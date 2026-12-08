#include "airside/browser/http_auth.h"

#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "base/functional/bind.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/no_destructor.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/sequenced_task_runner.h"
#include "components/strings/grit/components_strings.h"
#include "components/url_formatter/elide_url.h"
#include "content/public/browser/browser_context.h"
#include "content/public/browser/global_request_id.h"
#include "content/public/browser/navigation_controller.h"
#include "content/public/browser/navigation_entry.h"
#include "content/public/browser/navigation_handle.h"
#include "content/public/browser/navigation_throttle.h"
#include "content/public/browser/navigation_throttle_registry.h"
#include "content/public/browser/reload_type.h"
#include "content/public/browser/render_frame_host.h"
#include "content/public/browser/storage_partition.h"
#include "content/public/browser/web_contents.h"
#include "content/public/browser/web_contents_observer.h"
#include "content/public/browser/web_contents_user_data.h"
#include "net/base/auth.h"
#include "net/base/net_errors.h"
#include "net/http/http_response_headers.h"
#include "net/http/http_status_code.h"
#include "services/network/public/cpp/is_potentially_trustworthy.h"
#include "services/network/public/mojom/network_context.mojom.h"
#include "airside/browser/dialogs.h"
#include "airside/browser/tab.h"
#include "ui/base/l10n/l10n_util.h"

namespace airframe {

namespace {

using Callback = content::LoginDelegate::LoginAuthRequiredCallback;

class AuthPrompt;

std::vector<base::WeakPtr<AuthPrompt>>& AllPrompts() {
  static base::NoDestructor<std::vector<base::WeakPtr<AuthPrompt>>> prompts;
  return *prompts;
}

// LoginHandler (chrome/browser/ui/login/login_handler.cc): the "Sign in"
// prompt. Answering one answers the other prompts waiting for the same
// challenge in the same storage partition.
class AuthPrompt : public Dialog {
 public:
  AuthPrompt(Tab* tab,
             const net::AuthChallengeInfo& auth_info,
             const GURL& request_url,
             Callback callback)
      : tab_(tab), auth_info_(auth_info), callback_(std::move(callback)) {
    // LoginHandler::GetDialogStrings.
    GURL authority_url;
    if (auth_info.is_proxy) {
      authority_ = l10n_util::GetStringFUTF16(
          IDS_LOGIN_DIALOG_PROXY_AUTHORITY,
          url_formatter::FormatUrlForSecurityDisplay(
              auth_info.challenger.GetURL(), url_formatter::SchemeDisplay::SHOW));
      authority_url = auth_info.challenger.GetURL();
    } else {
      authority_ = url_formatter::FormatUrlForSecurityDisplay(request_url);
      authority_url = request_url;
    }
    if (!network::IsUrlPotentiallyTrustworthy(authority_url)) {
      explanation_ = l10n_util::GetStringUTF16(IDS_LOGIN_DIALOG_NOT_PRIVATE);
    }
    AllPrompts().push_back(weak_factory_.GetWeakPtr());
  }

  ~AuthPrompt() override {
    auto& all = AllPrompts();
    std::erase_if(all, [this](const auto& p) { return !p || p.get() == this; });
  }

  base::WeakPtr<AuthPrompt> GetWeakPtr() { return weak_factory_.GetWeakPtr(); }
  const net::AuthChallengeInfo& auth_info() const { return auth_info_; }
  Tab* tab() const { return tab_; }

  // Dialog:
  std::string kind() const override { return "auth"; }
  std::u16string title() const override {
    return l10n_util::GetStringUTF16(IDS_LOGIN_DIALOG_TITLE);
  }
  std::u16string message() const override {
    return explanation_.empty() ? authority_ : authority_ + u"\n" + explanation_;
  }
  std::u16string accept_label() const override {
    return l10n_util::GetStringUTF16(IDS_LOGIN_DIALOG_OK_BUTTON_LABEL);
  }
  bool blocks_page() const override { return false; }
  void Answer(const DialogAnswer& answer) override {
    if (answer.accept) {
      SetAuth(answer.username, answer.password);
    } else {
      CancelAuth(/*notify_others=*/true);
    }
  }

  // The request went away (content destroyed its LoginDelegate).
  void Withdraw() {
    callback_.Reset();
    tab_->RemoveDialog(this);
  }

  void SetAuth(const std::u16string& username, const std::u16string& password) {
    if (!callback_) {
      return;
    }
    Callback callback = std::move(callback_);
    NotifyOthers(/*supplied=*/true, username, password);
    tab_->RemoveDialog(this);
    std::move(callback).Run(net::AuthCredentials(username, password));
  }

  void CancelAuth(bool notify_others) {
    if (!callback_) {
      return;
    }
    Callback callback = std::move(callback_);
    if (notify_others) {
      NotifyOthers(/*supplied=*/false, {}, {});
    }
    tab_->RemoveDialog(this);
    std::move(callback).Run(std::nullopt);
  }

 protected:
  void AddJson(base::DictValue& json) const override {
    json.Set("proxy", auth_info_.is_proxy);
  }

 private:
  // LoginHandler::NotifyAuthSupplied / NotifyAuthCancelled /
  // OtherHandlerFinished.
  void NotifyOthers(bool supplied,
                    const std::u16string& username,
                    const std::u16string& password) {
    content::StoragePartition* partition =
        tab_->contents()->GetPrimaryMainFrame()->GetStoragePartition();
    std::vector<base::WeakPtr<AuthPrompt>> all = AllPrompts();
    for (auto& other : all) {
      if (!other || other.get() == this || !other->callback_) {
        continue;
      }
      if (other->tab()->contents()->GetBrowserContext() !=
              tab_->contents()->GetBrowserContext() ||
          !other->auth_info().MatchesExceptPath(auth_info_) ||
          other->tab()->contents()->GetPrimaryMainFrame()->GetStoragePartition() !=
              partition) {
        continue;
      }
      if (supplied) {
        other->SetAuth(username, password);
      } else {
        other->CancelAuth(/*notify_others=*/true);
      }
    }
  }

  const raw_ptr<Tab> tab_;
  const net::AuthChallengeInfo auth_info_;
  std::u16string authority_;
  std::u16string explanation_;
  Callback callback_;
  base::WeakPtrFactory<AuthPrompt> weak_factory_{this};
};

// HttpAuthCoordinator::LoginDelegateWrapper: content owns it while the
// request waits; when it goes, so does the prompt.
class PromptDelegate : public content::LoginDelegate {
 public:
  explicit PromptDelegate(base::WeakPtr<AuthPrompt> prompt)
      : prompt_(std::move(prompt)) {}
  ~PromptDelegate() override {
    if (prompt_) {
      prompt_->Withdraw();
    }
  }

 private:
  base::WeakPtr<AuthPrompt> prompt_;
};

// HttpAuthCoordinator::Flow::ShowDialog for a main-frame navigation (and
// do_not_prompt_for_login): no credentials now; LoginTabHelper prompts once
// the page commits.
class NoCredentialsDelegate : public content::LoginDelegate {
 public:
  explicit NoCredentialsDelegate(Callback callback) : callback_(std::move(callback)) {
    base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE, base::BindOnce(&NoCredentialsDelegate::Run,
                                  weak_factory_.GetWeakPtr()));
  }
  ~NoCredentialsDelegate() override = default;

 private:
  void Run() {
    if (callback_) {
      std::move(callback_).Run(std::nullopt);
    }
  }
  Callback callback_;
  base::WeakPtrFactory<NoCredentialsDelegate> weak_factory_{this};
};

bool ChallengeMatchesNavigation(const net::AuthChallengeInfo& challenge,
                                const GURL& url) {
  return challenge.is_proxy || challenge.challenger == url::SchemeHostPort(url);
}

// LoginTabHelper (chrome/browser/ui/login/login_tab_helper.cc).
class AuthTabHelper : public content::WebContentsObserver,
                      public content::WebContentsUserData<AuthTabHelper> {
 public:
  ~AuthTabHelper() override {
    if (prompt_) {
      prompt_->Withdraw();
    }
  }

  // content::WebContentsObserver:
  void DidStartNavigation(content::NavigationHandle* navigation_handle) override {
    if (!navigation_handle->IsInPrimaryMainFrame() ||
        navigation_handle->IsSameDocument()) {
      return;
    }
    if (prompt_) {
      prompt_->Withdraw();
      prompt_ = nullptr;
    }
  }

  void DidFinishNavigation(content::NavigationHandle* navigation_handle) override {
    if (!navigation_handle->IsInPrimaryMainFrame() ||
        navigation_handle->IsSameDocument()) {
      return;
    }
    navigation_entry_id_with_cancelled_prompt_ = 0;
    const int64_t cancelled = navigation_handle_id_with_cancelled_prompt_;
    navigation_handle_id_with_cancelled_prompt_ = 0;
    if (navigation_handle->GetNavigationId() == cancelled) {
      return;  // the server's own 401 page, after Cancel
    }
    if (!navigation_handle->GetAuthChallengeInfo() ||
        !ChallengeMatchesNavigation(*navigation_handle->GetAuthChallengeInfo(),
                                    navigation_handle->GetURL())) {
      return;
    }
    const int code = navigation_handle->GetResponseHeaders()->response_code();
    if (code != net::HTTP_PROXY_AUTHENTICATION_REQUIRED &&
        code != net::HTTP_UNAUTHORIZED) {
      return;
    }
    Tab* tab = Tab::FromWebContents(web_contents());
    if (!tab) {
      return;
    }
    challenge_ = *navigation_handle->GetAuthChallengeInfo();
    network_anonymization_key_ =
        navigation_handle->GetIsolationInfo().network_anonymization_key();
    auto prompt = std::make_unique<AuthPrompt>(
        tab, challenge_, navigation_handle->GetURL(),
        base::BindOnce(&AuthTabHelper::HandleCredentials,
                       weak_factory_.GetWeakPtr()));
    prompt_ = prompt->GetWeakPtr();
    tab->QueueDialog(std::move(prompt));
  }

  // LoginTabHelper::WillProcessMainFrameUnauthorizedResponse.
  content::NavigationThrottle::ThrottleCheckResult
  WillProcessMainFrameUnauthorizedResponse(content::NavigationHandle* handle) {
    content::NavigationEntry* pending =
        web_contents()->GetController().GetPendingEntry();
    if (pending && pending->GetUniqueID() == navigation_entry_id_with_cancelled_prompt_) {
      navigation_handle_id_with_cancelled_prompt_ = handle->GetNavigationId();
      if (handle->GetURL().SchemeIs(url::kHttpsScheme) &&
          handle->GetResponseHeaders()->response_code() ==
              net::HTTP_PROXY_AUTHENTICATION_REQUIRED) {
        return {content::NavigationThrottle::CANCEL,
                net::ERR_INVALID_AUTH_CREDENTIALS, "<html></html>"};
      }
      return content::NavigationThrottle::PROCEED;
    }
    if (!handle->GetAuthChallengeInfo() ||
        !ChallengeMatchesNavigation(*handle->GetAuthChallengeInfo(),
                                    handle->GetURL())) {
      return content::NavigationThrottle::PROCEED;
    }
    return {content::NavigationThrottle::CANCEL,
            net::ERR_INVALID_AUTH_CREDENTIALS, "<html></html>"};
  }

 private:
  friend class content::WebContentsUserData<AuthTabHelper>;

  explicit AuthTabHelper(content::WebContents* web_contents)
      : content::WebContentsObserver(web_contents),
        content::WebContentsUserData<AuthTabHelper>(*web_contents) {}

  void HandleCredentials(const std::optional<net::AuthCredentials>& credentials) {
    prompt_ = nullptr;
    if (credentials) {
      web_contents()
          ->GetBrowserContext()
          ->GetStoragePartition(web_contents()->GetSiteInstance())
          ->GetNetworkContext()
          ->AddAuthCacheEntry(challenge_, network_anonymization_key_, *credentials,
                              base::BindOnce(&AuthTabHelper::Reload,
                                             weak_factory_.GetWeakPtr()));
      return;
    }
    navigation_entry_id_with_cancelled_prompt_ =
        web_contents()->GetController().GetVisibleEntry()->GetUniqueID();
    base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE,
        base::BindOnce(&AuthTabHelper::Reload, weak_factory_.GetWeakPtr()));
  }

  void Reload() {
    web_contents()->GetController().Reload(content::ReloadType::NORMAL,
                                           /*check_for_repost=*/false);
  }

  base::WeakPtr<AuthPrompt> prompt_;
  net::AuthChallengeInfo challenge_;
  net::NetworkAnonymizationKey network_anonymization_key_;
  int navigation_entry_id_with_cancelled_prompt_ = 0;
  int64_t navigation_handle_id_with_cancelled_prompt_ = 0;
  base::WeakPtrFactory<AuthTabHelper> weak_factory_{this};

  WEB_CONTENTS_USER_DATA_KEY_DECL();
};

WEB_CONTENTS_USER_DATA_KEY_IMPL(AuthTabHelper);

// LoginNavigationThrottle.
class LoginNavigationThrottle : public content::NavigationThrottle {
 public:
  explicit LoginNavigationThrottle(content::NavigationThrottleRegistry& registry)
      : content::NavigationThrottle(registry) {}
  ~LoginNavigationThrottle() override = default;

  ThrottleCheckResult WillProcessResponse() override {
    if (navigation_handle()->IsSameDocument() ||
        !navigation_handle()->IsInPrimaryMainFrame()) {
      return PROCEED;
    }
    AuthTabHelper* helper =
        AuthTabHelper::FromWebContents(navigation_handle()->GetWebContents());
    const net::HttpResponseHeaders* headers =
        navigation_handle()->GetResponseHeaders();
    if (!helper || !headers) {
      return PROCEED;
    }
    if (headers->response_code() != net::HTTP_UNAUTHORIZED &&
        headers->response_code() != net::HTTP_PROXY_AUTHENTICATION_REQUIRED) {
      return PROCEED;
    }
    return helper->WillProcessMainFrameUnauthorizedResponse(navigation_handle());
  }
  const char* GetNameForLogging() override { return "LoginNavigationThrottle"; }
};

}  // namespace

std::unique_ptr<content::LoginDelegate> CreateLoginDelegate(
    const net::AuthChallengeInfo& auth_info,
    content::WebContents* web_contents,
    const content::GlobalRequestID& request_id,
    bool is_request_for_primary_main_frame_navigation,
    const GURL& url,
    scoped_refptr<net::HttpResponseHeaders> response_headers,
    bool do_not_prompt_for_login,
    Callback auth_required_callback) {
  Tab* tab = Tab::FromWebContents(web_contents);
  if (do_not_prompt_for_login || !tab) {
    return std::make_unique<NoCredentialsDelegate>(std::move(auth_required_callback));
  }
  if (is_request_for_primary_main_frame_navigation) {
    AuthTabHelper::CreateForWebContents(web_contents);
    return std::make_unique<NoCredentialsDelegate>(std::move(auth_required_callback));
  }
  auto prompt = std::make_unique<AuthPrompt>(tab, auth_info, url,
                                             std::move(auth_required_callback));
  base::WeakPtr<AuthPrompt> weak = prompt->GetWeakPtr();
  tab->QueueDialog(std::move(prompt));
  return std::make_unique<PromptDelegate>(weak);
}

void AddLoginNavigationThrottle(content::NavigationThrottleRegistry& registry) {
  registry.AddThrottle(std::make_unique<LoginNavigationThrottle>(registry));
}

}  // namespace airframe

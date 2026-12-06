#include "tewaza/browser/external_protocol.h"

#import <AppKit/AppKit.h>

#include <memory>
#include <string>
#include <string_view>

#include "base/apple/bundle_locations.h"
#include "base/apple/foundation_util.h"
#include "base/types/optional_util.h"
#include "base/containers/fixed_flat_set.h"
#include "base/memory/raw_ptr.h"
#include "base/strings/escape.h"
#include "base/strings/string_util.h"
#include "base/strings/sys_string_conversions.h"
#include "base/strings/utf_string_conversions.h"
#include "components/prefs/pref_registry_simple.h"
#include "components/prefs/pref_service.h"
#include "components/prefs/scoped_user_pref_update.h"
#include "components/url_formatter/elide_url.h"
#include "content/public/browser/render_frame_host.h"
#include "net/base/apple/url_conversions.h"
#include "services/network/public/cpp/is_potentially_trustworthy.h"
#include "services/network/public/cpp/web_sandbox_flags.h"
#include "services/network/public/mojom/web_sandbox_flags.mojom.h"
#include "tewaza/browser/chrome_strings.h"
#include "tewaza/browser/dialogs.h"
#include "tewaza/browser/profile.h"
#include "tewaza/browser/tab.h"
#include "third_party/blink/public/mojom/devtools/console_message.mojom.h"
#include "ui/gfx/text_elider.h"

namespace tewaza {

namespace {

// Chrome's prefs (chrome/common/pref_names.h).
constexpr char kAllowedOriginProtocolPairs[] =
    "protocol_handler.allowed_origin_protocol_pairs";
constexpr char kShowAlwaysOpenCheckbox[] =
    "external_protocol_dialog.show_always_open_checkbox";

// external_protocol_handler.cc: schemes that are never handed to the OS.
constexpr auto kDeniedSchemes = base::MakeFixedFlatSet<std::string_view>({
    "afp", "applescript", "data", "disk", "disks", "file", "hcp", "ie.http",
    "javascript", "mk", "ms-help", "nntp", "res", "shell", "vbscript",
    "view-source", "vnd.ms.radio",
});

// One launch per user interaction (ExternalProtocolHandler's
// g_accept_requests).
bool g_accept_requests = true;

enum class BlockState { kDontBlock, kBlock, kUnknown };

bool MayRememberAllowDecisionsForThisOrigin(const url::Origin* origin) {
  return origin && network::IsOriginPotentiallyTrustworthy(*origin);
}

// ExternalProtocolHandler::GetBlockState (enterprise policy aside; the
// "local+" prefix feature is off by default).
BlockState GetBlockState(const std::string& scheme,
                         const url::Origin* initiating_origin,
                         PrefService* prefs) {
  if (!g_accept_requests || scheme.length() == 1 ||
      kDeniedSchemes.contains(scheme)) {
    return BlockState::kBlock;
  }
  if (scheme == "mailto") {
    return BlockState::kDontBlock;
  }
  if (prefs && MayRememberAllowDecisionsForThisOrigin(initiating_origin)) {
    const base::DictValue* for_origin =
        prefs->GetDict(kAllowedOriginProtocolPairs)
            .FindDict(initiating_origin->Serialize());
    if (for_origin && for_origin->FindBool(scheme).value_or(false)) {
      return BlockState::kDontBlock;
    }
  }
  return BlockState::kUnknown;
}

void AddMessageToConsole(const content::WeakDocumentPtr& document,
                         blink::mojom::ConsoleMessageLevel level,
                         const std::string& message) {
  if (content::RenderFrameHost* rfh = document.AsRenderFrameHostIfValid()) {
    rfh->AddMessageToConsole(level, message);
  }
}

// shell_integration::GetApplicationNameForScheme (shell_integration_mac.mm).
std::u16string ApplicationNameForScheme(const GURL& url) {
  NSURL* ns_url = net::NSURLWithGURL(url);
  NSURL* app_url =
      ns_url ? [NSWorkspace.sharedWorkspace URLForApplicationToOpenURL:ns_url] : nil;
  if (!app_url) {
    return {};
  }
  return base::SysNSStringToUTF16(
      [NSFileManager.defaultManager displayNameAtPath:app_url.path]);
}

// Whether this app is the scheme's default handler (Chrome: IS_DEFAULT).
bool WeAreDefaultHandler(const GURL& url) {
  NSURL* ns_url = net::NSURLWithGURL(url);
  NSURL* app_url =
      ns_url ? [NSWorkspace.sharedWorkspace URLForApplicationToOpenURL:ns_url] : nil;
  NSURL* ours = base::apple::OuterBundleURL();
  return app_url && ours &&
         [app_url.URLByStandardizingPath isEqual:ours.URLByStandardizingPath];
}

// LaunchUrlWithoutSecurityCheckWithDelegate.
void LaunchWithoutSecurityCheck(const GURL& url,
                                content::WebContents* web_contents,
                                const content::WeakDocumentPtr& initiator_document) {
  if (!web_contents) {
    return;
  }
  AddMessageToConsole(initiator_document, blink::mojom::ConsoleMessageLevel::kInfo,
                      "Launched external handler for '" +
                          url.possibly_invalid_spec() + "'.");
  if (NSURL* ns_url = net::NSURLWithGURL(url)) {
    [NSWorkspace.sharedWorkspace openURL:ns_url];  // platform_util::OpenExternal
  }
  // A tab that existed only to open the app goes, if it isn't the only one.
  if (web_contents->GetController().IsInitialNavigation()) {
    if (Tab* tab = Tab::FromWebContents(web_contents)) {
      tab->CloseIfNotAlone();
    }
  }
}

// ExternalProtocolDialog (chrome/browser/ui/views/external_protocol_dialog.cc).
class ProtocolDialog : public Dialog {
 public:
  ProtocolDialog(Tab* tab,
                 const GURL& url,
                 const std::u16string& program_name,
                 const std::optional<url::Origin>& initiating_origin,
                 content::WeakDocumentPtr initiator_document)
      : tab_(tab),
        url_(url),
        program_name_(program_name),
        initiating_origin_(initiating_origin),
        initiator_document_(std::move(initiator_document)) {
    PrefService* prefs = Profile::FromBrowserContext(
                             tab->contents()->GetBrowserContext())
                             ->prefs();
    show_remember_ = prefs && prefs->GetBoolean(kShowAlwaysOpenCheckbox) &&
                     MayRememberAllowDecisionsForThisOrigin(
                         base::OptionalToPtr(initiating_origin_));
  }

  std::string kind() const override { return "protocol"; }
  std::u16string title() const override {
    std::u16string elided;
    gfx::ElideString(program_name_, /*kMaxCommandCharsToDisplay=*/32, &elided);
    return base::ReplaceStringPlaceholders(
        std::u16string(chrome_strings::kEXTERNAL_PROTOCOL_TITLE),
        std::vector<std::u16string>{elided}, nullptr);
  }
  std::u16string message() const override {
    if (!initiating_origin_ || initiating_origin_->opaque()) {
      return chrome_strings::kEXTERNAL_PROTOCOL_MESSAGE;
    }
    return base::ReplaceStringPlaceholders(
        std::u16string(chrome_strings::kEXTERNAL_PROTOCOL_MESSAGE_WITH_INITIATING_ORIGIN),
        std::vector<std::u16string>{
            url_formatter::FormatOriginForSecurityDisplay(*initiating_origin_)},
        nullptr);
  }
  std::u16string accept_label() const override {
    return base::ReplaceStringPlaceholders(
        std::u16string(chrome_strings::kEXTERNAL_PROTOCOL_OK_BUTTON_TEXT),
        std::vector<std::u16string>{program_name_}, nullptr);
  }
  std::u16string cancel_label() const override {
    return chrome_strings::kEXTERNAL_PROTOCOL_CANCEL_BUTTON_TEXT;
  }
  bool cancel_is_default() const override { return true; }
  bool blocks_page() const override { return false; }

  void Answer(const DialogAnswer& answer) override {
    base::WeakPtr<content::WebContents> contents = tab_->contents()->GetWeakPtr();
    const GURL url = url_;
    const bool remember = show_remember_ && answer.remember;
    const std::optional<url::Origin> origin = initiating_origin_;
    content::WeakDocumentPtr document = initiator_document_;
    tab_->RemoveDialog(this);
    if (!answer.accept || !contents) {
      return;
    }
    if (remember) {
      // ExternalProtocolHandler::SetBlockState(DONT_BLOCK).
      Profile* profile = Profile::FromBrowserContext(contents->GetBrowserContext());
      if (PrefService* prefs = profile->prefs()) {
        ScopedDictPrefUpdate update(prefs, kAllowedOriginProtocolPairs);
        base::DictValue* for_origin = update->EnsureDict(origin->Serialize());
        for_origin->Set(url.GetScheme(), true);
      }
    }
    LaunchWithoutSecurityCheck(url, contents.get(), document);
  }

 protected:
  void AddJson(base::DictValue& json) const override {
    json.Set("app", base::UTF16ToUTF8(program_name_));
    json.Set("url", url_.possibly_invalid_spec());
    if (show_remember_) {
      json.Set("remember",
               base::UTF16ToUTF8(base::ReplaceStringPlaceholders(
                   std::u16string(chrome_strings::kEXTERNAL_PROTOCOL_CHECKBOX_PER_ORIGIN_TEXT),
                   std::vector<std::u16string>{url_formatter::FormatOriginForSecurityDisplay(
                       *initiating_origin_,
                       url_formatter::SchemeDisplay::OMIT_CRYPTOGRAPHIC)},
                   nullptr)));
    }
  }

 private:
  const raw_ptr<Tab> tab_;
  const GURL url_;
  const std::u16string program_name_;
  const std::optional<url::Origin> initiating_origin_;
  const content::WeakDocumentPtr initiator_document_;
  bool show_remember_ = false;
};

}  // namespace

void LaunchExternalProtocol(const GURL& url,
                            content::WebContents::Getter web_contents_getter,
                            ui::PageTransition page_transition,
                            bool is_primary_main_frame,
                            network::mojom::WebSandboxFlags sandbox_flags,
                            bool has_user_gesture,
                            const std::optional<url::Origin>& initiating_origin,
                            content::WeakDocumentPtr initiator_document) {
  content::WebContents* web_contents = web_contents_getter.Run();
  if (!web_contents) {
    return;
  }
  // LaunchURL: a sandboxed frame needs one of Chrome's allow-* tokens
  // (kSandboxExternalProtocolBlocked is on by default).
  if (!is_primary_main_frame) {
    using SandboxFlags = network::mojom::WebSandboxFlags;
    auto allow = [&](SandboxFlags flag) {
      return (sandbox_flags & flag) == SandboxFlags::kNone;
    };
    if (!allow(SandboxFlags::kTopNavigationToCustomProtocols) &&
        !(allow(SandboxFlags::kTopNavigationByUserActivation) && has_user_gesture)) {
      web_contents->GetPrimaryMainFrame()->AddMessageToConsole(
          blink::mojom::ConsoleMessageLevel::kError,
          "Navigation to external protocol blocked by sandbox, because it "
          "doesn't contain any of: "
          "'allow-top-navigation-to-custom-protocols', "
          "'allow-top-navigation-by-user-activation', "
          "'allow-top-navigation', or "
          "'allow-popups'. See "
          "https://chromestatus.com/feature/5680742077038592 and "
          "https://chromeenterprise.google/policies/"
          "#SandboxExternalProtocolBlocked");
      return;
    }
  }

  // ExternalProtocolHandler::LaunchUrl.
  if (!g_accept_requests &&
      (ui::PageTransitionCoreTypeIs(page_transition, ui::PAGE_TRANSITION_AUTO_BOOKMARK) ||
       ui::PageTransitionCoreTypeIs(page_transition, ui::PAGE_TRANSITION_TYPED))) {
    g_accept_requests = true;
  }
  const GURL escaped_url(base::EscapeExternalHandlerValue(url.spec()));
  PrefService* prefs =
      Profile::FromBrowserContext(web_contents->GetBrowserContext())->prefs();
  const BlockState block_state = GetBlockState(
      escaped_url.GetScheme(), base::OptionalToPtr(initiating_origin), prefs);
  if (block_state == BlockState::kBlock) {
    AddMessageToConsole(initiator_document, blink::mojom::ConsoleMessageLevel::kError,
                        "Not allowed to launch '" + url.possibly_invalid_spec() +
                            "'" +
                            (g_accept_requests
                                 ? "."
                                 : " because a user gesture is required."));
    return;
  }
  g_accept_requests = false;

  std::optional<url::Origin> origin_or_precursor;
  if (initiating_origin) {
    origin_or_precursor =
        initiating_origin->opaque()
            ? url::Origin::Create(
                  initiating_origin->GetTupleOrPrecursorTupleIfOpaque().GetURL())
            : *initiating_origin;
  }
  // OnDefaultSchemeClientWorkerFinished.
  if (WeAreDefaultHandler(escaped_url)) {
    return;
  }
  if (block_state == BlockState::kUnknown) {
    content::WebContents* outermost = web_contents->GetOutermostWebContents();
    Tab* tab = Tab::FromWebContents(outermost);
    const std::u16string program_name = ApplicationNameForScheme(escaped_url);
    if (!tab || program_name.empty()) {
      return;  // RunExternalProtocolDialog: no app, no dialog
    }
    tab->QueueDialog(std::make_unique<ProtocolDialog>(
        tab, escaped_url, program_name, origin_or_precursor,
        std::move(initiator_document)));
    return;
  }
  LaunchWithoutSecurityCheck(escaped_url, web_contents, initiator_document);
}

void PermitExternalProtocolLaunch() {
  g_accept_requests = true;
}

void RegisterExternalProtocolPrefs(PrefRegistrySimple* registry) {
  registry->RegisterDictionaryPref(kAllowedOriginProtocolPairs);
  registry->RegisterBooleanPref(kShowAlwaysOpenCheckbox, true);
}

}  // namespace tewaza

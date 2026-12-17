// MOCK (see browser/mocks/README.md and platform_authenticator.h).

#include "airside/browser/mocks/platform_authenticator.h"

#include "build/build_config.h"

#include <algorithm>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "base/base64.h"
#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/files/important_file_writer.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/no_destructor.h"
#include "base/scoped_observation.h"
#include "base/strings/string_util.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/sequenced_task_runner.h"
#include "base/task/thread_pool.h"
#include "base/values.h"
#include "content/public/browser/authenticator_request_client_delegate.h"
#include "content/public/browser/global_routing_id.h"
#include "content/public/browser/render_frame_host.h"
#include "content/public/browser/web_contents.h"
#include "device/fido/fido_authenticator.h"
#include "device/fido/fido_device_discovery.h"
#include "device/fido/fido_request_handler_base.h"
#include "device/fido/public/fido_transport_protocol.h"
#include "device/fido/public/public_key_credential_rp_entity.h"
#include "device/fido/public/public_key_credential_user_entity.h"
#include "device/fido/virtual_ctap2_device.h"
#include "device/fido/virtual_fido_device.h"
#include "device/fido/virtual_fido_device_authenticator.h"
#include "airside/browser/chrome_strings.h"
#include "airside/browser/dialogs.h"
#include "airside/browser/profile.h"
#include "airside/browser/tab.h"

namespace airframe::mocks {

namespace {

using State = device::VirtualFidoDevice::State;
using Registration = device::VirtualFidoDevice::RegistrationData;

constexpr base::FilePath::CharType kFileName[] =
    FILE_PATH_LITERAL("Airframe Passkeys.json");
// Its name before the rename to Airside (moved to kFileName when read).
constexpr base::FilePath::CharType kOldFileName[] =
    FILE_PATH_LITERAL("Tewaza Passkeys.json");

// Touch ID's shape (device/fido/mac): a platform authenticator with
// discoverable credentials and biometric user verification, ES256 keys,
// "none" attestation.
device::VirtualCtap2Device::Config TouchIdConfig() {
  device::VirtualCtap2Device::Config config;
  config.is_platform_authenticator = true;
  config.internal_uv_support = true;
  config.resident_key_support = true;
  config.always_uv = true;
  config.none_attestation = true;
  config.transports_in_get_info = {device::FidoTransportProtocol::kInternal};
  return config;
}

// ---- passkeys kept per profile ----------------------------------------------

std::string Serialize(const State& state) {
  base::ListValue list;
  for (const auto& [id, reg] : state.registrations) {
    base::DictValue d;
    d.Set("id", base::Base64Encode(id));
    d.Set("key", base::Base64Encode(reg.private_key->GetPKCS8PrivateKey()));
    d.Set("rp_hash", base::Base64Encode(reg.application_parameter));
    d.Set("counter", static_cast<int>(reg.counter.value_or(0)));
    d.Set("resident", reg.is_resident);
    d.Set("protection", static_cast<int>(reg.protection));
    if (reg.rp) {
      d.Set("rp_id", reg.rp->id);
      if (reg.rp->name) {
        d.Set("rp_name", *reg.rp->name);
      }
    }
    if (reg.user) {
      d.Set("user_id", base::Base64Encode(reg.user->id));
      if (reg.user->name) {
        d.Set("user_name", *reg.user->name);
      }
      if (reg.user->display_name) {
        d.Set("user_display_name", *reg.user->display_name);
      }
    }
    list.Append(std::move(d));
  }
  return base::WriteJson(list).value_or("[]");
}

void Deserialize(const std::string& json, State& state) {
  std::optional<base::Value> value = base::JSONReader::Read(json, 0);
  if (!value || !value->is_list()) {
    return;
  }
  for (const base::Value& item : value->GetList()) {
    const base::DictValue* d = item.GetIfDict();
    if (!d) {
      continue;
    }
    auto bytes = [&](const char* key) -> std::optional<std::vector<uint8_t>> {
      const std::string* s = d->FindString(key);
      return s ? base::Base64Decode(*s) : std::nullopt;
    };
    std::optional<std::vector<uint8_t>> id = bytes("id");
    std::optional<std::vector<uint8_t>> key = bytes("key");
    std::optional<std::vector<uint8_t>> rp_hash = bytes("rp_hash");
    if (!id || !key || !rp_hash || rp_hash->size() != device::kRpIdHashLength) {
      continue;
    }
    auto private_key = device::VirtualFidoDevice::PrivateKey::FromPKCS8(*key);
    if (!private_key) {
      continue;
    }
    Registration reg;
    reg.private_key = std::move(*private_key);
    base::span(reg.application_parameter).copy_from(*rp_hash);
    reg.counter = static_cast<uint32_t>(d->FindInt("counter").value_or(0));
    reg.is_resident = d->FindBool("resident").value_or(false);
    reg.protection =
        static_cast<device::CredProtect>(d->FindInt("protection").value_or(1));
    if (const std::string* rp_id = d->FindString("rp_id")) {
      const std::string* rp_name = d->FindString("rp_name");
      reg.rp = device::PublicKeyCredentialRpEntity(
          *rp_id, rp_name ? std::optional<std::string>(*rp_name) : std::nullopt);
    }
    if (std::optional<std::vector<uint8_t>> user_id = bytes("user_id")) {
      const std::string* name = d->FindString("user_name");
      const std::string* display = d->FindString("user_display_name");
      reg.user = device::PublicKeyCredentialUserEntity(
          *user_id, name ? std::optional<std::string>(*name) : std::nullopt,
          display ? std::optional<std::string>(*display) : std::nullopt);
    }
    state.registrations.emplace(std::move(*id), std::move(reg));
  }
}

struct Store {
  scoped_refptr<State> state;
  base::FilePath file;  // empty: a temporary profile, kept in memory
};

std::map<base::FilePath, Store>& Stores() {
  static base::NoDestructor<std::map<base::FilePath, Store>> stores;
  return *stores;
}

scoped_refptr<base::SequencedTaskRunner> FileRunner() {
  static base::NoDestructor<scoped_refptr<base::SequencedTaskRunner>> runner(
      base::ThreadPool::CreateSequencedTaskRunner(
          {base::MayBlock(), base::TaskShutdownBehavior::BLOCK_SHUTDOWN}));
  return *runner;
}

Store& StoreFor(Profile* profile) {
  auto [it, added] = Stores().try_emplace(profile->GetPath());
  Store& store = it->second;
  if (added) {
    store.state = base::MakeRefCounted<State>();
    store.state->transport = device::FidoTransportProtocol::kInternal;
    // A Mac whose owner has enrolled a fingerprint.
    store.state->fingerprints_enrolled = true;
    if (!profile->temporary()) {
      store.file = profile->GetPath().Append(kFileName);
      FileRunner()->PostTaskAndReplyWithResult(
          FROM_HERE,
          base::BindOnce(
              [](base::FilePath file) {
                const base::FilePath old = file.DirName().Append(kOldFileName);
                if (!base::PathExists(file) && base::PathExists(old)) {
                  base::Move(old, file);
                }
                std::string json;
                base::ReadFileToString(file, &json);
                return json;
              },
              store.file),
          base::BindOnce(
              [](scoped_refptr<State> state, std::string json) {
                Deserialize(json, *state);
              },
              store.state));
    }
  }
  return store;
}

void Save(const Store& store) {
  if (store.file.empty()) {
    return;
  }
  FileRunner()->PostTask(
      FROM_HERE, base::BindOnce(
                     [](base::FilePath file, std::string json) {
                       base::ImportantFileWriter::WriteFileAtomically(file, json);
                       base::SetPosixFilePermissions(file, 0600);
                     },
                     store.file, Serialize(*store.state)));
}

// ---- the authenticator --------------------------------------------------------

class Discovery : public device::FidoDeviceDiscovery {
 public:
  explicit Discovery(scoped_refptr<device::VirtualFidoDevice::State> state)
      : FidoDeviceDiscovery(device::FidoTransportProtocol::kInternal),
        state_(std::move(state)) {}
  ~Discovery() override = default;

 private:
  void StartInternal() override {
    // The wrapper answers the platform-credential queries a platform
    // authenticator gets (as content's virtual authenticators do).
    AddAuthenticator(std::make_unique<device::VirtualFidoDeviceAuthenticator>(
        std::make_unique<device::VirtualCtap2Device>(state_, TouchIdConfig())));
    base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE, base::BindOnce(&Discovery::NotifyDiscoveryStarted,
                                  weak_factory_.GetWeakPtr(), /*success=*/true));
  }

  scoped_refptr<device::VirtualFidoDevice::State> state_;
  base::WeakPtrFactory<Discovery> weak_factory_{this};
};

class PasskeyRequestDelegate;

// A person continues to macOS verification or cancels. With several saved
// passkeys, the next dialog chooses one (Chrome's "Choose a passkey").
class PasskeyDialog : public Dialog {
 public:
  PasskeyDialog(Tab* tab,
                std::u16string title,
                std::u16string message,
                std::vector<std::string> accounts,
                base::OnceCallback<void(const DialogAnswer&)> answer,
                bool unavailable = false)
      : tab_(tab),
        title_(std::move(title)),
        message_(std::move(message)),
        accounts_(std::move(accounts)),
        answer_(std::move(answer)),
        unavailable_(unavailable) {}

  std::string kind() const override { return "passkey"; }
  std::u16string title() const override { return title_; }
  std::u16string message() const override { return message_; }
  std::u16string accept_label() const override {
    return unavailable_ ? u"Close" : chrome_strings::kWEBAUTHN_CONTINUE;
  }
  std::u16string cancel_label() const override {
    return unavailable_ ? std::u16string() : Dialog::cancel_label();
  }
  bool blocks_page() const override { return false; }
  std::string Problem(const DialogAnswer& answer) const override {
    if (answer.accept && !accounts_.empty() && !answer.text.empty() &&
        !std::ranges::contains(accounts_, base::UTF16ToUTF8(answer.text))) {
      return "not one of the passkeys: " + base::UTF16ToUTF8(answer.text);
    }
    return {};
  }
  void Answer(const DialogAnswer& answer) override {
    auto callback = std::move(answer_);
    tab_->RemoveDialog(this);
    if (callback) {
      std::move(callback).Run(answer);
    }
  }

 protected:
  void AddJson(base::DictValue& json) const override {
    if (!accounts_.empty()) {
      base::ListValue list;
      for (const auto& a : accounts_) {
        list.Append(a);
      }
      json.Set("accounts", std::move(list));
    }
  }

 private:
  const raw_ptr<Tab> tab_;
  const std::u16string title_;
  const std::u16string message_;
  const std::vector<std::string> accounts_;
  base::OnceCallback<void(const DialogAnswer&)> answer_;
  const bool unavailable_;
};

std::u16string WithSite(const char16_t* format, const std::string& site) {
  return base::ReplaceStringPlaceholders(
      std::u16string(format), std::vector<std::u16string>{base::UTF8ToUTF16(site)},
      nullptr);
}

// The request delegate (Chrome's is ChromeAuthenticatorRequestDelegate and
// its dialogs): hold platform dispatch until the person responds in the tab.
class PasskeyRequestDelegate : public content::AuthenticatorRequestClientDelegate {
 public:
  explicit PasskeyRequestDelegate(content::RenderFrameHost* render_frame_host)
      : frame_(render_frame_host->GetGlobalId()) {
    if (UsePlatformAuthenticatorMock()) {
      store_ = StoreFor(
          Profile::FromBrowserContext(render_frame_host->GetBrowserContext()));
    }
  }

  ~PasskeyRequestDelegate() override {
    if (dialog_) {
      if (Tab* tab = GetTab()) {
        tab->RemoveDialog(dialog_.get());
      }
    }
    if (store_) {
      Save(*store_);
    }
  }

  // content::AuthenticatorRequestClientDelegate:
  void ConfigureDiscoveries(
      const url::Origin& origin,
      const std::string& rp_id,
      RequestSource request_source,
      device::FidoRequestType request_type,
      std::optional<device::ResidentKeyRequirement> resident_key_requirement,
      device::UserVerificationRequirement user_verification_requirement,
      bool cmtg_key_requested,
      std::optional<std::string_view> user_name,
      bool is_enclave_authenticator_available,
      device::FidoDiscoveryFactory* fido_discovery_factory) override {
    AuthenticatorRequestClientDelegate::ConfigureDiscoveries(
        origin, rp_id, request_source, request_type, resident_key_requirement,
        user_verification_requirement, cmtg_key_requested, user_name,
        is_enclave_authenticator_available, fido_discovery_factory);
    rp_id_ = rp_id;
    request_type_ = request_type;
  }

  void SetUIPresentation(UIPresentation ui_presentation) override {
    AuthenticatorRequestClientDelegate::SetUIPresentation(ui_presentation);
    presentation_ = ui_presentation;
  }

  void RegisterActionCallbacks(
      base::OnceClosure cancel_callback,
      base::OnceClosure immediate_not_found_callback,
      base::RepeatingClosure start_over_callback,
      AccountPreselectedCallback account_preselected_callback,
      PasswordSelectedCallback password_selected_callback,
      device::FidoRequestHandlerBase::RequestCallback request_callback,
      base::OnceClosure cancel_ui_timeout_callback,
      base::RepeatingClosure bluetooth_adapter_power_on_callback,
      base::RepeatingCallback<
          void(device::FidoRequestHandlerBase::BlePermissionCallback)>
          request_ble_permission_callback) override {
    cancel_ = std::move(cancel_callback);
    dispatch_ = std::move(request_callback);
  }

  // As ChromeAuthenticatorRequestDelegate: watch the request.
  void StartObserving(device::FidoRequestHandlerBase* request_handler) override {
    observation_.Observe(request_handler);
  }
  void StopObserving(device::FidoRequestHandlerBase* request_handler) override {
    observation_.Reset();
  }

  std::vector<std::unique_ptr<device::FidoDiscoveryBase>> CreatePlatformDiscoveries()
      override {
    std::vector<std::unique_ptr<device::FidoDiscoveryBase>> discoveries;
    if (store_) {
      discoveries.push_back(std::make_unique<Discovery>(store_->state));
    }
    return discoveries;
  }

  bool EmbedderControlsAuthenticatorDispatch(
      const device::FidoAuthenticator& authenticator) override {
    return authenticator.AuthenticatorTransport() ==
           device::FidoTransportProtocol::kInternal;
  }

  void FidoAuthenticatorAdded(const device::FidoAuthenticator& authenticator) override {
    if (authenticator.AuthenticatorTransport() ==
        device::FidoTransportProtocol::kInternal) {
      authenticator_id_ = authenticator.GetId();
      MaybeAsk();
    }
  }

  void OnTransportAvailabilityEnumerated(
      device::FidoRequestHandlerBase::TransportAvailabilityInfo data) override {
    no_match_ = data.has_platform_authenticator_credential ==
                device::FidoRequestHandlerBase::RecognizedCredential::
                    kNoRecognizedCredential;
    enumerated_ = true;
    MaybeAsk();
  }

  void SelectAccount(
      std::vector<device::AuthenticatorGetAssertionResponse> responses,
      base::OnceCallback<void(device::AuthenticatorGetAssertionResponse)> callback)
      override {
    if (responses.size() == 1) {
      std::move(callback).Run(std::move(responses[0]));
      return;
    }
    Tab* tab = GetTab();
    if (!tab || responses.empty()) {
      if (cancel_) {
        std::move(cancel_).Run();
      }
      return;
    }
    std::vector<std::string> accounts;
    for (const auto& r : responses) {
      accounts.push_back(r.user_entity && r.user_entity->name
                             ? *r.user_entity->name
                             : std::string());
    }
    auto dialog = std::make_unique<PasskeyDialog>(
        tab, chrome_strings::kWEBAUTHN_CHOOSE_PASSKEY_TITLE,
        WithSite(chrome_strings::kWEBAUTHN_CHOOSE_PASSKEY_FOR_RP_TITLE, rp_id_),
        accounts,
        base::BindOnce(
            [](base::WeakPtr<PasskeyRequestDelegate> self,
               std::vector<device::AuthenticatorGetAssertionResponse> responses,
               std::vector<std::string> accounts,
               base::OnceCallback<void(device::AuthenticatorGetAssertionResponse)>
                   callback,
               const DialogAnswer& answer) {
              if (!self) {
                return;
              }
              self->dialog_ = nullptr;
              if (!answer.accept) {
                if (self->cancel_) {
                  std::move(self->cancel_).Run();
                }
                return;
              }
              size_t index = 0;
              const std::string chosen = base::UTF16ToUTF8(answer.text);
              for (size_t i = 0; i < accounts.size(); ++i) {
                if (accounts[i] == chosen) {
                  index = i;
                }
              }
              std::move(callback).Run(std::move(responses[index]));
            },
            weak_factory_.GetWeakPtr(), std::move(responses), accounts,
            std::move(callback)));
    dialog_ = dialog->AsWeakPtr();
    tab->QueueDialog(std::move(dialog));
  }

 private:
  Tab* GetTab() const {
    content::RenderFrameHost* rfh = content::RenderFrameHost::FromID(frame_);
    return rfh ? Tab::FromWebContents(content::WebContents::FromRenderFrameHost(rfh))
               : nullptr;
  }

  void DispatchIfVerified(bool verified) {
    if (verified) {
      dispatch_.Run(authenticator_id_);
    } else if (cancel_) {
      std::move(cancel_).Run();
    }
  }

  void Continue(bool unavailable, const DialogAnswer& answer) {
    dialog_ = nullptr;
    if (unavailable || !answer.accept) {
      DispatchIfVerified(false);
      return;
    }
    if (!store_) {
      // Chromium's signed keychain authenticator does its own verification.
      dispatch_.Run(authenticator_id_);
      return;
    }
#if BUILDFLAG(IS_MAC)
    // The software device has no biometric sensor. A dialog answer (including
    // one from the API) may request verification, never grant it.
    const bool create = request_type_ == device::FidoRequestType::kMakeCredential;
    verification_ = VerifyPasskey(
        WithSite(create ? u"create a passkey for $1" : u"use a passkey for $1",
                 rp_id_),
        base::BindOnce(&PasskeyRequestDelegate::DispatchIfVerified,
                       weak_factory_.GetWeakPtr()));
#endif
  }

  // Once the authenticator is there: ask in the tab first. Passkey
  // autofill, ambient and upgrade requests wait for a person instead, as in
  // Chrome where they need a click in the page.
  void MaybeAsk() {
    if (asked_ || !enumerated_ || authenticator_id_.empty() || !dispatch_) {
      return;
    }
    if (presentation_ == UIPresentation::kAutofill ||
        presentation_ == UIPresentation::kAmbient ||
        presentation_ == UIPresentation::kPasskeyUpgrade) {
      return;
    }
    Tab* tab = GetTab();
    if (!tab) {
      return;
    }
    asked_ = true;
    const bool create = request_type_ == device::FidoRequestType::kMakeCredential;
    std::u16string title = WithSite(
        create ? chrome_strings::kWEBAUTHN_CREATE_PASSKEY_TITLE
               : chrome_strings::kWEBAUTHN_CHOOSE_PASSKEY_FOR_RP_TITLE,
        rp_id_);
    std::u16string message = u"Continue to verify your identity on this Mac.";
    bool unavailable = !create && no_match_;
    if (unavailable) {
      title = WithSite(u"No matching passkey for $1", rp_id_);
      message = u"There’s no matching passkey in this Airside profile. "
                u"Try another sign-in method.";
    }
#if BUILDFLAG(IS_MAC)
    else if (store_ && !CanVerifyPasskey()) {
      unavailable = true;
      message = u"This Mac can’t verify your identity right now. "
                u"Try another sign-in method.";
    }
#endif
    auto dialog = std::make_unique<PasskeyDialog>(
        tab, std::move(title), std::move(message), std::vector<std::string>(),
        base::BindOnce(&PasskeyRequestDelegate::Continue,
                       weak_factory_.GetWeakPtr(), unavailable),
        unavailable);
    dialog_ = dialog->AsWeakPtr();
    tab->QueueDialog(std::move(dialog));
  }

  const content::GlobalRenderFrameHostId frame_;
  std::optional<Store> store_;
  base::OnceClosure verification_;
  std::string rp_id_;
  device::FidoRequestType request_type_ = device::FidoRequestType::kMakeCredential;
  UIPresentation presentation_ = UIPresentation::kModal;
  base::OnceClosure cancel_;
  device::FidoRequestHandlerBase::RequestCallback dispatch_;
  std::string authenticator_id_;
  bool no_match_ = false;
  bool enumerated_ = false;
  bool asked_ = false;
  base::WeakPtr<Dialog> dialog_;
  base::ScopedObservation<device::FidoRequestHandlerBase,
                          device::FidoRequestHandlerBase::Observer>
      observation_{this};
  base::WeakPtrFactory<PasskeyRequestDelegate> weak_factory_{this};
};

}  // namespace

void PreloadPasskeys(Profile* profile) {
  if (UsePlatformAuthenticatorMock()) {
    StoreFor(profile);
  }
}

bool UsePlatformAuthenticatorMock() {
#if defined(AIRFRAME_WEBAUTHN_KEYCHAIN_GROUP) || !BUILDFLAG(IS_MAC)
  // Signed with Chrome's keychain group, the real one; on Linux, Chrome has
  // no platform authenticator at all.
  return false;
#else
  return true;
#endif
}

std::unique_ptr<content::AuthenticatorRequestClientDelegate>
CreatePasskeyRequestDelegate(content::RenderFrameHost* render_frame_host) {
  return std::make_unique<PasskeyRequestDelegate>(render_frame_host);
}

}  // namespace airframe::mocks

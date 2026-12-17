// MOCK (see browser/mocks/README.md and platform_authenticator.h).

#include "airside/browser/mocks/platform_authenticator.h"

#include "build/build_config.h"

#include <algorithm>
#include <array>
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
#include "content/public/browser/storage_partition.h"
#include "content/public/browser/web_contents.h"
#include "crypto/random.h"
#include "device/fido/cable/v2_handshake.h"
#include "device/fido/fido_authenticator.h"
#include "device/fido/fido_device_discovery.h"
#include "device/fido/fido_discovery_factory.h"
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

using BleStatus = device::FidoRequestHandlerBase::BleStatus;

// Only the desktop's active prompt needs the QR payload. The server removes
// it from tab state and serves it separately by prompt id.
struct PhoneOption {
  std::string state;
  std::string qr;
};

// A person continues to macOS verification or cancels. With several saved
// passkeys, the next dialog chooses one (Chrome's "Choose a passkey").
class PasskeyDialog : public Dialog {
 public:
  PasskeyDialog(Tab* tab,
                std::u16string title,
                std::u16string message,
                std::vector<std::string> accounts,
                base::OnceCallback<void(const DialogAnswer&)> answer,
                bool unavailable = false,
                PhoneOption phone = {})
      : tab_(tab),
        title_(std::move(title)),
        message_(std::move(message)),
        accounts_(std::move(accounts)),
        answer_(std::move(answer)),
        unavailable_(unavailable),
        phone_(std::move(phone)) {}

  std::string kind() const override { return "passkey"; }
  std::u16string title() const override { return title_; }
  std::u16string message() const override { return message_; }
  std::u16string accept_label() const override {
    if (unavailable_) {
      return phone_.state.empty() ? u"Close" : u"Cancel";
    }
    return phone_.state.empty() ? chrome_strings::kWEBAUTHN_CONTINUE
                                : u"Use This Mac";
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
    if (!phone_.state.empty()) {
      json.Set("phone", phone_.state);
      if (!phone_.qr.empty()) {
        json.Set("passkey_qr", phone_.qr);
      }
    }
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
  const PhoneOption phone_;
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
    if (!fido_discovery_factory || request_source != RequestSource::kWebAuthentication ||
        presentation_ != UIPresentation::kModal) {
      return;
    }
    auto* frame = content::RenderFrameHost::FromID(frame_);
    if (!frame) {
      return;
    }
    // Chromium owns BLE proximity, the encrypted tunnel and the WebAuthn
    // transaction. The QR is per request, with no persistent phone pairing.
    std::array<uint8_t, device::cablev2::kQRKeySize> key;
    crypto::RandBytes(key);
    qr_ = device::cablev2::qr::Encode(key, request_type);
    fido_discovery_factory->set_cable_data(request_type, key);
    fido_discovery_factory->set_cable_event_callback(base::BindRepeating(
        &PasskeyRequestDelegate::OnPhoneEvent, weak_factory_.GetWeakPtr()));
    // The frame's storage partition outlives this document-bound request.
    fido_discovery_factory->set_network_context_factory(base::BindRepeating(
        &content::StoragePartition::GetNetworkContext,
        base::Unretained(frame->GetStoragePartition())));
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
    request_permission_ = std::move(request_ble_permission_callback);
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
    }
  }

  void OnTransportAvailabilityEnumerated(
      device::FidoRequestHandlerBase::TransportAvailabilityInfo data) override {
    no_match_ = data.has_platform_authenticator_credential ==
                device::FidoRequestHandlerBase::RecognizedCredential::
                    kNoRecognizedCredential;
    // Respect the RP's transports: e.g. platform-only creation must not
    // show a QR. Conversely a hybrid-only request has no internal device.
    hybrid_ = !qr_.empty() && data.available_transports.contains(
                                  device::FidoTransportProtocol::kHybrid);
    ble_ = data.ble_status;
    if (presentation_ == UIPresentation::kModal &&
        (hybrid_ || !authenticator_id_.empty())) {
      ShowOptions();
    }
  }

  void BluetoothAdapterStatusChanged(BleStatus status) override {
    if (ble_ != status) {
      ble_ = status;
      if (hybrid_ && choosing_ && dialog_ && !connecting_) {
        ShowOptions();
      }
    }
  }

  void SelectAccount(
      std::vector<device::AuthenticatorGetAssertionResponse> responses,
      base::OnceCallback<void(device::AuthenticatorGetAssertionResponse)> callback)
      override {
    choosing_ = false;
    if (dialog_ && GetTab()) {
      GetTab()->RemoveDialog(dialog_.get());
      dialog_ = nullptr;
    }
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
    if (answer.accept && answer.text == u"phone" && hybrid_ && !connecting_ &&
        ble_ == BleStatus::kPendingPermissionRequest && request_permission_) {
      request_permission_.Run(base::BindOnce(
          &PasskeyRequestDelegate::OnPermission, weak_factory_.GetWeakPtr()));
      return;
    }
    choosing_ = false;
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

  void OnPermission(BleStatus status) {
    ble_ = status;
    if (choosing_ && !dialog_) {
      ShowOptions();
    }
  }

  void OnPhoneEvent(device::cablev2::Event event) {
    if (!choosing_ || !dialog_ || !hybrid_) {
      return;
    }
    connecting_ = true;
    ready_ = event == device::cablev2::Event::kReady;
    ShowOptions();
  }

  PhoneOption Phone(std::u16string& message) const {
    if (!hybrid_) {
      return {};
    }
    if (connecting_) {
      message = ready_ ? u"Finish on your phone." : u"Connecting to your phone…";
      return {.state = "connecting"};
    }
    switch (ble_) {
      case BleStatus::kOn:
        message = u"Scan with your phone’s camera, then follow the prompts on "
                  u"your phone. Keep Bluetooth on and both devices nearby.";
        return {.state = "qr", .qr = qr_};
      case BleStatus::kPendingPermissionRequest:
        message = u"Allow Bluetooth to use a passkey on a nearby phone.";
        return {.state = "permission"};
      case BleStatus::kPermissionDenied:
        message = u"To use a phone, allow Bluetooth for Airside in System "
                  u"Settings → Privacy & Security → Bluetooth, then try again.";
        return {.state = "denied"};
      case BleStatus::kOff:
        message = u"Turn on Bluetooth on this Mac and your phone to use a phone passkey.";
        return {.state = "off"};
    }
  }

  void ShowOptions() {
    Tab* tab = GetTab();
    if (!tab) {
      return;
    }
    choosing_ = true;
    if (dialog_) {
      tab->RemoveDialog(dialog_.get());
    }
    const bool create = request_type_ == device::FidoRequestType::kMakeCredential;
    std::u16string title = WithSite(
        create ? chrome_strings::kWEBAUTHN_CREATE_PASSKEY_TITLE
               : chrome_strings::kWEBAUTHN_CHOOSE_PASSKEY_FOR_RP_TITLE,
        rp_id_);
    std::u16string message = u"Continue to verify your identity on this Mac.";
    bool unavailable = connecting_ || authenticator_id_.empty() || (!create && no_match_);
    if (unavailable) {
      title = WithSite(u"No matching passkey for $1", rp_id_);
      message = u"No matching passkey in this Airside profile. Phone sign-in "
                u"is unavailable for this request. Try another sign-in method.";
    }
#if BUILDFLAG(IS_MAC)
    if (store_ && !unavailable && !CanVerifyPasskey()) {
      unavailable = true;
      message = u"This Mac can’t verify your identity right now. "
                u"Try another sign-in method.";
    }
#endif
    if (hybrid_) {
      title = WithSite(create ? u"Create a passkey for $1" : u"Use a passkey for $1", rp_id_);
    }
    PhoneOption phone = Phone(message);
    auto dialog = std::make_unique<PasskeyDialog>(
        tab, std::move(title), std::move(message), std::vector<std::string>(),
        base::BindOnce(&PasskeyRequestDelegate::Continue,
                       weak_factory_.GetWeakPtr(), unavailable),
        unavailable, std::move(phone));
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
  base::RepeatingCallback<void(device::FidoRequestHandlerBase::BlePermissionCallback)>
      request_permission_;
  std::string qr_;
  BleStatus ble_ = BleStatus::kOff;
  bool hybrid_ = false;
  bool choosing_ = false;
  bool connecting_ = false;
  bool ready_ = false;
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

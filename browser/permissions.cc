#include "airside/browser/permissions.h"

#include <algorithm>
#include <optional>
#include <vector>

#include "base/no_destructor.h"
#include "base/notreached.h"
#include "build/build_config.h"
#include "components/background_sync/background_sync_permission_context.h"
#include "components/content_settings/core/browser/cookie_settings.h"
#include "components/content_settings/core/browser/host_content_settings_map.h"
#include "components/embedder_support/permission_context_utils.h"
#include "components/permissions/content_setting_permission_context_base.h"
#include "components/permissions/contexts/bluetooth_chooser_context.h"
#include "components/permissions/contexts/automatic_fullscreen_permission_context.h"
#include "components/permissions/contexts/camera_pan_tilt_zoom_permission_context.h"
#include "components/permissions/contexts/clipboard_permission_context_delegate.h"
#include "components/permissions/contexts/geolocation_permission_context.h"
#include "components/permissions/contexts/keyboard_lock_permission_context.h"
#include "components/permissions/contexts/local_fonts_permission_context.h"
#include "components/permissions/contexts/nfc_permission_context.h"
#include "components/permissions/contexts/pointer_lock_permission_context.h"
#include "components/permissions/contexts/speaker_selection_permission_context.h"
#include "components/permissions/contexts/web_app_installation_permission_context.h"
#include "components/permissions/contexts/window_management_permission_context.h"
#include "components/permissions/permission_decision.h"
#include "components/permissions/permission_prompt.h"
#include "components/permissions/permission_prompt_decision.h"
#include "components/webrtc/media_stream_device_enumerator.h"
#include "content/public/browser/media_capture_devices.h"
#include "content/public/browser/render_frame_host.h"
#include "services/device/public/cpp/geolocation/buildflags.h"
#include "services/network/public/mojom/permissions_policy/permissions_policy_feature.mojom.h"
#include "airside/browser/geolocation.h"
#include "airside/browser/profile.h"
#include "airside/browser/system_permissions.h"
#include "base/strings/string_util.h"
#include "base/strings/utf_string_conversions.h"
#include "components/permissions/permission_request.h"
#include "components/permissions/permission_util.h"
#include "components/permissions/request_type.h"
#include "components/strings/grit/components_strings.h"
#include "components/url_formatter/elide_url.h"
#include "content/public/browser/web_contents.h"
#include "airside/browser/chrome_strings.h"
#include "airside/browser/dialogs.h"
#include "airside/browser/tab.h"
#include "ui/base/l10n/l10n_util.h"
#include "url/origin.h"

#if BUILDFLAG(OS_LEVEL_GEOLOCATION_PERMISSION_SUPPORTED)
#include "services/device/public/cpp/device_features.h"
#include "services/device/public/cpp/geolocation/geolocation_system_permission_manager.h"
#endif

namespace airframe {

namespace {

using PolicyFeature = network::mojom::PermissionsPolicyFeature;

// ---- delegates the shared contexts ask (Chrome's only special-case extensions
// and <webview>, which pages never are) -----------------------------------------------

class GeolocationDelegate
    : public permissions::GeolocationPermissionContext::Delegate {
 public:
  bool DecidePermission(const permissions::PermissionRequestData&,
                        permissions::BrowserPermissionCallback*,
                        permissions::GeolocationPermissionContext*) override {
    return false;
  }
};

class CameraPanTiltZoomDelegate
    : public permissions::CameraPanTiltZoomPermissionContext::Delegate {
 public:
  bool GetPermissionStatusInternal(const GURL&, const GURL&,
                                   ContentSetting*) override {
    return false;
  }
};

class NfcDelegate : public permissions::NfcPermissionContext::Delegate {
 public:
#if BUILDFLAG(IS_ANDROID)
  bool IsInteractable(content::WebContents*) override { return true; }
#endif
};

class ClipboardDelegate : public permissions::ClipboardPermissionContextDelegate {
 public:
  bool DecidePermission(const permissions::PermissionRequestData&,
                        permissions::BrowserPermissionCallback) override {
    return false;
  }
  std::optional<ContentSetting> GetPermissionStatusForWebview(
      content::RenderFrameHost*, const GURL&) const override {
    return std::nullopt;
  }
  std::optional<ContentSetting> GetPermissionStatusForWorker(
      content::BrowserContext*, const GURL&) const override {
    return std::nullopt;
  }
};

// The capture devices the OS has, as Chrome's MediaCaptureDevicesDispatcher
// lists them (the first one is the default).
class CaptureDevices : public webrtc::MediaStreamDeviceEnumerator {
 public:
  const blink::MediaStreamDevices& GetAudioCaptureDevices() const override {
    return content::MediaCaptureDevices::GetInstance()->GetAudioCaptureDevices();
  }
  const blink::MediaStreamDevices& GetVideoCaptureDevices() const override {
    return content::MediaCaptureDevices::GetInstance()->GetVideoCaptureDevices();
  }
  const std::optional<blink::MediaStreamDevice>
  GetPreferredAudioDeviceForBrowserContext(
      content::BrowserContext*,
      const std::vector<std::string>& eligible) const override {
    return Pick(GetAudioCaptureDevices(), eligible);
  }
  const std::optional<blink::MediaStreamDevice>
  GetPreferredVideoDeviceForBrowserContext(
      content::BrowserContext*,
      const std::vector<std::string>& eligible) const override {
    return Pick(GetVideoCaptureDevices(), eligible);
  }

 private:
  static std::optional<blink::MediaStreamDevice> Pick(
      const blink::MediaStreamDevices& devices,
      const std::vector<std::string>& eligible) {
    for (const auto& device : devices) {
      if (eligible.empty() ||
          std::find(eligible.begin(), eligible.end(), device.id) != eligible.end()) {
        return device;
      }
    }
    return std::nullopt;
  }
};

CaptureDevices* GetCaptureDevices() {
  static base::NoDestructor<CaptureDevices> devices;
  return devices.get();
}

// ---- //chrome permission policies
// --------------------------------------------

// These settings can be ASK but have no Chromium RequestType. Sending
// one to PermissionRequestManager would CHECK in request_type(). Resolve
// without a grant or a saved decision, leaving existing settings intact.
class NonPromptingContext
    : public permissions::ContentSettingPermissionContextBase {
 public:
  using ContentSettingPermissionContextBase::
      ContentSettingPermissionContextBase;

  void DecidePermission(
      std::unique_ptr<permissions::PermissionRequestData> request_data,
      permissions::BrowserPermissionCallback callback) override {
    NotifyPermissionSet(*request_data, std::move(callback), /*persist=*/false,
                        /*permission_result=*/nullptr,
                        permissions::PermissionPromptDecision{
                            .overall_decision = PermissionDecision::kNone,
                            .prompt_options = std::monostate(),
                            .is_final = true});
  }
};

// chrome/browser/background_fetch/background_fetch_permission_context.cc: a
// main frame follows the tab's download allowance (a fresh tab may download
// once: allowed); workers and subframes follow the automatic-downloads
// setting, at most "ask".
class BackgroundFetchContext : public NonPromptingContext {
 public:
  explicit BackgroundFetchContext(Profile* profile)
      : NonPromptingContext(profile,
                            ContentSettingsType::BACKGROUND_FETCH,
                            PolicyFeature::kNotFound),
        profile_(profile) {}

 protected:
  ContentSetting GetContentSettingStatusInternal(
      content::RenderFrameHost* render_frame_host,
      const GURL& requesting_origin,
      const GURL& embedding_origin) const override {
    if (render_frame_host && !render_frame_host->GetParent()) {
      // Downloads aren't limited per tab here (DownloadRequestLimiter is
      // //chrome): the state of a tab that hasn't downloaded yet.
      return CONTENT_SETTING_ALLOW;
    }
    ContentSetting setting = profile_->settings_map()->GetContentSetting(
        requesting_origin, requesting_origin,
        ContentSettingsType::AUTOMATIC_DOWNLOADS);
    return setting == CONTENT_SETTING_ALLOW ? CONTENT_SETTING_ASK : setting;
  }

 private:
  raw_ptr<Profile> profile_;
};

// chrome/browser/background_sync/periodic_background_sync_permission_context.cc:
// only installed web apps (and, behind a feature, the default search engine)
// may sync periodically. Nothing is installed here.
class PeriodicBackgroundSyncContext
    : public permissions::ContentSettingPermissionContextBase {
 public:
  explicit PeriodicBackgroundSyncContext(Profile* profile)
      : ContentSettingPermissionContextBase(
            profile, ContentSettingsType::PERIODIC_BACKGROUND_SYNC,
            PolicyFeature::kNotFound) {}

 protected:
  ContentSetting GetContentSettingStatusInternal(content::RenderFrameHost*,
                                                 const GURL&,
                                                 const GURL&) const override {
    return CONTENT_SETTING_BLOCK;
  }
};

// chrome/browser/display_capture/display_capture_permission_context.cc:
// screen capture is decided by its picker, never remembered; the permission
// reads "ask".
class DisplayCaptureContext : public NonPromptingContext {
 public:
  explicit DisplayCaptureContext(Profile* profile)
      : NonPromptingContext(profile,
                            ContentSettingsType::DISPLAY_CAPTURE,
                            PolicyFeature::kDisplayCapture) {}

 protected:
  ContentSetting GetContentSettingStatusInternal(content::RenderFrameHost*,
                                                 const GURL&,
                                                 const GURL&) const override {
    return CONTENT_SETTING_ASK;
  }

  void UpdateSetting(const permissions::PermissionRequestData&,
                     const PermissionSetting&,
                     bool) override {
    NOTREACHED();
  }
};

// chrome/browser/storage_access_api/storage_access_grant_permission_context.cc
// (its status rule): a query from the top-level frame reads "granted".
class StorageAccessContext : public permissions::ContentSettingPermissionContextBase {
 public:
  explicit StorageAccessContext(Profile* profile)
      : ContentSettingPermissionContextBase(profile, ContentSettingsType::STORAGE_ACCESS,
                                            PolicyFeature::kStorageAccessAPI) {}

 protected:
  ContentSetting GetContentSettingStatusInternal(
      content::RenderFrameHost* render_frame_host,
      const GURL& requesting_origin,
      const GURL& embedding_origin) const override {
    if (render_frame_host) {
      if (render_frame_host->IsStorageAccessRestricted()) {
        return CONTENT_SETTING_BLOCK;
      }
      if (render_frame_host->IsInPrimaryMainFrame()) {
        return CONTENT_SETTING_ALLOW;
      }
    }
    return ContentSettingPermissionContextBase::GetContentSettingStatusInternal(
        render_frame_host, requesting_origin, embedding_origin);
  }
};

// The //chrome contexts that add nothing to their //components base class for
// a page (their extras are for extensions, apps or Android).
std::unique_ptr<permissions::PermissionContextBase> Plain(Profile* profile,
                                                          ContentSettingsType type,
                                                          PolicyFeature feature) {
  return std::make_unique<permissions::ContentSettingPermissionContextBase>(
      profile, type, feature);
}

// ---- prompts ----------------------------------------------------------------------------

// The permission prompt (Chrome's PermissionPromptBubbleOneOriginView): the
// request stays pending until a person answers it, as when Chrome's prompt is
// left open. Its text and buttons are Chrome's.
class PersonPrompt : public permissions::PermissionPrompt, public PermissionAsk {
 public:
  PersonPrompt(content::WebContents* web_contents, Delegate* delegate)
      : delegate_(delegate) {
    if (Tab* tab = Tab::FromWebContents(web_contents)) {
      tab_ = tab->GetWeakPtr();
      tab->SetPermissionAsk(this);
    }
  }
  ~PersonPrompt() override {
    if (tab_) {
      tab_->ClearPermissionAsk(this);
    }
  }

  // PermissionAsk:
  base::DictValue ToJson() const override {
    base::DictValue d;
    // PermissionPromptBaseView::GetUrlIdentityObject.
    const std::u16string site = url_formatter::FormatUrlForSecurityDisplay(
        delegate_->GetRequestingOrigin(),
        url_formatter::SchemeDisplay::OMIT_CRYPTOGRAPHIC);
    d.Set("title", base::UTF16ToUTF8(base::ReplaceStringPlaceholders(
                       std::u16string(chrome_strings::kPERMISSIONS_BUBBLE_PROMPT),
                       std::vector<std::u16string>{site}, nullptr)));
    base::ListValue requests;
    base::ListValue types;
    for (const auto& request : delegate_->Requests()) {
      requests.Append(base::UTF16ToUTF8(request->GetMessageTextFragment()));
      types.Append(permissions::PermissionUtil::GetPermissionString(
          request->GetContentSettingsType()));
    }
    d.Set("requests", std::move(requests));
    d.Set("types", std::move(types));
    d.Set("allow", base::UTF16ToUTF8(AllowText()));
    if (IsOneTime()) {
      d.Set("allow_once",
            base::UTF16ToUTF8(l10n_util::GetStringUTF16(IDS_PERMISSION_ALLOW_THIS_TIME)));
    }
    d.Set("block", base::UTF16ToUTF8(BlockText()));
    return d;
  }

  bool Answer(const std::string& decision) override {
    // PermissionPromptBubbleBaseView::RunButtonCallback. Accepting may
    // delete this prompt.
    const bool geolocation = std::ranges::any_of(
        delegate_->Requests(), [](const auto& request) {
          const ContentSettingsType type = request->GetContentSettingsType();
          return type == ContentSettingsType::GEOLOCATION ||
                 type == ContentSettingsType::GEOLOCATION_WITH_OPTIONS;
        });
    if (decision == "allow") {
      delegate_->Accept(std::monostate());
      if (geolocation) {
        OnGeolocationGrantedOnSiteLevel();
      }
    } else if (decision == "allow_once" && IsOneTime()) {
      delegate_->AcceptThisTime(std::monostate());
      if (geolocation) {
        OnGeolocationGrantedOnSiteLevel();
      }
    } else if (decision == "block") {
      delegate_->Deny(std::monostate());
    } else if (decision == "dismiss") {
      delegate_->Dismiss(std::monostate());
    } else {
      return false;
    }
    return true;
  }

  // permissions::PermissionPrompt:
  bool UpdateAnchor() override { return true; }
  TabSwitchingBehavior GetTabSwitchingBehavior() override {
    return TabSwitchingBehavior::kKeepPromptAlive;
  }
  permissions::PermissionPromptDisposition GetPromptDisposition() const override {
    return permissions::PermissionPromptDisposition::ANCHORED_BUBBLE;
  }
  bool IsAskPrompt() const override { return true; }
  std::optional<gfx::Rect> GetViewBoundsInScreen() const override {
    return std::nullopt;
  }
  std::vector<permissions::ElementAnchoredBubbleVariant> GetPromptVariants()
      const override {
    return {};
  }
  std::optional<permissions::feature_params::PermissionElementPromptPosition>
  GetPromptPosition() const override {
    return std::nullopt;
  }

 private:
  // PermissionPromptBubbleBaseView::IsOneTimePermission.
  bool IsOneTime() const {
    for (const auto& request : delegate_->Requests()) {
      auto type = permissions::RequestTypeToContentSettingsType(request->request_type());
      if (!type || !permissions::PermissionUtil::DoesSupportTemporaryGrants(*type)) {
        return false;
      }
    }
    return !delegate_->Requests().empty();
  }
  // GetAllowAlwaysTextInternal / GetBlockTextInternal.
  std::u16string AllowText() const {
    const auto& requests = delegate_->Requests();
    if (requests.size() == 1 && requests[0]->GetAllowAlwaysText()) {
      return *requests[0]->GetAllowAlwaysText();
    }
    return IsOneTime() ? l10n_util::GetStringUTF16(IDS_PERMISSION_ALLOW_WHILE_VISITING)
                       : l10n_util::GetStringUTF16(IDS_PERMISSION_ALLOW);
  }
  std::u16string BlockText() const {
    const auto& requests = delegate_->Requests();
    if (requests.size() == 1 && requests[0]->GetBlockText()) {
      return *requests[0]->GetBlockText();
    }
    return IsOneTime() ? l10n_util::GetStringUTF16(IDS_PERMISSION_NEVER_ALLOW)
                       : l10n_util::GetStringUTF16(IDS_PERMISSION_DENY);
  }

  base::WeakPtr<Tab> tab_;  // the prompt can outlive the tab's fields
  const raw_ptr<Delegate> delegate_;
};

}  // namespace

webrtc::MediaStreamDeviceEnumerator* CaptureDeviceEnumerator() {
  return GetCaptureDevices();
}

// ---- PermissionsClient ----------------------------------------------------------------

PermissionsClient::PermissionsClient() = default;
PermissionsClient::~PermissionsClient() = default;

HostContentSettingsMap* PermissionsClient::GetSettingsMap(
    content::BrowserContext* browser_context) {
  return Profile::FromBrowserContext(browser_context)->settings_map();
}

scoped_refptr<content_settings::CookieSettings>
PermissionsClient::GetCookieSettings(content::BrowserContext* browser_context) {
  return Profile::FromBrowserContext(browser_context)->cookie_settings();
}

bool PermissionsClient::IsSubresourceFilterActivated(content::BrowserContext*,
                                                     const GURL&) {
  return false;
}

permissions::OriginKeyedPermissionActionService*
PermissionsClient::GetOriginKeyedPermissionActionService(
    content::BrowserContext* browser_context) {
  return Profile::FromBrowserContext(browser_context)->permission_action_service();
}

permissions::PermissionActionsHistory*
PermissionsClient::GetPermissionActionsHistory(
    content::BrowserContext* browser_context) {
  return Profile::FromBrowserContext(browser_context)->permission_actions_history();
}

permissions::PermissionDecisionAutoBlocker*
PermissionsClient::GetPermissionDecisionAutoBlocker(
    content::BrowserContext* browser_context) {
  return Profile::FromBrowserContext(browser_context)->permission_auto_blocker();
}

permissions::ObjectPermissionContextBase* PermissionsClient::GetChooserContext(
    content::BrowserContext* browser_context,
    ContentSettingsType type) {
  if (type == ContentSettingsType::BLUETOOTH_CHOOSER_DATA) {
    return Profile::FromBrowserContext(browser_context)->bluetooth_chooser_context();
  }
  return nullptr;
}


// Chrome draws a bubble; here the request waits, as an open prompt does.
std::unique_ptr<permissions::PermissionPrompt> PermissionsClient::CreatePrompt(
    content::WebContents* web_contents,
    permissions::PermissionPrompt::Delegate* delegate) {
  return std::make_unique<PersonPrompt>(web_contents, delegate);
}

// As ChromePermissionsClient: what the OS lets the app do. A site's "granted"
// becomes "prompt" while the OS can still ask, "denied" when it has said no
// (only where the device status counts: the <usermedia> and <geolocation>
// elements).
bool PermissionsClient::HasDevicePermission(ContentSettingsType type) const {
  return IsSystemPermissionAllowed(type);
}

bool PermissionsClient::CanRequestDevicePermission(
    ContentSettingsType type) const {
  return airframe::CanPromptSystemPermission(type);
}

bool PermissionsClient::IsSystemDenied(ContentSettingsType type) const {
  return IsSystemPermissionDenied(type);
}

bool PermissionsClient::CanPromptSystemPermission(
    ContentSettingsType type) const {
  return airframe::CanPromptSystemPermission(type);
}

// ---- the contexts, as chrome/browser/permissions/permission_manager_factory.cc ---------

std::unique_ptr<permissions::PermissionManager> CreatePermissionManager(
    Profile* profile) {
  embedder_support::PermissionContextDelegates delegates;
  delegates.camera_pan_tilt_zoom_permission_context_delegate =
      std::make_unique<CameraPanTiltZoomDelegate>();
  delegates.geolocation_permission_context_delegate =
      std::make_unique<GeolocationDelegate>();
#if BUILDFLAG(OS_LEVEL_GEOLOCATION_PERMISSION_SUPPORTED)
  if (features::IsOsLevelGeolocationPermissionSupportEnabled()) {
    delegates.geolocation_system_permission_manager =
        device::GeolocationSystemPermissionManager::GetInstance();
  }
#endif
  delegates.media_stream_device_enumerator = GetCaptureDevices();
  delegates.nfc_permission_context_delegate = std::make_unique<NfcDelegate>();
  delegates.clipboard_read_write_permission_context_delegate =
      std::make_unique<ClipboardDelegate>();
  delegates.clipboard_sanitized_write_permission_context_delegate =
      std::make_unique<ClipboardDelegate>();

  permissions::PermissionManager::PermissionContextMap contexts =
      embedder_support::CreateDefaultPermissionContexts(
          profile, /*is_regular_profile=*/true, std::move(delegates));

  using T = ContentSettingsType;
  contexts[T::AUTOMATIC_FULLSCREEN] =
      std::make_unique<permissions::AutomaticFullscreenPermissionContext>(profile);
  contexts[T::BACKGROUND_FETCH] = std::make_unique<BackgroundFetchContext>(profile);
  contexts[T::DISPLAY_CAPTURE] = std::make_unique<DisplayCaptureContext>(profile);
  // Chrome grants durability based on installed apps and important sites,
  // neither of which Airside tracks. A new persist() request returns false.
  contexts[T::PERSISTENT_STORAGE] = std::make_unique<NonPromptingContext>(
      profile, T::PERSISTENT_STORAGE, PolicyFeature::kNotFound);
  contexts[T::IDLE_DETECTION] =
      Plain(profile, T::IDLE_DETECTION, PolicyFeature::kIdleDetection);
  contexts[T::KEYBOARD_LOCK] =
      std::make_unique<permissions::KeyboardLockPermissionContext>(profile);
  contexts[T::LOCAL_FONTS] =
      std::make_unique<LocalFontsPermissionContext>(profile);
  contexts[T::MEDIASTREAM_CAMERA] =
      Plain(profile, T::MEDIASTREAM_CAMERA, PolicyFeature::kCamera);
  contexts[T::MEDIASTREAM_MIC] =
      Plain(profile, T::MEDIASTREAM_MIC, PolicyFeature::kMicrophone);
  contexts[T::SPEAKER_SELECTION] =
      std::make_unique<SpeakerSelectionPermissionContext>(profile);
  contexts[T::NOTIFICATIONS] = Plain(profile, T::NOTIFICATIONS, PolicyFeature::kNotFound);
  contexts[T::PERIODIC_BACKGROUND_SYNC] =
      std::make_unique<PeriodicBackgroundSyncContext>(profile);
  contexts[T::POINTER_LOCK] =
      std::make_unique<permissions::PointerLockPermissionContext>(profile);
#if BUILDFLAG(IS_ANDROID) || BUILDFLAG(IS_CHROMEOS) || BUILDFLAG(IS_WIN)
  contexts[T::PROTECTED_MEDIA_IDENTIFIER] =
      Plain(profile, T::PROTECTED_MEDIA_IDENTIFIER, PolicyFeature::kEncryptedMedia);
#endif
  contexts[T::STORAGE_ACCESS] = std::make_unique<StorageAccessContext>(profile);
  contexts[T::WINDOW_MANAGEMENT] =
      std::make_unique<permissions::WindowManagementPermissionContext>(profile);
  contexts[T::CAPTURED_SURFACE_CONTROL] = Plain(
      profile, T::CAPTURED_SURFACE_CONTROL, PolicyFeature::kCapturedSurfaceControl);
  contexts[T::WEB_APP_INSTALLATION] =
      std::make_unique<permissions::WebAppInstallationPermissionContext>(profile);
#if BUILDFLAG(IS_CHROMEOS)
  contexts[T::WEB_PRINTING] = Plain(profile, T::WEB_PRINTING, PolicyFeature::kWebPrinting);
#endif

  return std::make_unique<permissions::PermissionManager>(profile,
                                                          std::move(contexts));
}

}  // namespace airframe

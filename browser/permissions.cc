#include "tewaza/browser/permissions.h"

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
#include "tewaza/browser/profile.h"
#include "url/origin.h"

#if BUILDFLAG(OS_LEVEL_GEOLOCATION_PERMISSION_SUPPORTED)
#include "services/device/public/cpp/device_features.h"
#include "services/device/public/cpp/geolocation/geolocation_system_permission_manager.h"
#endif

namespace tewaza {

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

// ---- the two //chrome policies carried over --------------------------------------------

// chrome/browser/background_fetch/background_fetch_permission_context.cc: a
// main frame follows the tab's download allowance (a fresh tab may download
// once: allowed); workers and subframes follow the automatic-downloads
// setting, at most "ask".
class BackgroundFetchContext
    : public permissions::ContentSettingPermissionContextBase {
 public:
  explicit BackgroundFetchContext(Profile* profile)
      : ContentSettingPermissionContextBase(profile,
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
class DisplayCaptureContext : public permissions::ContentSettingPermissionContextBase {
 public:
  explicit DisplayCaptureContext(Profile* profile)
      : ContentSettingPermissionContextBase(profile, ContentSettingsType::DISPLAY_CAPTURE,
                                            PolicyFeature::kDisplayCapture) {}

  void DecidePermission(std::unique_ptr<permissions::PermissionRequestData> request_data,
                        permissions::BrowserPermissionCallback callback) override {
    NotifyPermissionSet(*request_data, std::move(callback), /*persist=*/false,
                        /*permission_result=*/nullptr,
                        permissions::PermissionPromptDecision{
                            .overall_decision = PermissionDecision::kNone,
                            .prompt_options = std::monostate(),
                            .is_final = true});
  }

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

// A permission prompt nobody answers yet: the request stays pending, as when
// a person leaves Chrome's prompt open.
class UnansweredPrompt : public permissions::PermissionPrompt {
 public:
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
};

}  // namespace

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
    content::WebContents*,
    permissions::PermissionPrompt::Delegate*) {
  return std::make_unique<UnansweredPrompt>();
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
  contexts[T::PERSISTENT_STORAGE] =
      Plain(profile, T::PERSISTENT_STORAGE, PolicyFeature::kNotFound);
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
  contexts[T::TOP_LEVEL_STORAGE_ACCESS] =
      Plain(profile, T::TOP_LEVEL_STORAGE_ACCESS, PolicyFeature::kStorageAccessAPI);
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

}  // namespace tewaza

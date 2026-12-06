#include "tewaza/browser/profile.h"

#include "components/client_hints/browser/in_memory_client_hints_controller_delegate.h"
#include "components/content_settings/core/browser/cookie_settings.h"
#include "components/content_settings/core/browser/host_content_settings_map.h"
#include "components/permissions/contexts/bluetooth_chooser_context.h"
#include "components/permissions/origin_keyed_permission_action_service.h"
#include "components/permissions/permission_actions_history.h"
#include "components/permissions/permission_decision_auto_blocker.h"
#include "components/permissions/permission_manager.h"
#include "components/prefs/pref_service.h"
#include "components/user_prefs/user_prefs.h"
#include "content/public/browser/zoom_level_delegate.h"
#include "tewaza/browser/browser_client.h"
#include "tewaza/browser/browser_main_parts.h"
#include "tewaza/browser/notification_service.h"
#include "tewaza/browser/permissions.h"
#include "tewaza/browser/mocks/platform_authenticator.h"
#include "components/keyed_service/content/browser_context_dependency_manager.h"
#include "tewaza/browser/prefs.h"

namespace tewaza {

Profile::Profile(std::string id,
                 std::string name,
                 const base::FilePath& path,
                 bool temporary)
    : id_(std::move(id)),
      name_(std::move(name)),
      path_(path),
      temporary_(temporary) {
  // As Chrome sets up a profile's services: prefs, then content settings on
  // them, then what reads content settings.
  prefs_ = CreateProfilePrefs(path_, temporary_);
  user_prefs::UserPrefs::Set(this, prefs_.get());
  settings_map_ = base::MakeRefCounted<HostContentSettingsMap>(
      prefs_.get(), /*is_off_the_record=*/false, /*store_last_modified=*/true,
      /*restore_session=*/false, /*should_record_metrics=*/false);
  cookie_settings_ = base::MakeRefCounted<content_settings::CookieSettings>(
      settings_map_.get(), prefs_.get(), /*is_incognito=*/false,
      content_settings::CookieSettings::NoFedCmSharingPermissionsCallback());
  auto_blocker_ =
      std::make_unique<permissions::PermissionDecisionAutoBlocker>(settings_map_.get());
  actions_history_ = std::make_unique<permissions::PermissionActionsHistory>(
      prefs_.get(), settings_map_.get());
  action_service_ = std::make_unique<permissions::OriginKeyedPermissionActionService>();
  mocks::PreloadPasskeys(this);
  // Keyed services, as Chrome's ProfileImpl: live, then created.
  BrowserContextDependencyManager::GetInstance()->MarkBrowserContextLive(this);
  BrowserContextDependencyManager::GetInstance()->CreateBrowserContextServices(this);
}

Profile::~Profile() {
  NotifyWillBeDestroyed();
  BrowserContextDependencyManager::GetInstance()->DestroyBrowserContextServices(this);
  permission_manager_.reset();
  bluetooth_chooser_context_.reset();
  ShutdownStoragePartitions();
  if (cookie_settings_) {
    cookie_settings_->ShutdownOnUIThread();
  }
  settings_map_->ShutdownOnUIThread();
  prefs_->CommitPendingWrite();
}

permissions::BluetoothChooserContext* Profile::bluetooth_chooser_context() {
  if (!bluetooth_chooser_context_) {
    bluetooth_chooser_context_ =
        std::make_unique<permissions::BluetoothChooserContext>(this);
  }
  return bluetooth_chooser_context_.get();
}

scoped_refptr<content_settings::CookieSettings> Profile::cookie_settings() {
  return cookie_settings_;
}

base::FilePath Profile::GetPath() const {
  return path_;
}

std::unique_ptr<content::ZoomLevelDelegate> Profile::CreateZoomLevelDelegate(
    const base::FilePath&) {
  return nullptr;
}

bool Profile::IsOffTheRecord() {
  return false;
}

content::DownloadManagerDelegate* Profile::GetDownloadManagerDelegate() {
  return nullptr;  // TODO(downloads surface)
}

content::BrowserPluginGuestManager* Profile::GetGuestManager() {
  return nullptr;
}

storage::SpecialStoragePolicy* Profile::GetSpecialStoragePolicy() {
  return nullptr;
}

content::PlatformNotificationService*
Profile::GetPlatformNotificationService() {
  if (!notification_service_) {
    notification_service_ = std::make_unique<NotificationService>();
  }
  return notification_service_.get();
}

content::PushMessagingService* Profile::GetPushMessagingService() {
  return nullptr;
}

content::StorageNotificationService* Profile::GetStorageNotificationService() {
  return nullptr;
}

content::SSLHostStateDelegate* Profile::GetSSLHostStateDelegate() {
  return nullptr;
}

content::PermissionControllerDelegate*
Profile::GetPermissionControllerDelegate() {
  if (!permission_manager_) {
    permission_manager_ = CreatePermissionManager(this);
  }
  return permission_manager_.get();
}

content::ReduceAcceptLanguageControllerDelegate*
Profile::GetReduceAcceptLanguageControllerDelegate() {
  return nullptr;
}

content::ClientHintsControllerDelegate*
Profile::GetClientHintsControllerDelegate() {
  if (!client_hints_) {
    client_hints_ =
        std::make_unique<client_hints::InMemoryClientHintsControllerDelegate>(
            BrowserMainParts::network_quality_tracker(),
            base::BindRepeating([](const GURL&) { return true; }),
            BrowserClient::UserAgentMetadata());
  }
  return client_hints_.get();
}

content::BackgroundFetchDelegate* Profile::GetBackgroundFetchDelegate() {
  return nullptr;
}

content::BackgroundSyncController* Profile::GetBackgroundSyncController() {
  return nullptr;
}

content::BrowsingDataRemoverDelegate*
Profile::GetBrowsingDataRemoverDelegate() {
  return nullptr;
}

}  // namespace tewaza

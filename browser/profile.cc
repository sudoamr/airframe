#include "tewaza/browser/profile.h"

#include "content/public/browser/zoom_level_delegate.h"
#include "components/client_hints/browser/in_memory_client_hints_controller_delegate.h"
#include "tewaza/browser/browser_client.h"
#include "tewaza/browser/browser_main_parts.h"
#include "tewaza/browser/notification_service.h"
#include "tewaza/browser/permission_manager.h"

namespace tewaza {

Profile::Profile(std::string id,
                 std::string name,
                 const base::FilePath& path,
                 bool temporary)
    : id_(std::move(id)),
      name_(std::move(name)),
      path_(path),
      temporary_(temporary) {}

Profile::~Profile() {
  NotifyWillBeDestroyed();
  ShutdownStoragePartitions();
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
    permission_manager_ = std::make_unique<PermissionManager>();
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

#include "tewaza/browser/profile.h"

#include "base/files/file_util.h"
#include "base/threading/thread_restrictions.h"
#include "content/public/browser/zoom_level_delegate.h"
#include "tewaza/browser/permission_manager.h"

namespace tewaza {

Profile::Profile(std::string id,
                 std::string name,
                 const base::FilePath& path,
                 bool temporary)
    : id_(std::move(id)),
      name_(std::move(name)),
      path_(path),
      temporary_(temporary) {
  base::ScopedAllowBlocking allow_blocking;
  base::CreateDirectory(path_);
}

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
  return nullptr;  // TODO(notifications surface)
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
  return nullptr;  // TODO(parity): Chrome persists Accept-CH per origin.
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

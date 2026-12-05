#ifndef TEWAZA_BROWSER_PROFILE_H_
#define TEWAZA_BROWSER_PROFILE_H_

#include <memory>
#include <string>

#include "base/files/file_path.h"
#include "content/public/browser/browser_context.h"
#include "content/public/browser/client_hints_controller_delegate.h"

namespace tewaza {

class NotificationService;
class PermissionManager;

// A profile: cookies, logins, storage. Always on disk (never off-the-record):
// incognito is detectable, a fresh normal profile isn't. Temporary profiles
// are normal profiles whose directory is deleted when their session closes.
class Profile : public content::BrowserContext {
 public:
  Profile(std::string id,
          std::string name,
          const base::FilePath& path,
          bool temporary);
  Profile(const Profile&) = delete;
  Profile& operator=(const Profile&) = delete;
  ~Profile() override;

  const std::string& id() const { return id_; }
  const std::string& name() const { return name_; }
  bool temporary() const { return temporary_; }

  // content::BrowserContext:
  base::FilePath GetPath() const override;
  std::unique_ptr<content::ZoomLevelDelegate> CreateZoomLevelDelegate(
      const base::FilePath& partition_path) override;
  bool IsOffTheRecord() override;
  content::DownloadManagerDelegate* GetDownloadManagerDelegate() override;
  content::BrowserPluginGuestManager* GetGuestManager() override;
  storage::SpecialStoragePolicy* GetSpecialStoragePolicy() override;
  content::PlatformNotificationService* GetPlatformNotificationService()
      override;
  content::PushMessagingService* GetPushMessagingService() override;
  content::StorageNotificationService* GetStorageNotificationService()
      override;
  content::SSLHostStateDelegate* GetSSLHostStateDelegate() override;
  content::PermissionControllerDelegate* GetPermissionControllerDelegate()
      override;
  content::ReduceAcceptLanguageControllerDelegate*
  GetReduceAcceptLanguageControllerDelegate() override;
  content::ClientHintsControllerDelegate* GetClientHintsControllerDelegate()
      override;
  content::BackgroundFetchDelegate* GetBackgroundFetchDelegate() override;
  content::BackgroundSyncController* GetBackgroundSyncController() override;
  content::BrowsingDataRemoverDelegate* GetBrowsingDataRemoverDelegate()
      override;

 private:
  const std::string id_;
  const std::string name_;
  const base::FilePath path_;
  const bool temporary_;
  std::unique_ptr<PermissionManager> permission_manager_;
  std::unique_ptr<NotificationService> notification_service_;
  std::unique_ptr<content::ClientHintsControllerDelegate> client_hints_;
};

}  // namespace tewaza

#endif  // TEWAZA_BROWSER_PROFILE_H_

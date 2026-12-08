#ifndef AIRSIDE_BROWSER_NOTIFICATION_SERVICE_H_
#define AIRSIDE_BROWSER_NOTIFICATION_SERVICE_H_

#include <set>
#include <string>

#include "content/public/browser/platform_notification_service.h"

namespace airframe {

// Notifications exist (so Notification.permission is "default", as in
// Chrome), but nothing is shown on screen. Shown notifications are kept so
// the agent can read them later (a surface).
class NotificationService : public content::PlatformNotificationService {
 public:
  NotificationService();
  NotificationService(const NotificationService&) = delete;
  NotificationService& operator=(const NotificationService&) = delete;
  ~NotificationService() override;

  // content::PlatformNotificationService:
  void DisplayNotification(
      const std::string& notification_id,
      const GURL& origin,
      const GURL& document_url,
      const blink::PlatformNotificationData& notification_data,
      const blink::NotificationResources& notification_resources) override;
  void DisplayPersistentNotification(
      const std::string& notification_id,
      const GURL& service_worker_origin,
      const GURL& origin,
      const blink::PlatformNotificationData& notification_data,
      const blink::NotificationResources& notification_resources) override;
  void CloseNotification(const std::string& notification_id) override;
  void ClosePersistentNotification(const std::string& notification_id) override;
  void GetDisplayedNotifications(
      DisplayedNotificationsCallback callback) override;
  void GetDisplayedNotificationsForOrigin(
      const GURL& origin,
      DisplayedNotificationsCallback callback) override;
  void ScheduleTrigger(base::Time timestamp) override;
  base::Time ReadNextTriggerTimestamp() override;
  int64_t ReadNextPersistentNotificationId() override;
  void RecordNotificationUkmEvent(
      const content::NotificationDatabaseData& data) override;

 private:
  std::set<std::string> displayed_;
  int64_t next_persistent_id_ = 1;
};

}  // namespace airframe

#endif  // AIRSIDE_BROWSER_NOTIFICATION_SERVICE_H_

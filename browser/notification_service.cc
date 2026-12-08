#include "airside/browser/notification_service.h"

#include "base/functional/callback.h"
#include "base/time/time.h"

namespace airframe {

NotificationService::NotificationService() = default;
NotificationService::~NotificationService() = default;

void NotificationService::DisplayNotification(
    const std::string& notification_id,
    const GURL& origin,
    const GURL& document_url,
    const blink::PlatformNotificationData& notification_data,
    const blink::NotificationResources& notification_resources) {
  displayed_.insert(notification_id);
}

void NotificationService::DisplayPersistentNotification(
    const std::string& notification_id,
    const GURL& service_worker_origin,
    const GURL& origin,
    const blink::PlatformNotificationData& notification_data,
    const blink::NotificationResources& notification_resources) {
  displayed_.insert(notification_id);
}

void NotificationService::CloseNotification(
    const std::string& notification_id) {
  displayed_.erase(notification_id);
}

void NotificationService::ClosePersistentNotification(
    const std::string& notification_id) {
  displayed_.erase(notification_id);
}

void NotificationService::GetDisplayedNotifications(
    DisplayedNotificationsCallback callback) {
  std::move(callback).Run(displayed_, /*supports_synchronization=*/true);
}

void NotificationService::GetDisplayedNotificationsForOrigin(
    const GURL& origin,
    DisplayedNotificationsCallback callback) {
  std::move(callback).Run(displayed_, /*supports_synchronization=*/true);
}

void NotificationService::ScheduleTrigger(base::Time timestamp) {}

base::Time NotificationService::ReadNextTriggerTimestamp() {
  return base::Time::Max();
}

int64_t NotificationService::ReadNextPersistentNotificationId() {
  return next_persistent_id_++;
}

void NotificationService::RecordNotificationUkmEvent(
    const content::NotificationDatabaseData& data) {}

}  // namespace airframe

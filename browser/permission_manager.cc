#include "tewaza/browser/permission_manager.h"

#include "content/public/browser/permission_request_description.h"
#include "third_party/blink/public/common/permissions/permission_utils.h"
#include "third_party/blink/public/mojom/permissions/permission.mojom.h"

namespace tewaza {

namespace {

using blink::PermissionType;
using content::PermissionStatus;

// Granted without a prompt in Google Chrome 158 on a fresh profile
// (parity/results: accelerometer, background-sync, clipboard-write,
// payment-handler, screen-wake-lock, storage-access).
PermissionStatus DefaultStatus(PermissionType type) {
  switch (type) {
    case PermissionType::SENSORS:
    case PermissionType::BACKGROUND_SYNC:
    case PermissionType::CLIPBOARD_SANITIZED_WRITE:
    case PermissionType::PAYMENT_HANDLER:
    case PermissionType::WAKE_LOCK_SCREEN:
    case PermissionType::STORAGE_ACCESS_GRANT:
      return PermissionStatus::GRANTED;
    default:
      return PermissionStatus::ASK;
  }
}

PermissionStatus StatusFor(
    const blink::mojom::PermissionDescriptorPtr& descriptor) {
  return DefaultStatus(blink::PermissionDescriptorToPermissionType(descriptor));
}

}  // namespace

PermissionManager::PermissionManager() = default;
PermissionManager::~PermissionManager() = default;

void PermissionManager::RequestPermissionsFromCurrentDocument(
    content::RenderFrameHost* render_frame_host,
    const content::PermissionRequestDescription& request_description,
    base::OnceCallback<void(const std::vector<content::PermissionResult>&)>
        callback) {
  std::vector<content::PermissionResult> results;
  for (const auto& descriptor : request_description.permissions) {
    const PermissionStatus status = StatusFor(descriptor);
    // Until the agent can answer prompts, an unanswered prompt is a denial.
    results.emplace_back(status == PermissionStatus::GRANTED
                             ? PermissionStatus::GRANTED
                             : PermissionStatus::DENIED);
  }
  std::move(callback).Run(results);
}

PermissionStatus PermissionManager::GetPermissionStatus(
    const blink::mojom::PermissionDescriptorPtr& permission,
    const GURL& requesting_origin,
    const GURL& embedding_origin) {
  return StatusFor(permission);
}

content::PermissionResult
PermissionManager::GetPermissionResultForOriginWithoutContext(
    const blink::mojom::PermissionDescriptorPtr& permission,
    const url::Origin& requesting_origin,
    const url::Origin& embedding_origin) {
  return content::PermissionResult(StatusFor(permission));
}

content::PermissionResult
PermissionManager::GetPermissionResultForCurrentDocument(
    const blink::mojom::PermissionDescriptorPtr& permission,
    content::RenderFrameHost* render_frame_host,
    bool should_include_device_status) {
  return content::PermissionResult(StatusFor(permission));
}

content::PermissionResult PermissionManager::GetPermissionResultForWorker(
    const blink::mojom::PermissionDescriptorPtr& permission,
    content::RenderProcessHost* render_process_host,
    const GURL& worker_origin) {
  return content::PermissionResult(StatusFor(permission));
}

content::PermissionResult
PermissionManager::GetPermissionResultForEmbeddedRequester(
    const blink::mojom::PermissionDescriptorPtr& permission,
    content::RenderFrameHost* render_frame_host,
    const url::Origin& requesting_origin) {
  return content::PermissionResult(StatusFor(permission));
}

void PermissionManager::ResetPermission(blink::PermissionType permission,
                                        const GURL& requesting_origin,
                                        const GURL& embedding_origin) {}

}  // namespace tewaza

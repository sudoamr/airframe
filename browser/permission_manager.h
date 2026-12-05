#ifndef TEWAZA_BROWSER_PERMISSION_MANAGER_H_
#define TEWAZA_BROWSER_PERMISSION_MANAGER_H_

#include <vector>

#include "content/public/browser/permission_controller_delegate.h"

namespace tewaza {

// Permission state as pages see it. Defaults match Google Chrome on a fresh
// profile (measured with parity/): most permissions are "prompt", a few are
// granted. Requests are denied for now; later they become a surface the agent
// answers (allow / block), like a person clicking the prompt.
class PermissionManager : public content::PermissionControllerDelegate {
 public:
  PermissionManager();
  PermissionManager(const PermissionManager&) = delete;
  PermissionManager& operator=(const PermissionManager&) = delete;
  ~PermissionManager() override;

  // content::PermissionControllerDelegate:
  void RequestPermissionsFromCurrentDocument(
      content::RenderFrameHost* render_frame_host,
      const content::PermissionRequestDescription& request_description,
      base::OnceCallback<void(const std::vector<content::PermissionResult>&)>
          callback) override;
  content::PermissionStatus GetPermissionStatus(
      const blink::mojom::PermissionDescriptorPtr& permission,
      const GURL& requesting_origin,
      const GURL& embedding_origin) override;
  content::PermissionResult GetPermissionResultForOriginWithoutContext(
      const blink::mojom::PermissionDescriptorPtr& permission,
      const url::Origin& requesting_origin,
      const url::Origin& embedding_origin) override;
  content::PermissionResult GetPermissionResultForCurrentDocument(
      const blink::mojom::PermissionDescriptorPtr& permission,
      content::RenderFrameHost* render_frame_host,
      bool should_include_device_status) override;
  content::PermissionResult GetPermissionResultForWorker(
      const blink::mojom::PermissionDescriptorPtr& permission,
      content::RenderProcessHost* render_process_host,
      const GURL& worker_origin) override;
  content::PermissionResult GetPermissionResultForEmbeddedRequester(
      const blink::mojom::PermissionDescriptorPtr& permission,
      content::RenderFrameHost* render_frame_host,
      const url::Origin& requesting_origin) override;
  void ResetPermission(blink::PermissionType permission,
                       const GURL& requesting_origin,
                       const GURL& embedding_origin) override;
};

}  // namespace tewaza

#endif  // TEWAZA_BROWSER_PERMISSION_MANAGER_H_

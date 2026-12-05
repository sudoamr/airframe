#ifndef TEWAZA_RENDERER_RENDERER_CLIENT_H_
#define TEWAZA_RENDERER_RENDERER_CLIENT_H_

#include "content/public/renderer/content_renderer_client.h"

namespace tewaza {

// Runs in renderer processes. Empty for now; the agent's isolated-world
// reading and the page-visible pieces we add back will live here.
class RendererClient : public content::ContentRendererClient {
 public:
  RendererClient();
  RendererClient(const RendererClient&) = delete;
  RendererClient& operator=(const RendererClient&) = delete;
  ~RendererClient() override;
};

}  // namespace tewaza

#endif  // TEWAZA_RENDERER_RENDERER_CLIENT_H_

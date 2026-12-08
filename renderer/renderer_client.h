#ifndef AIRSIDE_RENDERER_RENDERER_CLIENT_H_
#define AIRSIDE_RENDERER_RENDERER_CLIENT_H_

#include <memory>

#include "content/public/renderer/content_renderer_client.h"

namespace airframe {

// Runs in renderer processes: puts back what pages see from Chrome's
// renderer layer (window.chrome, key systems).
class RendererClient : public content::ContentRendererClient {
 public:
  RendererClient();
  RendererClient(const RendererClient&) = delete;
  RendererClient& operator=(const RendererClient&) = delete;
  ~RendererClient() override;

  // content::ContentRendererClient:
  void RenderThreadStarted() override;
  void RenderFrameCreated(content::RenderFrame* render_frame) override;
  // Blink features Chrome's renderer client turns on for web pages.
  void SetRuntimeFeaturesDefaultsBeforeBlinkInitialization() override;
  std::unique_ptr<media::KeySystemSupportRegistration> GetSupportedKeySystems(
      content::RenderFrame* render_frame,
      media::GetSupportedKeySystemsCB cb) override;
};

}  // namespace airframe

#endif  // AIRSIDE_RENDERER_RENDERER_CLIENT_H_

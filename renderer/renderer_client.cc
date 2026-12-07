#include "tewaza/renderer/renderer_client.h"

#include "third_party/blink/public/platform/web_runtime_features.h"

#include "base/command_line.h"
#include "components/cdm/renderer/key_system_support_update.h"
#include "content/public/renderer/render_frame.h"
#include "content/public/renderer/render_frame_observer.h"
#include "tewaza/common/switches.h"
#include "tewaza/renderer/chrome_object.h"
#include "tewaza/renderer/skia_stream.h"
#include "tewaza/renderer/skp_capture_agent.h"
#include "v8/include/v8-context.h"

namespace tewaza {

namespace {

// Installs window.chrome in every script context of the frame, as Chrome's
// ChromeRenderFrameObserver does.
class FrameObserver : public content::RenderFrameObserver {
 public:
  explicit FrameObserver(content::RenderFrame* frame)
      : content::RenderFrameObserver(frame) {}

  void DidCreateScriptContext(v8::Local<v8::Context> context,
                              int32_t world_id) override {
    InstallChromeObject(render_frame(), context, /*main_world=*/world_id == 0);
  }

  void OnDestruct() override { delete this; }
};

}  // namespace

RendererClient::RendererClient() = default;
RendererClient::~RendererClient() = default;

// As ChromeContentRendererClient: Web Share on macOS (the rest it turns on is
// for extension processes, or behind features that are off by default).
void RendererClient::SetRuntimeFeaturesDefaultsBeforeBlinkInitialization() {
  blink::WebRuntimeFeatures::EnableWebShare(true);
}

void RendererClient::RenderThreadStarted() {
  // Debug: live Skia streams (renderer/skia_stream.h).
  if (base::CommandLine::ForCurrentProcess()->HasSwitch(
          switches::kSkpCapture)) {
    skia_stream::Install();
  }
}

void RendererClient::RenderFrameCreated(content::RenderFrame* render_frame) {
  new FrameObserver(render_frame);  // deletes itself in OnDestruct()
  SkpCaptureAgent::MaybeCreate(render_frame);
}

std::unique_ptr<media::KeySystemSupportRegistration>
RendererClient::GetSupportedKeySystems(content::RenderFrame* render_frame,
                                       media::GetSupportedKeySystemsCB cb) {
  // Widevine and friends, from what the browser process registered.
  return cdm::GetSupportedKeySystemsUpdates(render_frame,
                                            /*can_persist_data=*/true,
                                            std::move(cb));
}

}  // namespace tewaza

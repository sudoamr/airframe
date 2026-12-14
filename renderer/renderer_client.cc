#include "airside/renderer/renderer_client.h"

#include "third_party/blink/public/platform/web_runtime_features.h"

#include "components/cdm/renderer/key_system_support_update.h"
#include "content/public/renderer/render_frame.h"
#include "content/public/renderer/render_frame_observer.h"
#include "airside/renderer/chrome_object.h"
#include "airside/text/buildflags.h"
#include "airside/renderer/skia_stream.h"
#include "airside/renderer/skp_capture_agent.h"
#include "v8/include/v8-context.h"

namespace airframe {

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
#if BUILDFLAG(AIRSIDE_PERSONA)
  // The persona: Web Bluetooth is on in Chrome on Windows and macOS
  // (runtime_enabled_features.json5: "Win" and "Mac": "stable").
  blink::WebRuntimeFeatures::EnableWebBluetooth(true);
#endif
}

void RendererClient::RenderThreadStarted() {
  // Live Skia streams (renderer/skia_stream.h). Until a viewer starts
  // one, cc's calls only note which compositors exist.
  skia_stream::Install();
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

}  // namespace airframe

#include "airside/browser/layer_capture.h"

#import <AppKit/AppKit.h>
#import <QuartzCore/QuartzCore.h>

#include "base/functional/bind.h"
#include "base/task/sequenced_task_runner.h"
#include "base/memory/weak_ptr.h"
#include "base/timer/timer.h"
#include "content/public/browser/render_widget_host_view.h"
#include "content/public/browser/web_contents.h"
#include "content/public/browser/web_contents_observer.h"

namespace airframe {

namespace {

// How often the id is checked besides navigations (a compositor can come
// a little after its view).
constexpr base::TimeDelta kCheckEvery = base::Milliseconds(100);

// The CAContext id the view's layers show: Chromium's DisplayCALayerTree
// puts a CALayerHost (private QuartzCore) under the view's layer for the
// GPU process's context. 0 if none.
uint32_t HostedContext(CALayer* layer, int depth = 0) {
  static Class host_class = NSClassFromString(@"CALayerHost");
  if (!layer || depth > 8) {
    return 0;
  }
  if (host_class && [layer isKindOfClass:host_class]) {
    return [[layer valueForKey:@"contextId"] unsignedIntValue];
  }
  for (CALayer* sublayer in layer.sublayers) {
    if (uint32_t id = HostedContext(sublayer, depth + 1)) {
      return id;
    }
  }
  return 0;
}

class LayerCaptureMac : public LayerCapture,
                        public content::WebContentsObserver {
 public:
  LayerCaptureMac(content::WebContents* contents, Callback callback)
      : content::WebContentsObserver(contents),
        callback_(std::move(callback)) {
    timer_.Start(FROM_HERE, kCheckEvery,
                 base::BindRepeating(&LayerCaptureMac::Check,
                                     base::Unretained(this)));
    // The first one comes from the loop, never from inside the start call.
    base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE, base::BindOnce(&LayerCaptureMac::Check,
                                  weak_factory_.GetWeakPtr()));
  }

  // content::WebContentsObserver:
  void RenderViewHostChanged(content::RenderViewHost* old_host,
                             content::RenderViewHost* new_host) override {
    Check();
  }
  void PrimaryPageChanged(content::Page& page) override { Check(); }

 private:
  void Check() {
    content::RenderWidgetHostView* view =
        web_contents() ? web_contents()->GetRenderWidgetHostView() : nullptr;
    Layer layer;
    if (view) {
      NSView* ns_view = view->GetNativeView().GetNativeNSView();
      layer.context_id = HostedContext(ns_view.layer);
      layer.scale = view->GetDeviceScaleFactor();
      const gfx::Size dip = view->GetViewBounds().size();
      layer.size = gfx::Size(dip.width() * layer.scale,
                             dip.height() * layer.scale);
    }
    if (told_ && layer.context_id == last_.context_id &&
        layer.size == last_.size && layer.scale == last_.scale) {
      return;
    }
    told_ = true;
    last_ = layer;
    callback_.Run(layer);
  }

  Callback callback_;
  Layer last_;
  bool told_ = false;
  base::RepeatingTimer timer_;
  base::WeakPtrFactory<LayerCaptureMac> weak_factory_{this};
};

}  // namespace

// static
std::unique_ptr<LayerCapture> LayerCapture::Create(
    content::WebContents* contents,
    Callback callback) {
  return std::make_unique<LayerCaptureMac>(contents, std::move(callback));
}

}  // namespace airframe

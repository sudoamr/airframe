#include "airside/browser/frame_capture.h"

#include <algorithm>
#include <utility>

#include "base/functional/bind.h"
#include "base/memory/shared_memory_mapping.h"
#include "base/task/sequenced_task_runner.h"
#include "base/time/time.h"
#include "content/public/browser/render_frame_host.h"
#include "content/public/browser/render_widget_host_view.h"
#include "content/public/browser/web_contents.h"
#include "media/base/limits.h"
#include "media/base/video_frame.h"
#include "media/capture/mojom/video_capture_buffer.mojom.h"
#include "media/capture/mojom/video_capture_types.mojom.h"
#include "mojo/public/cpp/bindings/remote.h"

namespace airframe {

namespace {

// At most this often, like a 60 Hz display.
constexpr base::TimeDelta kMinFramePeriod = base::Hertz(60);

}  // namespace

FrameCapture::FrameCapture(content::WebContents* contents,
                           int in_flight,
                           FrameCallback frame)
    : content::WebContentsObserver(contents),
      frame_callback_(std::move(frame)),
      in_flight_max_(std::clamp(in_flight, 1, 8)) {
  Start();
}

FrameCapture::~FrameCapture() = default;

void FrameCapture::Start() {
  content::RenderWidgetHostView* view =
      web_contents() ? web_contents()->GetRenderWidgetHostView() : nullptr;
  if (!view) {
    return;
  }
  capturer_ = view->CreateVideoCapturer();
  capturer_->SetFormat(media::PIXEL_FORMAT_ARGB);
  capturer_->SetMinCapturePeriod(kMinFramePeriod);
  capturer_->SetMinSizeChangePeriod(base::TimeDelta());
  // The page's own pixels (CSS px times its scale): viewers scale them to
  // their pane, so nothing larger crosses the wire.
  capturer_->SetResolutionConstraints(
      gfx::Size(2, 2),
      gfx::Size(media::limits::kMaxDimension, media::limits::kMaxDimension),
      /*use_fixed_aspect_ratio=*/false);
  capturer_->SetAutoThrottlingEnabled(false);
  capturer_->Start(this, viz::mojom::BufferFormatPreference::kDefault);
  capturer_->RequestRefreshFrame();  // a still page draws nothing new
  frame_size_ = gfx::Size();         // the next frame goes whole
  last_counter_.reset();
}

void FrameCapture::RenderFrameHostChanged(content::RenderFrameHost* old_host,
                                          content::RenderFrameHost* new_host) {
  if (new_host && !new_host->GetParent() && new_host->IsInPrimaryMainFrame()) {
    Start();
  }
}

void FrameCapture::RenderViewReady() {
  Start();
}

void FrameCapture::WebContentsDestroyed() {
  capturer_.reset();
}

void FrameCapture::Ack() {
  in_flight_ = std::max(0, in_flight_ - 1);
  ScheduleSend();
}

void FrameCapture::OnFrameCaptured(
    media::mojom::VideoBufferHandlePtr data,
    media::mojom::VideoFrameInfoPtr info,
    const gfx::Rect& content_rect,
    mojo::PendingRemote<viz::mojom::FrameSinkVideoConsumerFrameCallbacks>
        callbacks) {
  // Dropping the callbacks when done hands the buffer back.
  mojo::Remote<viz::mojom::FrameSinkVideoConsumerFrameCallbacks> done(
      std::move(callbacks));
  if (!data->is_read_only_shmem_region() ||
      info->pixel_format != media::PIXEL_FORMAT_ARGB ||
      content_rect.IsEmpty()) {
    return;
  }
  base::ReadOnlySharedMemoryMapping mapping =
      data->get_read_only_shmem_region().Map();
  if (!mapping.IsValid()) {
    return;
  }
  const base::span<const uint8_t> memory(mapping);
  const size_t stride = media::VideoFrame::RowBytes(
      0, info->pixel_format, info->coded_size.width());
  if (memory.size() < stride * static_cast<size_t>(info->coded_size.height())) {
    return;
  }
  const gfx::Size size = content_rect.size();
  gfx::Rect changed(size);
  const media::CaptureMetadata& capture = info->metadata.capture;
  if (size != frame_size_) {
    frame_size_ = size;
    frame_.assign(static_cast<size_t>(size.GetArea()) * 4, 0);
    dirty_ = gfx::Rect();
  } else if (capture.counter && last_counter_ &&
             *capture.counter == *last_counter_ + 1 && capture.update_rect) {
    changed = *capture.update_rect;
    changed.Offset(-content_rect.OffsetFromOrigin());
    changed.Intersect(gfx::Rect(size));
  }
  last_counter_ = capture.counter;
  color_space_ = info->color_space;
  if (changed.IsEmpty()) {
    return;
  }
  const base::span<uint8_t> frame(frame_);
  const size_t row_bytes = static_cast<size_t>(changed.width()) * 4;
  for (int y = changed.y(); y < changed.bottom(); ++y) {
    const size_t from = static_cast<size_t>(content_rect.y() + y) * stride +
                        static_cast<size_t>(content_rect.x() + changed.x()) * 4;
    const size_t to =
        (static_cast<size_t>(y) * size.width() + changed.x()) * 4;
    frame.subspan(to, row_bytes).copy_from(memory.subspan(from, row_bytes));
  }
  dirty_.Union(changed);
  ScheduleSend();
}

void FrameCapture::ScheduleSend() {
  // From a task of its own: the callback may delete this, or close the tab.
  if (send_pending_) {
    return;
  }
  send_pending_ = true;
  base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
      FROM_HERE,
      base::BindOnce(&FrameCapture::MaybeSend, weak_factory_.GetWeakPtr()));
}

void FrameCapture::MaybeSend() {
  send_pending_ = false;
  if (in_flight_ >= in_flight_max_ || dirty_.IsEmpty()) {
    return;
  }
  Frame frame;
  frame.number = ++number_;
  frame.size = frame_size_;
  content::RenderWidgetHostView* view =
      web_contents() ? web_contents()->GetRenderWidgetHostView() : nullptr;
  frame.scale = view ? view->GetDeviceScaleFactor() : 1.0f;
  frame.dirty = dirty_;
  frame.stride = static_cast<size_t>(frame_size_.width()) * 4;
  frame.pixels = frame_;
  frame.color_space = color_space_;
  dirty_ = gfx::Rect();
  ++in_flight_;
  frame_callback_.Run(frame);  // may delete this
}

}  // namespace airframe

#include "airside/browser/skia_capture.h"

#include <algorithm>
#include <optional>
#include <utility>

#include "base/functional/bind.h"
#include "base/task/sequenced_task_runner.h"
#include "content/public/browser/render_frame_host.h"
#include "content/public/browser/web_contents.h"
#include "airside/common/skia_stream_format.h"
#include "third_party/blink/public/common/associated_interfaces/associated_interface_provider.h"

namespace airframe {

SkiaCapture::SkiaCapture(content::WebContents* contents,
                         int in_flight,
                         MessageCallback message)
    : content::WebContentsObserver(contents),
      message_callback_(std::move(message)),
      in_flight_(std::clamp(in_flight, 1, 8)) {
  Start();
}

SkiaCapture::~SkiaCapture() = default;

void SkiaCapture::Start() {
  // Whatever the last renderer sent and we haven't delivered is moot: the
  // new stream starts with a snapshot.
  client_.reset();
  control_.reset();
  capturer_.reset();
  queue_.clear();
  unacked_earlier_ += unacked_;
  unacked_ = 0;
  content::RenderFrameHost* frame =
      web_contents() ? web_contents()->GetPrimaryMainFrame() : nullptr;
  if (!frame || !frame->IsRenderFrameLive()) {
    return;  // RenderViewReady or RenderFrameHostChanged comes
  }
  frame->GetRemoteAssociatedInterfaces()->GetInterface(&capturer_);
  // A renderer with no capturer (none yet: its frame is still coming) just
  // closes the pipes, and this waits for the next renderer.
  capturer_->StartStream(client_.BindNewPipeAndPassRemote(),
                         control_.BindNewPipeAndPassReceiver(),
                         static_cast<uint32_t>(in_flight_));
}

void SkiaCapture::RenderFrameHostChanged(content::RenderFrameHost* old_host,
                                         content::RenderFrameHost* new_host) {
  if (new_host && !new_host->GetParent() && new_host->IsInPrimaryMainFrame()) {
    Start();
  }
}

void SkiaCapture::RenderViewReady() {
  Start();
}

void SkiaCapture::WebContentsDestroyed() {
  client_.reset();
  control_.reset();
  capturer_.reset();
}

void SkiaCapture::Ack() {
  if (unacked_earlier_ > 0) {
    --unacked_earlier_;
    return;
  }
  if (unacked_ > 0) {
    --unacked_;
    if (control_.is_bound()) {
      control_->Ack();
    }
  }
}

void SkiaCapture::OnMessage(mojo_base::BigBuffer message) {
  queue_.push_back(std::move(message));
  // From a task of its own: the callback may delete this, or close the tab.
  base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
      FROM_HERE,
      base::BindOnce(&SkiaCapture::Deliver, weak_factory_.GetWeakPtr()));
}

void SkiaCapture::Deliver() {
  if (queue_.empty()) {
    return;  // dropped by a restart
  }
  const mojo_base::BigBuffer buffer = std::move(queue_.front());
  queue_.pop_front();
  const base::span<const uint8_t> bytes(buffer);
  skia_stream::Reader reader(bytes);
  const std::optional<skia_stream::Header> header =
      skia_stream::ReadHeader(reader);
  if (!header) {
    // Not something a viewer could read: let the renderer go on.
    if (control_.is_bound()) {
      control_->Ack();
    }
    return;
  }
  Message message;
  message.number = header->number;
  message.size = gfx::Size(static_cast<int>(header->width),
                           static_cast<int>(header->height));
  message.scale = header->scale;
  message.bytes = bytes;
  ++unacked_;
  message_callback_.Run(message);  // may delete this
}

}  // namespace airframe

#include "airside/server/vector_shot.h"

#include <memory>
#include <utility>

#include "base/compiler_specific.h"
#include "base/containers/span.h"
#include "base/containers/to_vector.h"
#include "base/functional/bind.h"
#include "base/memory/weak_ptr.h"
#include "base/task/sequenced_task_runner.h"
#include "base/task/thread_pool.h"
#include "base/time/time.h"
#include "airside/common/skia_stream_format.h"
#include "airside/common/skia_stream_replay.h"
#include "third_party/skia/include/core/SkStream.h"
#include "third_party/skia/include/docs/SkPDFDocument.h"
#include "third_party/skia/include/docs/SkPDFJpegHelpers.h"

namespace airside::server {

namespace {

namespace ss = airframe::skia_stream;

constexpr base::TimeDelta kWait = base::Seconds(3);
constexpr size_t kMaxPdf = 4 * 1024 * 1024;

// What the worker found: the PDF, or that it needs the page's pixels (and
// how wide, device px).
struct Drawn {
  std::optional<std::vector<uint8_t>> pdf;
  int pixels_width = 0;
};

// Fills an area Skia doesn't draw from the page's last frame (the canvas
// is clipped to it, at the viewport's device px).
struct Fill {
  sk_sp<SkImage> frame;
  float width = 0;
  float height = 0;
};
void FillPixels(SkCanvas& canvas, void* context) {
  const Fill& fill = *static_cast<Fill*>(context);
  if (fill.frame) {
    canvas.drawImageRect(fill.frame, SkRect::MakeWH(fill.width, fill.height),
                         SkSamplingOptions(SkFilterMode::kLinear));
  }
}

// On a worker: the snapshot `message` as a one-page PDF. Without `frame`,
// a page that has pixel areas asks for them instead.
Drawn Draw(const std::vector<uint8_t>& message,
           std::optional<std::vector<uint8_t>> frame,
           bool asked) {
  Drawn drawn;
  ss::Replay replay;
  if (!replay.Apply(message) || replay.header().width == 0 ||
      replay.header().height == 0) {
    return drawn;
  }
  const ss::Header& header = replay.header();
  if (!asked && replay.HasPixels()) {
    drawn.pixels_width = static_cast<int>(header.width);
    return drawn;
  }
  Fill fill;
  fill.width = static_cast<float>(header.width);
  fill.height = static_cast<float>(header.height);
  if (frame) {
    fill.frame = ss::DecodeStreamImage(*frame);
  }
  const float scale = header.scale > 0 ? header.scale : 1;
  SkDynamicMemoryWStream out;
  SkPDF::Metadata metadata = SkPDF::JPEG::MetadataWithCallbacks();
  metadata.fCreator = "Airside";
  metadata.fEncodingQuality = 85;  // opaque images as JPEG
  sk_sp<SkDocument> document = SkPDF::MakeDocument(&out, metadata);
  if (!document) {
    return drawn;
  }
  // CSS px as points: the page as big as it is on a 1x screen.
  SkCanvas* canvas =
      document->beginPage(fill.width / scale, fill.height / scale);
  canvas->scale(1 / scale, 1 / scale);
  replay.DrawTo(*canvas, &FillPixels, &fill);
  document->endPage();
  document->close();
  if (out.bytesWritten() == 0 || out.bytesWritten() > kMaxPdf) {
    return drawn;
  }
  std::vector<uint8_t> bytes(out.bytesWritten());
  out.copyTo(bytes.data());
  drawn.pdf = std::move(bytes);
  return drawn;
}

// One shot: the capture until its snapshot, then the worker.
class VectorShot {
 public:
  VectorShot(PixelsCallback pixels, ImageCallback done)
      : pixels_(std::move(pixels)), done_(std::move(done)) {}

  void Start(airframe_tab_t* tab) {
    airframe_capture_config_t config = {};
    config.format = AIRFRAME_FRAME_SKIA;
    config.in_flight = 1;
    config.frame = &VectorShot::OnFrame;
    config.userdata = this;
    capture_ = airframe_tab_capture_start(tab, &config);
    if (!capture_) {
      return Finish(std::nullopt);
    }
    base::SequencedTaskRunner::GetCurrentDefault()->PostDelayedTask(
        FROM_HERE,
        base::BindOnce(&VectorShot::TimedOut, weak_factory_.GetWeakPtr()),
        kWait);
  }

 private:
  static void OnFrame(void* userdata, const airframe_frame_t* frame) {
    static_cast<VectorShot*>(userdata)->Frame(frame);
  }

  void Frame(const airframe_frame_t* frame) {
    if (!frame) {
      capture_ = nullptr;  // the tab closed: the handle is gone
      return Finish(std::nullopt);
    }
    if (!frame->data || !frame->size) {
      return;
    }
    // SAFETY: the lib gives `size` bytes at `data` for the call.
    std::vector<uint8_t> message =
        base::ToVector(UNSAFE_BUFFERS(base::span(frame->data, frame->size)));
    airframe_capture_stop(capture_);
    capture_ = nullptr;
    message_ = std::move(message);
    DrawOnWorker(std::nullopt, /*asked=*/false);
  }

  void DrawOnWorker(std::optional<std::vector<uint8_t>> frame, bool asked) {
    base::ThreadPool::PostTaskAndReplyWithResult(
        FROM_HERE, {base::TaskPriority::BEST_EFFORT},
        base::BindOnce(&Draw, message_, std::move(frame), asked),
        base::BindOnce(&VectorShot::Drawn, weak_factory_.GetWeakPtr(),
                       asked));
  }

  void Drawn(bool asked, struct Drawn drawn) {
    if (drawn.pdf || asked || drawn.pixels_width <= 0 || !pixels_) {
      return Finish(std::move(drawn.pdf));
    }
    std::move(pixels_).Run(
        drawn.pixels_width,
        base::BindOnce(&VectorShot::GotPixels, weak_factory_.GetWeakPtr()));
  }

  void GotPixels(std::optional<std::vector<uint8_t>> frame) {
    DrawOnWorker(std::move(frame), /*asked=*/true);
  }

  void TimedOut() {
    if (capture_) {
      airframe_capture_stop(capture_);
      capture_ = nullptr;
      Finish(std::nullopt);
    }
  }

  // Answers and goes.
  void Finish(std::optional<std::vector<uint8_t>> pdf) {
    ImageCallback done = std::move(done_);
    delete this;
    std::move(done).Run(std::move(pdf));
  }

  raw_ptr<airframe_capture_t> capture_ = nullptr;
  std::vector<uint8_t> message_;
  PixelsCallback pixels_;
  ImageCallback done_;
  base::WeakPtrFactory<VectorShot> weak_factory_{this};
};

}  // namespace

void TakeVectorShot(airframe_tab_t* tab,
                    PixelsCallback pixels,
                    ImageCallback done) {
  (new VectorShot(std::move(pixels), std::move(done)))->Start(tab);
}

}  // namespace airside::server

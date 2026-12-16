#include "airside/server/vector_shot.h"

#include <algorithm>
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
#include "third_party/skia/include/core/SkPath.h"
#include "third_party/skia/include/core/SkPicture.h"
#include "third_party/skia/include/core/SkRRect.h"
#include "third_party/skia/include/core/SkRegion.h"
#include "third_party/skia/include/core/SkShader.h"
#include "third_party/skia/include/core/SkStream.h"
#include "third_party/skia/include/core/SkSurface.h"
#include "third_party/skia/include/utils/SkNWayCanvas.h"
#include "third_party/skia/include/docs/SkPDFDocument.h"
#include "third_party/skia/include/docs/SkPDFJpegHelpers.h"
#include "ui/gfx/codec/jpeg_codec.h"

namespace airside::server {

namespace {

namespace ss = airframe::skia_stream;

constexpr base::TimeDelta kWait = base::Seconds(3);
constexpr size_t kMaxPdf = 4 * 1024 * 1024;

// What the worker found: the PDF, or that it needs the page's pixels (and
// how wide, device px).
struct Drawn {
  PagePreview preview;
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

// The PDF canvas, with the page's gradients turned into images.
//
// Chrome draws CSS gradients interpolated premultiplied, as CSS says, which
// PDF's own gradients can't express, so Skia writes them as PDF "Type 4"
// functions: little PostScript programs a viewer runs for every pixel.
// CoreGraphics takes 200-600 ms per page drawing those. Here each draw
// filled with a gradient (or any shader but an image) becomes an image of
// exactly that draw, at the stream's own device px (Retina): gradients are
// smooth, so it looks the same, and the page draws in a few ms. Everything
// else (text, shapes, images) goes to the PDF as it was.
class FlatShadersCanvas : public SkNWayCanvas {
 public:
  FlatShadersCanvas(SkCanvas* pdf, int width, int height)
      : SkNWayCanvas(width, height),
        pdf_(pdf),
        pdf_base_(pdf->getLocalToDevice()) {
    addCanvas(pdf);
  }

 protected:
  void onDrawPaint(const SkPaint& paint) override {
    if (!Flatten(nullptr, paint, [&](SkCanvas& c, const SkPaint& p) { c.drawPaint(p); })) {
      SkNWayCanvas::onDrawPaint(paint);
    }
  }
  void onDrawRect(const SkRect& rect, const SkPaint& paint) override {
    if (!Flatten(&rect, paint, [&](SkCanvas& c, const SkPaint& p) { c.drawRect(rect, p); })) {
      SkNWayCanvas::onDrawRect(rect, paint);
    }
  }
  void onDrawRRect(const SkRRect& rrect, const SkPaint& paint) override {
    if (!Flatten(&rrect.rect(), paint,
                 [&](SkCanvas& c, const SkPaint& p) { c.drawRRect(rrect, p); })) {
      SkNWayCanvas::onDrawRRect(rrect, paint);
    }
  }
  void onDrawDRRect(const SkRRect& outer,
                    const SkRRect& inner,
                    const SkPaint& paint) override {
    if (!Flatten(&outer.rect(), paint,
                 [&](SkCanvas& c, const SkPaint& p) { c.drawDRRect(outer, inner, p); })) {
      SkNWayCanvas::onDrawDRRect(outer, inner, paint);
    }
  }
  void onDrawOval(const SkRect& oval, const SkPaint& paint) override {
    if (!Flatten(&oval, paint, [&](SkCanvas& c, const SkPaint& p) { c.drawOval(oval, p); })) {
      SkNWayCanvas::onDrawOval(oval, paint);
    }
  }
  void onDrawArc(const SkRect& oval,
                 SkScalar start,
                 SkScalar sweep,
                 bool center,
                 const SkPaint& paint) override {
    if (!Flatten(&oval, paint, [&](SkCanvas& c, const SkPaint& p) {
          c.drawArc(oval, start, sweep, center, p);
        })) {
      SkNWayCanvas::onDrawArc(oval, start, sweep, center, paint);
    }
  }
  void onDrawPath(const SkPath& path, const SkPaint& paint) override {
    const SkRect bounds = path.getBounds();
    if (path.isInverseFillType() ||
        !Flatten(&bounds, paint, [&](SkCanvas& c, const SkPaint& p) { c.drawPath(path, p); })) {
      SkNWayCanvas::onDrawPath(path, paint);
    }
  }
  void onDrawRegion(const SkRegion& region, const SkPaint& paint) override {
    const SkRect bounds = SkRect::Make(region.getBounds());
    if (!Flatten(&bounds, paint,
                 [&](SkCanvas& c, const SkPaint& p) { c.drawRegion(region, p); })) {
      SkNWayCanvas::onDrawRegion(region, paint);
    }
  }
  // Through this canvas, so the picture's own draws are seen.
  void onDrawPicture(const SkPicture* picture,
                     const SkMatrix* matrix,
                     const SkPaint* paint) override {
    SkAutoCanvasRestore keep(this, /*doSave=*/true);
    if (matrix) {
      concat(*matrix);
    }
    if (paint) {
      const SkRect cull = picture->cullRect();
      saveLayer(&cull, paint);
    }
    picture->playback(this);
  }

 private:
  // A draw filled with a shader that isn't an image: drawn by `draw` into an
  // image of its device bounds (`local`: its bounds before the matrix;
  // null: the clip's), which goes to the PDF instead. False: draw it as it
  // is.
  template <typename Draw>
  bool Flatten(const SkRect* local, const SkPaint& paint, Draw draw) {
    const SkShader* shader = paint.getShader();
    if (!shader || shader->isAImage()) {
      return false;
    }
    SkRect device = SkRect::Make(getDeviceClipBounds());
    if (local) {
      SkRect storage;
      const SkRect& bounds = paint.canComputeFastBounds()
                                 ? paint.computeFastBounds(*local, &storage)
                                 : device;
      SkRect mapped = getLocalToDevice().asM33().mapRect(bounds);
      if (!mapped.intersect(device)) {
        return true;  // nothing of it shows
      }
      device = mapped;
    }
    const SkIRect pixels = device.roundOut();
    if (pixels.isEmpty()) {
      return true;
    }
    if (static_cast<int64_t>(pixels.width()) * pixels.height() >
        4096 * 4096) {
      return false;  // too big to be worth it
    }
    sk_sp<SkSurface> surface = SkSurfaces::Raster(SkImageInfo::MakeN32Premul(
        pixels.width(), pixels.height(), SkColorSpace::MakeSRGB()));
    if (!surface) {
      return false;
    }
    SkCanvas* raster = surface->getCanvas();
    raster->translate(-pixels.left(), -pixels.top());
    raster->concat(getLocalToDevice());
    // Drawn over nothing; its blending with what's under it is the PDF's.
    SkPaint over = paint;
    over.setBlendMode(SkBlendMode::kSrcOver);
    draw(*raster, over);
    sk_sp<SkImage> image = surface->makeImageSnapshot();
    SkPaint place;
    if (std::optional<SkBlendMode> mode = paint.asBlendMode()) {
      place.setBlendMode(*mode);
    }
    pdf_->save();
    pdf_->setMatrix(pdf_base_);
    pdf_->drawImageRect(image, SkRect::Make(pixels),
                        SkSamplingOptions(SkFilterMode::kLinear), &place);
    pdf_->restore();
    return true;
  }

  const raw_ptr<SkCanvas> pdf_;
  const SkM44 pdf_base_;
};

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
  // Reuse the display list for the thumbnail. CopyFromSurface would make
  // the GPU composite a full Retina frame even for a 480 px destination.
  constexpr int kWidth = 480;
  const float ratio = kWidth / fill.width;
  if (fill.height * ratio <= 4096 && (!asked || fill.frame)) {
    SkBitmap bitmap;
    const int height = std::max(1, static_cast<int>(fill.height * ratio));
    if (bitmap.tryAllocN32Pixels(kWidth, height)) {
      SkCanvas thumbnail(bitmap);
      thumbnail.scale(ratio, ratio);
      replay.DrawTo(thumbnail, &FillPixels, &fill);
      drawn.preview.jpeg = gfx::JPEGCodec::Encode(bitmap, 80);
    }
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
  FlatShadersCanvas flat(canvas, static_cast<int>(header.width),
                         static_cast<int>(header.height));
  replay.DrawTo(flat, &FillPixels, &fill);
  document->endPage();
  document->close();
  if (out.bytesWritten() == 0 || out.bytesWritten() > kMaxPdf) {
    return drawn;
  }
  std::vector<uint8_t> bytes(out.bytesWritten());
  out.copyTo(bytes.data());
  drawn.preview.pdf = std::move(bytes);
  return drawn;
}

// One shot: the capture until its snapshot, then the worker.
class VectorShot {
 public:
  VectorShot(PixelsCallback pixels, PreviewCallback done)
      : pixels_(std::move(pixels)), done_(std::move(done)) {}

  void Start(airframe_tab_t* tab) {
    airframe_capture_config_t config = {};
    config.format = AIRFRAME_FRAME_SKIA;
    config.in_flight = 1;
    config.frame = &VectorShot::OnFrame;
    config.userdata = this;
    capture_ = airframe_tab_capture_start(tab, &config);
    if (!capture_) {
      return Finish({});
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
      return Finish({});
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
    if (asked || drawn.pixels_width <= 0 || !pixels_) {
      return Finish(std::move(drawn.preview));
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
      Finish({});
    }
  }

  // Answers and goes.
  void Finish(PagePreview preview) {
    PreviewCallback done = std::move(done_);
    delete this;
    std::move(done).Run(std::move(preview));
  }

  raw_ptr<airframe_capture_t> capture_ = nullptr;
  std::vector<uint8_t> message_;
  PixelsCallback pixels_;
  PreviewCallback done_;
  base::WeakPtrFactory<VectorShot> weak_factory_{this};
};

}  // namespace

void TakeVectorShot(airframe_tab_t* tab,
                    PixelsCallback pixels,
                    PreviewCallback done) {
  (new VectorShot(std::move(pixels), std::move(done)))->Start(tab);
}

}  // namespace airside::server

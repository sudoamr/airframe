#include "airside/browser/skp_capture.h"

#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "base/environment.h"
#include "base/files/file_util.h"
#include "base/functional/bind.h"
#include "base/json/json_reader.h"
#include "base/memory/weak_ptr.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/stringprintf.h"
#include "base/time/time.h"
#include "base/task/thread_pool.h"
#include "components/viz/common/frame_sinks/copy_output_result.h"
#include "content/public/browser/render_frame_host.h"
#include "content/public/browser/render_widget_host_view.h"
#include "content/public/browser/web_contents.h"
#include "mojo/public/cpp/bindings/associated_remote.h"
#include "airside/app/host_config.h"
#include "airside/common/skp_capture.mojom.h"
#include "third_party/blink/public/common/associated_interfaces/associated_interface_provider.h"
#include "third_party/skia/include/core/SkBitmap.h"
#include "third_party/skia/include/core/SkColorSpace.h"
#include "ui/gfx/codec/jpeg_codec.h"
#include "ui/gfx/codec/png_codec.h"

namespace airframe {

namespace {

using Result = base::expected<base::Value, std::string>;
using Done = base::OnceCallback<void(Result)>;

bool WriteBytes(const base::FilePath& path, base::span<const uint8_t> bytes) {
  return base::WriteFile(path, bytes);
}

// On a worker: the files, and the summary the tool returns.
Result WriteCapture(base::FilePath dir,
                    mojom::SkpCapturePtr capture,
                    std::optional<SkBitmap> shot) {
  if (!base::CreateDirectory(dir)) {
    return base::unexpected("couldn't make " + dir.AsUTF8Unsafe());
  }
  size_t layer_bytes = 0;
  for (size_t i = 0; i < capture->layers.size(); ++i) {
    const base::span<const uint8_t> bytes(capture->layers[i]);
    layer_bytes += bytes.size();
    if (!WriteBytes(dir.AppendASCII("layer-" + base::NumberToString(i) +
                                    ".skp"),
                    bytes)) {
      return base::unexpected("couldn't write into " + dir.AsUTF8Unsafe());
    }
  }
  const base::span<const uint8_t> page(capture->page);
  if (!WriteBytes(dir.AppendASCII("page.skp"), page) ||
      !base::WriteFile(dir.AppendASCII("capture.json"), capture->meta_json)) {
    return base::unexpected("couldn't write into " + dir.AsUTF8Unsafe());
  }

  base::DictValue summary;
  summary.Set("dir", dir.AsUTF8Unsafe());
  summary.Set("layers", static_cast<int>(capture->layers.size()));
  summary.Set("layer_bytes", static_cast<double>(layer_bytes));
  summary.Set("page_bytes", static_cast<double>(page.size()));
  if (std::optional<base::DictValue> meta =
          base::JSONReader::ReadDict(capture->meta_json, base::JSON_PARSE_RFC)) {
    if (base::DictValue* timing = meta->FindDict("timing")) {
      summary.Set("timing", std::move(*timing));
    }
    if (base::ListValue* viewport = meta->FindList("viewport")) {
      summary.Set("viewport", std::move(*viewport));
    }
  }
  if (shot && shot->colorSpace() && !shot->colorSpace()->isSRGB()) {
    // The compositor's output is in the display's color space (P3 on most
    // Macs); the pictures draw in sRGB, as CSS colors are.
    SkBitmap srgb;
    if (srgb.tryAllocPixels(
            shot->info().makeColorSpace(SkColorSpace::MakeSRGB())) &&
        shot->readPixels(srgb.pixmap())) {
      summary.Set("screenshot_converted_to_srgb", true);
      shot = std::move(srgb);
    }
  }
  if (shot) {
    std::optional<std::vector<uint8_t>> png =
        gfx::PNGCodec::EncodeBGRASkBitmap(*shot, /*discard_transparency=*/true);
    std::optional<std::vector<uint8_t>> jpeg =
        gfx::JPEGCodec::Encode(*shot, /*quality=*/80);
    if (png && WriteBytes(dir.AppendASCII("screenshot.png"), *png)) {
      summary.Set("screenshot_png_bytes", static_cast<double>(png->size()));
    }
    if (jpeg && WriteBytes(dir.AppendASCII("screenshot.jpg"), *jpeg)) {
      summary.Set("screenshot_jpeg_bytes", static_cast<double>(jpeg->size()));
    }
  }
  return base::Value(std::move(summary));
}

// One capture: asks the renderer, then takes the screenshot, then writes.
// Owns itself until it answers.
class Call {
 public:
  Call(content::WebContents* contents, base::FilePath dir, Done done)
      : contents_(contents->GetWeakPtr()),
        dir_(std::move(dir)),
        done_(std::move(done)) {}
  Call(const Call&) = delete;
  Call& operator=(const Call&) = delete;

  void Start() {
    content::RenderFrameHost* frame = contents_->GetPrimaryMainFrame();
    if (!frame->IsRenderFrameLive()) {
      Finish(base::unexpected("the page has no renderer"));
      return;
    }
    frame->GetRemoteAssociatedInterfaces()->GetInterface(&capturer_);
    // A renderer started before AIRSIDE_SKP_CAPTURE has no capturer: the
    // pipe just closes.
    capturer_.set_disconnect_handler(base::BindOnce(
        &Call::Finish, base::Unretained(this),
        Result(base::unexpected(
            "the page's renderer doesn't capture (reload the tab)"))));
    capturer_->Capture(
        base::BindOnce(&Call::OnCaptured, base::Unretained(this)));
  }

 private:
  void OnCaptured(mojom::SkpCapturePtr capture) {
    capturer_.reset();
    if (!capture) {
      Finish(base::unexpected("nothing composited yet"));
      return;
    }
    capture_ = std::move(capture);
    content::RenderWidgetHostView* view =
        contents_ ? contents_->GetRenderWidgetHostView() : nullptr;
    if (!view) {
      Write(std::nullopt);
      return;
    }
    view->CopyFromSurface(
        gfx::Rect(), gfx::Size(), base::Seconds(3),
        base::BindOnce(
            [](Call* call, const content::CopyFromSurfaceResult& result) {
              call->Write(result.has_value() && !result->bitmap.drawsNothing()
                              ? std::make_optional(result->bitmap)
                              : std::nullopt);
            },
            base::Unretained(this)));
  }

  void Write(std::optional<SkBitmap> shot) {
    base::ThreadPool::PostTaskAndReplyWithResult(
        FROM_HERE, {base::MayBlock(), base::TaskPriority::USER_VISIBLE},
        base::BindOnce(&WriteCapture, dir_, std::move(capture_),
                       std::move(shot)),
        base::BindOnce(&Call::Finish, base::Unretained(this)));
  }

  void Finish(Result result) {
    std::move(done_).Run(std::move(result));
    delete this;
  }

  base::WeakPtr<content::WebContents> contents_;
  const base::FilePath dir_;
  Done done_;
  mojo::AssociatedRemote<mojom::SkpCapturer> capturer_;
  mojom::SkpCapturePtr capture_;
};

// <home>/Captures/skp-<local time>.
base::FilePath DefaultDir() {
  base::FilePath home = GetHostConfig().home;
  if (home.empty() && !base::GetTempDir(&home)) {
    return base::FilePath();
  }
  base::Time::Exploded now;
  base::Time::Now().LocalExplode(&now);
  return home.AppendASCII("Captures")
      .AppendASCII(base::StringPrintf("skp-%04d%02d%02d-%02d%02d%02d", now.year,
                                      now.month, now.day_of_month, now.hour,
                                      now.minute, now.second));
}

}  // namespace

bool SkpCaptureEnabled() {
  static const bool enabled =
      base::Environment::Create()->GetVar("AIRSIDE_SKP_CAPTURE") == "1";
  return enabled;
}

void CaptureSkp(content::WebContents* contents,
                const base::FilePath& dir,
                Done done) {
  if (!SkpCaptureEnabled()) {
    std::move(done).Run(base::unexpected("AIRSIDE_SKP_CAPTURE is off"));
    return;
  }
  (new Call(contents, dir.empty() ? DefaultDir() : dir, std::move(done)))
      ->Start();
}

}  // namespace airframe

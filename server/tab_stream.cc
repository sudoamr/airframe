#include "airside/server/tab_stream.h"

#include <algorithm>
#include <cmath>
#include <optional>
#include <utility>
#include <vector>

#include "base/compiler_specific.h"
#include "base/containers/span.h"
#include "base/functional/bind.h"
#include "base/functional/callback_helpers.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/task/thread_pool.h"
#include "third_party/zlib/google/compression_utils.h"
#include "third_party/skia/include/core/SkBitmap.h"
#include "third_party/skia/include/core/SkColorSpace.h"
#include "third_party/skia/include/core/SkRect.h"
#include "ui/gfx/codec/jpeg_codec.h"

namespace airside::server {

namespace {

void AppendU32(std::string& out, uint32_t value) {
  for (int i = 0; i < 4; ++i) {
    out.push_back(static_cast<char>((value >> (8 * i)) & 0xff));
  }
}

std::string Json(char type, const base::Value& value) {
  return std::string(1, type) + base::WriteJson(value).value_or("null");
}

// The viewer's input message as airframe_tab_person_input takes it: "t" is
// "type", "b" "button", "n" "count".
base::DictValue PersonEvent(const base::DictValue& message) {
  base::DictValue event = message.Clone();
  event.Set("type", *message.FindString("t"));
  event.Remove("t");
  if (std::optional<int> b = message.FindInt("b")) {
    event.Set("button", *b);
    event.Remove("b");
  }
  if (std::optional<int> n = message.FindInt("n")) {
    event.Set("count", *n);
    event.Remove("n");
  }
  return event;
}

}  // namespace

struct TabStream::Sink {
  base::WeakPtr<TabStream> stream;
  raw_ptr<airframe_capture_t> capture = nullptr;
};

TabStream::TabStream(Tabs* tabs,
                     std::string tab_id,
                     CallCallback call,
                     RequestHandler::SendCallback send,
                     base::OnceClosure ended)
    : tabs_(tabs->AsWeakPtr()),
      tab_id_(std::move(tab_id)),
      tab_(tabs->Handle(tab_id_)),
      call_(std::move(call)),
      send_(std::move(send)),
      ended_(std::move(ended)) {
  tabs->AddWatcher(tab_id_, this);
  SendState();
}

TabStream::~TabStream() {
  StopCapture();
  if (tabs_) {
    tabs_->RemoveWatcher(tab_id_, this);
    if (!own_client_.empty()) {
      tabs_->clients()->Drop(own_client_);
    }
  }
}

std::string TabStream::client() const {
  return client_;
}

void TabStream::SetClient(const base::DictValue& hello) {
  if (!client_.empty() || !tabs_) {
    return;
  }
  Clients* clients = tabs_->clients();
  const std::string* client = hello.FindString("client");
  if (client && clients->Has(*client)) {
    client_ = *client;
  } else {
    auto text = [&](const char* key, const char* fallback) {
      const std::string* value = hello.FindString(key);
      return value && !value->empty() ? *value : std::string(fallback);
    };
    own_client_ = clients->ConnectViewer(text("kind", "viewer"),
                                         text("name", "Viewer"),
                                         text("version", ""),
                                         text("host", ""));
    client_ = own_client_;
  }
  SendState();  // with viewer_client
}

// ---- Frames -------------------------------------------------------------

void TabStream::StartCapture(int jpeg_quality,
                             int in_flight,
                             airframe_frame_format_e format) {
  StopCapture();
  jpeg_quality_ = jpeg_quality;
  sink_ = Start(format, in_flight);
}

TabStream::Sink* TabStream::Start(airframe_frame_format_e format,
                                  int in_flight) {
  if (!tab_) {
    return nullptr;
  }
  auto sink = std::make_unique<Sink>();
  sink->stream = weak_factory_.GetWeakPtr();
  airframe_capture_config_t config = {};
  config.format = format;
  config.in_flight = static_cast<uint32_t>(in_flight);
  config.frame = &TabStream::OnFrame;
  config.userdata = sink.get();
  sink->capture = airframe_tab_capture_start(tab_, &config);
  return sink->capture ? sink.release() : nullptr;
}

void TabStream::Stop(raw_ptr<Sink>& sink_ref) {
  if (!sink_ref) {
    return;
  }
  Sink* sink = sink_ref;
  sink_ref = nullptr;
  if (tab_) {
    // No more frames, not even a NULL one.
    airframe_capture_stop(sink->capture);
    delete sink;
  }
  // Else its tab closed: its NULL frame is on its way, and deletes it.
}

void TabStream::StopCapture() {
  Stop(sink_);
  Stop(region_sink_);
}

// static
void TabStream::OnFrame(void* userdata, const airframe_frame_t* frame) {
  Sink* sink = static_cast<Sink*>(userdata);
  TabStream* stream = sink->stream.get();
  if (!frame) {
    // The capture ended with its tab; the handle is gone.
    if (stream && stream->sink_ == sink) {
      stream->sink_ = nullptr;
    }
    if (stream && stream->region_sink_ == sink) {
      stream->region_sink_ = nullptr;
    }
    delete sink;
    return;
  }
  if (stream) {
    stream->OnSinkFrame(sink, *frame);
  }
}

void TabStream::OnSinkFrame(Sink* sink, const airframe_frame_t& frame) {
  if (sink == region_sink_) {
    SendRegions(frame);
  } else if (sink == sink_) {
    SendFrame(frame);
  }
}

void TabStream::SetRegions(const base::ListValue& rects, bool fresh) {
  std::vector<std::array<int, 4>> regions;
  for (const base::Value& rect : rects) {
    const base::ListValue* r = rect.GetIfList();
    if (!r || r->size() != 4 || regions.size() >= 16) {
      continue;
    }
    std::array<int, 4> region;
    for (size_t i = 0; i < 4; ++i) {
      region[i] = static_cast<int>(std::floor((*r)[i].GetIfDouble().value_or(0)));
    }
    if (region[2] > 0 && region[3] > 0) {
      regions.push_back(region);
    }
  }
  // Overlapping regions go as one.
  for (bool merged = true; merged;) {
    merged = false;
    for (size_t i = 0; i < regions.size() && !merged; ++i) {
      for (size_t j = i + 1; j < regions.size() && !merged; ++j) {
        SkIRect a = SkIRect::MakeXYWH(regions[i][0], regions[i][1],
                                      regions[i][2], regions[i][3]);
        const SkIRect b = SkIRect::MakeXYWH(regions[j][0], regions[j][1],
                                            regions[j][2], regions[j][3]);
        if (SkIRect::Intersects(a, b)) {
          a.join(b);
          regions[i] = {a.x(), a.y(), a.width(), a.height()};
          regions.erase(regions.begin() + static_cast<ptrdiff_t>(j));
          merged = true;
        }
      }
    }
  }
  // A region that's new (or that the viewer lost) needs all its pixels:
  // they go with the next frame. If none comes (nothing on the page
  // changes), a new capture's first frame is whole.
  bool grew = false;
  for (const auto& region : regions) {
    if (fresh || std::ranges::find(regions_, region) == regions_.end()) {
      fresh_regions_.push_back(region);
      grew = true;
    }
  }
  regions_ = std::move(regions);
  if (regions_.empty()) {
    Stop(region_sink_);
    fresh_regions_.clear();
    fresh_timer_.Stop();
  } else if (!region_sink_) {
    fresh_regions_.clear();
    region_sink_ = Start(AIRFRAME_FRAME_BGRA, /*in_flight=*/2);
  } else if (grew && !fresh_timer_.IsRunning()) {
    fresh_timer_.Start(FROM_HERE, base::Milliseconds(200),
                       base::BindOnce(&TabStream::RestartRegions,
                                      base::Unretained(this)));
  }
}

void TabStream::RestartRegions() {
  if (fresh_regions_.empty() || regions_.empty()) {
    return;
  }
  fresh_regions_.clear();
  Stop(region_sink_);
  region_sink_ = Start(AIRFRAME_FRAME_BGRA, /*in_flight=*/2);
}

void TabStream::SendRegions(const airframe_frame_t& frame) {
  // SAFETY: the lib's frame has `height` rows of `stride` bytes.
  const base::span<const uint8_t> all = UNSAFE_BUFFERS(base::span(
      frame.pixels, static_cast<size_t>(frame.stride) * frame.height));
  const SkIRect dirty = SkIRect::MakeXYWH(frame.dirty.x, frame.dirty.y,
                                          frame.dirty.width,
                                          frame.dirty.height);
  const SkIRect bounds = SkIRect::MakeWH(static_cast<int>(frame.width),
                                         static_cast<int>(frame.height));
  // The pictures draw in sRGB, as CSS colors are; the capture is in the
  // display's color space.
  sk_sp<SkColorSpace> space =
      frame.color_space == AIRFRAME_COLOR_DISPLAY_P3
          ? SkColorSpace::MakeRGB(SkNamedTransferFn::kSRGB,
                                  SkNamedGamut::kDisplayP3)
          : SkColorSpace::MakeSRGB();
  SkBitmap whole;
  whole.installPixels(
      SkImageInfo::Make(bounds.width(), bounds.height(), kBGRA_8888_SkColorType,
                        kOpaque_SkAlphaType, space),
      const_cast<uint8_t*>(all.data()), frame.stride);
  std::string body;
  uint32_t count = 0;
  const auto fresh = std::move(fresh_regions_);
  fresh_regions_.clear();
  fresh_timer_.Stop();
  for (const auto& region : regions_) {
    SkIRect r = SkIRect::MakeXYWH(region[0], region[1], region[2], region[3]);
    if (!r.intersect(bounds)) {
      continue;
    }
    // A fresh region whole; the others where they changed.
    if (std::ranges::find(fresh, region) == fresh.end() &&
        !r.intersect(dirty)) {
      continue;
    }
    SkBitmap srgb;
    srgb.allocPixels(SkImageInfo::Make(r.width(), r.height(),
                                       kBGRA_8888_SkColorType,
                                       kOpaque_SkAlphaType,
                                       SkColorSpace::MakeSRGB()));
    if (!whole.readPixels(srgb.pixmap(), r.x(), r.y())) {
      continue;
    }
    std::optional<std::vector<uint8_t>> jpeg = gfx::JPEGCodec::Encode(
        srgb, jpeg_quality_ > 0 ? jpeg_quality_ : 80);
    if (!jpeg) {
      continue;
    }
    for (int v : {r.x(), r.y(), r.width(), r.height()}) {
      AppendU32(body, static_cast<uint32_t>(v));
    }
    AppendU32(body, static_cast<uint32_t>(jpeg->size()));
    body.append(jpeg->begin(), jpeg->end());
    ++count;
  }
  if (!count) {
    // Nothing of the regions changed: nothing to wait for.
    airframe_capture_ack(region_sink_->capture);
    return;
  }
  std::string message(1, 'P');
  AppendU32(message, frame.width);
  AppendU32(message, frame.height);
  AppendU32(message, count);
  Send(message + body, /*binary=*/true);
}

void TabStream::SendFrame(const airframe_frame_t& frame) {
  if (layer_) {
    Send("L" + base::WriteJson(base::DictValue()
                                   .Set("context", static_cast<double>(
                                                       frame.layer_context))
                                   .Set("width", static_cast<int>(frame.width))
                                   .Set("height", static_cast<int>(frame.height))
                                   .Set("scale", frame.scale))
                   .value_or("{}"),
         /*binary=*/false);
    return;
  }
  if (frame.data) {
    // SAFETY: the lib's message is `size` bytes.
    const base::span<const uint8_t> bytes =
        UNSAFE_BUFFERS(base::span(frame.data, frame.size));
    std::string message(1, 'K');
    message.append(base::as_string_view(bytes));
    Send(std::move(message), /*binary=*/true);
    return;
  }
  const airframe_rect_t& r = frame.dirty;
  // SAFETY: the lib's frame has `height` rows of `stride` bytes.
  const base::span<const uint8_t> all = UNSAFE_BUFFERS(base::span(
      frame.pixels, static_cast<size_t>(frame.stride) * frame.height));
  std::string pixels;
  const size_t row_bytes = static_cast<size_t>(r.width) * 4;
  pixels.reserve(row_bytes * static_cast<size_t>(r.height));
  for (int y = r.y; y < r.y + r.height; ++y) {
    pixels.append(base::as_string_view(
        all.subspan(static_cast<size_t>(y) * frame.stride +
                        static_cast<size_t>(r.x) * 4,
                    row_bytes)));
  }
  std::string message;
  if (jpeg_quality_ > 0) {
    // The captured pixels are BGRA.
    SkBitmap bitmap;
    bitmap.installPixels(
        SkImageInfo::Make(r.width, r.height, kBGRA_8888_SkColorType,
                          kOpaque_SkAlphaType),
        pixels.data(), row_bytes);
    std::optional<std::vector<uint8_t>> jpeg =
        gfx::JPEGCodec::Encode(bitmap, jpeg_quality_);
    if (!jpeg) {
      // Nothing went: the capture's count of frames in flight wants it.
      airframe_capture_ack(sink_->capture);
      return;
    }
    message.push_back('J');
    pixels.assign(jpeg->begin(), jpeg->end());
  } else {
    message.push_back('F');
  }
  for (int v : {static_cast<int>(frame.width), static_cast<int>(frame.height),
                r.x, r.y, r.width, r.height}) {
    AppendU32(message, static_cast<uint32_t>(v));
  }
  message += pixels;
  Send(std::move(message), binary_frames_);
}

void TabStream::SendText(std::string message) {
  Send(std::move(message), /*binary=*/false);
}

void TabStream::Send(std::string message, bool binary) {
  if (!gzip_runner_) {
    send_.Run(std::move(message), binary);
    return;
  }
  // Every message goes through the same sequence, so they stay in order.
  gzip_runner_->PostTaskAndReplyWithResult(
      FROM_HERE,
      base::BindOnce(
          [](std::string message, bool binary) {
            // The Skia stream's draw commands and fonts shrink to a third
            // or so; pixels (JPEG) and small messages aren't worth it.
            constexpr size_t kWorthIt = 1024;
            if (binary && message.size() >= kWorthIt && message[0] == 'K') {
              std::string gzipped;
              if (compression::GzipCompress(base::span(message), &gzipped) &&
                  gzipped.size() + 1 < message.size()) {
                return std::string(1, 'Z') + gzipped;
              }
            }
            return message;
          },
          std::move(message), binary),
      base::BindOnce(
          [](base::WeakPtr<TabStream> stream, bool binary,
             std::string message) {
            if (stream) {
              stream->send_.Run(std::move(message), binary);
            }
          },
          weak_factory_.GetWeakPtr(), binary));
}

// ---- The tab ------------------------------------------------------------

void TabStream::OnTabChanged() {
  FollowPane();
  SendState();
}

void TabStream::OnTabHand(double x, double y, bool pressed) {
  SendText(Json('H', base::Value(base::DictValue()
                                      .Set("x", x)
                                      .Set("y", y)
                                      .Set("pressed", pressed))));
}

void TabStream::OnTabCursor(const std::string& cursor) {
  SendText(Json('C', base::Value(base::DictValue().Set("cursor", cursor))));
}

void TabStream::OnTabCopied(const base::DictValue& copy) {
  // For the person's own clipboard, where they watch.
  SendText(Json('B', base::Value(copy.Clone())));
}

void TabStream::OnTabClosed() {
  tab_ = nullptr;
  End("closed");
}

void TabStream::OnTabHide() {
  End("hidden");
}

void TabStream::End(const char* reason) {
  if (ended_) {
    SendText(Json('E', base::Value(base::DictValue().Set("reason", reason))));
    std::move(ended_).Run();
  }
}

void TabStream::FollowPane() {
  // The window follows the viewer's pane's size only while its client
  // owns the tab (a person took it there; docs/api.md, "Who has the
  // page"): no one else resizes it, and with no owner its size stays (an
  // agent's tab doesn't change because someone looks at it). Other viewers
  // show it scaled to fit. It follows where the person put the window
  // showing the page (once they moved it) while that viewer's client owns
  // it or no one does: moving doesn't change the layout.
  if (!tab_ || !tabs_) {
    return;
  }
  const std::string owner = tabs_->OwnerOf(tab_id_);
  const bool owns = !client_.empty() && owner == client_;
  const bool resize = pane_width_ > 0 && owns;
  const bool place = pane_origin_.has_value() && (owns || owner.empty());
  if (!resize && !place) {
    return;
  }
  std::optional<base::DictValue> state = tabs_->StreamState(tab_id_);
  if (!state || state->FindBool("fullscreen").value_or(false)) {
    return;
  }
  // A native viewer hosts just the page. Its toolbar is already outside
  // the pane, so constrain the visible page to the work area, not the
  // page plus a second, taller toolbar. Other viewers fit the whole window.
  constexpr int kMinWidth = 500;
  constexpr int kMinHeight = 375;
  const airframe_window_t window = airframe_tab_window(tab_);
  const airframe_rect_t work = airframe_work_area(tabs_->app());
  const int extra = layer_ && resize ? window.top_inset : 0;
  airframe_rect_t bounds = window.bounds;
  if (resize) {
    bounds.width =
        std::clamp(pane_width_, kMinWidth, std::max(kMinWidth, work.width));
    const int max_height = std::max(kMinHeight, work.height + extra);
    bounds.height = std::clamp(pane_height_, kMinHeight - window.top_inset,
                               max_height - window.top_inset) +
                    window.top_inset;
  }
  if (place) {
    bounds.x = (*pane_origin_)[0];
    bounds.y = (*pane_origin_)[1] - window.top_inset;
  }
  bounds.x =
      std::max(work.x, std::min(bounds.x, work.x + work.width - bounds.width));
  bounds.y = std::max(work.y - extra,
                      std::min(bounds.y, work.y + work.height - bounds.height));
  if (bounds.x == window.bounds.x && bounds.y == window.bounds.y &&
      bounds.width == window.bounds.width &&
      bounds.height == window.bounds.height) {
    return;
  }
  airframe_tab_set_window_bounds(tab_, bounds);
}

void TabStream::SendState() {
  std::optional<base::DictValue> state =
      tabs_ ? tabs_->StreamState(tab_id_) : std::nullopt;
  if (state) {
    if (!client_.empty()) {
      state->Set("viewer_client", client_);
    }
    SendText(Json('S', base::Value(std::move(*state))));
  }
}

// ---- The viewer ---------------------------------------------------------

void TabStream::OnMessage(const std::string& message) {
  std::optional<base::DictValue> event =
      base::JSONReader::ReadDict(message, base::JSON_PARSE_RFC);
  if (!event || !tab_) {
    return;
  }
  const std::string* type = event->FindString("t");
  if (!type) {
    return;
  }
  if (*type == "hello") {
    // The next frame whole, in the new encoding. Over a slow, distant link
    // a few frames in flight hide the round trip (the viewer says).
    const std::string* format = event->FindString("format");
    binary_frames_ = event->FindBool("binary").value_or(false);
    // A viewer far away (a share link's page) takes 'Z': gzipped 'K's.
    const std::string* compress = event->FindString("compress");
    if (compress && *compress == "gzip" && binary_frames_ && !gzip_runner_) {
      gzip_runner_ = base::ThreadPool::CreateSequencedTaskRunner(
          {base::TaskPriority::USER_BLOCKING,
           base::TaskShutdownBehavior::SKIP_ON_SHUTDOWN});
    }
    SetClient(*event);
    layer_ = format && *format == "layer";
    StartCapture(std::clamp(event->FindInt("jpeg").value_or(0), 0, 100),
                 std::clamp(event->FindInt("window").value_or(1), 1, 8),
                 layer_                          ? AIRFRAME_FRAME_LAYER
                 : format && *format == "skia" ? AIRFRAME_FRAME_SKIA
                                               : AIRFRAME_FRAME_BGRA);
  } else if (*type == "ack") {
    Sink* sink = event->FindBool("regions").value_or(false) ? region_sink_.get()
                                                            : sink_.get();
    if (sink) {
      airframe_capture_ack(sink->capture);
    }
  } else if (*type == "regions") {
    if (const base::ListValue* rects = event->FindList("rects")) {
      SetRegions(*rects, event->FindBool("fresh").value_or(false));
    }
  } else if (*type == "size") {
    const int w = event->FindInt("w").value_or(0);
    const int h = event->FindInt("h").value_or(0);
    if (w >= 100 && h >= 100) {
      pane_width_ = w;
      pane_height_ = h;
      FollowPane();
    }
  } else if (*type == "move") {
    // The person moved or resized the window showing the page: where the
    // page's top left is on their screen, and the pane's size.
    const std::optional<double> x = event->FindDouble("x");
    const std::optional<double> y = event->FindDouble("y");
    if (!x || !y || !std::isfinite(*x) || !std::isfinite(*y) ||
        std::abs(*x) > 1e6 || std::abs(*y) > 1e6) {
      return;
    }
    pane_origin_ = std::array<int, 2>{static_cast<int>(std::lround(*x)),
                                      static_cast<int>(std::lround(*y))};
    const int w = event->FindInt("w").value_or(0);
    const int h = event->FindInt("h").value_or(0);
    if (w >= 100 && h >= 100) {
      pane_width_ = w;
      pane_height_ = h;
    }
    FollowPane();
  } else if (*type == "rpc") {
    const std::string* method = event->FindString("method");
    if (!method) {
      return;
    }
    base::Value id =
        event->Find("id") ? event->Find("id")->Clone() : base::Value();
    base::DictValue params;
    if (const base::DictValue* p = event->FindDict("params")) {
      params = p->Clone();
    }
    call_.Run(*method, params,
              base::BindOnce(&TabStream::OnRpcResult,
                             weak_factory_.GetWeakPtr(), std::move(id)));
  } else {
    Input(*event);
  }
}

void TabStream::OnRpcResult(base::Value id, Result result) {
  base::DictValue reply;
  reply.Set("id", std::move(id));
  if (result.has_value()) {
    reply.Set("result", std::move(result).value());
  } else {
    reply.Set("error", base::DictValue()
                           .Set("code", result.error().code)
                           .Set("message", result.error().message));
  }
  SendText(Json('R', base::Value(std::move(reply))));
}

void TabStream::Input(const base::DictValue& event) {
  const std::string type = *event.FindString("t");
  // The person uses the page here (not a move, nor a release, nor a
  // modifier key alone): it's theirs here, and follows this viewer's pane.
  const std::string* e = event.FindString("e");
  const std::string* key = event.FindString("key");
  const bool modifier = key && (*key == "Shift" || *key == "Control" ||
                                *key == "Alt" || *key == "Meta");
  const bool use =
      type == "wheel" || type == "paste" || type == "nav" ||
      (type == "mouse" && e && *e == "down") ||
      (type == "key" && e && *e == "down" && !modifier);
  if (type != "nav") {
    const std::string json =
        base::WriteJson(PersonEvent(event)).value_or("{}");
    airframe_tab_person_input(tab_, json.c_str());
    if (use && tabs_) {
      tabs_->Own(tab_id_, client_,
                 type == "wheel"   ? "scroll"
                 : type == "mouse" ? "click"
                                   : "keyboard");
    }
    return;
  }
  if (tabs_) {
    tabs_->Own(tab_id_, client_, "navigate");
  }
  // The toolbar: back, forward, reload, stop, or an address typed. It
  // takes the page from the agent, and goes on.
  if (tabs_ && !tabs_->PersonHasPage(tab_id_)) {
    airframe_tab_set_paused(tab_, true);
  }
  const std::string kind = e ? *e : std::string();
  if (const std::string* url = event.FindString("url")) {
    call_.Run("tab.navigate",
              base::DictValue().Set("id", tab_id_).Set("url", *url),
              base::DoNothing());
  } else if (kind == "back" || kind == "forward") {
    if (tabs_) {
      tabs_->boards()->Leaving(tab_id_);
      tabs_->boards()->ExpectCause(tab_id_, kind);
    }
    airframe_tab_go(tab_, kind == "back" ? AIRFRAME_NAV_BACK
                                         : AIRFRAME_NAV_FORWARD);
  } else if (kind == "reload") {
    airframe_tab_go(tab_, AIRFRAME_NAV_RELOAD);
  } else if (kind == "stop") {
    airframe_tab_go(tab_, AIRFRAME_NAV_STOP);
  }
}

}  // namespace airside::server

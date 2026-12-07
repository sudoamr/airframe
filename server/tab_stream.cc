#include "tewaza/server/tab_stream.h"

#include <algorithm>
#include <optional>
#include <utility>
#include <vector>

#include "base/compiler_specific.h"
#include "base/containers/span.h"
#include "base/functional/bind.h"
#include "base/functional/callback_helpers.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "third_party/skia/include/core/SkBitmap.h"
#include "ui/gfx/codec/jpeg_codec.h"

namespace tewaza::server {

namespace {

void AppendU32(std::string& out, uint32_t value) {
  for (int i = 0; i < 4; ++i) {
    out.push_back(static_cast<char>((value >> (8 * i)) & 0xff));
  }
}

std::string Json(char type, const base::Value& value) {
  return std::string(1, type) + base::WriteJson(value).value_or("null");
}

// The viewer's input message as tewaza_tab_person_input takes it: "t" is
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
  raw_ptr<tewaza_capture_t> capture = nullptr;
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
  }
}

// ---- Frames -------------------------------------------------------------

void TabStream::StartCapture(int jpeg_quality, int in_flight) {
  StopCapture();
  if (!tab_) {
    return;
  }
  jpeg_quality_ = jpeg_quality;
  auto sink = std::make_unique<Sink>();
  sink->stream = weak_factory_.GetWeakPtr();
  tewaza_capture_config_t config = {};
  config.format = TEWAZA_FRAME_BGRA;
  config.in_flight = static_cast<uint32_t>(in_flight);
  config.frame = &TabStream::OnFrame;
  config.userdata = sink.get();
  sink->capture = tewaza_tab_capture_start(tab_, &config);
  if (sink->capture) {
    sink_ = sink.release();
  }
}

void TabStream::StopCapture() {
  if (!sink_) {
    return;
  }
  Sink* sink = sink_;
  sink_ = nullptr;
  if (tab_) {
    // No more frames, not even a NULL one.
    tewaza_capture_stop(sink->capture);
    delete sink;
  }
  // Else its tab closed: its NULL frame is on its way, and deletes it.
}

// static
void TabStream::OnFrame(void* userdata, const tewaza_frame_t* frame) {
  Sink* sink = static_cast<Sink*>(userdata);
  TabStream* stream = sink->stream.get();
  if (!frame) {
    // The capture ended with its tab; the handle is gone.
    if (stream && stream->sink_ == sink) {
      stream->sink_ = nullptr;
    }
    delete sink;
    return;
  }
  if (stream) {
    stream->SendFrame(*frame);
  }
}

void TabStream::SendFrame(const tewaza_frame_t& frame) {
  const tewaza_rect_t& r = frame.dirty;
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
      tewaza_capture_ack(sink_->capture);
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
  send_.Run(std::move(message));
}

// ---- The tab ------------------------------------------------------------

void TabStream::OnTabChanged() {
  FollowPane();
  SendState();
}

void TabStream::OnTabHand(double x, double y, bool pressed) {
  send_.Run(Json('H', base::Value(base::DictValue()
                                      .Set("x", x)
                                      .Set("y", y)
                                      .Set("pressed", pressed))));
}

void TabStream::OnTabCursor(const std::string& cursor) {
  send_.Run(Json('C', base::Value(base::DictValue().Set("cursor", cursor))));
}

void TabStream::OnTabClosed() {
  tab_ = nullptr;
  End();
}

void TabStream::End() {
  if (ended_) {
    std::move(ended_).Run();
  }
}

void TabStream::FollowPane() {
  // The window follows the viewer's pane only while the person has the
  // page: resizing under the agent would move what it measured. Meanwhile
  // the viewer shows the agent's window scaled to fit.
  if (!tab_ || !tabs_ || pane_width_ <= 0 ||
      !tabs_->PersonHasPage(tab_id_)) {
    return;
  }
  std::optional<base::DictValue> state = tabs_->StreamState(tab_id_);
  const base::DictValue* viewport = state ? state->FindDict("viewport") : nullptr;
  if (!viewport || (viewport->FindInt("w") == pane_width_ &&
                    viewport->FindInt("h") == pane_height_)) {
    return;
  }
  // The page the pane's size: the window keeps its top left corner.
  tewaza_window_t window = tewaza_tab_window(tab_);
  window.bounds.width = pane_width_;
  window.bounds.height = pane_height_ + window.top_inset;
  tewaza_tab_set_window_bounds(tab_, window.bounds);
}

void TabStream::SendState() {
  std::optional<base::DictValue> state =
      tabs_ ? tabs_->StreamState(tab_id_) : std::nullopt;
  if (state) {
    send_.Run(Json('S', base::Value(std::move(*state))));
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
    StartCapture(std::clamp(event->FindInt("jpeg").value_or(0), 0, 100),
                 std::clamp(event->FindInt("window").value_or(1), 1, 8));
  } else if (*type == "ack") {
    if (sink_) {
      tewaza_capture_ack(sink_->capture);
    }
  } else if (*type == "size") {
    const int w = event->FindInt("w").value_or(0);
    const int h = event->FindInt("h").value_or(0);
    if (w >= 100 && h >= 100) {
      pane_width_ = w;
      pane_height_ = h;
      FollowPane();
    }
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
  send_.Run(Json('R', base::Value(std::move(reply))));
}

void TabStream::Input(const base::DictValue& event) {
  const std::string type = *event.FindString("t");
  if (type != "nav") {
    const std::string json =
        base::WriteJson(PersonEvent(event)).value_or("{}");
    tewaza_tab_person_input(tab_, json.c_str());
    return;
  }
  // The toolbar: back, forward, reload, stop, or an address typed. It
  // takes the page from the agent, and goes on.
  if (tabs_ && !tabs_->PersonHasPage(tab_id_)) {
    tewaza_tab_set_paused(tab_, true);
  }
  const std::string* e = event.FindString("e");
  const std::string kind = e ? *e : std::string();
  if (const std::string* url = event.FindString("url")) {
    call_.Run("tab.navigate",
              base::DictValue().Set("id", tab_id_).Set("url", *url),
              base::DoNothing());
  } else if (kind == "back") {
    tewaza_tab_go(tab_, TEWAZA_NAV_BACK);
  } else if (kind == "forward") {
    tewaza_tab_go(tab_, TEWAZA_NAV_FORWARD);
  } else if (kind == "reload") {
    tewaza_tab_go(tab_, TEWAZA_NAV_RELOAD);
  } else if (kind == "stop") {
    tewaza_tab_go(tab_, TEWAZA_NAV_STOP);
  }
}

}  // namespace tewaza::server

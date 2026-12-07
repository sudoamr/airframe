#include "tewaza/browser/tab_stream.h"

#include <algorithm>
#include <optional>
#include <utility>
#include <vector>

#include "base/containers/span.h"
#include "base/functional/bind.h"
#include "base/functional/callback_helpers.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/strings/stringprintf.h"
#include "content/public/browser/navigation_controller.h"
#include "content/public/browser/reload_type.h"
#include "content/public/browser/render_widget_host_view.h"
#include "content/public/browser/web_contents.h"
#include "tewaza/browser/person_input.h"
#include "third_party/skia/include/core/SkBitmap.h"
#include "third_party/skia/include/core/SkColor.h"
#include "ui/gfx/codec/jpeg_codec.h"

namespace tewaza {

namespace {

void AppendU32(std::string& out, uint32_t value) {
  for (int i = 0; i < 4; ++i) {
    out.push_back(static_cast<char>((value >> (8 * i)) & 0xff));
  }
}

std::string Json(char type, const base::Value& value) {
  return std::string(1, type) + base::WriteJson(value).value_or("null");
}

// The viewer's input message as PersonInput takes it (person_input.h):
// "t" is "type", "b" "button", "n" "count".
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

TabStream::TabStream(Engine* engine, Tab* tab, SendCallback send, base::OnceClosure ended)
    : content::WebContentsObserver(tab->contents()),
      engine_(engine),
      tab_(tab->GetWeakPtr()),
      send_(std::move(send)),
      ended_(std::move(ended)),
      person_(std::make_unique<PersonInput>(tab)) {
  tab->AddViewer(this);
  SendState();
  if (tab->cursor() != "default") {
    OnCursorChanged();
  }
}

TabStream::~TabStream() {
  capture_.reset();
  if (tab_) {
    tab_->RemoveViewer(this);
  }
}

void TabStream::OnBackgroundColorChanged() {
  SendState();
}

void TabStream::OnCursorChanged() {
  if (tab_) {
    send_.Run(Json('C', base::Value(base::DictValue().Set("cursor", tab_->cursor()))));
  }
}

void TabStream::WebContentsDestroyed() {
  End();
}

void TabStream::End() {
  capture_.reset();
  if (ended_) {
    std::move(ended_).Run();  // may delete this
  }
}

void TabStream::SendFrame(const FrameCapture::Frame& frame) {
  const gfx::Rect& r = frame.dirty;
  std::string pixels;
  pixels.reserve(static_cast<size_t>(r.size().GetArea()) * 4);
  const size_t row_bytes = static_cast<size_t>(r.width()) * 4;
  for (int y = r.y(); y < r.bottom(); ++y) {
    pixels.append(base::as_string_view(frame.pixels.subspan(
        static_cast<size_t>(y) * frame.stride + static_cast<size_t>(r.x()) * 4, row_bytes)));
  }
  std::string message;
  if (jpeg_quality_ > 0) {
    // The captured pixels are BGRA (PIXEL_FORMAT_ARGB, little-endian).
    SkBitmap bitmap;
    bitmap.installPixels(SkImageInfo::Make(r.width(), r.height(), kBGRA_8888_SkColorType,
                                           kOpaque_SkAlphaType),
                         pixels.data(), row_bytes);
    std::optional<std::vector<uint8_t>> jpeg = gfx::JPEGCodec::Encode(bitmap, jpeg_quality_);
    if (!jpeg) {
      // Nothing went: the capture's count of frames in flight wants it back.
      capture_->Ack();
      return;
    }
    message.push_back('J');
    pixels.assign(jpeg->begin(), jpeg->end());
  } else {
    message.push_back('F');
  }
  for (int v : {frame.size.width(), frame.size.height(), r.x(), r.y(), r.width(), r.height()}) {
    AppendU32(message, static_cast<uint32_t>(v));
  }
  message += pixels;
  send_.Run(std::move(message));
}

void TabStream::OnTabChanged() {
  FollowPane();
  SendState();
}

void TabStream::FollowPane() {
  // The window follows the viewer's pane only while the person has the
  // page: resizing under the agent would move what it measured. Meanwhile
  // the viewer shows the agent's window scaled to fit.
  if (!tab_ || pane_size_.IsEmpty() || tab_->control() != Tab::Control::kPerson ||
      tab_->page_size() == pane_size_) {
    return;
  }
  tab_->SetPageSize(pane_size_);
}

void TabStream::OnHandMoved(double x, double y, bool pressed) {
  send_.Run(Json('H', base::Value(base::DictValue()
                                      .Set("x", x)
                                      .Set("y", y)
                                      .Set("pressed", pressed))));
}

void TabStream::SendState() {
  if (!tab_) {
    return;
  }
  base::DictValue state = tab_->ToJson();
  const gfx::Size viewport = tab_->page_size();
  state.Set("viewport", base::DictValue().Set("w", viewport.width()).Set("h", viewport.height()));
  content::RenderWidgetHostView* view = web_contents()->GetRenderWidgetHostView();
  state.Set("scale", view ? static_cast<double>(view->GetDeviceScaleFactor()) : 1.0);
  // The page's background (Chrome's canvas is white): the viewer paints
  // the terminal's padding around the page with it.
  SkColor background = web_contents()->GetBackgroundColor().value_or(SK_ColorWHITE);
  if (SkColorGetA(background) != SK_AlphaOPAQUE) {
    background = SK_ColorWHITE;
  }
  state.Set("background", base::StringPrintf("#%02x%02x%02x", SkColorGetR(background),
                                             SkColorGetG(background), SkColorGetB(background)));
  if (std::optional<SkColor> theme = web_contents()->GetThemeColor();
      theme && SkColorGetA(*theme) == SK_AlphaOPAQUE) {
    state.Set("theme_color", base::StringPrintf("#%02x%02x%02x", SkColorGetR(*theme),
                                                SkColorGetG(*theme), SkColorGetB(*theme)));
  }
  state.Set("can_go_back", web_contents()->GetController().CanGoBack());
  state.Set("can_go_forward", web_contents()->GetController().CanGoForward());
  send_.Run(Json('S', base::Value(std::move(state))));
}

void TabStream::OnMessage(const std::string& message) {
  std::optional<base::DictValue> event = base::JSONReader::ReadDict(message, base::JSON_PARSE_RFC);
  if (!event || !tab_) {
    return;
  }
  const std::string* type = event->FindString("t");
  if (!type) {
    return;
  }
  if (*type == "hello") {
    jpeg_quality_ = std::clamp(event->FindInt("jpeg").value_or(0), 0, 100);
    // The next frame whole, in the new encoding. Over a slow, distant link
    // a few frames in flight hide the round trip (the viewer says).
    capture_ = std::make_unique<FrameCapture>(
        web_contents(), std::clamp(event->FindInt("window").value_or(1), 1, 8),
        base::BindRepeating(&TabStream::SendFrame, base::Unretained(this)));
  } else if (*type == "ack") {
    if (capture_) {
      capture_->Ack();
    }
  } else if (*type == "size") {
    const int w = event->FindInt("w").value_or(0);
    const int h = event->FindInt("h").value_or(0);
    if (w >= 100 && h >= 100) {
      pane_size_ = gfx::Size(w, h);
      FollowPane();
    }
  } else if (*type == "rpc") {
    const std::string* method = event->FindString("method");
    if (!method) {
      return;
    }
    base::Value id = event->Find("id") ? event->Find("id")->Clone() : base::Value();
    base::DictValue params;
    if (const base::DictValue* p = event->FindDict("params")) {
      params = p->Clone();
    }
    engine_->Call(*method, params,
                  base::BindOnce(&TabStream::OnRpcResult, weak_factory_.GetWeakPtr(),
                                 std::move(id)));
  } else {
    Input(*event);
  }
}

void TabStream::OnRpcResult(base::Value id, Engine::Result result) {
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
    person_->Handle(PersonEvent(event));
    return;
  }
  // The toolbar: back, forward, reload, stop, or an address typed. It
  // takes the page from the agent, and goes on.
  if (tab_->control() == Tab::Control::kAgent) {
    tab_->SetPaused(true);
  }
  const std::string* e = event.FindString("e");
  const std::string kind = e ? *e : std::string();
  content::NavigationController& controller = web_contents()->GetController();
  const std::string* url = event.FindString("url");
  if (url) {
    engine_->Call("tab.navigate", base::DictValue().Set("id", tab_->id()).Set("url", *url),
                  base::DoNothing());
  } else if (kind == "back" && controller.CanGoBack()) {
    controller.GoBack();
  } else if (kind == "forward" && controller.CanGoForward()) {
    controller.GoForward();
  } else if (kind == "reload") {
    controller.Reload(content::ReloadType::NORMAL, /*check_for_repost=*/true);
  } else if (kind == "stop") {
    web_contents()->Stop();
  }
}

}  // namespace tewaza

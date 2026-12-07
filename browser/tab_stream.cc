#include "tewaza/browser/tab_stream.h"

#include <algorithm>
#include <cstring>
#include <utility>

#include "base/containers/span.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/memory/shared_memory_mapping.h"
#include "base/strings/stringprintf.h"
#include "base/strings/utf_string_conversions.h"
#include "base/time/time.h"
#include "base/functional/callback_helpers.h"
#include "content/public/browser/navigation_controller.h"
#include "content/public/browser/reload_type.h"
#include "content/public/browser/render_frame_host.h"
#include "content/public/browser/render_widget_host_view.h"
#include "content/public/browser/web_contents.h"
#include "media/base/limits.h"
#include "media/base/video_frame.h"
#include "media/capture/mojom/video_capture_buffer.mojom.h"
#include "media/capture/mojom/video_capture_types.mojom.h"
#include "mojo/public/cpp/bindings/remote.h"
#include "tewaza/browser/input/keys.h"
#include "tewaza/browser/input/native_input.h"
#include "tewaza/browser/input/person.h"
#include "third_party/skia/include/core/SkColor.h"
#include "ui/base/clipboard/scoped_clipboard_writer.h"
#include "ui/base/cursor/cursor.h"
#include "ui/base/cursor/mojom/cursor_type.mojom-shared.h"

namespace tewaza {

namespace {

// At most this often, like a 60 Hz display.
constexpr base::TimeDelta kMinFramePeriod = base::Hertz(60);

void AppendU32(std::string& out, uint32_t value) {
  for (int i = 0; i < 4; ++i) {
    out.push_back(static_cast<char>((value >> (8 * i)) & 0xff));
  }
}

std::string Json(char type, const base::Value& value) {
  return std::string(1, type) + base::WriteJson(value).value_or("null");
}

// A cursor's CSS name (what `cursor:` takes, and OSC 22).
const char* CssCursor(ui::mojom::CursorType type) {
  using T = ui::mojom::CursorType;
  switch (type) {
    case T::kHand: return "pointer";
    case T::kIBeam: return "text";
    case T::kVerticalText: return "vertical-text";
    case T::kWait: return "wait";
    case T::kProgress: return "progress";
    case T::kHelp: return "help";
    case T::kCross: return "crosshair";
    case T::kCell: return "cell";
    case T::kContextMenu: return "context-menu";
    case T::kAlias: return "alias";
    case T::kCopy: return "copy";
    case T::kMove: return "move";
    case T::kNoDrop: return "no-drop";
    case T::kNotAllowed: return "not-allowed";
    case T::kGrab: return "grab";
    case T::kGrabbing: return "grabbing";
    case T::kZoomIn: return "zoom-in";
    case T::kZoomOut: return "zoom-out";
    case T::kNone: return "none";
    case T::kColumnResize: return "col-resize";
    case T::kRowResize: return "row-resize";
    case T::kEastResize: return "e-resize";
    case T::kWestResize: return "w-resize";
    case T::kNorthResize: return "n-resize";
    case T::kSouthResize: return "s-resize";
    case T::kNorthEastResize: return "ne-resize";
    case T::kNorthWestResize: return "nw-resize";
    case T::kSouthEastResize: return "se-resize";
    case T::kSouthWestResize: return "sw-resize";
    case T::kEastWestResize: return "ew-resize";
    case T::kNorthSouthResize: return "ns-resize";
    case T::kNorthEastSouthWestResize: return "nesw-resize";
    case T::kNorthWestSouthEastResize: return "nwse-resize";
    default: return "default";  // the arrow, and custom cursors
  }
}

// Input that takes the page from the agent: a person acting, not passing by.
bool TakesPage(const std::string& type, const std::string& e) {
  return (type == "mouse" && e == "down") || type == "wheel" ||
         (type == "key" && e == "down") || type == "paste" || type == "nav";
}

}  // namespace

TabStream::TabStream(Engine* engine, Tab* tab, SendCallback send, base::OnceClosure ended)
    : content::WebContentsObserver(tab->contents()),
      engine_(engine),
      tab_(tab->GetWeakPtr()),
      send_(std::move(send)),
      ended_(std::move(ended)),
      input_(std::make_unique<NativeInput>(tab->contents())) {
  input_->set_shows_hand(false);  // the person's own pointer is theirs
  tab->AddViewer(this);
  SendState();
  StartCapture();
}

TabStream::~TabStream() {
  capturer_.reset();
  if (tab_) {
    tab_->RemoveViewer(this);
  }
}

void TabStream::StartCapture() {
  content::RenderWidgetHostView* view =
      web_contents() ? web_contents()->GetRenderWidgetHostView() : nullptr;
  if (!view) {
    return;
  }
  capturer_ = view->CreateVideoCapturer();
  capturer_->SetFormat(media::PIXEL_FORMAT_ARGB);
  capturer_->SetMinCapturePeriod(kMinFramePeriod);
  capturer_->SetMinSizeChangePeriod(base::TimeDelta());
  // The viewer's pixel size once it said; until then the page's own.
  if (!frame_px_.IsEmpty()) {
    capturer_->SetResolutionConstraints(frame_px_, frame_px_, /*use_fixed_aspect_ratio=*/true);
  } else {
    capturer_->SetResolutionConstraints(
        gfx::Size(2, 2),
        gfx::Size(media::limits::kMaxDimension, media::limits::kMaxDimension),
        /*use_fixed_aspect_ratio=*/false);
  }
  capturer_->SetAutoThrottlingEnabled(false);
  capturer_->Start(this, viz::mojom::BufferFormatPreference::kDefault);
  capturer_->RequestRefreshFrame();  // a still page draws nothing new
  frame_size_ = gfx::Size();         // the next frame is sent whole
  last_counter_.reset();
}

void TabStream::RenderFrameHostChanged(content::RenderFrameHost* old_host,
                                       content::RenderFrameHost* new_host) {
  if (new_host && !new_host->GetParent() && new_host->IsInPrimaryMainFrame()) {
    StartCapture();
  }
}

void TabStream::RenderViewReady() {
  StartCapture();
}

void TabStream::OnBackgroundColorChanged() {
  SendState();
}

void TabStream::DidChangeCursor(const ui::Cursor& cursor) {
  const std::string name = CssCursor(cursor.type());
  if (name == cursor_) {
    return;
  }
  cursor_ = name;
  send_.Run(Json('C', base::Value(base::DictValue().Set("cursor", name))));
}

void TabStream::WebContentsDestroyed() {
  End();
}

void TabStream::End() {
  capturer_.reset();
  if (ended_) {
    std::move(ended_).Run();  // may delete this
  }
}

void TabStream::OnFrameCaptured(
    media::mojom::VideoBufferHandlePtr data,
    media::mojom::VideoFrameInfoPtr info,
    const gfx::Rect& content_rect,
    mojo::PendingRemote<viz::mojom::FrameSinkVideoConsumerFrameCallbacks> callbacks) {
  // Dropping the callbacks when done hands the buffer back.
  mojo::Remote<viz::mojom::FrameSinkVideoConsumerFrameCallbacks> done(std::move(callbacks));
  if (!data->is_read_only_shmem_region() || info->pixel_format != media::PIXEL_FORMAT_ARGB ||
      content_rect.IsEmpty()) {
    return;
  }
  base::ReadOnlySharedMemoryMapping mapping = data->get_read_only_shmem_region().Map();
  if (!mapping.IsValid()) {
    return;
  }
  const base::span<const uint8_t> memory(mapping);
  const size_t stride =
      media::VideoFrame::RowBytes(0, info->pixel_format, info->coded_size.width());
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
  } else if (capture.counter && last_counter_ && *capture.counter == *last_counter_ + 1 &&
             capture.update_rect) {
    changed = *capture.update_rect;
    changed.Offset(-content_rect.OffsetFromOrigin());
    changed.Intersect(gfx::Rect(size));
  }
  last_counter_ = capture.counter;
  if (changed.IsEmpty()) {
    return;
  }
  const base::span<uint8_t> frame(frame_);
  const size_t row_bytes = static_cast<size_t>(changed.width()) * 4;
  for (int y = changed.y(); y < changed.bottom(); ++y) {
    const size_t from = static_cast<size_t>(content_rect.y() + y) * stride +
                        static_cast<size_t>(content_rect.x() + changed.x()) * 4;
    const size_t to = (static_cast<size_t>(y) * size.width() + changed.x()) * 4;
    frame.subspan(to, row_bytes).copy_from(memory.subspan(from, row_bytes));
  }
  dirty_.Union(changed);
  MaybeSendFrame();
}

void TabStream::MaybeSendFrame() {
  if (awaiting_ack_ || dirty_.IsEmpty()) {
    return;
  }
  const gfx::Rect r = dirty_;
  dirty_ = gfx::Rect();
  std::string message;
  message.reserve(25 + static_cast<size_t>(r.size().GetArea()) * 4);
  message.push_back('F');
  for (int v : {frame_size_.width(), frame_size_.height(), r.x(), r.y(), r.width(), r.height()}) {
    AppendU32(message, static_cast<uint32_t>(v));
  }
  const base::span<const uint8_t> frame(frame_);
  const size_t row_bytes = static_cast<size_t>(r.width()) * 4;
  for (int y = r.y(); y < r.bottom(); ++y) {
    const base::span<const uint8_t> row =
        frame.subspan((static_cast<size_t>(y) * frame_size_.width() + r.x()) * 4, row_bytes);
    message.append(base::as_string_view(row));
  }
  awaiting_ack_ = true;
  send_.Run(std::move(message));
}

void TabStream::OnTabChanged() {
  SendState();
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
  if (*type == "ack") {
    awaiting_ack_ = false;
    MaybeSendFrame();
  } else if (*type == "size") {
    const int w = event->FindInt("w").value_or(0);
    const int h = event->FindInt("h").value_or(0);
    // Frames at the viewer's pixel size (its pane), so it shows them 1:1.
    const gfx::Size px(event->FindInt("pw").value_or(0), event->FindInt("ph").value_or(0));
    if (px.width() >= 16 && px.height() >= 16 && px.width() <= media::limits::kMaxDimension &&
        px.height() <= media::limits::kMaxDimension) {
      frame_px_ = px;
      if (capturer_) {
        capturer_->SetResolutionConstraints(px, px, /*use_fixed_aspect_ratio=*/true);
      }
    }
    if (w >= 100 && h >= 100) {
      tab_->SetPageSize(gfx::Size(w, h));
      SendState();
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
  const std::string* e = event.FindString("e");
  const std::string kind = e ? *e : std::string();
  if (tab_->control() == Tab::Control::kAgent) {
    if (!TakesPage(type, kind)) {
      return;  // watching the agent: passing over the page changes nothing
    }
    tab_->SetPaused(true);
  }
  if (type == "nav") {
    // The toolbar: back, forward, reload, stop, or an address typed.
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
    return;
  }
  if (!input_->Ready()) {
    return;
  }
  const person::Point at{event.FindDouble("x").value_or(0), event.FindDouble("y").value_or(0)};
  if (type == "mouse") {
    const NativeInput::Button button =
        event.FindInt("b").value_or(0) == 2 ? NativeInput::Button::kRight : NativeInput::Button::kLeft;
    const int count = std::max(1, event.FindInt("n").value_or(1));
    if (kind == "move") {
      input_->MouseMove(at, event.FindInt("buttons").value_or(0));
    } else if (kind == "down") {
      if (!page_focused_) {
        input_->FocusPage();
        page_focused_ = true;
      }
      input_->MouseDown(at, button, count);
    } else if (kind == "up") {
      input_->MouseUp(at, button, count);
    }
  } else if (type == "wheel") {
    // A wheel step from the terminal: a smooth-scrolling mouse's pixel
    // scroll, without a trackpad's phases.
    input_->Scroll(at, person::ScrollSample{0, event.FindInt("dx").value_or(0),
                                            event.FindInt("dy").value_or(0), 0, 0});
  } else if (type == "key") {
    if (!page_focused_) {
      input_->FocusPage();
      page_focused_ = true;
    }
    const std::string* name = event.FindString("key");
    const std::string* text = event.FindString("text");
    person::Key key;
    bool known = false;
    if (name && !name->empty()) {
      std::u16string chars = base::UTF8ToUTF16(*name);
      if (chars.size() == 1) {
        std::vector<person::Key> keys = person::KeysForChar(chars[0]);
        if (keys.size() == 1) {
          key = keys[0];
          known = true;
        }
      }
      if (!known) {
        known = person::KeyForName(*name, &key);
      }
    }
    // Text no US key types (another layout, an input method): as typed.
    const bool down = kind != "up";
    if (text && !text->empty() &&
        (!known || base::UTF16ToUTF8(key.chars) != *text)) {
      if (down) {
        input_->InsertText(base::UTF8ToUTF16(*text));
      }
      return;
    }
    if (known) {
      input_->Key(key, down);
    }
  } else if (type == "paste") {
    // The person pasted into their terminal: Chrome's Edit > Paste with it
    // on the clipboard.
    const std::string* text = event.FindString("text");
    if (text) {
      {
        ui::ScopedClipboardWriter writer(ui::ClipboardBuffer::kCopyPaste);
        writer.WriteText(base::UTF8ToUTF16(*text));
      }
      web_contents()->Paste();
    }
  }
}

}  // namespace tewaza

#ifndef TEWAZA_BROWSER_TAB_STREAM_H_
#define TEWAZA_BROWSER_TAB_STREAM_H_

#include <memory>
#include <string>

#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/values.h"
#include "content/public/browser/web_contents_observer.h"
#include "tewaza/browser/engine.h"
#include "tewaza/browser/frame_capture.h"
#include "tewaza/browser/tab.h"
#include "ui/gfx/geometry/size.h"

namespace tewaza {

class PersonInput;

// A tab streamed live to a person watching it elsewhere (`tewaza view`, a
// terminal): its frames as the page changes, its state, and their mouse and
// keyboard as a person's input. docs/api.md, "Streaming a tab".
//
// It sits on what the C API's viewers use: frames from FrameCapture
// (frame_capture.h, as tewaza_tab_capture_start) and the person's input
// through PersonInput (person_input.h, as tewaza_tab_person_input). Each
// frame waits for the viewer's "ack" of the previous one; changes in the
// meantime merge, so a slow viewer gets fewer, larger updates, never a
// backlog.
//
// Messages to the viewer (binary, first byte the type):
//   'F' frame update: u32 LE width, height (of the frame), x, y, w, h (the
//       changed rectangle), then w*h BGRA pixels, row by row.
//   'J' as 'F', but the rectangle's pixels as a JPEG (after hello jpeg).
//   'S' state, JSON: Tab::ToJson() plus "viewport" {w, h} (CSS px),
//       "scale" (device pixels per CSS px), "background" and
//       "theme_color" (#rrggbb).
//   'H' the agent's hand, JSON {x, y, pressed} (CSS px in the viewport).
//   'R' an rpc's reply, JSON {id, result} or {id, error}.
//   'C' the page's cursor, JSON {cursor} (a CSS cursor name, as the
//       terminal's pointer shape protocol takes: pointer, text...).
// Messages from the viewer (JSON, "t" the type):
//   hello {jpeg: quality 1-100 (0: raw), window: frames in flight (1-8)};
//   ack (a frame arrived); size {w, h} (CSS px: the viewer's pane, which the window follows
//   while the person has the page);
//   mouse {e: move|down|up, x, y, b: 0 left / 2 right, n: click count};
//   wheel {x, y, dx, dy} (page px); key {e: down|up, key, text};
//   paste {text}; nav {e: back|forward|reload|stop} or {url} (the
//   toolbar); rpc {id, method, params} (any API method).
// The person's first click, key, wheel, paste or nav takes the page from
// the agent (Tab::SetPaused) and goes no further (a nav does go on), as Esc
// does in the tab window; moves alone don't.
class TabStream : public Tab::Viewer, public content::WebContentsObserver {
 public:
  using SendCallback = base::RepeatingCallback<void(std::string message)>;

  // `send` delivers one message; `ended` runs once when the tab goes away.
  TabStream(Engine* engine, Tab* tab, SendCallback send, base::OnceClosure ended);
  TabStream(const TabStream&) = delete;
  TabStream& operator=(const TabStream&) = delete;
  ~TabStream() override;

  // A message from the viewer.
  void OnMessage(const std::string& message);

 private:
  // Tab::Viewer:
  void OnTabChanged() override;
  void OnHandMoved(double x, double y, bool pressed) override;
  void OnCursorChanged() override;

  // content::WebContentsObserver:
  void OnBackgroundColorChanged() override;
  void WebContentsDestroyed() override;

  void FollowPane();
  void SendFrame(const FrameCapture::Frame& frame);
  void SendState();
  void Input(const base::DictValue& event);
  void OnRpcResult(base::Value id, Engine::Result result);
  void End();

  const raw_ptr<Engine> engine_;
  base::WeakPtr<Tab> tab_;
  SendCallback send_;
  base::OnceClosure ended_;
  // Made at the viewer's hello (how it wants frames): a whole raw frame
  // would hold a slow link for seconds.
  std::unique_ptr<FrameCapture> capture_;
  gfx::Size pane_size_;  // the viewer's pane, CSS px
  // 0: raw pixels (same machine); else JPEG at this quality (a network).
  int jpeg_quality_ = 0;
  std::unique_ptr<PersonInput> person_;
  base::WeakPtrFactory<TabStream> weak_factory_{this};
};

}  // namespace tewaza

#endif  // TEWAZA_BROWSER_TAB_STREAM_H_

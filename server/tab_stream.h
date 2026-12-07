#ifndef TEWAZA_SERVER_TAB_STREAM_H_
#define TEWAZA_SERVER_TAB_STREAM_H_

#include <string>

#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/values.h"
#include "tewaza/public/tewaza.h"
#include "tewaza/server/request_handler.h"
#include "tewaza/server/tabs.h"

namespace tewaza::server {

// A tab streamed live to a person watching it elsewhere (`tewaza view`, a
// terminal) over /stream: its frames as the page changes, its state, and
// their mouse and keyboard as a person's input. Frames come from the lib's
// capture (tewaza_tab_capture_start), each waiting for the viewer's "ack"
// of the ones before it; changes in the meantime merge, so a slow viewer
// gets fewer, larger updates, never a backlog. Input goes to
// tewaza_tab_person_input.
//
// Messages to the viewer (binary, first byte the type):
//   'F' frame update: u32 LE width, height (of the frame), x, y, w, h (the
//       changed rectangle), then w*h BGRA pixels, row by row.
//   'J' as 'F', but the rectangle's pixels as a JPEG (after hello jpeg).
//   'S' state, JSON: the API's Tab plus "viewport" {w, h} (CSS px),
//       "scale" (device pixels per CSS px), "background" and
//       "theme_color" (#rrggbb), "can_go_back", "can_go_forward".
//   'H' the agent's hand, JSON {x, y, pressed} (CSS px in the viewport).
//   'R' an rpc's reply, JSON {id, result} or {id, error}.
//   'C' the page's cursor, JSON {cursor} (a CSS cursor name, as the
//       terminal's pointer shape protocol takes: pointer, text...).
// Messages from the viewer (JSON, "t" the type):
//   hello {jpeg: quality 1-100 (0: raw), window: frames in flight (1-8)};
//   ack (a frame arrived); size {w, h} (CSS px: the viewer's pane, which
//   the window follows while the person has the page);
//   mouse {e: move|down|up, x, y, b: 0 left / 2 right, n: click count};
//   wheel {x, y, dx, dy} (page px); key {e: down|up, key, text};
//   paste {text}; nav {e: back|forward|reload|stop} or {url} (the
//   toolbar); rpc {id, method, params} (any API method).
// The person's first click, key, wheel, paste or nav takes the page from
// the agent and goes no further (a nav does go on); moves alone don't.
class TabStream : public Stream, public Tabs::Watcher {
 public:
  // Runs one API method (the router's), for rpc.
  using CallCallback =
      base::RepeatingCallback<void(const std::string& method,
                                   const base::DictValue& params,
                                   ResultCallback callback)>;

  // `tab_id` is one of `tabs`' tabs. `send` delivers one message; `ended`
  // runs once when the tab goes away.
  TabStream(Tabs* tabs,
            std::string tab_id,
            CallCallback call,
            RequestHandler::SendCallback send,
            base::OnceClosure ended);
  TabStream(const TabStream&) = delete;
  TabStream& operator=(const TabStream&) = delete;
  ~TabStream() override;

  // Stream:
  void OnMessage(const std::string& message) override;

 private:
  // The capture's frame callback's userdata. It outlives the stream when
  // the tab closed first: the lib still owes it its last (NULL) frame.
  struct Sink;
  static void OnFrame(void* userdata, const tewaza_frame_t* frame);

  // Tabs::Watcher:
  void OnTabChanged() override;
  void OnTabHand(double x, double y, bool pressed) override;
  void OnTabCursor(const std::string& cursor) override;
  void OnTabClosed() override;

  void StartCapture(int jpeg_quality, int in_flight);
  void StopCapture();
  void SendFrame(const tewaza_frame_t& frame);
  void FollowPane();
  void SendState();
  void Input(const base::DictValue& event);
  void OnRpcResult(base::Value id, Result result);
  void End();

  const base::WeakPtr<Tabs> tabs_;
  const std::string tab_id_;
  // Null once the tab closed.
  raw_ptr<tewaza_tab_t> tab_;
  CallCallback call_;
  RequestHandler::SendCallback send_;
  base::OnceClosure ended_;
  // Its capture, from the viewer's hello (how it wants frames: a whole raw
  // frame would hold a slow link for seconds).
  raw_ptr<Sink> sink_ = nullptr;
  int pane_width_ = 0;  // the viewer's pane, CSS px
  int pane_height_ = 0;
  // 0: raw pixels (same machine); else JPEG at this quality (a network).
  int jpeg_quality_ = 0;
  base::WeakPtrFactory<TabStream> weak_factory_{this};
};

}  // namespace tewaza::server

#endif  // TEWAZA_SERVER_TAB_STREAM_H_

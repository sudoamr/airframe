#ifndef AIRSIDE_SERVER_TAB_STREAM_H_
#define AIRSIDE_SERVER_TAB_STREAM_H_

#include <array>
#include <optional>
#include <string>
#include <vector>

#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/scoped_refptr.h"
#include "base/memory/weak_ptr.h"
#include "base/task/sequenced_task_runner.h"
#include "base/timer/timer.h"
#include "base/values.h"
#include "airside/public/airframe.h"
#include "airside/server/request_handler.h"
#include "airside/server/tabs.h"

namespace airside::server {

// A tab streamed live to a person watching it elsewhere (`airside view`, a
// terminal; the viewer page, /viewer/<tab>) over /stream/<tab>: its frames
// or its Skia stream as the page changes, its state, and their mouse and
// keyboard as a person's input. Both come from the lib's capture
// (airframe_tab_capture_start), each message waiting for the viewer's "ack"
// of the ones before it; changes in the meantime merge, so a slow viewer
// gets fewer, larger updates, never a backlog. Input goes to
// airframe_tab_person_input.
//
// Messages to the viewer (binary, first byte the type):
//   'F' frame update: u32 LE width, height (of the frame), x, y, w, h (the
//       changed rectangle), then w*h BGRA pixels, row by row.
//   'J' as 'F', but the rectangle's pixels as a JPEG (after hello jpeg).
//   'K' one message of the tab's Skia stream (after hello format skia;
//       docs/streaming.md, "The stream format").
//   'Z' a gzipped message (after hello compress "gzip"): the whole of
//       one of the others (only 'K's of 1 KB or more, today).
//   'P' pixel regions (after regions): u32 LE width, height (of the
//       frame), count, then per region i32 x, y, w, h (device px), u32
//       length and a JPEG of its pixels, in sRGB. Only regions that changed
//       come; the first after `regions` has all of them.
//   'S' state, JSON: the API's Tab plus "viewport" {w, h} (CSS px),
//       "scale" (device pixels per CSS px), "background" and
//       "theme_color" (#rrggbb), "can_go_back", "can_go_forward", "window"
//       (the frame the page is told: x, y, width, height, top_inset),
//       "focus" (the focused editable field: TabState.focus in
//       public/airframe.h; absent when none has).
//   'H' the agent's hand, JSON {x, y, pressed} (CSS px in the viewport).
//   'R' an rpc's reply, JSON {id, result} or {id, error}.
//   'C' the page's cursor, JSON {cursor} (a CSS cursor name, as the
//       terminal's pointer shape protocol takes: pointer, text...).
//   'B' the person copied in the page (they have it), JSON {text, html,
//       png} (each when copied; png in base64): for their own clipboard.
//   'L' the tab's layer (after hello format layer, a viewer on this Mac),
//       JSON {context, width, height, scale}: the CAContext id to host in a
//       CALayerHost (AIRFRAME_FRAME_LAYER; 0: nothing drawn yet), the
//       page's size in device px and device px per CSS px. Again when one
//       changes. No ack.
//   'E' the stream ends (the server closes it next), JSON {reason}:
//       "closed" (the tab closed) or "hidden" (tab.close_window, or the
//       tab's show ended: no one is to show it now).
// Messages from the viewer (JSON, "t" the type):
//   hello {jpeg: quality 1-100 (0: raw), window: frames in flight (1-8),
//     format: "frames" (the default), "skia" or "layer" (a Mac's viewer on
//     the same Mac: 'L' instead of pictures), binary: true (binary
//     messages in binary WebSocket frames, as browsers need), client: the
//     /events client it is a viewer of (Airside's id), or, for a viewer
//     with none, who it is (kind, name, version, host: it is a client of
//     its own while connected, as `airside view` is), compress: "gzip"
//     (with binary: large messages may come gzipped, as 'Z')};
//   ack (a frame or Skia message arrived; {regions: true}: a 'P');
//   regions {rects: [[x, y, w, h], ...], fresh} (device px: the Skia
//     stream's pixel layers, which the frame capture fills; [] stops it;
//     fresh: send them all again);
//   size {w, h} (CSS px: the viewer's pane, which the window follows
//     while the viewer's client owns the tab: docs/api.md, "Who has the
//     page"; another viewer's is kept for when its client gets it);
//   move {x, y, w, h} (the person moved or resized the window showing the
//     page, a window of its own placed where the page is told it is: x, y
//     is the page's top left on their screen, in points from the main
//     screen's top left; w, h the pane, as size. From then on the window
//     the page is told is there, while its client owns the tab or no one
//     does, as Chrome's window moved by a person);
//   mouse {e: move|down|up, x, y, b: 0 left / 2 right, n: click count};
//   wheel {x, y, dx, dy} (page px); key {e: down|up, key, text}; mouse,
//   wheel and key may say the modifier keys down, modifiers: ["Shift",
//   "Control", "Alt", "Meta"] (airframe_tab_person_input);
//   paste {text}; nav {e: back|forward|reload|stop} or {url} (the
//   toolbar); rpc {id, method, params} (any API method).
// The person's first click, key (not a modifier alone), wheel, paste or
// nav takes the page from the agent and goes no further (a nav does go
// on); moves alone don't.
// Each of them makes the viewer's client the tab's owner (tab.own take).
// 'S' has "viewer_client": that client's id.
// While a stream is open the tab's window_open is true: a client shows it.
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
  static void OnFrame(void* userdata, const airframe_frame_t* frame);

  // Tabs::Watcher:
  void OnTabChanged() override;
  void OnTabHand(double x, double y, bool pressed) override;
  void OnTabCursor(const std::string& cursor) override;
  void OnTabCopied(const base::DictValue& copy) override;
  void OnTabClosed() override;
  void OnTabHide() override;
  std::string client() const override;

  // The viewer says who it is (hello).
  void SetClient(const base::DictValue& hello);

  // Its capture's frame callback; `sink` is one of the stream's two.
  void OnSinkFrame(Sink* sink, const airframe_frame_t& frame);
  // The main capture: frames, the Skia stream, or a Mac's layer.
  void StartCapture(int jpeg_quality,
                    int in_flight,
                    airframe_frame_format_e format);
  // The pixel regions' frames (the Skia stream's video and canvas).
  // `fresh`: the viewer needs all their pixels again.
  void SetRegions(const base::ListValue& rects, bool fresh);
  void RestartRegions();
  Sink* Start(airframe_frame_format_e format, int in_flight);
  void Stop(raw_ptr<Sink>& sink);
  void StopCapture();
  void SendFrame(const airframe_frame_t& frame);
  void SendRegions(const airframe_frame_t& frame);
  // A JSON message ('S', 'H', 'C', 'R'), in a text frame.
  void SendText(std::string message);
  // Any message: at once, or after the ones before it are gzipped.
  void Send(std::string message, bool binary);
  void FollowPane();
  void SendState();
  void Input(const base::DictValue& event);
  void OnRpcResult(base::Value id, Result result);
  // 'E' with `reason`, then the stream ends.
  void End(const char* reason);

  const base::WeakPtr<Tabs> tabs_;
  const std::string tab_id_;
  // Null once the tab closed.
  raw_ptr<airframe_tab_t> tab_;
  CallCallback call_;
  RequestHandler::SendCallback send_;
  base::OnceClosure ended_;
  // Its capture, from the viewer's hello (how it wants frames: a whole raw
  // frame would hold a slow link for seconds).
  raw_ptr<Sink> sink_ = nullptr;
  // The pixel regions' capture, and the regions (device px).
  raw_ptr<Sink> region_sink_ = nullptr;
  std::vector<std::array<int, 4>> regions_;
  // Regions to send whole with the next frame, and the wait for it.
  std::vector<std::array<int, 4>> fresh_regions_;
  base::OneShotTimer fresh_timer_;
  // The client it's a viewer of (hello), and the one it is itself, if it
  // has no other (Clients::ConnectViewer), which goes with it.
  std::string client_;
  std::string own_client_;
  int pane_width_ = 0;  // the viewer's pane, CSS px
  int pane_height_ = 0;
  // Where the person put the page (move), in web coordinates; until they
  // move it, the window stays where it is.
  std::optional<std::array<int, 2>> pane_origin_;
  // 0: raw pixels (same machine); else JPEG at this quality (a network).
  int jpeg_quality_ = 0;
  // 'F' and 'J' in binary frames (hello binary), as a browser needs; the
  // first viewers read them from text frames. 'K' and 'P' are always.
  bool binary_frames_ = false;
  // hello format layer: 'L's, not pictures.
  bool layer_ = false;
  // Messages go through it once the viewer takes gzip (hello compress).
  scoped_refptr<base::SequencedTaskRunner> gzip_runner_;
  base::WeakPtrFactory<TabStream> weak_factory_{this};
};

}  // namespace airside::server

#endif  // AIRSIDE_SERVER_TAB_STREAM_H_

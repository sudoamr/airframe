#ifndef AIRSIDE_SERVER_REQUEST_HANDLER_H_
#define AIRSIDE_SERVER_REQUEST_HANDLER_H_

#include <stdint.h>

#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "base/files/file_path.h"
#include "base/functional/callback.h"
#include "base/types/expected.h"
#include "base/values.h"

namespace airside::server {

// An API error: {"error": {"code", "message"}} (docs/api.md).
struct Error {
  std::string code;  // bad_request, not_found, unsupported, internal...
  std::string message;
};
inline Error BadRequest(std::string message) {
  return {"bad_request", std::move(message)};
}
// "<what> not found".
inline Error NotFound(std::string what) {
  return {"not_found", std::move(what) + " not found"};
}
using Result = base::expected<base::Value, Error>;
using ResultCallback = base::OnceCallback<void(Result)>;
// An image's bytes; nullopt answers 404.
using ImageCallback =
    base::OnceCallback<void(std::optional<std::vector<uint8_t>>)>;

// GET /tab/<id>/shot: a screenshot, as the query asks.
struct ShotOptions {
  std::string format = "jpeg";  // jpeg, png or webp
  int quality = 80;             // jpeg and webp
  bool full = false;            // device px (2x on a Retina Mac), else CSS px
  int max_side = 0;             // scaled down to fit (0: as it is)
};
struct Shot {
  std::vector<uint8_t> bytes;
  std::string type;  // image/jpeg ...
  int width = 0;     // px
  int height = 0;
  int capture_ms = 0;
};
using ShotCallback = base::OnceCallback<void(base::expected<Shot, Error>)>;

// One tab streamed to a viewer over /stream's WebSocket (docs/api.md,
// "Streaming a tab"). The server only frames the messages; what they say
// is the handler's.
class Stream {
 public:
  virtual ~Stream() = default;
  // A message from the viewer.
  virtual void OnMessage(const std::string& message) = 0;
};

// What answers the server's requests (Server, server.h). Called on the
// thread that made the Server.
class RequestHandler {
 public:
  // Sends one message to the stream's viewer: in a text frame (what the
  // first viewers read, even for binary messages) or a binary one.
  using SendCallback =
      base::RepeatingCallback<void(std::string message, bool binary)>;

  virtual ~RequestHandler() = default;

  // POST /rpc {"method", "params"}: one API method.
  virtual void Call(const std::string& method,
                    const base::DictValue& params,
                    ResultCallback callback) = 0;
  // GET /events?<query> opened on `connection` (a client, clients.h): its
  // first event, "hello".
  virtual base::DictValue OpenEvents(int connection,
                                     const std::string& query) = 0;
  // GET /thumb/<tab>?w=: a JPEG of the tab, `width` px wide.
  virtual void Thumbnail(const std::string& tab_id,
                         int width,
                         ImageCallback callback) = 0;
  // GET /shot/<node>: a page of a board's log, as its JPEG (boards.h).
  virtual void PageShot(const std::string& node_id, ImageCallback callback) = 0;
  // GET /tab/<id>/shot?format=&quality=&scale=&max=: a screenshot.
  virtual void TakeShot(const std::string& tab_id,
                        const ShotOptions& options,
                        ShotCallback callback) = 0;
  // GET /favicon/<tab or node>: the tab's (or a board's page's) favicon as
  // PNG, if it has one.
  virtual std::optional<std::vector<uint8_t>> Favicon(
      const std::string& tab_id) = 0;
  // GET /download/<id>: a complete download's file.
  struct DownloadFile {
    base::FilePath path;
    std::string filename;
    std::string mime_type;
  };
  virtual std::optional<DownloadFile> Download(const std::string& id) = 0;
  // GET /stream?tab=<id> (a WebSocket). Null if there's no such tab: the
  // server closes the connection. `ended` runs once when the tab goes
  // away; the server then deletes the stream (soon) and closes.
  virtual std::unique_ptr<Stream> OpenStream(const std::string& tab_id,
                                             SendCallback send,
                                             base::OnceClosure ended) = 0;
  // That /events connection closed.
  virtual void CloseEvents(int connection) {}

  // Share links (docs/sharing.md), on the listener the relay brings
  // browsers to: may this browser (its `cookie`, from `peer`) open link
  // `token`'s page (`page`) or one of its files?
  struct ShareAccess {
    int status = 404;        // 200: yes
    std::string set_cookie;  // a Set-Cookie value to send with it
    std::string message;     // why not, for people
  };
  virtual ShareAccess OpenShare(const std::string& token,
                                const std::string& cookie,
                                bool page,
                                const std::string& peer) = 0;
  // The link's tab, live, as /stream gives it, for that browser only; null
  // closes it.
  virtual std::unique_ptr<Stream> OpenShareStream(const std::string& token,
                                                  const std::string& cookie,
                                                  const std::string& peer,
                                                  SendCallback send,
                                                  base::OnceClosure ended) = 0;
};

}  // namespace airside::server

#endif  // AIRSIDE_SERVER_REQUEST_HANDLER_H_

#ifndef AIRSIDE_CLI_RPC_H_
#define AIRSIDE_CLI_RPC_H_

// A call to the server's /rpc (docs/api.md) over its Unix socket, on POSIX
// alone (cli/main.cc); and its /events' hello.

#include <functional>
#include <string>
#include <string_view>

#include "airside/cli/json.h"

namespace airside::cli {

struct Reply {
  enum class Status {
    kOk,        // `value` is the result
    kError,     // `value` is the error ({"code", "message"})
    kNoServer,  // nothing listens on the socket
    kFailed,    // no answer, or not one we understand (`message`)
  };
  Status status = Status::kFailed;
  Json value;
  std::string message;

  bool ok() const { return status == Status::kOk; }
};

// `timeout_ms` < 0: wait as long as it takes. `slow`: runs once if there's
// no answer after `slow_ms` (the call goes on waiting).
Reply Call(const std::string& socket,
           std::string_view method,
           const Json& params,
           int timeout_ms = -1,
           int slow_ms = -1,
           const std::function<void()>& slow = {});

// Connects to /events as a client (docs/api.md, "Clients"), `query` saying
// who it is, and returns the first event, "hello" (its `client` and
// `state`); then it hangs up.
Reply Hello(const std::string& socket,
            const std::string& query,
            int timeout_ms);

// Connects to /events as Hello does and calls `event` with each event after
// the hello, until it returns false or the server closes the connection
// (then kFailed). kOk when `event` stopped it.
Reply Follow(const std::string& socket,
             const std::string& query,
             const std::function<bool(const Json& event)>& event);

// GET `path` (e.g. /download/d_12): its body in `body` (and its headers,
// lowercased, in `headers` if given). kOk on 200, kError on any other
// status (`message` says which, or the server's JSON error message).
Reply Fetch(const std::string& socket,
            const std::string& path,
            int timeout_ms,
            std::string* body,
            std::string* headers = nullptr);

// The server answers server.version within `timeout_ms`.
bool Answers(const std::string& socket, int timeout_ms = 2000);

// What starts the server when a call finds none (on a Mac: Airside, which
// runs it), once per process; true once it answers. Unset: calls fail with
// kNoServer.
void SetServerStarter(bool (*start)());

}  // namespace airside::cli

#endif  // AIRSIDE_CLI_RPC_H_

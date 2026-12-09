#include "airside/cli/rpc.h"

#include <errno.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <memory>
#include <optional>
#include <span>
#include <utility>

namespace airside::cli {

namespace {

class Fd {
 public:
  explicit Fd(int fd) : fd_(fd) {}
  Fd(const Fd&) = delete;
  Fd& operator=(const Fd&) = delete;
  Fd(Fd&& other) : fd_(std::exchange(other.fd_, -1)) {}
  Fd& operator=(Fd&& other) {
    if (this != &other) {
      if (fd_ >= 0) {
        close(fd_);
      }
      fd_ = std::exchange(other.fd_, -1);
    }
    return *this;
  }
  ~Fd() {
    if (fd_ >= 0) {
      close(fd_);
    }
  }
  int get() const { return fd_; }

 private:
  int fd_;
};

Reply Failed(std::string message) {
  Reply reply;
  reply.status = Reply::Status::kFailed;
  reply.message = std::move(message);
  return reply;
}

using Clock = std::chrono::steady_clock;

// Milliseconds left until `deadline`, or -1 (no deadline).
int Remaining(std::optional<Clock::time_point> deadline) {
  if (!deadline) {
    return -1;
  }
  const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
      *deadline - Clock::now());
  return static_cast<int>(std::max<long long>(0, left.count()));
}

std::string Lower(std::string_view text) {
  std::string out(text);
  std::ranges::transform(out, out.begin(), [](char c) {
    return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
  });
  return out;
}

// The body's length from the headers, or nullopt if they don't say.
std::optional<size_t> ContentLength(std::string_view headers) {
  const std::string lower = Lower(headers);
  const size_t at = lower.find("\r\ncontent-length:");
  if (at == std::string::npos) {
    return std::nullopt;
  }
  size_t pos = at + 17;
  while (pos < lower.size() && lower[pos] == ' ') {
    ++pos;
  }
  const size_t end = lower.find("\r\n", pos);
  const std::string digits = lower.substr(pos, end - pos);
  size_t length = 0;
  const auto [ptr, ec] =
      std::from_chars(std::to_address(digits.cbegin()),
                      std::to_address(digits.cend()), length);
  if (ec != std::errc()) {
    return std::nullopt;
  }
  return length;
}

bool (*g_starter)() = nullptr;
bool g_start_tried = false;
bool g_starting = false;

// Starts the server once, if a starter is set (and this isn't its own
// call). True if it answers now.
bool StartOnce() {
  if (!g_starter || g_start_tried || g_starting) {
    return false;
  }
  g_start_tried = true;
  g_starting = true;
  const bool started = g_starter();
  g_starting = false;
  return started;
}

// Connects to the server's socket and sends `request`; on failure, `fd`
// stays -1 and `failure` says why.
Fd Send(const std::string& socket_path,
        const std::string& request,
        Reply* failure) {
  sockaddr_un addr = {};
  addr.sun_family = AF_UNIX;
  std::span<char> sun_path(addr.sun_path);
  if (socket_path.size() >= sun_path.size()) {
    *failure = Failed("the socket path is too long: " + socket_path);
    return Fd(-1);
  }
  std::ranges::copy(socket_path, sun_path.begin());

  // A new socket for each try (a failed connect may leave one unusable).
  auto connected = [&](Fd& fd) {
    fd = Fd(socket(AF_UNIX, SOCK_STREAM, 0));
    if (fd.get() < 0) {
      return false;
    }
#if defined(SO_NOSIGPIPE)
    const int one = 1;
    setsockopt(fd.get(), SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
    return connect(fd.get(), reinterpret_cast<const sockaddr*>(&addr),
                   sizeof(addr)) == 0;
  };
  Fd fd(-1);
  if (!connected(fd) && !(StartOnce() && connected(fd))) {
    if (fd.get() < 0) {
      *failure = Failed("socket: " + std::to_string(errno));
      return Fd(-1);
    }
    failure->status = Reply::Status::kNoServer;
    failure->message = "the server isn't running (" + socket_path + ")";
    return Fd(-1);
  }

  std::string_view pending = request;
  while (!pending.empty()) {
#if defined(MSG_NOSIGNAL)
    const int flags = MSG_NOSIGNAL;
#else
    const int flags = 0;
#endif
    const ssize_t n = send(fd.get(), pending.data(), pending.size(), flags);
    if (n < 0 && errno == EINTR) {
      continue;
    }
    if (n <= 0) {
      *failure = Failed("the server closed the connection");
      return Fd(-1);
    }
    pending.remove_prefix(static_cast<size_t>(n));
  }
  return fd;
}

}  // namespace

Reply Call(const std::string& socket_path,
           std::string_view method,
           const Json& params,
           int timeout_ms,
           int slow_ms,
           const std::function<void()>& slow) {
  std::optional<Clock::time_point> deadline;
  if (timeout_ms >= 0) {
    deadline = Clock::now() + std::chrono::milliseconds(timeout_ms);
  }
  std::optional<Clock::time_point> slow_at;
  if (slow && slow_ms >= 0) {
    slow_at = Clock::now() + std::chrono::milliseconds(slow_ms);
  }

  Json request = Json::Object();
  request.Set("method", Json::String(std::string(method)));
  request.Set("params", params.is_null() ? Json::Object() : params);
  const std::string body = request.Write();
  std::string out = "POST /rpc HTTP/1.1\r\nHost: localhost\r\n";
  out += "Content-Type: application/json\r\n";
  out += "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n";
  out += body;

  Reply failure;
  Fd fd = Send(socket_path, out, &failure);
  if (fd.get() < 0) {
    return failure;
  }

  // The answer: headers, then a body of Content-Length bytes (the
  // connection stays open).
  std::string in;
  std::array<char, 65536> buffer;
  size_t header_end = std::string::npos;
  std::optional<size_t> length;
  while (true) {
    if (header_end != std::string::npos && length &&
        in.size() >= header_end + 4 + *length) {
      break;
    }
    pollfd p = {fd.get(), POLLIN, 0};
    int wait = Remaining(deadline);
    if (slow_at) {
      const int until_slow = Remaining(slow_at);
      wait = wait < 0 ? until_slow : std::min(wait, until_slow);
    }
    const int ready = poll(&p, 1, wait);
    if (ready < 0 && errno == EINTR) {
      continue;
    }
    if (ready == 0 && slow_at && Remaining(slow_at) == 0) {
      slow_at.reset();
      slow();
      continue;
    }
    if (ready == 0) {
      return Failed("no answer from the server in " +
                    std::to_string(timeout_ms / 1000) + " s (" +
                    std::string(method) + ")");
    }
    const ssize_t n = recv(fd.get(), buffer.data(), buffer.size(), 0);
    if (n < 0 && errno == EINTR) {
      continue;
    }
    if (n <= 0) {
      if (header_end != std::string::npos && !length) {
        break;  // a body up to the close
      }
      return Failed("the server closed the connection");
    }
    in.append(buffer.data(), static_cast<size_t>(n));
    if (header_end == std::string::npos) {
      header_end = in.find("\r\n\r\n");
      if (header_end != std::string::npos) {
        length = ContentLength(std::string_view(in).substr(0, header_end));
      }
    }
  }

  const std::string_view status_line =
      std::string_view(in).substr(0, in.find("\r\n"));
  if (status_line.find(" 200") == std::string_view::npos) {
    return Failed("the server answered " + std::string(status_line));
  }
  std::string_view payload = std::string_view(in).substr(header_end + 4);
  if (length) {
    payload = payload.substr(0, *length);
  }
  std::optional<Json> json = Json::Parse(payload);
  if (!json || !json->is_object()) {
    return Failed("the server's answer isn't JSON");
  }
  Reply reply;
  if (const Json* error = json->Find("error")) {
    reply.status = Reply::Status::kError;
    reply.value = *error;
    reply.message = error->FindString("message");
    if (reply.message.empty()) {
      reply.message = error->Write();
    }
  } else if (const Json* result = json->Find("result")) {
    reply.status = Reply::Status::kOk;
    reply.value = *result;
  } else {
    return Failed("the server's answer has no result");
  }
  return reply;
}

Reply Hello(const std::string& socket_path,
            const std::string& query,
            int timeout_ms) {
  const auto deadline = Clock::now() + std::chrono::milliseconds(timeout_ms);
  const std::string out = "GET /events?" + query +
                          " HTTP/1.1\r\nHost: localhost\r\n"
                          "Accept: text/event-stream\r\n\r\n";
  Reply failure;
  Fd fd = Send(socket_path, out, &failure);
  if (fd.get() < 0) {
    return failure;
  }
  // Headers, then "data: <json>\n\n": the first event is the hello.
  std::string in;
  std::array<char, 65536> buffer;
  size_t start = std::string::npos;
  size_t end = std::string::npos;
  while (end == std::string::npos) {
    pollfd p = {fd.get(), POLLIN, 0};
    const int ready = poll(&p, 1, Remaining(deadline));
    if (ready < 0 && errno == EINTR) {
      continue;
    }
    if (ready == 0) {
      return Failed("no answer from the server (/events)");
    }
    const ssize_t n = recv(fd.get(), buffer.data(), buffer.size(), 0);
    if (n < 0 && errno == EINTR) {
      continue;
    }
    if (n <= 0) {
      return Failed("the server closed the connection");
    }
    in.append(buffer.data(), static_cast<size_t>(n));
    if (start == std::string::npos) {
      const size_t header_end = in.find("\r\n\r\n");
      if (header_end == std::string::npos) {
        continue;
      }
      const std::string_view status_line =
          std::string_view(in).substr(0, in.find("\r\n"));
      if (status_line.find(" 200") == std::string_view::npos) {
        return Failed("the server answered " + std::string(status_line));
      }
      start = header_end + 4;
    }
    end = in.find("\n\n", start);
  }
  std::string_view event = std::string_view(in).substr(start, end - start);
  if (!event.starts_with("data: ")) {
    return Failed("the server's events aren't what we expect");
  }
  std::optional<Json> json = Json::Parse(event.substr(6));
  if (!json || json->FindString("type") != "hello") {
    return Failed("the server's hello isn't JSON");
  }
  Reply reply;
  reply.status = Reply::Status::kOk;
  reply.value = std::move(*json);
  return reply;
}

Reply Follow(const std::string& socket_path,
             const std::string& query,
             const std::function<bool(const Json& event)>& event) {
  const std::string out = "GET /events?" + query +
                          " HTTP/1.1\r\nHost: localhost\r\n"
                          "Accept: text/event-stream\r\n\r\n";
  Reply failure;
  Fd fd = Send(socket_path, out, &failure);
  if (fd.get() < 0) {
    return failure;
  }
  std::string in;
  std::array<char, 65536> buffer;
  size_t start = std::string::npos;
  bool hello = true;
  while (true) {
    const ssize_t n = recv(fd.get(), buffer.data(), buffer.size(), 0);
    if (n < 0 && errno == EINTR) {
      continue;
    }
    if (n <= 0) {
      return Failed("the server closed the connection");
    }
    in.append(buffer.data(), static_cast<size_t>(n));
    if (start == std::string::npos) {
      const size_t header_end = in.find("\r\n\r\n");
      if (header_end == std::string::npos) {
        continue;
      }
      const std::string_view status_line =
          std::string_view(in).substr(0, in.find("\r\n"));
      if (status_line.find(" 200") == std::string_view::npos) {
        return Failed("the server answered " + std::string(status_line));
      }
      start = header_end + 4;
    }
    // "data: <json>\n\n", one after another.
    while (true) {
      const size_t end = in.find("\n\n", start);
      if (end == std::string::npos) {
        break;
      }
      std::string_view line = std::string_view(in).substr(start, end - start);
      start = end + 2;
      if (!line.starts_with("data: ")) {
        continue;
      }
      std::optional<Json> json = Json::Parse(line.substr(6));
      if (!json) {
        continue;
      }
      if (hello) {
        hello = false;  // the snapshot: not news
        continue;
      }
      if (!event(*json)) {
        Reply reply;
        reply.status = Reply::Status::kOk;
        return reply;
      }
    }
    in.erase(0, start);
    start = 0;
  }
}

Reply Fetch(const std::string& socket_path,
            const std::string& path,
            int timeout_ms,
            std::string* body,
            std::string* headers) {
  const auto deadline = Clock::now() + std::chrono::milliseconds(timeout_ms);
  const std::string out =
      "GET " + path + " HTTP/1.1\r\nHost: localhost\r\n\r\n";
  Reply failure;
  Fd fd = Send(socket_path, out, &failure);
  if (fd.get() < 0) {
    return failure;
  }
  std::string in;
  std::array<char, 65536> buffer;
  size_t header_end = std::string::npos;
  std::optional<size_t> length;
  while (header_end == std::string::npos || !length ||
         in.size() < header_end + 4 + *length) {
    pollfd p = {fd.get(), POLLIN, 0};
    const int ready = poll(&p, 1, Remaining(deadline));
    if (ready < 0 && errno == EINTR) {
      continue;
    }
    if (ready == 0) {
      return Failed("no answer from the server (" + path + ")");
    }
    const ssize_t n = recv(fd.get(), buffer.data(), buffer.size(), 0);
    if (n < 0 && errno == EINTR) {
      continue;
    }
    if (n <= 0) {
      if (header_end != std::string::npos && !length) {
        break;  // a body up to the close
      }
      return Failed("the server closed the connection");
    }
    in.append(buffer.data(), static_cast<size_t>(n));
    if (header_end == std::string::npos) {
      header_end = in.find("\r\n\r\n");
      if (header_end != std::string::npos) {
        length = ContentLength(std::string_view(in).substr(0, header_end));
      }
    }
  }
  const std::string status_line = in.substr(0, in.find("\r\n"));
  Reply reply;
  *body = in.substr(header_end + 4, length.value_or(std::string::npos));
  if (headers) {
    *headers = Lower(std::string_view(in).substr(0, header_end));
  }
  if (status_line.find(" 200") == std::string::npos) {
    reply.status = Reply::Status::kError;
    reply.message = "the server answered " + status_line;
    // A JSON error, as /rpc's.
    if (std::optional<Json> json = Json::Parse(*body)) {
      if (const Json* error = json->Find("error")) {
        reply.value = *error;
        if (const std::string message = error->FindString("message");
            !message.empty()) {
          reply.message = message;
        }
      }
    }
    return reply;
  }
  reply.status = Reply::Status::kOk;
  return reply;
}

bool Answers(const std::string& socket, int timeout_ms) {
  return Call(socket, "server.version", Json::Object(), timeout_ms).ok();
}

void SetServerStarter(bool (*start)()) {
  g_starter = start;
}

}  // namespace airside::cli

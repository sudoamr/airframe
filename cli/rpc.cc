#include "tewaza/cli/rpc.h"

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

namespace tewaza::cli {

namespace {

class Fd {
 public:
  explicit Fd(int fd) : fd_(fd) {}
  Fd(const Fd&) = delete;
  Fd& operator=(const Fd&) = delete;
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

}  // namespace

Reply Call(const std::string& socket_path,
           std::string_view method,
           const Json& params,
           int timeout_ms) {
  std::optional<Clock::time_point> deadline;
  if (timeout_ms >= 0) {
    deadline = Clock::now() + std::chrono::milliseconds(timeout_ms);
  }

  sockaddr_un addr = {};
  addr.sun_family = AF_UNIX;
  std::span<char> sun_path(addr.sun_path);
  if (socket_path.size() >= sun_path.size()) {
    return Failed("the socket path is too long: " + socket_path);
  }
  std::ranges::copy(socket_path, sun_path.begin());

  Fd fd(socket(AF_UNIX, SOCK_STREAM, 0));
  if (fd.get() < 0) {
    return Failed("socket: " + std::to_string(errno));
  }
#if defined(SO_NOSIGPIPE)
  const int one = 1;
  setsockopt(fd.get(), SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
  if (connect(fd.get(), reinterpret_cast<const sockaddr*>(&addr),
              sizeof(addr)) != 0) {
    Reply reply;
    reply.status = Reply::Status::kNoServer;
    reply.message = "the server isn't running (" + socket_path + ")";
    return reply;
  }

  Json request = Json::Object();
  request.Set("method", Json::String(std::string(method)));
  request.Set("params", params.is_null() ? Json::Object() : params);
  const std::string body = request.Write();
  std::string out = "POST /rpc HTTP/1.1\r\nHost: localhost\r\n";
  out += "Content-Type: application/json\r\n";
  out += "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n";
  out += body;

  std::string_view pending = out;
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
      return Failed("the server closed the connection");
    }
    pending.remove_prefix(static_cast<size_t>(n));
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
    const int ready = poll(&p, 1, Remaining(deadline));
    if (ready < 0 && errno == EINTR) {
      continue;
    }
    if (ready == 0) {
      return Failed("no answer from the server (" + std::string(method) +
                    ")");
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

bool Answers(const std::string& socket, int timeout_ms) {
  return Call(socket, "server.version", Json::Object(), timeout_ms).ok();
}

}  // namespace tewaza::cli

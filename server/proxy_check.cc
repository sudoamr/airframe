#include "airside/server/proxy_check.h"

#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <algorithm>
#include <string_view>
#include <vector>

#include "base/base64.h"
#include "base/compiler_specific.h"
#include "base/containers/span.h"
#include "base/strings/strcat.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_split.h"
#include "base/strings/string_util.h"

namespace airside::server {

namespace {

constexpr int kTimeoutMs = 10000;

// A socket closed when it goes.
class Socket {
 public:
  Socket() = default;
  Socket(const Socket&) = delete;
  Socket& operator=(const Socket&) = delete;
  ~Socket() {
    if (fd_ >= 0) {
      close(fd_);
    }
  }
  int fd() const { return fd_; }
  void set_fd(int fd) { fd_ = fd; }

 private:
  int fd_ = -1;
};

std::string Where(const ProxyUrl& proxy) {
  return base::StrCat({proxy.host, ":", base::NumberToString(proxy.port)});
}

// Connects to `addr`, waiting at most kTimeoutMs; 0 or the errno.
int ConnectWithTimeout(int fd, const addrinfo* addr) {
  const int flags = fcntl(fd, F_GETFL, 0);
  fcntl(fd, F_SETFL, flags | O_NONBLOCK);
  if (connect(fd, addr->ai_addr, addr->ai_addrlen) != 0) {
    if (errno != EINPROGRESS) {
      return errno;
    }
    pollfd p = {fd, POLLOUT, 0};
    if (poll(&p, 1, kTimeoutMs) <= 0) {
      return ETIMEDOUT;
    }
    int error = 0;
    socklen_t len = sizeof(error);
    getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &len);
    if (error) {
      return error;
    }
  }
  fcntl(fd, F_SETFL, flags);
  timeval timeout = {kTimeoutMs / 1000, 0};
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
  setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
#if defined(SO_NOSIGPIPE)
  int one = 1;
  setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
  return 0;
}

bool SendAll(int fd, base::span<const uint8_t> bytes) {
  while (!bytes.empty()) {
    const ssize_t n = send(fd, bytes.data(), bytes.size(), 0);
    if (n <= 0) {
      return false;
    }
    bytes = bytes.subspan(static_cast<size_t>(n));
  }
  return true;
}

// Reads exactly `n` bytes; false if the connection ends or times out first.
bool RecvExactly(int fd, size_t n, std::vector<uint8_t>& out) {
  out.resize(n);
  size_t got = 0;
  while (got < n) {
    base::span<uint8_t> rest = base::span(out).subspan(got);
    const ssize_t r = recv(fd, rest.data(), rest.size(), 0);
    if (r <= 0) {
      return false;
    }
    got += static_cast<size_t>(r);
  }
  return true;
}

std::string Socks5Reply(uint8_t code) {
  switch (code) {
    case 1:
      return "a general failure";
    case 2:
      return "not allowed by its rules";
    case 3:
      return "network unreachable";
    case 4:
      return "host unreachable";
    case 5:
      return "connection refused";
    case 6:
      return "timed out";
    case 7:
      return "command not supported";
    case 8:
      return "address type not supported";
    default:
      return "error " + base::NumberToString(code);
  }
}

std::string CheckSocks5(int fd,
                        const ProxyUrl& proxy,
                        const std::string& host,
                        uint16_t port) {
  const bool auth = !proxy.username.empty();
  const std::vector<uint8_t> greeting = {5, 1,
                                         static_cast<uint8_t>(auth ? 2 : 0)};
  std::vector<uint8_t> reply;
  if (!SendAll(fd, greeting) || !RecvExactly(fd, 2, reply) || reply[0] != 5) {
    return "it isn't answering as a SOCKS5 proxy";
  }
  if (reply[1] == 0xff) {
    return auth ? "it doesn't take a username and password"
                : "it needs a username and password";
  }
  if (reply[1] == 2) {
    if (!auth) {
      return "it needs a username and password";
    }
    const std::string& u = proxy.username;
    const std::string& p = proxy.password;
    std::vector<uint8_t> login = {
        1, static_cast<uint8_t>(std::min<size_t>(u.size(), 255))};
    login.insert(login.end(), u.begin(),
                 u.begin() + static_cast<ptrdiff_t>(std::min<size_t>(u.size(), 255)));
    login.push_back(static_cast<uint8_t>(std::min<size_t>(p.size(), 255)));
    login.insert(login.end(), p.begin(),
                 p.begin() + static_cast<ptrdiff_t>(std::min<size_t>(p.size(), 255)));
    if (!SendAll(fd, login) || !RecvExactly(fd, 2, reply)) {
      return "it closed the connection while logging in";
    }
    if (reply[1] != 0) {
      return "the proxy refused the username or password";
    }
  } else if (reply[1] != 0) {
    return "it asked for a login method Airside doesn't know";
  }
  std::vector<uint8_t> request = {5, 1, 0, 3,
                                  static_cast<uint8_t>(host.size())};
  request.insert(request.end(), host.begin(), host.end());
  request.push_back(static_cast<uint8_t>(port >> 8));
  request.push_back(static_cast<uint8_t>(port & 0xff));
  if (!SendAll(fd, request) || !RecvExactly(fd, 4, reply)) {
    return "it closed the connection when asked to reach " + host;
  }
  if (reply[1] != 0) {
    return base::StrCat({"it couldn't reach ", host, " (",
                         Socks5Reply(reply[1]), ")"});
  }
  return std::string();
}

std::string CheckHttp(int fd,
                      const ProxyUrl& proxy,
                      const std::string& host,
                      uint16_t port) {
  const std::string target =
      base::StrCat({host, ":", base::NumberToString(port)});
  std::string request =
      base::StrCat({"CONNECT ", target, " HTTP/1.1\r\nHost: ", target, "\r\n"});
  if (!proxy.username.empty()) {
    base::StrAppend(&request,
                    {"Proxy-Authorization: Basic ",
                     base::Base64Encode(proxy.username + ":" + proxy.password),
                     "\r\n"});
  }
  request += "\r\n";
  if (!SendAll(fd, base::as_byte_span(request))) {
    return "it closed the connection";
  }
  std::string head;
  char c = 0;
  while (head.size() < 8192 && !head.ends_with("\r\n\r\n")) {
    if (recv(fd, &c, 1, 0) != 1) {
      break;
    }
    head += c;
  }
  const std::string status_line = head.substr(0, head.find("\r\n"));
  const std::vector<std::string_view> parts = base::SplitStringPiece(
      status_line, " ", base::TRIM_WHITESPACE, base::SPLIT_WANT_NONEMPTY);
  if (parts.size() < 2 || !parts[0].starts_with("HTTP/")) {
    return "it isn't answering as an HTTP proxy";
  }
  if (parts[1] == "200") {
    return std::string();
  }
  if (parts[1] == "407") {
    return proxy.username.empty() ? "it needs a username and password"
                                  : "the proxy refused the username or password";
  }
  return base::StrCat({"it answered \"", status_line, "\""});
}

}  // namespace

std::string CheckProxyLogin(const ProxyUrl& proxy,
                            const std::string& host,
                            uint16_t port) {
  addrinfo hints = {};
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  addrinfo* addresses = nullptr;
  const std::string service = base::NumberToString(proxy.port);
  if (getaddrinfo(proxy.host.c_str(), service.c_str(), &hints, &addresses) != 0 ||
      !addresses) {
    return "can't find the proxy's host " + proxy.host;
  }
  int error = ECONNREFUSED;
  Socket socket;
  for (const addrinfo* a = addresses; a; a = a->ai_next) {
    const int fd = ::socket(a->ai_family, a->ai_socktype, a->ai_protocol);
    if (fd < 0) {
      continue;
    }
    error = ConnectWithTimeout(fd, a);
    if (!error) {
      socket.set_fd(fd);
      break;
    }
    close(fd);
  }
  freeaddrinfo(addresses);
  if (socket.fd() < 0) {
    if (error == ETIMEDOUT) {
      return "can't connect to the proxy at " + Where(proxy) +
             ": it didn't answer";
    }
    if (error == ECONNREFUSED) {
      return "can't connect to the proxy at " + Where(proxy) +
             ": connection refused";
    }
    return base::StrCat({"can't connect to the proxy at ", Where(proxy), ": ",
                         strerror(error)});
  }
  std::string problem = proxy.socks ? CheckSocks5(socket.fd(), proxy, host, port)
                                    : CheckHttp(socket.fd(), proxy, host, port);
  if (!problem.empty() && !problem.starts_with("the proxy") &&
      !problem.starts_with("can't")) {
    problem = base::StrCat({"the proxy at ", Where(proxy), ": ", problem});
  }
  return problem;
}

}  // namespace airside::server

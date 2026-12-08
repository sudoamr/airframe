#include "airside/relay/client.h"

#include <errno.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <utility>

#include "airside/relay/crypto.h"
#include "airside/relay/mux.h"

namespace airside::relay {

namespace {

constexpr int64_t kConnectMs = 10 * 1000;
constexpr int64_t kHandshakeMs = 10 * 1000;
// Nothing from the relay for this long: the tunnel is gone (pings go every
// 20 s, and the relay answers each).
constexpr int64_t kDeadMs = 50 * 1000;
constexpr int64_t kMaxBackoffMs = 60 * 1000;
// The relay refused us: try again after this long (a token pasted on the
// relay later, say).
constexpr int64_t kRefusedBackoffMs = 60 * 1000;

bool SendAll(int fd, const std::string& text) {
#if defined(MSG_NOSIGNAL)
  const int flags = MSG_NOSIGNAL;
#else
  const int flags = 0;
#endif
  std::string_view rest(text);
  const int64_t deadline = NowMs() + kHandshakeMs;
  while (!rest.empty()) {
    const ssize_t n = send(fd, rest.data(), rest.size(), flags);
    if (n > 0) {
      rest.remove_prefix(static_cast<size_t>(n));
      continue;
    }
    if (n < 0 && (errno == EAGAIN || errno == EINTR)) {
      pollfd p = {fd, POLLOUT, 0};
      const int64_t left = deadline - NowMs();
      if (left <= 0 || poll(&p, 1, static_cast<int>(left)) <= 0) {
        return false;
      }
      continue;
    }
    return false;
  }
  return true;
}

}  // namespace

TunnelClient::TunnelClient(std::string address,
                           Token token,
                           std::vector<std::string> hostnames,
                           StreamCallback on_stream,
                           StateCallback on_state)
    : token_(std::move(token)),
      hostnames_(std::move(hostnames)),
      on_stream_(std::move(on_stream)),
      on_state_(std::move(on_state)) {
  // host, host:port, [v6], [v6]:port
  port_ = "443";
  if (address.starts_with("[")) {
    const size_t close = address.find(']');
    host_ = address.substr(1, close == std::string::npos ? std::string::npos
                                                         : close - 1);
    if (close != std::string::npos && address.size() > close + 2 &&
        address[close + 1] == ':') {
      port_ = address.substr(close + 2);
    }
  } else if (const size_t colon = address.find(':');
             colon != std::string::npos &&
             address.find(':', colon + 1) == std::string::npos) {
    host_ = address.substr(0, colon);
    port_ = address.substr(colon + 1);
  } else {
    host_ = address;  // a name, or a bare IPv6 address
  }
  if (pipe(wake_.data()) == 0) {
    PrepareSocket(wake_[0]);
    PrepareSocket(wake_[1]);
  }
}

TunnelClient::~TunnelClient() {
  for (const int fd : wake_) {
    if (fd >= 0) {
      close(fd);
    }
  }
}

void TunnelClient::Stop() {
  stop_ = true;
  if (wake_[1] >= 0) {
    (void)write(wake_[1], "x", 1);
  }
}

bool TunnelClient::Wait(int64_t ms) {
  const int64_t deadline = NowMs() + ms;
  while (!stop_) {
    const int64_t left = deadline - NowMs();
    if (left <= 0) {
      return true;
    }
    pollfd p = {wake_[0], POLLIN, 0};
    poll(&p, 1, static_cast<int>(std::min<int64_t>(left, 1000)));
  }
  return false;
}

void TunnelClient::Run() {
  int64_t backoff = 1000;
  while (!stop_) {
    on_state_(State::kConnecting, std::string());
    std::string error;
    const int fd = Connect(&error);
    int64_t wait = backoff;
    if (fd >= 0) {
      Keys keys;
      std::string rest;
      bool refused = false;
      if (Handshake(fd, &keys, &rest, &error, &refused)) {
        const int64_t connected = NowMs();
        on_state_(State::kConnected, std::string());
        Serve(fd, keys, std::move(rest));  // closes fd
        error = "the tunnel dropped";
        // It held for a while: the next try comes soon.
        if (NowMs() - connected > 30 * 1000) {
          backoff = 1000;
        }
        wait = backoff;
      } else {
        close(fd);
        if (refused) {
          wait = std::max(backoff, kRefusedBackoffMs);
          if (stop_) {
            break;
          }
          on_state_(State::kRefused, error);
          Wait(wait);
          continue;
        }
      }
    }
    if (stop_) {
      break;
    }
    on_state_(State::kRetrying, error);
    // Some jitter, so Macs don't all come back at once after a restart.
    const auto jitter =
        static_cast<int64_t>(static_cast<uint8_t>(RandomBytes(1)[0])) *
        wait / 1024;
    Wait(wait + jitter);
    backoff = std::min(backoff * 2, kMaxBackoffMs);
  }
}

int TunnelClient::Connect(std::string* error) {
  addrinfo hints = {};
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  addrinfo* found = nullptr;
  const int lookup = getaddrinfo(host_.c_str(), port_.c_str(), &hints, &found);
  if (lookup != 0) {
    *error = "can't find the relay " + host_ + ": " + gai_strerror(lookup);
    return -1;
  }
  *error = "can't connect to the relay at " + host_ + ":" + port_;
  int fd = -1;
  for (addrinfo* a = found; a && fd < 0 && !stop_; a = a->ai_next) {
    fd = socket(a->ai_family, a->ai_socktype, a->ai_protocol);
    if (fd < 0) {
      continue;
    }
    PrepareSocket(fd);
    if (connect(fd, a->ai_addr, a->ai_addrlen) != 0 &&
        errno != EINPROGRESS) {
      *error += std::string(": ") + strerror(errno);
      close(fd);
      fd = -1;
      continue;
    }
    std::array<pollfd, 2> p = {pollfd{fd, POLLOUT, 0},
                               pollfd{wake_[0], POLLIN, 0}};
    int result = 0;
    socklen_t length = sizeof(result);
    if (poll(p.data(), p.size(), kConnectMs) <= 0 || !(p[0].revents) ||
        getsockopt(fd, SOL_SOCKET, SO_ERROR, &result, &length) != 0 ||
        result != 0) {
      *error += std::string(": ") +
                (result ? strerror(result) : "no answer");
      close(fd);
      fd = -1;
    }
  }
  freeaddrinfo(found);
  if (fd >= 0) {
    const int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
#if defined(SO_KEEPALIVE)
    setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &one, sizeof(one));
#endif
  }
  return fd;
}

bool TunnelClient::ReadLine(int fd,
                            std::string& buffer,
                            int64_t deadline,
                            std::string* line) {
  while (true) {
    if (const size_t end = buffer.find('\n'); end != std::string::npos) {
      *line = buffer.substr(0, end);
      buffer.erase(0, end + 1);
      return true;
    }
    if (buffer.size() > kMaxLine || stop_) {
      return false;
    }
    const int64_t left = deadline - NowMs();
    std::array<pollfd, 2> p = {pollfd{fd, POLLIN, 0},
                               pollfd{wake_[0], POLLIN, 0}};
    if (left <= 0 || poll(p.data(), p.size(), static_cast<int>(left)) <= 0) {
      return false;
    }
    if (!p[0].revents) {
      continue;
    }
    std::array<char, 1024> chunk;
    const ssize_t n = recv(fd, chunk.data(), chunk.size(), 0);
    if (n == 0 || (n < 0 && errno != EAGAIN && errno != EINTR)) {
      return false;
    }
    if (n > 0) {
      buffer.append(chunk.data(), static_cast<size_t>(n));
    }
  }
}

bool TunnelClient::Handshake(int fd,
                             Keys* keys,
                             std::string* rest,
                             std::string* error,
                             bool* refused) {
  const int64_t deadline = NowMs() + kHandshakeMs;
  const std::string mac_nonce = RandomBytes(32);
  std::string hostnames;
  for (const std::string& host : hostnames_) {
    hostnames += (hostnames.empty() ? "" : ",") + host;
  }
  std::string buffer;
  std::string line;
  if (!SendAll(fd, std::string(kGreeting) + " " + std::to_string(kVersion) +
                       " " + token_.id + " " + Hex(mac_nonce) + "\n") ||
      !ReadLine(fd, buffer, deadline, &line)) {
    *error = "the relay didn't answer (is it an Airside relay?)";
    return false;
  }
  std::vector<std::string> words = Words(line);
  if (!words.empty() && words[0] == "ERR") {
    *error = "the relay said: " + line.substr(std::min<size_t>(4, line.size()));
    *refused = true;
    return false;
  }
  std::optional<std::string> relay_nonce =
      words.size() == 3 ? FromHex(words[1]) : std::nullopt;
  std::optional<std::string> proof =
      words.size() == 3 ? FromHex(words[2]) : std::nullopt;
  if (words.size() != 3 || words[0] != "OK" || !relay_nonce || !proof ||
      relay_nonce->size() != 32) {
    *error = "the relay answered something else (is it an Airside relay?)";
    return false;
  }
  if (!SameBytes(*proof, RelayProof(token_.secret, mac_nonce, *relay_nonce))) {
    *error = "the relay doesn't have this token's secret";
    *refused = true;
    return false;
  }
  if (!SendAll(fd, Hex(MacProof(token_.secret, mac_nonce, *relay_nonce,
                                hostnames)) +
                       " " + hostnames + "\n") ||
      !ReadLine(fd, buffer, deadline, &line)) {
    *error = "the relay didn't finish the handshake";
    return false;
  }
  if (line != "OK") {
    *error = "the relay said: " +
             (line.starts_with("ERR ") ? line.substr(4) : line);
    *refused = true;
    return false;
  }
  *keys = SessionKeys(token_.secret, mac_nonce, *relay_nonce);
  *rest = std::move(buffer);
  return true;
}

void TunnelClient::Serve(int fd, const Keys& keys, std::string rest) {
  Mux mux(
      fd, keys.mac_to_relay, keys.relay_to_mac,
      [this](Mux& m, uint32_t id, uint8_t kind, std::string_view info) {
        std::array<int, 2> pair = {-1, -1};
        if (socketpair(AF_UNIX, SOCK_STREAM, 0, pair.data()) != 0) {
          m.Reset(id);
          return;
        }
        PrepareSocket(pair[0]);
        m.Attach(id, pair[0]);
        on_stream_(pair[1], kind, std::string(info));
      },
      std::move(rest));
  while (!stop_ && !mux.closed()) {
    std::vector<pollfd> fds = {pollfd{wake_[0], POLLIN, 0}};
    mux.AddFds(fds);
    const int ready = poll(fds.data(), fds.size(), 1000);
    if (ready < 0 && errno != EINTR) {
      break;
    }
    if (ready > 0) {
      if (fds[0].revents) {
        std::array<char, 16> drain;
        while (read(wake_[0], drain.data(), drain.size()) > 0) {
        }
      }
      mux.Process(std::span<const pollfd>(fds).subspan(1));
    }
    mux.Tick(NowMs(), kDeadMs);
  }
}

}  // namespace airside::relay

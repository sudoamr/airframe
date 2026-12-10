// `airside relay run`: the relay itself (cli/relay.h). One thread and one
// poll() loop: the listeners, connections still saying where they go, and
// the Macs' tunnels (relay/mux.h). It never decrypts anything: an HTTPS
// connection is routed by the name in its TLS ClientHello (SNI), a plain
// HTTP one by its Host header, and their bytes go to the Mac as they came.
// A Mac's tunnel comes on the HTTPS port as text lines, or on the HTTP port
// as a WebSocket at /.tunnel (relay/websocket.h), which is how it comes
// through Cloudflare.

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "airside/cli/json.h"
#include "airside/cli/relay.h"
#include "airside/cli/system.h"
#include "airside/relay/crypto.h"
#include "airside/relay/mux.h"
#include "airside/relay/protocol.h"
#include "airside/relay/websocket.h"

namespace airside::cli {

namespace {

using relay::Mux;

// A connection has this long to say where it goes (or to finish the
// tunnel handshake).
constexpr int64_t kPendingMs = 10 * 1000;
constexpr size_t kMaxPending = 512;
// What a ClientHello or a request's headers may take, at most.
constexpr size_t kMaxSniff = 16 * 1024;
// Streams per tunnel, at most.
constexpr size_t kMaxStreams = 512;
// A tunnel that sent nothing for this long is gone (the Mac pings every
// 20 s).
constexpr int64_t kTunnelDeadMs = 70 * 1000;

volatile sig_atomic_t g_stop = 0;

void OnSignal(int) {
  g_stop = 1;
}

void Log(const std::string& text) {
  Err("relay: " + text + "\n");
}

double WallTime() {
  timespec now = {};
  clock_gettime(CLOCK_REALTIME, &now);
  return static_cast<double>(now.tv_sec) + now.tv_nsec / 1e9;
}

std::string PeerName(const sockaddr_storage& address) {
  std::array<char, INET6_ADDRSTRLEN> text = {};
  int port = 0;
  if (address.ss_family == AF_INET) {
    const auto* in = reinterpret_cast<const sockaddr_in*>(&address);
    inet_ntop(AF_INET, &in->sin_addr, text.data(), text.size());
    port = ntohs(in->sin_port);
  } else if (address.ss_family == AF_INET6) {
    const auto* in6 = reinterpret_cast<const sockaddr_in6*>(&address);
    inet_ntop(AF_INET6, &in6->sin6_addr, text.data(), text.size());
    port = ntohs(in6->sin6_port);
    std::string name(text.data());
    // An IPv4 client on a dual-stack socket.
    if (name.starts_with("::ffff:") && name.find('.') != std::string::npos) {
      return name.substr(7) + ":" + std::to_string(port);
    }
    return "[" + name + "]:" + std::to_string(port);
  }
  return std::string(text.data()) + ":" + std::to_string(port);
}

// "443", "1.2.3.4:443", "[::1]:443" → a listening socket, or -1.
int Listen(const std::string& spec, std::string* error) {
  std::string host;
  std::string port = spec;
  if (spec.starts_with("[")) {
    const size_t close = spec.find("]:");
    if (close == std::string::npos) {
      *error = "bad address " + spec;
      return -1;
    }
    host = spec.substr(1, close - 1);
    port = spec.substr(close + 2);
  } else if (const size_t colon = spec.rfind(':');
             colon != std::string::npos) {
    host = spec.substr(0, colon);
    port = spec.substr(colon + 1);
  }
  const int number = atoi(port.c_str());
  if (number <= 0 || number > 65535) {
    *error = "bad port in " + spec;
    return -1;
  }
  sockaddr_storage address = {};
  socklen_t length = 0;
  bool v6_only = false;
  if (host.empty() || host.find(':') != std::string::npos) {
    auto* in6 = reinterpret_cast<sockaddr_in6*>(&address);
    in6->sin6_family = AF_INET6;
    in6->sin6_port = htons(static_cast<uint16_t>(number));
    if (!host.empty()) {
      if (inet_pton(AF_INET6, host.c_str(), &in6->sin6_addr) != 1) {
        *error = "bad address " + spec;
        return -1;
      }
      v6_only = true;
    } else {
      in6->sin6_addr = in6addr_any;
    }
    length = sizeof(sockaddr_in6);
  } else {
    auto* in = reinterpret_cast<sockaddr_in*>(&address);
    in->sin_family = AF_INET;
    in->sin_port = htons(static_cast<uint16_t>(number));
    if (inet_pton(AF_INET, host.c_str(), &in->sin_addr) != 1) {
      *error = "bad address " + spec;
      return -1;
    }
    length = sizeof(sockaddr_in);
  }
  const int fd = socket(address.ss_family, SOCK_STREAM, 0);
  if (fd < 0) {
    *error = std::string("socket: ") + strerror(errno);
    return -1;
  }
  const int one = 1;
  setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
  if (address.ss_family == AF_INET6) {
    const int v6 = v6_only ? 1 : 0;
    setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &v6, sizeof(v6));
  }
  if (bind(fd, reinterpret_cast<sockaddr*>(&address), length) != 0 ||
      listen(fd, 128) != 0) {
    *error = "can't listen on " + spec + ": " + strerror(errno);
    close(fd);
    return -1;
  }
  relay::PrepareSocket(fd);
  return fd;
}

enum class Sniff { kNeedMore, kFound, kBad };

// The server name in a TLS ClientHello (which may span records).
Sniff FindSni(std::string_view in, std::string* name) {
  // The handshake message, gathered from the records.
  std::string hello;
  size_t at = 0;
  while (true) {
    if (in.size() < at + 5) {
      return Sniff::kNeedMore;
    }
    if (static_cast<uint8_t>(in[at]) != 0x16) {
      return Sniff::kBad;
    }
    const size_t length = static_cast<size_t>(static_cast<uint8_t>(in[at + 3])) << 8 |
                          static_cast<uint8_t>(in[at + 4]);
    if (in.size() < at + 5 + length) {
      return Sniff::kNeedMore;
    }
    hello.append(in.substr(at + 5, length));
    at += 5 + length;
    if (hello.size() >= 4) {
      const size_t size = static_cast<size_t>(static_cast<uint8_t>(hello[1])) << 16 |
                          static_cast<size_t>(static_cast<uint8_t>(hello[2])) << 8 |
                          static_cast<uint8_t>(hello[3]);
      if (static_cast<uint8_t>(hello[0]) != 1 || size > kMaxSniff) {
        return Sniff::kBad;
      }
      if (hello.size() >= 4 + size) {
        hello.resize(4 + size);
        break;
      }
    }
  }
  const std::string_view h(hello);
  auto u8 = [&](size_t i) { return static_cast<size_t>(static_cast<uint8_t>(h[i])); };
  auto u16 = [&](size_t i) { return u8(i) << 8 | u8(i + 1); };
  size_t p = 4 + 2 + 32;  // type, length; version, random
  if (h.size() < p + 1) {
    return Sniff::kBad;
  }
  p += 1 + u8(p);  // session id
  if (h.size() < p + 2) {
    return Sniff::kBad;
  }
  p += 2 + u16(p);  // cipher suites
  if (h.size() < p + 1) {
    return Sniff::kBad;
  }
  p += 1 + u8(p);  // compression methods
  if (h.size() < p + 2) {
    return Sniff::kBad;  // no extensions: no name
  }
  const size_t end = std::min(h.size(), p + 2 + u16(p));
  p += 2;
  while (p + 4 <= end) {
    const size_t type = u16(p);
    const size_t length = u16(p + 2);
    p += 4;
    if (p + length > end) {
      return Sniff::kBad;
    }
    if (type == 0) {  // server_name
      size_t q = p + 2;
      while (q + 3 <= p + length) {
        const size_t name_type = u8(q);
        const size_t name_length = u16(q + 1);
        q += 3;
        if (q + name_length > p + length) {
          return Sniff::kBad;
        }
        if (name_type == 0) {
          *name = relay::NormalizeHost(h.substr(q, name_length));
          return name->empty() ? Sniff::kBad : Sniff::kFound;
        }
        q += name_length;
      }
      return Sniff::kBad;
    }
    p += length;
  }
  return Sniff::kBad;
}

// The Host of an HTTP request, from its headers.
Sniff FindHost(std::string_view in, std::string* name) {
  const size_t end = in.find("\r\n\r\n");
  if (end == std::string_view::npos) {
    return in.size() > kMaxSniff ? Sniff::kBad : Sniff::kNeedMore;
  }
  std::string_view headers = in.substr(0, end);
  size_t at = headers.find("\r\n");
  while (at != std::string_view::npos) {
    const size_t next = headers.find("\r\n", at + 2);
    std::string_view line = headers.substr(
        at + 2, next == std::string_view::npos ? std::string_view::npos
                                               : next - at - 2);
    if (line.size() > 5) {
      std::string key(line.substr(0, 5));
      std::ranges::transform(key, key.begin(), [](char c) {
        return static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
      });
      if (key == "host:") {
        std::string_view value = line.substr(5);
        while (!value.empty() && value.front() == ' ') {
          value.remove_prefix(1);
        }
        while (!value.empty() && value.back() == ' ') {
          value.remove_suffix(1);
        }
        if (const size_t colon = value.find(':');
            colon != std::string_view::npos) {
          value = value.substr(0, colon);
        }
        *name = relay::NormalizeHost(value);
        return name->empty() ? Sniff::kBad : Sniff::kFound;
      }
    }
    at = next;
  }
  return Sniff::kBad;
}

void SendAll(int fd, std::string_view text) {
#if defined(MSG_NOSIGNAL)
  const int flags = MSG_NOSIGNAL;
#else
  const int flags = 0;
#endif
  // Small and once: a socket just accepted takes it whole.
  (void)send(fd, text.data(), text.size(), flags);
}

void HttpError(int fd, int status, const std::string& reason,
               const std::string& text) {
  const std::string body = text + "\n";
  SendAll(fd, "HTTP/1.1 " + std::to_string(status) + " " + reason +
                  "\r\nContent-Type: text/plain; charset=utf-8\r\n"
                  "Content-Length: " +
                  std::to_string(body.size()) +
                  "\r\nConnection: close\r\n\r\n" + body);
}

// TLS alert: fatal, unrecognized_name.
constexpr char kUnrecognizedName[] = "\x15\x03\x03\x00\x02\x02\x70";

struct Pending {
  int fd = -1;
  bool https = true;
  std::string peer;
  std::string in;
  int64_t deadline = 0;
  // A Mac's tunnel as a WebSocket (on the HTTP port): `in` has what came
  // in its messages.
  std::unique_ptr<relay::WebSocketCodec> websocket;
  // A Mac's tunnel, between its two lines.
  bool tunnel = false;
  relay::Token token;
  std::string mac_nonce;
  std::string relay_nonce;
};

struct Tunnel {
  std::unique_ptr<Mux> mux;
  std::string token_id;
  std::vector<std::string> hosts;
  std::string peer;
  double since = 0;
};

class Relay {
 public:
  explicit Relay(std::vector<std::pair<int, bool>> listeners,
                 std::vector<std::string> specs)
      : listeners_(std::move(listeners)), specs_(std::move(specs)) {
    started_ = WallTime();
  }

  int Run() {
    WriteStatus();
    int64_t last_tick = relay::NowMs();
    while (!g_stop) {
      std::vector<pollfd> fds;
      for (const auto& [fd, https] : listeners_) {
        fds.push_back({fd, POLLIN, 0});
      }
      for (const Pending& pending : pending_) {
        fds.push_back({pending.fd, POLLIN, 0});
      }
      const size_t pending_count = pending_.size();
      std::vector<std::pair<size_t, size_t>> ranges;  // per tunnel
      for (Tunnel& tunnel : tunnels_) {
        const size_t start = fds.size();
        tunnel.mux->AddFds(fds);
        ranges.emplace_back(start, fds.size() - start);
      }
      const int ready = poll(fds.data(), fds.size(), 1000);
      if (ready < 0 && errno != EINTR) {
        Log(std::string("poll: ") + strerror(errno));
        return 1;
      }
      const int64_t now = relay::NowMs();
      if (ready > 0) {
        size_t i = 0;
        for (const auto& [fd, https] : listeners_) {
          if (fds[i++].revents & POLLIN) {
            Accept(fd, https);
          }
        }
        std::vector<int> readable;
        for (size_t j = 0; j < pending_count; ++j, ++i) {
          if (fds[i].revents) {
            readable.push_back(fds[i].fd);
          }
        }
        for (size_t t = 0; t < tunnels_.size() && t < ranges.size(); ++t) {
          const auto [start, count] = ranges[t];
          tunnels_[t].mux->Process(std::span<const pollfd>(fds).subspan(start, count));
        }
        for (int fd : readable) {
          ReadPending(fd);
        }
      }
      if (now - last_tick >= 1000) {
        last_tick = now;
        Tick(now);
      }
      Cleanup();
    }
    Log("stopping");
    for (Pending& pending : pending_) {
      close(pending.fd);
    }
    pending_.clear();
    tunnels_.clear();
    RemoveFile(RelayHome() + "/status.json");
    return 0;
  }

 private:
  void Accept(int listener, bool https) {
    for (int i = 0; i < 64; ++i) {
      sockaddr_storage address = {};
      socklen_t length = sizeof(address);
      const int fd =
          accept(listener, reinterpret_cast<sockaddr*>(&address), &length);
      if (fd < 0) {
        return;
      }
      if (pending_.size() >= kMaxPending || !relay::PrepareSocket(fd)) {
        close(fd);
        continue;
      }
      const int one = 1;
      setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
      Pending pending;
      pending.fd = fd;
      pending.https = https;
      pending.peer = PeerName(address);
      pending.deadline = relay::NowMs() + kPendingMs;
      pending_.push_back(std::move(pending));
    }
  }

  void ReadPending(int fd) {
    auto it = std::ranges::find(pending_, fd, &Pending::fd);
    if (it == pending_.end()) {
      return;
    }
    std::array<char, 4096> buffer;
    const ssize_t n = recv(fd, buffer.data(), buffer.size(), 0);
    if (n == 0 || (n < 0 && errno != EAGAIN && errno != EINTR)) {
      Close(it);
      return;
    }
    if (n < 0) {
      return;
    }
    const std::string_view got(buffer.data(), static_cast<size_t>(n));
    if (it->websocket) {
      std::string reply;
      const relay::WebSocketCodec::Result result =
          it->websocket->Decode(got, it->in, reply);
      if (!reply.empty()) {
        SendAll(fd, reply);
      }
      if (result != relay::WebSocketCodec::Result::kOk) {
        Close(it);
        return;
      }
    } else {
      it->in.append(got);
    }
    if (it->in.size() > kMaxSniff + 4096) {
      Close(it);
      return;
    }
    if (it->tunnel) {
      FinishHandshake(it);
      return;
    }
    // A Mac's first line: on the HTTPS port as it is, or in a WebSocket.
    if ((it->https || it->websocket) && it->in.starts_with(relay::kGreeting)) {
      StartHandshake(it);
      return;
    }
    if ((it->https || it->websocket) &&
        std::string_view(relay::kGreeting).starts_with(it->in)) {
      return;  // in parts
    }
    if (it->websocket) {
      Close(it);  // a WebSocket that isn't a Mac
      return;
    }
    if (!it->https && it->in.starts_with(std::string("GET ") +
                                         relay::kTunnelPath + " ")) {
      UpgradeTunnel(it);
      return;
    }
    if (it->https && static_cast<uint8_t>(it->in[0]) != 0x16) {
      Close(it);  // neither TLS nor a Mac
      return;
    }
    std::string host;
    const Sniff sniff = it->https ? FindSni(it->in, &host)
                                  : FindHost(it->in, &host);
    if (sniff == Sniff::kNeedMore) {
      return;
    }
    if (sniff == Sniff::kBad) {
      if (!it->https) {
        HttpError(fd, 400, "Bad Request", "Bad request.");
      }
      Close(it);
      return;
    }
    Route(it, host);
  }

  void Route(std::vector<Pending>::iterator it, const std::string& host) {
    auto found = hosts_.find(host);
    Tunnel* tunnel = nullptr;
    if (found != hosts_.end()) {
      for (Tunnel& t : tunnels_) {
        if (t.mux.get() == found->second && !t.mux->closed()) {
          tunnel = &t;
        }
      }
    }
    if (!tunnel || tunnel->mux->stream_count() >= kMaxStreams) {
      if (it->https) {
        SendAll(it->fd, std::string_view(kUnrecognizedName, 7));
      } else {
        HttpError(it->fd, 404, "Not Found",
                  tunnel ? "Too many connections." : "Nothing is here.");
      }
      Close(it);
      return;
    }
    Pending pending = std::move(*it);
    pending_.erase(it);
    tunnel->mux->Open(pending.fd,
                      pending.https ? relay::kHttps : relay::kHttp,
                      pending.peer, std::move(pending.in));
    ++connections_;
  }

  // GET /.tunnel on the HTTP port: a Mac's tunnel as a WebSocket, as a
  // proxy in front (Cloudflare) passes it on.
  void UpgradeTunnel(std::vector<Pending>::iterator it) {
    const size_t end = it->in.find("\r\n\r\n");
    if (end == std::string::npos) {
      if (it->in.size() > kMaxSniff) {
        Close(it);
      }
      return;
    }
    const std::string_view head = std::string_view(it->in).substr(0, end + 2);
    const std::optional<std::string> upgrade =
        relay::HttpHeader(head, "upgrade");
    const std::optional<std::string> key =
        relay::HttpHeader(head, "sec-websocket-key");
    std::string lower = upgrade.value_or("");
    std::ranges::transform(lower, lower.begin(), [](char c) {
      return static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
    });
    if (lower != "websocket" || !key || key->empty()) {
      HttpError(it->fd, 426, "Upgrade Required",
                "This is an Airside relay's tunnel: it takes a WebSocket.");
      Close(it);
      return;
    }
    // Cloudflare says whose connection it carries: for the log and status.
    if (const std::optional<std::string> from =
            relay::HttpHeader(head, "cf-connecting-ip")) {
      it->peer = *from + " via " + it->peer;
    }
    SendAll(it->fd, "HTTP/1.1 101 Switching Protocols\r\n"
                    "Upgrade: websocket\r\nConnection: Upgrade\r\n"
                    "Sec-WebSocket-Accept: " +
                        relay::WebSocketAccept(*key) + "\r\n\r\n");
    const std::string rest = it->in.substr(end + 4);
    it->in.clear();
    it->websocket = std::make_unique<relay::WebSocketCodec>(/*client=*/false);
    it->deadline = relay::NowMs() + kPendingMs;
    if (!rest.empty()) {
      std::string reply;
      if (it->websocket->Decode(rest, it->in, reply) !=
          relay::WebSocketCodec::Result::kOk) {
        Close(it);
        return;
      }
      if (it->in.starts_with(relay::kGreeting)) {
        StartHandshake(it);
      }
    }
  }

  // A handshake line to the Mac, in a message if its tunnel is a WebSocket.
  void Say(Pending& pending, const std::string& line) {
    if (pending.websocket) {
      std::string framed;
      pending.websocket->Encode(line, framed);
      SendAll(pending.fd, framed);
    } else {
      SendAll(pending.fd, line);
    }
  }

  void StartHandshake(std::vector<Pending>::iterator it) {
    const size_t end = it->in.find('\n');
    if (end == std::string::npos) {
      if (it->in.size() > relay::kMaxLine) {
        Close(it);
      }
      return;
    }
    const std::vector<std::string> words =
        relay::Words(std::string_view(it->in).substr(0, end));
    it->in.erase(0, end + 1);
    if (words.size() != 4 || words[0] != relay::kGreeting) {
      Close(it);
      return;
    }
    if (words[1] != std::to_string(relay::kVersion)) {
      Refuse(it, "this relay speaks version " +
                     std::to_string(relay::kVersion) +
                     "; update airside on one side");
      return;
    }
    std::optional<std::string> mac_nonce = relay::FromHex(words[3]);
    std::optional<relay::Token> token = FindToken(words[2]);
    if (!mac_nonce || mac_nonce->size() != 32) {
      Close(it);
      return;
    }
    if (!token) {
      Log("tunnel from " + it->peer + ": unknown token " + words[2]);
      Refuse(it, "the relay doesn't know this token");
      return;
    }
    it->tunnel = true;
    it->token = std::move(*token);
    it->mac_nonce = std::move(*mac_nonce);
    it->relay_nonce = relay::RandomBytes(32);
    Say(*it, "OK " + relay::Hex(it->relay_nonce) + " " +
                        relay::Hex(relay::RelayProof(it->token.secret,
                                                     it->mac_nonce,
                                                     it->relay_nonce)) +
                        "\n");
    if (!it->in.empty()) {
      FinishHandshake(it);
    }
  }

  void FinishHandshake(std::vector<Pending>::iterator it) {
    const size_t end = it->in.find('\n');
    if (end == std::string::npos) {
      if (it->in.size() > relay::kMaxLine) {
        Close(it);
      }
      return;
    }
    const std::vector<std::string> words =
        relay::Words(std::string_view(it->in).substr(0, end));
    std::string rest = it->in.substr(end + 1);
    if (words.size() != 2) {
      Close(it);
      return;
    }
    std::optional<std::string> proof = relay::FromHex(words[0]);
    if (!proof || !relay::SameBytes(*proof,
                                    relay::MacProof(it->token.secret,
                                                    it->mac_nonce,
                                                    it->relay_nonce,
                                                    words[1]))) {
      Log("tunnel from " + it->peer + ": wrong proof for token " +
          it->token.id);
      Refuse(it, "the token's secret is wrong");
      return;
    }
    std::vector<std::string> hosts;
    for (const std::string& part : Split(words[1], ',')) {
      std::string host = relay::NormalizeHost(part);
      if (host.empty()) {
        Refuse(it, "bad hostname " + part);
        return;
      }
      if (!Allowed(it->token.id, host)) {
        Refuse(it, "this token may not serve " + host);
        return;
      }
      hosts.push_back(host);
    }
    if (hosts.empty()) {
      Refuse(it, "no hostname");
      return;
    }
    Say(*it, "OK\n");
    const relay::Keys keys = relay::SessionKeys(
        it->token.secret, it->mac_nonce, it->relay_nonce);
    Tunnel tunnel;
    tunnel.token_id = it->token.id;
    tunnel.hosts = hosts;
    tunnel.peer = it->peer;
    tunnel.since = WallTime();
    tunnel.mux = std::make_unique<Mux>(
        it->fd, keys.relay_to_mac, keys.mac_to_relay,
        [](Mux& mux, uint32_t id, uint8_t, std::string_view) {
          mux.Reset(id);  // a Mac opens nothing
        },
        std::move(rest), std::move(it->websocket));
    pending_.erase(it);
    std::string list;
    for (const std::string& host : hosts) {
      // The newest tunnel for a name wins: a Mac reconnecting replaces its
      // old one, which may not know yet that it's gone.
      if (auto old = hosts_.find(host); old != hosts_.end()) {
        for (Tunnel& t : tunnels_) {
          if (t.mux.get() == old->second) {
            std::erase(t.hosts, host);
          }
        }
      }
      hosts_[host] = tunnel.mux.get();
      list += (list.empty() ? "" : ", ") + host;
    }
    Log("tunnel from " + tunnel.peer + " (token " + tunnel.token_id +
        ") for " + list);
    tunnels_.push_back(std::move(tunnel));
    status_changed_ = true;
  }

  void Refuse(std::vector<Pending>::iterator it, const std::string& why) {
    Say(*it, "ERR " + why + "\n");
    Close(it);
  }

  void Close(std::vector<Pending>::iterator it) {
    close(it->fd);
    pending_.erase(it);
  }

  static std::vector<std::string> Split(const std::string& text, char sep) {
    std::vector<std::string> parts;
    size_t at = 0;
    while (at <= text.size()) {
      const size_t next = text.find(sep, at);
      const size_t end = next == std::string::npos ? text.size() : next;
      if (end > at) {
        parts.push_back(text.substr(at, end - at));
      }
      at = end + 1;
    }
    return parts;
  }

  // relay.json, read again when it changed (`airside relay token` adds to
  // it while the relay runs).
  void LoadConfig() {
    struct stat info = {};
    const std::string path = RelayHome() + "/relay.json";
    if (stat(path.c_str(), &info) != 0) {
      config_ = Json::Object();
      config_mtime_ = 0;
      return;
    }
#if defined(__APPLE__)
    const int64_t mtime = static_cast<int64_t>(info.st_mtimespec.tv_sec) *
                              1000000000 + info.st_mtimespec.tv_nsec;
#else
    const int64_t mtime = static_cast<int64_t>(info.st_mtim.tv_sec) *
                              1000000000 + info.st_mtim.tv_nsec;
#endif
    if (mtime == config_mtime_) {
      return;
    }
    config_mtime_ = mtime;
    config_ = ReadRelayConfig();
  }

  const Json* FindTokenEntry(const std::string& id) {
    LoadConfig();
    const Json* tokens = config_.Find("tokens");
    if (!tokens || !tokens->is_array()) {
      return nullptr;
    }
    for (const Json& entry : tokens->items()) {
      if (entry.FindString("id") == id) {
        return &entry;
      }
    }
    return nullptr;
  }

  std::optional<relay::Token> FindToken(const std::string& id) {
    const Json* entry = FindTokenEntry(id);
    if (!entry) {
      return std::nullopt;
    }
    std::optional<std::string> secret =
        relay::FromBase64Url(entry->FindString("secret"));
    if (!secret || secret->size() != 32) {
      return std::nullopt;
    }
    return relay::Token{id, std::move(*secret)};
  }

  bool Allowed(const std::string& token_id, const std::string& host) {
    const Json* entry = FindTokenEntry(token_id);
    const Json* hosts = entry ? entry->Find("hosts") : nullptr;
    if (!hosts || !hosts->is_array() || hosts->items().empty()) {
      return entry != nullptr;  // any name that reaches this relay
    }
    for (const Json& allowed : hosts->items()) {
      if (allowed.is_string() && relay::NormalizeHost(allowed.text()) == host) {
        return true;
      }
    }
    return false;
  }

  void Tick(int64_t now) {
    for (Tunnel& tunnel : tunnels_) {
      tunnel.mux->Tick(now, kTunnelDeadMs);
    }
    for (size_t i = 0; i < pending_.size();) {
      if (now > pending_[i].deadline) {
        close(pending_[i].fd);
        pending_.erase(pending_.begin() + static_cast<long>(i));
      } else {
        ++i;
      }
    }
    // Counters at most every 10 s; who's connected at once.
    if (status_changed_ || now - status_written_ > 10 * 1000) {
      WriteStatus();
      status_written_ = now;
    }
  }

  void Cleanup() {
    for (size_t i = 0; i < tunnels_.size();) {
      Tunnel& tunnel = tunnels_[i];
      if (!tunnel.mux->closed() && !tunnel.hosts.empty()) {
        ++i;
        continue;
      }
      Log("tunnel from " + tunnel.peer + " (token " + tunnel.token_id +
          ") closed" +
          (tunnel.mux->error().empty() ? std::string(", replaced")
                                       : ": " + tunnel.mux->error()));
      std::erase_if(hosts_, [&](const auto& entry) {
        return entry.second == tunnel.mux.get();
      });
      bytes_ += tunnel.mux->stats().bytes_in + tunnel.mux->stats().bytes_out;
      tunnels_.erase(tunnels_.begin() + static_cast<long>(i));
      status_changed_ = true;
    }
    if (status_changed_) {
      WriteStatus();
    }
  }

  void WriteStatus() {
    status_changed_ = false;
    Json status = Json::Object();
    status.Set("pid", Json::Number(static_cast<long long>(getpid())));
    status.Set("started", Json::Number(std::to_string(started_)));
    status.Set("updated", Json::Number(std::to_string(WallTime())));
    Json listen = Json::Array();
    for (const std::string& spec : specs_) {
      listen.Append(Json::String(spec));
    }
    status.Set("listen", std::move(listen));
    Json tunnels = Json::Array();
    uint64_t bytes = bytes_;
    for (const Tunnel& tunnel : tunnels_) {
      Json t = Json::Object();
      t.Set("token", Json::String(tunnel.token_id));
      Json hosts = Json::Array();
      for (const std::string& host : tunnel.hosts) {
        hosts.Append(Json::String(host));
      }
      t.Set("hosts", std::move(hosts));
      t.Set("peer", Json::String(tunnel.peer));
      t.Set("since", Json::Number(std::to_string(tunnel.since)));
      t.Set("streams", Json::Number(static_cast<long long>(
                           tunnel.mux->stream_count())));
      const Mux::Stats& stats = tunnel.mux->stats();
      t.Set("connections", Json::Number(static_cast<long long>(
                               stats.streams_opened)));
      t.Set("bytes_in", Json::Number(static_cast<long long>(stats.bytes_in)));
      t.Set("bytes_out",
            Json::Number(static_cast<long long>(stats.bytes_out)));
      bytes += stats.bytes_in + stats.bytes_out;
      tunnels.Append(std::move(t));
    }
    status.Set("tunnels", std::move(tunnels));
    status.Set("connections",
               Json::Number(static_cast<long long>(connections_)));
    status.Set("bytes", Json::Number(static_cast<long long>(bytes)));
    WriteFile(RelayHome() + "/status.json", status.Write(true) + "\n");
  }

  std::vector<std::pair<int, bool>> listeners_;  // fd, https
  std::vector<std::string> specs_;
  std::vector<Pending> pending_;
  std::vector<Tunnel> tunnels_;
  std::map<std::string, Mux*> hosts_;
  Json config_ = Json::Object();
  int64_t config_mtime_ = -1;
  double started_ = 0;
  uint64_t connections_ = 0;
  uint64_t bytes_ = 0;  // of tunnels gone
  bool status_changed_ = true;
  int64_t status_written_ = 0;
};

}  // namespace

int RunRelay(const RelayOptions& options) {
  signal(SIGPIPE, SIG_IGN);
  struct sigaction action = {};
  action.sa_handler = OnSignal;
  sigaction(SIGTERM, &action, nullptr);
  sigaction(SIGINT, &action, nullptr);
  if (!MakeDirs(RelayHome())) {
    Log("can't make " + RelayHome());
    return 1;
  }
  std::vector<std::pair<int, bool>> listeners;
  std::vector<std::string> specs;
  for (const bool https : {true, false}) {
    for (const std::string& spec : https ? options.https : options.http) {
      std::string error;
      const int fd = Listen(spec, &error);
      if (fd < 0) {
        Log(error);
        return 1;
      }
      listeners.emplace_back(fd, https);
      specs.push_back((https ? "https " : "http ") + spec);
      Log("listening for " + specs.back());
    }
  }
  Relay relay(std::move(listeners), std::move(specs));
  return relay.Run();
}

}  // namespace airside::cli

#include "airside/browser/proxy/proxy_relay.h"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "base/base64.h"
#include "base/check.h"
#include "base/compiler_specific.h"
#include "base/memory/ptr_util.h"
#include "base/containers/span.h"
#include "base/logging.h"
#include "base/no_destructor.h"
#include "base/strings/strcat.h"
#include "base/strings/string_number_conversions.h"
#include "base/synchronization/lock.h"
#include "base/threading/platform_thread.h"

namespace airframe {

namespace {

using Bytes = std::vector<uint8_t>;

// Don't read more from one side while this much waits to go to the other.
constexpr size_t kMaxPending = 256 * 1024;

void SetNonBlocking(int fd) {
  fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
#if defined(SO_NOSIGPIPE)
  int one = 1;
  setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
}

void Append(Bytes& to, base::span<const uint8_t> from) {
  to.insert(to.end(), from.begin(), from.end());
}

void Append(Bytes& to, std::string_view from) {
  Append(to, base::as_byte_span(from));
}

void Consume(Bytes& buf, size_t n) {
  buf.erase(buf.begin(), buf.begin() + static_cast<ptrdiff_t>(n));
}

struct Address {
  sockaddr_storage storage = {};
  socklen_t length = 0;
  sockaddr* get() { return reinterpret_cast<sockaddr*>(&storage); }
  const sockaddr* get() const { return reinterpret_cast<const sockaddr*>(&storage); }
};

std::optional<Address> Resolve(const std::string& host, uint16_t port) {
  addrinfo hints = {};
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  addrinfo* result = nullptr;
  const std::string service = base::NumberToString(port);
  if (getaddrinfo(host.c_str(), service.c_str(), &hints, &result) != 0 || !result) {
    return std::nullopt;
  }
  Address address;
  address.length = std::min<socklen_t>(result->ai_addrlen, sizeof(address.storage));
  // SAFETY: getaddrinfo's ai_addr points at ai_addrlen bytes.
  base::byte_span_from_ref(address.storage)
      .first(address.length)
      .copy_from(UNSAFE_BUFFERS(base::span(
          reinterpret_cast<const uint8_t*>(result->ai_addr), address.length)));
  freeaddrinfo(result);
  return address;
}

// SOCKS5 address (ATYP, address, port) <-> Address.
std::optional<Address> FromSocksAddress(base::span<const uint8_t> a,
                                        const Address& fallback_ip) {
  Address address;
  if (a.size() >= 7 && a[0] == 1) {
    sockaddr_in sin = {};
    sin.sin_family = AF_INET;
    base::byte_span_from_ref(sin.sin_addr).copy_from(a.subspan<1, 4>());
    sin.sin_port = htons(static_cast<uint16_t>((a[5] << 8) | a[6]));
    const bool unspecified = sin.sin_addr.s_addr == 0;
    if (unspecified && fallback_ip.get()->sa_family == AF_INET) {
      sin.sin_addr = reinterpret_cast<const sockaddr_in*>(fallback_ip.get())->sin_addr;
    }
    base::byte_span_from_ref(address.storage)
        .first(sizeof(sin))
        .copy_from(base::byte_span_from_ref(sin));
    address.length = sizeof(sin);
    return address;
  }
  if (a.size() >= 19 && a[0] == 4) {
    sockaddr_in6 sin6 = {};
    sin6.sin6_family = AF_INET6;
    base::byte_span_from_ref(sin6.sin6_addr).copy_from(a.subspan<1, 16>());
    sin6.sin6_port = htons(static_cast<uint16_t>((a[17] << 8) | a[18]));
    base::byte_span_from_ref(address.storage)
        .first(sizeof(sin6))
        .copy_from(base::byte_span_from_ref(sin6));
    address.length = sizeof(sin6);
    return address;
  }
  return std::nullopt;
}

// Length of a SOCKS5 address starting at `a` (ATYP ... port), or 0 if `a`
// doesn't hold all of it yet.
size_t SocksAddressLength(base::span<const uint8_t> a) {
  if (a.empty()) {
    return 0;
  }
  size_t need = 0;
  switch (a[0]) {
    case 1:
      need = 1 + 4 + 2;
      break;
    case 4:
      need = 1 + 16 + 2;
      break;
    case 3:
      if (a.size() < 2) {
        return 0;
      }
      need = 1 + 1 + a[1] + 2;
      break;
    default:
      return SIZE_MAX;
  }
  return a.size() >= need ? need : 0;
}

// "host:port" of a SOCKS5 address, for HTTP CONNECT.
std::string HostPort(base::span<const uint8_t> a) {
  const size_t n = a.size();
  const uint16_t port = static_cast<uint16_t>((a[n - 2] << 8) | a[n - 1]);
  std::string host;
  if (a[0] == 3) {
    host.assign(reinterpret_cast<const char*>(a.subspan(2u, a[1]).data()), a[1]);
  } else if (a[0] == 1) {
    char text[INET_ADDRSTRLEN] = {};
    inet_ntop(AF_INET, a.subspan(1u, 4u).data(), text, sizeof(text));
    host = text;
  } else {
    char text[INET6_ADDRSTRLEN] = {};
    inet_ntop(AF_INET6, a.subspan(1u, 16u).data(), text, sizeof(text));
    host = base::StrCat({"[", text, "]"});
  }
  return base::StrCat({host, ":", base::NumberToString(port)});
}

// SOCKS5 reply with a bound address.
Bytes Reply(uint8_t code, const std::optional<Address>& bound) {
  Bytes r = {5, code, 0};
  if (bound && bound->get()->sa_family == AF_INET) {
    const auto* sin = reinterpret_cast<const sockaddr_in*>(bound->get());
    r.push_back(1);
    Append(r, base::byte_span_from_ref(sin->sin_addr));
    const uint16_t port = ntohs(sin->sin_port);
    r.push_back(static_cast<uint8_t>(port >> 8));
    r.push_back(static_cast<uint8_t>(port & 0xff));
  } else {
    Append(r, base::span<const uint8_t>({1, 0, 0, 0, 0, 0, 0}));
  }
  return r;
}

struct Relay {
  int listen_fd = -1;
  ProxySpec upstream;
  std::optional<Address> upstream_address;  // resolved when first needed
  // Takes connections but sends none on until released (ProxyRelay::Release).
  bool held = false;
};

// One client connection and whatever it leads to.
struct Conn {
  enum class State {
    kGreeting,
    kRequest,
    kHeld,  // waits for its relay to be released
    kUpConnecting,
    kUpGreeting,
    kUpAuth,
    kUpRequest,
    kHttpConnect,
    kPiping,
    kUdp,
    kClosing,  // flush what's queued for the client, then close
    kDead,
  };

  int relay_id = 0;
  ProxySpec upstream;
  Address upstream_address;
  State state = State::kGreeting;
  uint8_t command = 0;
  Bytes destination;  // SOCKS5 address of the request

  int client = -1;
  int up = -1;
  Bytes from_client, to_client, from_up, to_up;
  bool client_eof = false;
  bool up_eof = false;

  // UDP ASSOCIATE.
  int udp_local = -1;   // faces the client (127.0.0.1)
  int udp_remote = -1;  // faces the upstream relay
  std::optional<Address> udp_client;

  void Fail(uint8_t code) {
    to_client = Reply(code, std::nullopt);
    state = State::kClosing;
  }
};

class Loop : public base::PlatformThread::Delegate {
 public:
  static Loop& Get() {
    static base::NoDestructor<Loop> loop;
    return *loop;
  }

  int AddRelay(int listen_fd, const ProxySpec& upstream, bool held) {
    base::AutoLock lock(lock_);
    const int id = ++next_id_;
    pending_.push_back(
        {held ? Command::kAddHeld : Command::kAdd, id, listen_fd, upstream});
    Wake();
    return id;
  }
  void ReleaseRelay(int id) {
    base::AutoLock lock(lock_);
    pending_.push_back({Command::kRelease, id, -1, ProxySpec()});
    Wake();
  }
  void RemoveRelay(int id) {
    base::AutoLock lock(lock_);
    pending_.push_back({Command::kRemove, id, -1, ProxySpec()});
    Wake();
  }

 private:
  friend class base::NoDestructor<Loop>;

  struct Command {
    enum Type { kAdd, kAddHeld, kRelease, kRemove } type;
    int id;
    int fd;
    ProxySpec upstream;
  };

  Loop() {
    int fds[2];
    CHECK_EQ(pipe(fds), 0);
    wake_read_ = fds[0];
    wake_write_ = fds[1];
    SetNonBlocking(wake_read_);
    SetNonBlocking(wake_write_);
    CHECK(base::PlatformThread::CreateNonJoinable(0, this));
  }

  void Wake() {
    const uint8_t b = 1;
    std::ignore = write(wake_write_, &b, 1);
  }

  void ThreadMain() override {
    base::PlatformThread::SetName("AirframeProxyRelay");
    for (;;) {
      RunOnce();
    }
  }

  void TakeCommands() {
    std::vector<Command> commands;
    {
      base::AutoLock lock(lock_);
      commands.swap(pending_);
    }
    for (auto& c : commands) {
      switch (c.type) {
        case Command::kAdd:
        case Command::kAddHeld:
          relays_[c.id] = Relay{c.fd, c.upstream, std::nullopt,
                                c.type == Command::kAddHeld};
          break;
        case Command::kRelease:
          if (auto it = relays_.find(c.id); it != relays_.end()) {
            it->second.held = false;
            for (auto& conn : conns_) {
              if (conn->relay_id == c.id && conn->state == Conn::State::kHeld) {
                StartUpstream(*conn);
              }
            }
          }
          break;
        case Command::kRemove:
          if (auto it = relays_.find(c.id); it != relays_.end()) {
            close(it->second.listen_fd);
            relays_.erase(it);
          }
          for (auto& conn : conns_) {
            if (conn->relay_id == c.id) {
              conn->state = Conn::State::kDead;
            }
          }
          break;
      }
    }
  }

  void RunOnce() {
    struct Slot {
      raw_ptr<Conn> conn;
      raw_ptr<int> fd;
    };
    std::vector<pollfd> fds;
    std::vector<Slot> slots;
    std::vector<int> listeners;
    fds.push_back({wake_read_, POLLIN, 0});
    slots.push_back({nullptr, nullptr});
    for (auto& [id, relay] : relays_) {
      fds.push_back({relay.listen_fd, POLLIN, 0});
      slots.push_back({nullptr, nullptr});
      listeners.push_back(id);
    }
    for (auto& conn : conns_) {
      Conn& c = *conn;
      if (c.client >= 0) {
        short events = 0;
        if (!c.client_eof && c.to_up.size() < kMaxPending &&
            c.state != Conn::State::kClosing) {
          events |= POLLIN;
        }
        if (!c.to_client.empty()) {
          events |= POLLOUT;
        }
        fds.push_back({c.client, events, 0});
        slots.push_back({&c, &c.client});
      }
      if (c.up >= 0) {
        short events = 0;
        if (c.state == Conn::State::kUpConnecting) {
          events = POLLOUT;
        } else {
          if (!c.up_eof && c.to_client.size() < kMaxPending) {
            events |= POLLIN;
          }
          if (!c.to_up.empty()) {
            events |= POLLOUT;
          }
        }
        fds.push_back({c.up, events, 0});
        slots.push_back({&c, &c.up});
      }
      if (c.udp_local >= 0) {
        fds.push_back({c.udp_local, POLLIN, 0});
        slots.push_back({&c, &c.udp_local});
      }
      if (c.udp_remote >= 0) {
        fds.push_back({c.udp_remote, POLLIN, 0});
        slots.push_back({&c, &c.udp_remote});
      }
    }

    if (poll(fds.data(), static_cast<nfds_t>(fds.size()), -1) < 0) {
      return;
    }

    if (fds[0].revents) {
      uint8_t drain[64];
      while (read(wake_read_, drain, sizeof(drain)) > 0) {
      }
    }
    for (size_t i = 0; i < listeners.size(); ++i) {
      if (fds[i + 1].revents & POLLIN) {
        Accept(listeners[i]);
      }
    }
    for (size_t i = 1 + listeners.size(); i < fds.size(); ++i) {
      if (!fds[i].revents) {
        continue;
      }
      Conn& c = *slots[i].conn;
      const int fd = *slots[i].fd;
      if (c.state == Conn::State::kDead || fd < 0) {
        continue;
      }
      if (fd == c.udp_local || fd == c.udp_remote) {
        ForwardUdp(c, fd == c.udp_local);
        continue;
      }
      const bool is_client = fd == c.client;
      if (!is_client && c.state == Conn::State::kUpConnecting) {
        OnUpConnected(c);
        continue;
      }
      if (fds[i].revents & (POLLIN | POLLHUP | POLLERR)) {
        ReadFrom(c, is_client);
      }
      if (fds[i].revents & POLLOUT) {
        WriteTo(c, is_client);
      }
    }
    for (auto& conn : conns_) {
      Advance(*conn);
    }
    TakeCommands();
    std::erase_if(conns_, [](const std::unique_ptr<Conn>& c) {
      if (c->state != Conn::State::kDead) {
        return false;
      }
      for (int fd : {c->client, c->up, c->udp_local, c->udp_remote}) {
        if (fd >= 0) {
          close(fd);
        }
      }
      return true;
    });
  }

  void Accept(int relay_id) {
    Relay& relay = relays_.at(relay_id);
    for (;;) {
      const int fd = accept(relay.listen_fd, nullptr, nullptr);
      if (fd < 0) {
        return;
      }
      SetNonBlocking(fd);
      auto conn = std::make_unique<Conn>();
      conn->relay_id = relay_id;
      conn->client = fd;
      conns_.push_back(std::move(conn));
    }
  }

  void ReadFrom(Conn& c, bool client) {
    Bytes& into = client ? c.from_client : c.from_up;
    uint8_t buf[16384];
    for (;;) {
      const ssize_t n = recv(client ? c.client : c.up, buf, sizeof(buf), 0);
      if (n > 0) {
        Append(into, base::span(buf).first(static_cast<size_t>(n)));
        continue;
      }
      if (n == 0 || (errno != EAGAIN && errno != EWOULDBLOCK)) {
        (client ? c.client_eof : c.up_eof) = true;
      }
      return;
    }
  }

  void WriteTo(Conn& c, bool client) {
    Bytes& out = client ? c.to_client : c.to_up;
    while (!out.empty()) {
      const ssize_t n = send(client ? c.client : c.up, out.data(), out.size(), 0);
      if (n <= 0) {
        if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
          c.state = Conn::State::kDead;
        }
        return;
      }
      Consume(out, static_cast<size_t>(n));
    }
  }

  void StartUpstream(Conn& c) {
    Relay& relay = relays_.at(c.relay_id);
    if (!relay.upstream_address) {
      relay.upstream_address = Resolve(relay.upstream.host, relay.upstream.port);
    }
    if (!relay.upstream_address) {
      c.Fail(4);  // host unreachable
      return;
    }
    c.upstream = relay.upstream;
    c.upstream_address = *relay.upstream_address;
    if (c.command == 3 && !c.upstream.CarriesUdp()) {
      c.Fail(7);  // command not supported: an HTTP proxy carries no UDP
      return;
    }
    c.up = socket(c.upstream_address.get()->sa_family, SOCK_STREAM, 0);
    if (c.up < 0) {
      c.Fail(1);
      return;
    }
    SetNonBlocking(c.up);
    if (connect(c.up, c.upstream_address.get(), c.upstream_address.length) != 0 &&
        errno != EINPROGRESS) {
      relay.upstream_address.reset();
      c.Fail(5);
      return;
    }
    c.state = Conn::State::kUpConnecting;
  }

  void OnUpConnected(Conn& c) {
    int error = 0;
    socklen_t len = sizeof(error);
    getsockopt(c.up, SOL_SOCKET, SO_ERROR, &error, &len);
    if (error) {
      relays_[c.relay_id].upstream_address.reset();
      c.Fail(5);
      return;
    }
    if (c.upstream.scheme == ProxySpec::Scheme::kSocks5) {
      const bool auth = !c.upstream.username.empty();
      c.to_up = {5, 1, static_cast<uint8_t>(auth ? 2 : 0)};
      c.state = Conn::State::kUpGreeting;
    } else {
      std::string request = base::StrCat(
          {"CONNECT ", HostPort(c.destination), " HTTP/1.1\r\nHost: ",
           HostPort(c.destination), "\r\n"});
      if (!c.upstream.username.empty()) {
        base::StrAppend(&request,
                        {"Proxy-Authorization: Basic ",
                         base::Base64Encode(c.upstream.username + ":" +
                                            c.upstream.password),
                         "\r\n"});
      }
      request += "\r\n";
      Append(c.to_up, request);
      c.state = Conn::State::kHttpConnect;
    }
  }

  void SendUpstreamRequest(Conn& c) {
    c.to_up = {5, c.command, 0};
    Append(c.to_up, c.destination);
    c.state = Conn::State::kUpRequest;
  }

  // Moves the connection along as far as the bytes it has allow.
  void Advance(Conn& c) {
    using S = Conn::State;
    switch (c.state) {
      case S::kGreeting: {
        if (c.from_client.size() < 2) {
          break;
        }
        const size_t n = 2u + c.from_client[1];
        if (c.from_client[0] != 5) {
          c.state = S::kDead;
          break;
        }
        if (c.from_client.size() < n) {
          break;
        }
        Consume(c.from_client, n);
        c.to_client = {5, 0};  // no password: only this machine reaches it
        c.state = S::kRequest;
        [[fallthrough]];
      }
      case S::kRequest: {
        if (c.from_client.size() < 4) {
          break;
        }
        const size_t addr_len =
            SocksAddressLength(base::span(c.from_client).subspan(3u));
        if (addr_len == SIZE_MAX) {
          c.Fail(8);
          break;
        }
        if (addr_len == 0) {
          break;
        }
        c.command = c.from_client[1];
        c.destination.assign(c.from_client.begin() + 3,
                             c.from_client.begin() + 3 + static_cast<ptrdiff_t>(addr_len));
        Consume(c.from_client, 3 + addr_len);
        if (c.command != 1 && c.command != 3) {
          c.Fail(7);
          break;
        }
        if (relays_.at(c.relay_id).held) {
          c.state = S::kHeld;
          break;
        }
        StartUpstream(c);
        break;
      }
      case S::kUpGreeting: {
        if (c.from_up.size() < 2) {
          break;
        }
        const uint8_t method = c.from_up[1];
        Consume(c.from_up, 2);
        if (method == 2) {
          const std::string& u = c.upstream.username;
          const std::string& p = c.upstream.password;
          c.to_up = {1, static_cast<uint8_t>(std::min<size_t>(u.size(), 255))};
          Append(c.to_up, std::string_view(u).substr(0, 255));
          c.to_up.push_back(static_cast<uint8_t>(std::min<size_t>(p.size(), 255)));
          Append(c.to_up, std::string_view(p).substr(0, 255));
          c.state = S::kUpAuth;
        } else if (method == 0) {
          SendUpstreamRequest(c);
        } else {
          c.Fail(1);
        }
        break;
      }
      case S::kUpAuth: {
        if (c.from_up.size() < 2) {
          break;
        }
        const bool ok = c.from_up[1] == 0;
        Consume(c.from_up, 2);
        if (!ok) {
          LOG(ERROR) << "proxy relay: the proxy refused the username/password";
          c.Fail(2);
          break;
        }
        SendUpstreamRequest(c);
        break;
      }
      case S::kUpRequest: {
        if (c.from_up.size() < 4) {
          break;
        }
        const size_t addr_len = SocksAddressLength(base::span(c.from_up).subspan(3u));
        if (addr_len == SIZE_MAX) {
          c.Fail(1);
          break;
        }
        if (addr_len == 0) {
          break;
        }
        const uint8_t rep = c.from_up[1];
        Bytes bound(c.from_up.begin() + 3,
                    c.from_up.begin() + 3 + static_cast<ptrdiff_t>(addr_len));
        Consume(c.from_up, 3 + addr_len);
        if (rep != 0) {
          c.Fail(rep);
          break;
        }
        if (c.command == 1) {
          c.to_client = Reply(0, std::nullopt);
          Append(c.to_client, c.from_up);  // anything already relayed
          c.from_up.clear();
          c.state = S::kPiping;
        } else {
          StartUdp(c, bound);
        }
        break;
      }
      case S::kHttpConnect: {
        static constexpr std::string_view kEnd = "\r\n\r\n";
        auto end = std::search(c.from_up.begin(), c.from_up.end(), kEnd.begin(),
                               kEnd.end());
        if (end == c.from_up.end()) {
          if (c.up_eof) {
            c.Fail(5);
          }
          break;
        }
        const std::string head(c.from_up.begin(), end);
        const bool ok = head.find(" 200") != std::string::npos &&
                        head.find(" 200") < head.find("\r\n");
        Consume(c.from_up, static_cast<size_t>(end - c.from_up.begin()) + kEnd.size());
        if (!ok) {
          LOG(ERROR) << "proxy relay: CONNECT refused: " << head.substr(0, head.find("\r\n"));
          c.Fail(5);
          break;
        }
        c.to_client = Reply(0, std::nullopt);
        Append(c.to_client, c.from_up);
        c.from_up.clear();
        c.state = S::kPiping;
        break;
      }
      case S::kPiping: {
        Append(c.to_up, c.from_client);
        c.from_client.clear();
        Append(c.to_client, c.from_up);
        c.from_up.clear();
        // One side has gone: close once the other has what was meant for it.
        if ((c.client_eof && c.to_up.empty()) || (c.up_eof && c.to_client.empty())) {
          c.state = S::kDead;
        }
        break;
      }
      case S::kUdp:
        c.from_client.clear();
        c.from_up.clear();
        if (c.client_eof || c.up_eof) {
          c.state = S::kDead;
        }
        break;
      case S::kClosing:
        if (c.to_client.empty() || c.client_eof) {
          c.state = S::kDead;
        }
        break;
      case S::kHeld:
      case S::kUpConnecting:
      case S::kDead:
        break;
    }
    if (c.state != S::kDead && c.client_eof && c.state != S::kPiping &&
        c.state != S::kClosing) {
      c.state = S::kDead;
    }
  }

  // UDP ASSOCIATE granted upstream: a local socket for the client, one facing
  // the upstream relay; datagrams (SOCKS5 UDP header included) pass through.
  void StartUdp(Conn& c, const Bytes& bound) {
    std::optional<Address> remote = FromSocksAddress(bound, c.upstream_address);
    if (!remote) {
      c.Fail(1);
      return;
    }
    c.udp_remote = socket(remote->get()->sa_family, SOCK_DGRAM, 0);
    c.udp_local = socket(AF_INET, SOCK_DGRAM, 0);
    if (c.udp_remote < 0 || c.udp_local < 0 ||
        connect(c.udp_remote, remote->get(), remote->length) != 0) {
      c.Fail(1);
      return;
    }
    sockaddr_in local = {};
    local.sin_family = AF_INET;
    local.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(c.udp_local, reinterpret_cast<sockaddr*>(&local), sizeof(local)) != 0) {
      c.Fail(1);
      return;
    }
    SetNonBlocking(c.udp_local);
    SetNonBlocking(c.udp_remote);
    Address bound_local;
    bound_local.length = sizeof(bound_local.storage);
    getsockname(c.udp_local, bound_local.get(), &bound_local.length);
    c.to_client = Reply(0, bound_local);
    c.state = Conn::State::kUdp;
  }

  void ForwardUdp(Conn& c, bool from_client) {
    uint8_t buf[65536];
    for (;;) {
      Address from;
      from.length = sizeof(from.storage);
      const ssize_t n = recvfrom(from_client ? c.udp_local : c.udp_remote, buf,
                                 sizeof(buf), 0, from.get(), &from.length);
      if (n <= 0) {
        return;
      }
      if (from_client) {
        c.udp_client = from;  // the WebRTC socket on this machine
        std::ignore = send(c.udp_remote, buf, static_cast<size_t>(n), 0);
      } else if (c.udp_client) {
        std::ignore = sendto(c.udp_local, buf, static_cast<size_t>(n), 0,
                             c.udp_client->get(), c.udp_client->length);
      }
    }
  }

  base::Lock lock_;
  std::vector<Command> pending_;
  int next_id_ = 0;
  int wake_read_ = -1;
  int wake_write_ = -1;
  // Only touched on the loop thread.
  std::map<int, Relay> relays_;
  std::vector<std::unique_ptr<Conn>> conns_;
};

}  // namespace

// static
std::unique_ptr<ProxyRelay> ProxyRelay::Start(const ProxySpec& upstream,
                                              bool held) {
  const int fd = socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0) {
    return nullptr;
  }
  int one = 1;
  setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
  sockaddr_in addr = {};
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  socklen_t len = sizeof(addr);
  if (bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 ||
      listen(fd, 128) != 0 ||
      getsockname(fd, reinterpret_cast<sockaddr*>(&addr), &len) != 0) {
    close(fd);
    return nullptr;
  }
  SetNonBlocking(fd);
  const int id = Loop::Get().AddRelay(fd, upstream, held);
  return base::WrapUnique(new ProxyRelay(id, ntohs(addr.sin_port)));
}

ProxyRelay::ProxyRelay(int id, uint16_t port) : id_(id), port_(port) {}

ProxyRelay::~ProxyRelay() {
  Loop::Get().RemoveRelay(id_);
}

void ProxyRelay::Release() {
  Loop::Get().ReleaseRelay(id_);
}

}  // namespace airframe

#include "airside/relay/mux.h"

#include <errno.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <utility>

namespace airside::relay {

namespace {

// Pings after this long without sending anything.
constexpr int64_t kPingMs = 20 * 1000;
// Stops reading local sockets while this much waits for the tunnel.
constexpr size_t kMaxTunnelBacklog = 1024 * 1024;
// Credits written bytes back in steps at least this big.
constexpr uint32_t kCreditStep = 32 * 1024;

#if defined(MSG_NOSIGNAL)
constexpr int kSendFlags = MSG_NOSIGNAL;
#else
constexpr int kSendFlags = 0;
#endif

bool WouldBlock() {
  return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR;
}

}  // namespace

int64_t NowMs() {
  timespec now = {};
  clock_gettime(CLOCK_MONOTONIC, &now);
  return static_cast<int64_t>(now.tv_sec) * 1000 + now.tv_nsec / 1000000;
}

bool PrepareSocket(int fd) {
  const int flags = fcntl(fd, F_GETFL);
  if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) {
    return false;
  }
  fcntl(fd, F_SETFD, FD_CLOEXEC);
#if defined(SO_NOSIGPIPE)
  const int one = 1;
  setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
  return true;
}

Mux::Mux(int fd,
         std::string send_key,
         std::string receive_key,
         OpenCallback on_open,
         std::string pending,
         std::unique_ptr<WebSocketCodec> websocket)
    : fd_(fd),
      sender_(std::move(send_key)),
      receiver_(std::move(receive_key)),
      on_open_(std::move(on_open)),
      websocket_(std::move(websocket)),
      in_(std::move(pending)) {
  last_received_ = last_sent_ = NowMs();
}

Mux::~Mux() {
  for (auto& [id, stream] : streams_) {
    if (stream.fd >= 0) {
      close(stream.fd);
    }
  }
  if (fd_ >= 0) {
    close(fd_);
  }
}

uint32_t Mux::Open(int fd,
                   uint8_t kind,
                   std::string_view info,
                   std::string initial) {
  const uint32_t id = next_id_++;
  Stream& stream = streams_[id];
  stream.fd = fd;
  ++stats_.streams_opened;
  std::string payload(1, static_cast<char>(kind));
  payload += info;
  Send(kOpen, id, payload);
  // What was read to route it goes first, within the window.
  std::string_view rest(initial);
  while (!rest.empty()) {
    const size_t n = std::min(rest.size(), kMaxPayload);
    Send(kData, id, rest.substr(0, n));
    stream.send_window -= static_cast<uint32_t>(n);
    rest.remove_prefix(n);
  }
  Flush();
  return id;
}

void Mux::Attach(uint32_t id, int fd) {
  auto it = streams_.find(id);
  if (it == streams_.end()) {
    close(fd);
    return;
  }
  it->second.fd = fd;
}

void Mux::Reset(uint32_t id) {
  if (streams_.contains(id)) {
    Send(kReset, id, {});
    Drop(id);
    Flush();
  }
}

void Mux::Fail(std::string why) {
  if (fd_ < 0) {
    return;
  }
  error_ = std::move(why);
  close(fd_);
  fd_ = -1;
  for (auto& [id, stream] : streams_) {
    if (stream.fd >= 0) {
      close(stream.fd);
    }
  }
  streams_.clear();
}

void Mux::Send(uint8_t type, uint32_t stream, std::string_view payload) {
  if (fd_ < 0) {
    return;
  }
  const size_t before = out_.size();
  if (websocket_) {
    std::string frame;
    sender_.Encode(type, stream, payload, frame);
    websocket_->Encode(frame, out_);
  } else {
    sender_.Encode(type, stream, payload, out_);
  }
  stats_.bytes_out += out_.size() - before;
}

void Mux::Flush() {
  while (fd_ >= 0 && !out_.empty()) {
    const ssize_t n = send(fd_, out_.data(), out_.size(), kSendFlags);
    if (n < 0) {
      if (!WouldBlock()) {
        Fail(std::string("tunnel write: ") + strerror(errno));
      }
      return;
    }
    out_.erase(0, static_cast<size_t>(n));
    last_sent_ = NowMs();
  }
}

void Mux::AddFds(std::vector<pollfd>& fds) {
  polled_.clear();
  if (fd_ < 0) {
    return;
  }
  pollfd tunnel = {};
  tunnel.fd = fd_;
  tunnel.events = POLLIN;
  if (!out_.empty()) {
    tunnel.events |= POLLOUT;
  }
  fds.push_back(tunnel);
  polled_.push_back(0);
  for (const auto& [id, stream] : streams_) {
    if (stream.fd < 0) {
      continue;
    }
    pollfd p = {};
    p.fd = stream.fd;
    if (!stream.read_eof && stream.send_window > 0 &&
        out_.size() < kMaxTunnelBacklog) {
      p.events |= POLLIN;
    }
    if (!stream.out.empty()) {
      p.events |= POLLOUT;
    }
    if (p.events == 0) {
      continue;
    }
    fds.push_back(p);
    polled_.push_back(id);
  }
}

void Mux::Process(std::span<const pollfd> fds) {
  for (size_t i = 0; i < fds.size() && i < polled_.size(); ++i) {
    const pollfd& p = fds[i];
    if (p.revents == 0) {
      continue;
    }
    if (polled_[i] == 0) {
      if (p.revents & POLLOUT) {
        Flush();
      }
      if (p.revents & (POLLIN | POLLHUP | POLLERR)) {
        ReadTunnel();
      }
      if (fd_ < 0) {
        return;
      }
      continue;
    }
    const uint32_t id = polled_[i];
    auto it = streams_.find(id);
    if (it == streams_.end() || it->second.fd != p.fd) {
      continue;
    }
    if (p.revents & POLLOUT) {
      WriteStream(id, it->second);
    }
    it = streams_.find(id);
    if (it != streams_.end() && (p.revents & (POLLIN | POLLHUP | POLLERR))) {
      ReadStream(id, it->second);
    }
  }
  Flush();
}

void Mux::Tick(int64_t now_ms, int64_t dead_ms) {
  if (fd_ < 0) {
    return;
  }
  if (now_ms - last_received_ > dead_ms) {
    Fail("the other side stopped answering");
    return;
  }
  if (now_ms - last_sent_ > kPingMs) {
    std::string payload;
    AppendU32(payload, 0);
    AppendU32(payload, static_cast<uint32_t>(now_ms));
    Send(kPing, 0, payload);
    Flush();
    last_sent_ = now_ms;  // even if the kernel holds it
  }
}

void Mux::ReadTunnel() {
  std::array<char, 64 * 1024> buffer;
  while (fd_ >= 0) {
    const ssize_t n = recv(fd_, buffer.data(), buffer.size(), 0);
    if (n == 0) {
      Fail("the other side closed the tunnel");
      return;
    }
    if (n < 0) {
      if (!WouldBlock()) {
        Fail(std::string("tunnel read: ") + strerror(errno));
      }
      break;
    }
    const std::string_view got(buffer.data(), static_cast<size_t>(n));
    if (websocket_) {
      std::string reply;
      const WebSocketCodec::Result result =
          websocket_->Decode(got, in_, reply);
      out_ += reply;
      if (result != WebSocketCodec::Result::kOk) {
        Flush();
        Fail(result == WebSocketCodec::Result::kClosed
                 ? "the other side closed the tunnel"
                 : "the tunnel's WebSocket broke");
        return;
      }
    } else {
      in_.append(got);
    }
    stats_.bytes_in += static_cast<uint64_t>(n);
    last_received_ = NowMs();
    if (static_cast<size_t>(n) < buffer.size()) {
      break;
    }
  }
  Frame frame;
  while (fd_ >= 0) {
    const FrameCoder::Result result = receiver_.Decode(in_, frame);
    if (result == FrameCoder::Result::kNeedMore) {
      break;
    }
    if (result == FrameCoder::Result::kBad) {
      Fail("a frame failed its check");
      return;
    }
    OnFrame(frame);
  }
}

void Mux::OnFrame(const Frame& frame) {
  if (frame.type == kPing) {
    Send(kPong, 0, frame.payload);
    return;
  }
  if (frame.type == kPong) {
    return;
  }
  if (frame.type == kOpen) {
    if (frame.payload.empty() || streams_.contains(frame.stream)) {
      Fail("a bad open");
      return;
    }
    streams_[frame.stream];
    ++stats_.streams_opened;
    on_open_(*this, frame.stream, static_cast<uint8_t>(frame.payload[0]),
             std::string_view(frame.payload).substr(1));
    return;
  }
  auto it = streams_.find(frame.stream);
  if (it == streams_.end()) {
    return;  // gone here already
  }
  Stream& stream = it->second;
  switch (frame.type) {
    case kData:
      if (frame.payload.size() > stream.receive_window || stream.remote_fin) {
        Reset(frame.stream);
        return;
      }
      stream.receive_window -= static_cast<uint32_t>(frame.payload.size());
      stream.out += frame.payload;
      WriteStream(frame.stream, stream);
      return;
    case kWindowUpdate:
      if (frame.payload.size() == 4) {
        stream.send_window += ReadU32(frame.payload, 0);
      }
      return;
    case kFin:
      stream.remote_fin = true;
      WriteStream(frame.stream, stream);
      return;
    case kReset:
      Drop(frame.stream);
      return;
    default:
      return;
  }
}

void Mux::ReadStream(uint32_t id, Stream& stream) {
  if (stream.read_eof || stream.fd < 0) {
    return;
  }
  std::array<char, kMaxPayload> buffer;
  const size_t want = std::min<size_t>(buffer.size(), stream.send_window);
  if (want == 0) {
    return;
  }
  const ssize_t n = recv(stream.fd, buffer.data(), want, 0);
  if (n < 0) {
    if (!WouldBlock()) {
      Reset(id);
    }
    return;
  }
  if (n == 0) {
    stream.read_eof = true;
    Send(kFin, id, {});
    MaybeFinish(id);
    return;
  }
  stream.send_window -= static_cast<uint32_t>(n);
  Send(kData, id, std::string_view(buffer.data(), static_cast<size_t>(n)));
}

void Mux::WriteStream(uint32_t id, Stream& stream) {
  if (stream.fd < 0) {
    return;  // not attached yet
  }
  while (!stream.out.empty()) {
    const ssize_t n =
        send(stream.fd, stream.out.data(), stream.out.size(), kSendFlags);
    if (n < 0) {
      if (!WouldBlock()) {
        Reset(id);
        return;
      }
      break;
    }
    stream.out.erase(0, static_cast<size_t>(n));
    stream.to_credit += static_cast<uint32_t>(n);
  }
  if (stream.to_credit >= kCreditStep ||
      (stream.out.empty() && stream.to_credit > 0)) {
    std::string payload;
    AppendU32(payload, stream.to_credit);
    stream.receive_window += stream.to_credit;
    stream.to_credit = 0;
    Send(kWindowUpdate, id, payload);
  }
  if (stream.out.empty() && stream.remote_fin && !stream.write_shut) {
    stream.write_shut = true;
    shutdown(stream.fd, SHUT_WR);
  }
  MaybeFinish(id);
}

bool Mux::MaybeFinish(uint32_t id) {
  auto it = streams_.find(id);
  if (it == streams_.end()) {
    return true;
  }
  const Stream& stream = it->second;
  if (stream.read_eof && stream.remote_fin && stream.out.empty()) {
    Drop(id);
    return true;
  }
  return false;
}

void Mux::Drop(uint32_t id) {
  auto it = streams_.find(id);
  if (it == streams_.end()) {
    return;
  }
  if (it->second.fd >= 0) {
    close(it->second.fd);
  }
  streams_.erase(it);
}

}  // namespace airside::relay

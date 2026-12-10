#ifndef AIRSIDE_RELAY_MUX_H_
#define AIRSIDE_RELAY_MUX_H_

#include <poll.h>
#include <stdint.h>

#include <functional>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "airside/relay/protocol.h"
#include "airside/relay/websocket.h"

namespace airside::relay {

// Milliseconds on a clock that only goes forward.
int64_t NowMs();
// O_NONBLOCK, and no SIGPIPE when the other end is gone.
bool PrepareSocket(int fd);

// Both ends of a tunnel (protocol.h) after the handshake: many streams over
// one connection, each tied to a local socket whose bytes it carries. Not
// thread-safe; it runs in its owner's poll() loop: AddFds() before poll,
// Process() after it.
class Mux {
 public:
  // The other side opened stream `id` (the relay: a browser came): it
  // calls Attach() with a socket for it, or Reset().
  using OpenCallback = std::function<
      void(Mux& mux, uint32_t id, uint8_t kind, std::string_view info)>;

  struct Stats {
    uint64_t bytes_in = 0;   // from the tunnel, frames included
    uint64_t bytes_out = 0;  // to the tunnel
    uint64_t streams_opened = 0;
  };

  // Takes `fd`, the tunnel, which must be nonblocking. `pending` is what
  // was read past the handshake. With `websocket` the tunnel's bytes go in
  // its messages (websocket.h), and it has what came of a frame already.
  Mux(int fd,
      std::string send_key,
      std::string receive_key,
      OpenCallback on_open,
      std::string pending = std::string(),
      std::unique_ptr<WebSocketCodec> websocket = nullptr);
  Mux(const Mux&) = delete;
  Mux& operator=(const Mux&) = delete;
  // Closes the tunnel and every stream's socket.
  ~Mux();

  // The relay: a new stream for local socket `fd` (taken), whose first
  // bytes, read already, are `initial`.
  uint32_t Open(int fd,
                uint8_t kind,
                std::string_view info,
                std::string initial);
  // The Mac: stream `id`'s socket (taken).
  void Attach(uint32_t id, int fd);
  void Reset(uint32_t id);

  void AddFds(std::vector<pollfd>& fds);
  // `fds`: what AddFds() added, as poll() left them.
  void Process(std::span<const pollfd> fds);
  // Pings when the tunnel has been quiet for a while; ends it when nothing
  // came from the other side for `dead_ms`.
  void Tick(int64_t now_ms, int64_t dead_ms);

  bool closed() const { return fd_ < 0; }
  const std::string& error() const { return error_; }
  size_t stream_count() const { return streams_.size(); }
  const Stats& stats() const { return stats_; }

 private:
  struct Stream {
    int fd = -1;
    // To the local socket, not written yet.
    std::string out;
    // Bytes this side may still send.
    uint32_t send_window = kWindow;
    // Bytes the other side may still send.
    uint32_t receive_window = kWindow;
    // Written to the local socket and not credited back yet.
    uint32_t to_credit = 0;
    bool read_eof = false;    // the local socket ended (kFin sent)
    bool remote_fin = false;  // the other side ended
    bool write_shut = false;  // so the local socket's peer saw the end
  };

  void Fail(std::string why);
  void Send(uint8_t type, uint32_t stream, std::string_view payload);
  void Flush();
  void ReadTunnel();
  void OnFrame(const Frame& frame);
  void ReadStream(uint32_t id, Stream& stream);
  void WriteStream(uint32_t id, Stream& stream);
  // Closes it if both ends are done; true if it did.
  bool MaybeFinish(uint32_t id);
  void Drop(uint32_t id);

  int fd_;
  std::string error_;
  FrameCoder sender_;
  FrameCoder receiver_;
  const OpenCallback on_open_;
  std::unique_ptr<WebSocketCodec> websocket_;
  std::string in_;
  std::string out_;
  std::map<uint32_t, Stream> streams_;
  uint32_t next_id_ = 1;
  // What AddFds() added, in order: 0 for the tunnel, else a stream.
  std::vector<uint32_t> polled_;
  int64_t last_received_ = 0;
  int64_t last_sent_ = 0;
  Stats stats_;
};

}  // namespace airside::relay

#endif  // AIRSIDE_RELAY_MUX_H_

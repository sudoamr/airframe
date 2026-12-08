// airside-tailscale: the server's own tailnet device (docs/architecture.md,
// "Remote: Tailscale"), on libtailscale. The server is to start it while
// Tailscale is on (parked: nothing starts it yet) and talk to it over a
// datagram socket on fd 3:
//
//   server -> node  the auth key, if --auth-key: one message, its bytes
//   node -> server  "ready <LocalAPI address> <LocalAPI credential>"
//                   "conn <remote IP>", with the connection's fd attached:
//                   one TCP connection to port 443 of the device, as it
//                   came (TLS and who may come in are the server's)
//                   "error <message>", and it exits
//
// Everything else (state, the sign-in link, WhoIs, certificates, sign out,
// rename) is the device's LocalAPI, which the server calls itself. The node
// exits when fd 3 closes (the server went away).
//
// Its own process, not the engine's: Go's runtime starts threads when its
// image loads, and the engine's image is also every renderer's and the
// zygote's (script/build-libtailscale). Plain C++ and POSIX.
//
//   airside-tailscale --dir=<state> --hostname=<name> [--control-url=<url>]
//                    [--auth-key]
//
// tsnet's log goes to stderr, which the server points at a file.

#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <unistd.h>

#include <array>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#if defined(__linux__)
#include <sys/prctl.h>
#endif

#include "tailscale.h"

namespace {

constexpr int kControlFd = 3;
void Send(std::string_view message, int fd = -1) {
  iovec iov = {const_cast<char*>(message.data()), message.size()};
  msghdr msg = {};
  msg.msg_iov = &iov;
  msg.msg_iovlen = 1;
  alignas(cmsghdr) std::array<char, CMSG_SPACE(sizeof(int))> control = {};
  if (fd >= 0) {
    msg.msg_control = control.data();
    msg.msg_controllen = control.size();
    cmsghdr* header = CMSG_FIRSTHDR(&msg);
    header->cmsg_level = SOL_SOCKET;
    header->cmsg_type = SCM_RIGHTS;
    header->cmsg_len = CMSG_LEN(sizeof(int));
#pragma clang unsafe_buffer_usage begin
    memcpy(CMSG_DATA(header), &fd, sizeof(int));
#pragma clang unsafe_buffer_usage end
  }
  while (sendmsg(kControlFd, &msg, 0) < 0 && errno == EINTR) {
  }
}

std::string ErrorMessage(tailscale sd) {
  std::array<char, 512> buffer = {};
  tailscale_errmsg(sd, buffer.data(), buffer.size());
  return std::string(buffer.data());
}

[[noreturn]] void Fail(std::string_view what, tailscale sd) {
  Send("error " + std::string(what) + ": " + ErrorMessage(sd));
  _exit(1);
}

// "--name=value" -> value, or `fallback`.
std::string Flag(std::span<const std::string> args,
                 std::string_view name,
                 std::string fallback = "") {
  const std::string prefix = "--" + std::string(name) + "=";
  for (const std::string& arg : args) {
    if (arg.starts_with(prefix)) {
      return arg.substr(prefix.size());
    }
  }
  return fallback;
}

bool HasFlag(std::span<const std::string> args, std::string_view name) {
  for (const std::string& arg : args) {
    if (arg == "--" + std::string(name)) {
      return true;
    }
  }
  return false;
}

// The auth key: the first message on fd 3.
std::string ReadAuthKey() {
  std::array<char, 1024> buffer = {};
  ssize_t n;
  while ((n = recv(kControlFd, buffer.data(), buffer.size(), 0)) < 0 &&
         errno == EINTR) {
  }
  return n > 0 ? std::string(buffer.data(), static_cast<size_t>(n))
               : std::string();
}

}  // namespace

int main(int argc, char** argv) {
  std::vector<std::string> args;
#pragma clang unsafe_buffer_usage begin
  for (int i = 1; i < argc; ++i) {
    args.emplace_back(argv[i]);
  }
#pragma clang unsafe_buffer_usage end
  struct stat control;
  if (fstat(kControlFd, &control) != 0 || !S_ISSOCK(control.st_mode)) {
    static constexpr char kUsage[] =
        "airside-tailscale is started by the airside server.\n";
    (void)!write(2, kUsage, sizeof(kUsage) - 1);
    return 64;
  }
  signal(SIGPIPE, SIG_IGN);
#if defined(__linux__)
  prctl(PR_SET_PDEATHSIG, SIGTERM);
#endif

  const std::string dir = Flag(args, "dir");
  const std::string hostname = Flag(args, "hostname");
  const std::string control_url = Flag(args, "control-url");
  const std::string auth_key = HasFlag(args, "auth-key") ? ReadAuthKey() : "";

  const tailscale sd = tailscale_new();
  if (tailscale_set_dir(sd, dir.c_str()) != 0) {
    Fail("dir", sd);
  }
  if (!hostname.empty() && tailscale_set_hostname(sd, hostname.c_str()) != 0) {
    Fail("hostname", sd);
  }
  if (!control_url.empty() &&
      tailscale_set_control_url(sd, control_url.c_str()) != 0) {
    Fail("control URL", sd);
  }
  if (!auth_key.empty() && tailscale_set_authkey(sd, auth_key.c_str()) != 0) {
    Fail("auth key", sd);
  }
  // tsnet's own log (it writes a few lines to stderr itself, too).
  tailscale_set_logfd(sd, STDERR_FILENO);

  if (tailscale_start(sd) != 0) {
    Fail("start", sd);
  }
  std::array<char, 256> address = {};
  std::array<char, 33> proxy_credential = {};
  std::array<char, 33> local_credential = {};
  if (tailscale_loopback(sd, address.data(), address.size(),
                         proxy_credential.data(),
                         local_credential.data()) != 0) {
    Fail("LocalAPI", sd);
  }
  tailscale_listener listener;
  if (tailscale_listen(sd, "tcp", ":443", &listener) != 0) {
    Fail("listen", sd);
  }
  Send("ready " + std::string(address.data()) + " " +
       std::string(local_credential.data()));

  while (true) {
    std::array<pollfd, 2> fds = {{{kControlFd, POLLIN, 0},
                                  {listener, POLLIN, 0}}};
    if (poll(fds.data(), fds.size(), -1) < 0) {
      if (errno == EINTR) {
        continue;
      }
      break;
    }
    if (fds[0].revents) {
      // The server went away (or wrote, which it doesn't after the key).
      std::array<char, 64> buffer;
      if (recv(kControlFd, buffer.data(), buffer.size(), MSG_DONTWAIT) <= 0 &&
          errno != EAGAIN && errno != EINTR) {
        break;
      }
    }
    if (fds[1].revents & (POLLERR | POLLHUP | POLLNVAL)) {
      Fail("listener", sd);
    }
    if (fds[1].revents & POLLIN) {
      tailscale_conn conn;
      if (tailscale_accept(listener, &conn) != 0) {
        continue;
      }
      std::array<char, 64> remote = {};
      tailscale_getremoteaddr(listener, conn, remote.data(), remote.size());
      Send("conn " + std::string(remote.data()), conn);
      close(conn);
    }
  }
  close(listener);
  tailscale_close(sd);
  return 0;
}

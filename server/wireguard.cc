#include "airside/server/wireguard.h"

#include <poll.h>
#include <unistd.h>

#include <array>
#include <utility>
#include <vector>

#include "base/base_paths.h"
#include "base/files/file_util.h"
#include "base/functional/bind.h"
#include "base/path_service.h"
#include "base/process/kill.h"
#include "base/process/launch.h"
#include "base/task/thread_pool.h"
#include "airside/server/proxy_url.h"

namespace airside::server {

WireGuard::WireGuard() = default;

// Runs on a worker: the peer endpoint may need a DNS lookup.
std::unique_ptr<WireGuard> WireGuard::Start(const std::string& path) {
  auto tunnel = std::make_unique<WireGuard>();
  base::FilePath dir;
  base::ScopedFD input, reader, output;
  if (!base::PathService::Get(base::DIR_EXE, &dir) ||
      !base::CreatePipe(&input, &tunnel->lifetime_) ||
      !base::CreatePipe(&reader, &output)) {
    return nullptr;
  }
  base::LaunchOptions options;
  options.fds_to_remap.emplace_back(input.get(), STDIN_FILENO);
  options.fds_to_remap.emplace_back(output.get(), STDOUT_FILENO);
  tunnel->process_ = base::LaunchProcess(
      std::vector<std::string>{dir.Append("airside-wireguard").value(), path},
      options);
  output.reset();
  if (!tunnel->process_.IsValid()) {
    return nullptr;
  }
  // The helper writes one short URL atomically after binding its port.
  pollfd ready{reader.get(), POLLIN, 0};
  if (poll(&ready, 1, 15000) != 1) {
    return nullptr;
  }
  std::array<char, 256> buffer;
  const ssize_t n = read(reader.get(), buffer.data(), buffer.size());
  if (n <= 0) {
    return nullptr;
  }
  tunnel->proxy_.assign(buffer.data(), n);
  auto url = ProxyUrl::Parse(tunnel->proxy_);
  if (!url || !url->socks || url->host != "127.0.0.1" || url->password.empty()) {
    return nullptr;
  }
  return tunnel;
}

WireGuard::~WireGuard() {
  lifetime_.reset();  // EOF on the helper's stdin, even on server exit.
  if (process_.IsValid()) {
    base::ThreadPool::PostTask(
        FROM_HERE, {base::MayBlock()},
        base::BindOnce(&base::EnsureProcessTerminated, std::move(process_)));
  }
}

}  // namespace airside::server

#ifndef AIRSIDE_SERVER_WIREGUARD_H_
#define AIRSIDE_SERVER_WIREGUARD_H_

#include <memory>
#include <string>

#include "base/files/scoped_file.h"
#include "base/process/process.h"

namespace airside::server {

// A profile owns its helper. Only the path is durable; the authenticated
// loopback listener and its password are new on each launch.
class WireGuard {
 public:
  static std::unique_ptr<WireGuard> Start(const std::string& path);
  WireGuard();
  ~WireGuard();
  const std::string& proxy() const { return proxy_; }

 private:
  base::Process process_;
  base::ScopedFD lifetime_;
  std::string proxy_;
};

}  // namespace airside::server
#endif  // AIRSIDE_SERVER_WIREGUARD_H_

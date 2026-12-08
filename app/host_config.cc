#include "airside/app/host_config.h"

#include "base/no_destructor.h"

namespace airframe {

namespace {

HostConfig& Config() {
  static base::NoDestructor<HostConfig> config;
  return *config;
}

std::string OrEmpty(const char* s) {
  return s ? std::string(s) : std::string();
}

}  // namespace

void SetHostConfig(const airframe_config_t* config,
                   const airframe_runtime_t* runtime) {
  HostConfig& host = Config();
  if (config) {
    host.home = base::FilePath(OrEmpty(config->home));
    host.log_file = base::FilePath(OrEmpty(config->log_file));
    host.safe_storage_password = OrEmpty(config->safe_storage_password);
  }
  if (runtime) {
    host.runtime = *runtime;
  }
}

const HostConfig& GetHostConfig() {
  return Config();
}

}  // namespace airframe

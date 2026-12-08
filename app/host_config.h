#ifndef AIRSIDE_APP_HOST_CONFIG_H_
#define AIRSIDE_APP_HOST_CONFIG_H_

#include <string>

#include "base/files/file_path.h"
#include "airside/public/airframe.h"

namespace airframe {

// What the host gave airframe_main (public/airframe.h), in the browser process.
// Set once before anything else runs, read-only after. Empty: the default.
// Child processes get none (their host passes NULL); the browser hands them
// the home and log file as switches (common/switches.h).
struct HostConfig {
  base::FilePath home;
  base::FilePath log_file;
  std::string safe_storage_password;
  airframe_runtime_t runtime = {};
};

void SetHostConfig(const airframe_config_t* config,
                   const airframe_runtime_t* runtime);
const HostConfig& GetHostConfig();

}  // namespace airframe

#endif  // AIRSIDE_APP_HOST_CONFIG_H_

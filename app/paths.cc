#include "airside/app/paths.h"

#include <memory>
#include <optional>
#include <string>

#include "base/command_line.h"
#include "base/environment.h"
#include "airside/app/host_config.h"
#include "airside/common/switches.h"

namespace airframe {

base::FilePath GetHomeDir() {
  if (const base::FilePath& home = GetHostConfig().home; !home.empty()) {
    return home;
  }
  const base::CommandLine& cmd = *base::CommandLine::ForCurrentProcess();
  if (cmd.HasSwitch(switches::kHome)) {
    return cmd.GetSwitchValuePath(switches::kHome);
  }
  std::unique_ptr<base::Environment> env = base::Environment::Create();
  if (std::optional<std::string> home = env->GetVar("AIRSIDE_HOME");
      home && !home->empty()) {
    return base::FilePath(*home);
  }
  return GetDefaultHomeDir();
}

base::FilePath GetLogFile() {
  if (const base::FilePath& file = GetHostConfig().log_file; !file.empty()) {
    return file;
  }
  const base::CommandLine& cmd = *base::CommandLine::ForCurrentProcess();
  if (cmd.HasSwitch(switches::kLogFile)) {
    return cmd.GetSwitchValuePath(switches::kLogFile);
  }
  return GetHomeDir().Append("server.log");
}

}  // namespace airframe

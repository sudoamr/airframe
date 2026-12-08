// `airside server run` on a Mac: loads "Airframe" (the lib, with the
// server compiled in: server/BUILD.gn) from the bundle and runs
// airside_server_main in this process. Nothing else in the airside command
// loads it.

#include <dlfcn.h>
#include <stdlib.h>

#include <string>
#include <vector>

#include "base/allocator/early_zone_registration_apple.h"
#include "airside/cli/commands.h"
#include "airside/cli/system.h"

namespace airside::cli {

int RunEngine(const std::vector<std::string>& args) {
  // PartitionAlloc's malloc zone, before any thread exists (the framework
  // brings PartitionAlloc; see app/main_mac.cc).
  partition_alloc::EarlyMallocZoneRegistration();

  // <App>.app/Contents/MacOS/airside ->
  // <App>.app/Contents/Frameworks/<FW>.framework/<FW>
  const std::string exe = ExePath();
  const std::string framework = Dirname(Dirname(exe)) +
                                "/Frameworks/" AIRFRAME_FRAMEWORK_NAME
                                ".framework/" AIRFRAME_FRAMEWORK_NAME;
  void* library = dlopen(framework.c_str(), RTLD_LAZY | RTLD_LOCAL | RTLD_FIRST);
  if (!library) {
    Err("airside: can't load " + framework + ": " + dlerror() + "\n");
    return 1;
  }
  using ServerMain = int (*)(int, const char**);
  const auto server_main =
      reinterpret_cast<ServerMain>(dlsym(library, "airside_server_main"));
  if (!server_main) {
    Err(std::string("airside: ") + dlerror() + "\n");
    return 1;
  }
  // The engine's command line: this program, then the flags given.
  std::vector<const char*> argv = {exe.c_str()};
  for (const std::string& arg : args) {
    argv.push_back(arg.c_str());
  }
  argv.push_back(nullptr);
  // exit(), not return, so main stays in stack traces.
  exit(server_main(static_cast<int>(argv.size() - 1), argv.data()));
}

}  // namespace airside::cli

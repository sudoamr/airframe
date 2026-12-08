// `airside server run` on Linux: becomes airside-engine (app/main_linux.cc),
// the lib and the server in one executable beside this one. Exec rather
// than dlopen: Chromium's allocator shim replaces malloc for the whole
// process, which a library loaded later can't do, and child processes
// (zygote, renderers, GPU) start again from the engine's own binary.

#include <errno.h>
#include <string.h>

#include <string>
#include <vector>

#include "airside/cli/commands.h"
#include "airside/cli/system.h"

namespace airside::cli {

int RunEngine(const std::vector<std::string>& args) {
  const std::string engine = Dirname(ExePath()) + "/airside-engine";
  std::vector<std::string> argv = {engine};
  argv.insert(argv.end(), args.begin(), args.end());
  Exec(argv);
  Err("airside: can't run " + engine + ": " + std::to_string(errno) + "\n");
  return 1;
}

}  // namespace airside::cli

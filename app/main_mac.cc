// The tiny executable of the framework's helper apps (renderer, GPU, ...).
// It loads "Airframe" (the library) and calls airframe_main()
// (public/airframe.h). It must not depend on //base: the framework carries its
// own copy. Airside Server.app's own executable is `airside` (cli/main.cc), which
// loads it the same way for `airside server run` (cli/engine_mac.cc).

#include <dlfcn.h>
#include <errno.h>
#include <libgen.h>
#include <mach-o/dyld.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <memory>

#include "base/allocator/early_zone_registration_apple.h"
#include "base/compiler_specific.h"

#include "airside/public/airframe.h"

#include "sandbox/mac/seatbelt_exec.h"

namespace {

using AirframeMainPtr = decltype(&airframe_main);

void* Symbol(void* library, const char* name) {
  void* symbol = dlsym(library, name);
  if (!symbol) {
    UNSAFE_TODO(fprintf(stderr, "dlsym %s: %s\n", name, dlerror()));
    abort();
  }
  return symbol;
}

}  // namespace

int main(int argc, const char* argv[]) {
  partition_alloc::EarlyMallocZoneRegistration();

  uint32_t exec_path_size = 0;
  if (_NSGetExecutablePath(nullptr, &exec_path_size) != -1) {
    fprintf(stderr, "_NSGetExecutablePath: get length failed\n");
    abort();
  }
  std::unique_ptr<char[]> exec_path(new char[exec_path_size]);
  if (_NSGetExecutablePath(exec_path.get(), &exec_path_size) != 0) {
    fprintf(stderr, "_NSGetExecutablePath: get path failed\n");
    abort();
  }

  sandbox::SeatbeltExecServer::CreateFromArgumentsResult seatbelt =
      sandbox::SeatbeltExecServer::CreateFromArguments(
          exec_path.get(), argc, const_cast<char**>(argv));
  if (seatbelt.sandbox_required) {
    if (!seatbelt.server || !seatbelt.server->InitializeSandbox()) {
      fprintf(stderr, "airframe: failed to initialize the sandbox\n");
      abort();
    }
  }
  // Helpers live in the framework's versioned directory:
  // <Framework>.framework/Versions/A/Helpers/<Helper>.app/Contents/MacOS/
  const char rel_path[] = "../../../../" AIRFRAME_FRAMEWORK_NAME;

  const char* parent_dir = dirname(exec_path.get());
  if (!parent_dir) {
    UNSAFE_TODO(fprintf(stderr, "dirname %s: %s\n", exec_path.get(),
                        strerror(errno)));
    abort();
  }
  const size_t size = UNSAFE_TODO(strlen(parent_dir)) +
                      UNSAFE_TODO(strlen(rel_path)) + 2;
  std::unique_ptr<char[]> framework_path(new char[size]);
  UNSAFE_TODO(snprintf(framework_path.get(), size, "%s/%s", parent_dir,
                       rel_path));

  void* library =
      dlopen(framework_path.get(), RTLD_LAZY | RTLD_LOCAL | RTLD_FIRST);
  if (!library) {
    UNSAFE_TODO(fprintf(stderr, "dlopen %s: %s\n", framework_path.get(),
                        dlerror()));
    abort();
  }
  // exit(), don't return, so main stays in stack traces. No config or
  // runtime: a helper inherits what it needs on its command line.
  const auto airframe_main_ptr =
      reinterpret_cast<AirframeMainPtr>(Symbol(library, "airframe_main"));
  exit(airframe_main_ptr(argc, argv, nullptr, nullptr));
}

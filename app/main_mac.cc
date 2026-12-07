// The tiny executable of Tewaza Server.app and of its helper apps. It loads
// "Tewaza Framework" (the library) and calls tewaza_main() (public/tewaza.h).
// It must not depend on //base: the framework carries its own copy.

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

#include "tewaza/public/tewaza.h"

#if defined(HELPER_EXECUTABLE)
#include "sandbox/mac/seatbelt_exec.h"  // nogncheck
#endif

namespace {

using TewazaMainPtr = decltype(&tewaza_main);

void* Symbol(void* library, const char* name) {
  void* symbol = dlsym(library, name);
  if (!symbol) {
    UNSAFE_TODO(fprintf(stderr, "dlsym %s: %s\n", name, dlerror()));
    abort();
  }
  return symbol;
}

#if !defined(HELPER_EXECUTABLE)
// TODO(split): Tewaza Server is today's server, still answered by the
// lib's Engine (legacy/legacy_server.h); started once the engine is up.
using LegacyServerStartPtr = void (*)(tewaza_app_t*);
LegacyServerStartPtr g_legacy_server_start = nullptr;

void OnReady(void* userdata, tewaza_app_t* app) {
  g_legacy_server_start(app);
}
#endif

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

#if defined(HELPER_EXECUTABLE)
  sandbox::SeatbeltExecServer::CreateFromArgumentsResult seatbelt =
      sandbox::SeatbeltExecServer::CreateFromArguments(
          exec_path.get(), argc, const_cast<char**>(argv));
  if (seatbelt.sandbox_required) {
    if (!seatbelt.server || !seatbelt.server->InitializeSandbox()) {
      fprintf(stderr, "tewaza: failed to initialize the sandbox\n");
      abort();
    }
  }
  // Helpers live in the framework's versioned directory:
  // <Framework>.framework/Versions/A/Helpers/<Helper>.app/Contents/MacOS/
  const char rel_path[] = "../../../../" TEWAZA_FRAMEWORK_NAME;
#else
  const char rel_path[] = "../Frameworks/" TEWAZA_FRAMEWORK_NAME
                          ".framework/" TEWAZA_FRAMEWORK_NAME;
#endif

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
  const auto tewaza_main_ptr =
      reinterpret_cast<TewazaMainPtr>(Symbol(library, "tewaza_main"));
  // exit(), don't return, so main stays in stack traces.
#if defined(HELPER_EXECUTABLE)
  // A helper (renderer, GPU, ...): no config or runtime.
  exit(tewaza_main_ptr(argc, argv, nullptr, nullptr));
#else
  g_legacy_server_start = reinterpret_cast<LegacyServerStartPtr>(
      Symbol(library, "tewaza_legacy_server_start"));
  tewaza_runtime_t runtime = {};
  runtime.ready = OnReady;
  exit(tewaza_main_ptr(argc, argv, /*config=*/nullptr, &runtime));
#endif
}

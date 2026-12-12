#ifdef UNSAFE_BUFFERS_BUILD
// C-style string code, like the Win32 it stands in for.
#pragma allow_unsafe_buffers
#endif

#include "airside/text/dwritecore.h"

#include <dlfcn.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <string>

namespace airside::win_text {

namespace {

pthread_once_t g_once = PTHREAD_ONCE_INIT;
CreateFactoryFn g_create_factory = nullptr;

std::string LibraryPath() {
  if (const char* path = getenv("AIRSIDE_DWRITECORE"); path && *path) {
    return path;
  }
  char exe[PATH_MAX];
  ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
  if (n <= 0) {
    return "libdwritecore.so";
  }
  exe[n] = '\0';
  std::string dir(exe);
  dir.resize(dir.rfind('/') + 1);
  return dir + "libdwritecore.so";
}

void Load() {
  // No fontconfig: the fonts are ours (win_text.cc), not this machine's.
  setenv("DWRITECORE_SYSTEM_FONTS", "0", /*overwrite=*/1);
  const std::string path = LibraryPath();
  void* lib = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
  if (!lib) {
    fprintf(stderr, "airside_win_text: %s\n", dlerror());
    return;
  }
  // The shim loads DWriteCore's implementation on first use; do it now,
  // while files can still be opened.
  using LoadErrorFn = const char* (*)();
  auto load_error =
      reinterpret_cast<LoadErrorFn>(dlsym(lib, "DWriteCoreShimGetLastLoadError"));
  if (load_error) {
    if (const char* error = load_error()) {
      fprintf(stderr, "airside_win_text: %s\n", error);
      return;
    }
  }
  g_create_factory =
      reinterpret_cast<CreateFactoryFn>(dlsym(lib, "DWriteCoreCreateFactory"));
  if (!g_create_factory) {
    fprintf(stderr, "airside_win_text: no DWriteCoreCreateFactory in %s\n",
            path.c_str());
  }
}

}  // namespace

bool LoadDWriteCore() {
  pthread_once(&g_once, Load);
  return g_create_factory != nullptr;
}

CreateFactoryFn DWriteCoreCreateFactoryFn() {
  LoadDWriteCore();
  return g_create_factory;
}

}  // namespace airside::win_text

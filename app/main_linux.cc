// Tewaza Server on Linux: one executable for the browser and its child
// processes (as Chrome on Linux), on Ozone's headless platform unless told
// otherwise: a server has no display, and with no GPU, ANGLE on SwiftShader
// as Google Chrome uses on such a machine (headless_content_main_delegate.cc).

#include <string>
#include <string_view>
#include <vector>

#include "tewaza/legacy/legacy_server.h"
#include "tewaza/public/tewaza.h"

namespace {

// TODO(split): tewaza-server is today's server, still answered by the
// lib's Engine (legacy/legacy_server.h); started once the engine is up.
void OnReady(void* userdata, tewaza_app_t* app) {
  tewaza_legacy_server_start(app);
}

}  // namespace

int main(int argc, const char** argv) {
  std::vector<const char*> args(argv, argv + argc);
  bool child = false;
  bool has_platform = false;
  bool has_gl = false;
  for (size_t i = 1; i < args.size(); ++i) {
    const std::string_view arg(args[i]);
    child |= arg.starts_with("--type=");  // inherits the browser's
    has_platform |= arg.starts_with("--ozone-platform");
    has_gl |= arg.starts_with("--use-gl") || arg.starts_with("--use-angle");
  }
  if (!child && !has_platform) {
    args.insert(args.begin() + 1, "--ozone-platform=headless");
  }
  if (!child && !has_gl) {
    args.insert(args.begin() + 1, "--use-gl=angle");
    args.insert(args.begin() + 1, "--use-angle=swiftshader");
  }
  // Child processes start here too; they ignore the runtime.
  tewaza_runtime_t runtime = {};
  runtime.ready = OnReady;
  return tewaza_main(static_cast<int>(args.size()), args.data(),
                     /*config=*/nullptr, &runtime);
}

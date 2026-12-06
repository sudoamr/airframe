// Tewaza Server on Linux: one executable for the browser and its child
// processes (as Chrome on Linux), on Ozone's headless platform unless told
// otherwise: a server has no display.

#include <string.h>

#include <string>
#include <vector>

#include "tewaza/app/content_main.h"

int main(int argc, const char** argv) {
  std::vector<const char*> args(argv, argv + argc);
  bool has_platform = false;
  for (int i = 1; i < argc; ++i) {
    if (strncmp(argv[i], "--ozone-platform", 16) == 0 ||
        strncmp(argv[i], "--type=", 7) == 0) {
      has_platform = true;  // given, or a child process (it inherits)
    }
  }
  static const char kHeadless[] = "--ozone-platform=headless";
  if (!has_platform) {
    args.insert(args.begin() + 1, kHeadless);
  }
  return TewazaContentMain(static_cast<int>(args.size()), args.data());
}

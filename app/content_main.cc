#include "tewaza/app/content_main.h"

#include "content/public/app/content_main.h"
#include "tewaza/app/main_delegate.h"
#include "tewaza/app/paths_mac.h"

int TewazaContentMain(int argc, const char** argv) {
  tewaza::MainDelegate delegate;
  content::ContentMainParams params(&delegate);
  params.argc = argc;
  params.argv = argv;
  // Bundle locations must be known before ContentMain() starts any process.
  tewaza::OverrideBundlePaths();
  return content::ContentMain(std::move(params));
}

// tewaza_main (public/tewaza.h): where every process of the engine starts.

#include <utility>

#include "content/public/app/content_main.h"
#include "tewaza/app/host_config.h"
#include "tewaza/app/main_delegate.h"
#include "tewaza/app/paths.h"
#include "tewaza/public/tewaza.h"

int tewaza_main(int argc,
                const char** argv,
                const tewaza_config_t* config,
                const tewaza_runtime_t* runtime) {
  // Only the browser process gets them; BrowserMainParts makes the App.
  tewaza::SetHostConfig(config, runtime);
  tewaza::MainDelegate delegate;
  content::ContentMainParams params(&delegate);
  params.argc = argc;
  params.argv = argv;
  // Bundle locations must be known before ContentMain() starts any process.
  tewaza::OverrideBundlePaths();
  return content::ContentMain(std::move(params));
}

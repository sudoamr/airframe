// airframe_main (public/airframe.h): where every process of the engine starts.

#include <utility>

#include "content/public/app/content_main.h"
#include "airside/app/host_config.h"
#include "airside/app/main_delegate.h"
#include "airside/app/paths.h"
#include "airside/public/airframe.h"

int airframe_main(int argc,
                const char** argv,
                const airframe_config_t* config,
                const airframe_runtime_t* runtime) {
  // Only the browser process gets them; BrowserMainParts makes the App.
  airframe::SetHostConfig(config, runtime);
  airframe::MainDelegate delegate;
  content::ContentMainParams params(&delegate);
  params.argc = argc;
  params.argv = argv;
  // Bundle locations must be known before ContentMain() starts any process.
  airframe::OverrideBundlePaths();
  return content::ContentMain(std::move(params));
}

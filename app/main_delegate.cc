#include "tewaza/app/main_delegate.h"

#include "base/command_line.h"
#include "base/files/file_util.h"
#include "base/logging.h"
#include "base/logging/logging_settings.h"
#include "base/process/current_process.h"
#include "content/public/common/content_switches.h"
#include "tewaza/app/paths_mac.h"
#include "tewaza/browser/application_mac.h"
#include "tewaza/browser/browser_client.h"
#include "tewaza/common/content_client.h"
#include "tewaza/renderer/renderer_client.h"
#include "ui/base/resource/resource_bundle.h"

namespace tewaza {

MainDelegate::MainDelegate() = default;
MainDelegate::~MainDelegate() = default;

std::optional<int> MainDelegate::BasicStartupComplete() {
  const base::CommandLine& cmd = *base::CommandLine::ForCurrentProcess();
  logging::LoggingSettings settings;
  if (cmd.GetSwitchValueASCII(switches::kEnableLogging) == "stderr") {
    settings.logging_dest = logging::LOG_TO_STDERR;
  } else {
    // All processes append to one log in the server's home directory.
    const base::FilePath home = GetHomeDir();
    base::CreateDirectory(home);
    settings.logging_dest = logging::LOG_TO_FILE;
    settings.log_file_path = home.Append("server.log").value();
    settings.delete_old = logging::APPEND_TO_OLD_LOG_FILE;
  }
  logging::InitLogging(settings);
  logging::SetLogItems(/*enable_process_id=*/true, /*enable_thread_id=*/true,
                       /*enable_timestamp=*/true, /*enable_tickcount=*/false);
  return std::nullopt;
}

void MainDelegate::PreSandboxStartup() {
  ui::ResourceBundle::InitSharedInstanceWithPakPath(GetResourcesPakPath());
}

std::optional<int> MainDelegate::PreBrowserMain() {
  if (std::optional<int> exit_code =
          content::ContentMainDelegate::PreBrowserMain()) {
    return exit_code;
  }
  base::CurrentProcess::GetInstance().SetProcessType(
      base::CurrentProcessType::PROCESS_BROWSER);
  // Chromium's Mac event handling needs an NSApplication that implements
  // CrAppProtocol; it must exist before anything touches NSApp.
  RegisterApplication();
  return std::nullopt;
}

content::ContentClient* MainDelegate::CreateContentClient() {
  content_client_ = std::make_unique<ContentClient>();
  return content_client_.get();
}

content::ContentBrowserClient* MainDelegate::CreateContentBrowserClient() {
  browser_client_ = std::make_unique<BrowserClient>();
  return browser_client_.get();
}

content::ContentRendererClient* MainDelegate::CreateContentRendererClient() {
  renderer_client_ = std::make_unique<RendererClient>();
  return renderer_client_.get();
}

}  // namespace tewaza

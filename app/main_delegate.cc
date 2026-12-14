#include "airside/app/main_delegate.h"

#include "base/command_line.h"
#include "base/files/file_util.h"
#include "base/logging.h"
#include "base/logging/logging_settings.h"
#include "base/base_switches.h"
#include "base/process/current_process.h"
#include "base/strings/string_number_conversions.h"
#include "base/system/sys_info.h"
#include "airside/common/switches.h"
#include "content/public/common/content_switches.h"
#include "airside/app/paths.h"
#include "airside/text/buildflags.h"
#if BUILDFLAG(AIRSIDE_PERSONA)
#include "airside/persona/ablate.h"
#include "airside/persona/platform.h"
#include "base/strings/string_split.h"
#endif
#if BUILDFLAG(AIRSIDE_WIN_TEXT)
#include "airside/text/win_text.h"
#endif
#include "build/build_config.h"
#if BUILDFLAG(IS_MAC)
#include "services/video_capture/public/mojom/video_capture_service.mojom.h"
#include "airside/browser/application_mac.h"
#include "airside/browser/stock_mac.h"
#endif
#include "airside/browser/browser_client.h"
#include "third_party/blink/public/common/switches.h"
#include "airside/common/content_client.h"
#include "airside/renderer/renderer_client.h"
#include "ui/base/resource/resource_bundle.h"
#include "ui/base/ui_base_switches.h"

namespace airframe {

MainDelegate::MainDelegate() = default;
MainDelegate::~MainDelegate() = default;

std::optional<int> MainDelegate::BasicStartupComplete() {
  const base::CommandLine& cmd = *base::CommandLine::ForCurrentProcess();
  logging::LoggingSettings settings;
  if (cmd.GetSwitchValueASCII(::switches::kEnableLogging) == "stderr") {
    settings.logging_dest = logging::LOG_TO_STDERR;
  } else {
    // All processes append to one log, in the home directory unless the
    // host says where (airframe_config_t).
    const base::FilePath log_file = GetLogFile();
    base::CreateDirectory(log_file.DirName());
    settings.logging_dest = logging::LOG_TO_FILE;
    settings.log_file_path = log_file.value();
    settings.delete_old = logging::APPEND_TO_OLD_LOG_FILE;
  }
  logging::InitLogging(settings);
  logging::SetLogItems(/*enable_process_id=*/true, /*enable_thread_id=*/true,
                       /*enable_timestamp=*/true, /*enable_tickcount=*/false);
  if (cmd.GetSwitchValueASCII(::switches::kProcessType).empty()) {
    // The browser: this Mac's settings pages could see, pinned to a stock
    // Mac's (stock_mac.h), before anything reads them. Local Font Access
    // lists a stock Mac's fonts, as renderers match them.
#if BUILDFLAG(IS_MAC)
    PinStockMacDefaults();
    FilterContinuityCamerasAsForChrome();
#endif
    base::CommandLine::ForCurrentProcess()->AppendSwitch(
        blink::switches::kSystemFontsOnly);
#if BUILDFLAG(AIRSIDE_WIN_TEXT)
    // Windows text: system-ui is Windows' menu font, as Chrome on Windows
    // has it (FontCache::SystemFontFamily), not this machine's.
    if (!cmd.HasSwitch(::switches::kSystemFontFamily)) {
      base::CommandLine::ForCurrentProcess()->AppendSwitchASCII(
          ::switches::kSystemFontFamily, "Segoe UI");
    }
#endif
#if BUILDFLAG(AIRSIDE_PERSONA)
    // Renderers keep the font manager the zygote gave them (Windows text's
    // DirectWrite; the Mac persona's fontconfig with FreeType typefaces,
    // which draw its CoreGraphics-like glyphs): no font data service (whose
    // typefaces are Fontations').
    std::string disabled = cmd.GetSwitchValueASCII(::switches::kDisableFeatures);
    disabled += std::string(disabled.empty() ? "" : ",") + "FontDataServiceLinux";
    base::CommandLine::ForCurrentProcess()->AppendSwitchASCII(
        ::switches::kDisableFeatures, disabled);
#endif
#if BUILDFLAG(AIRSIDE_PERSONA_MAC)
    // The Mac persona (task 75): system-ui is the system font (SF Pro,
    // SFNS.ttf's family among the persona's fonts), and scrollbars overlay
    // the page as on a MacBook used with its trackpad (no layout width).
    if (!cmd.HasSwitch(::switches::kSystemFontFamily)) {
      base::CommandLine::ForCurrentProcess()->AppendSwitchASCII(
          ::switches::kSystemFontFamily, airside::persona::kSystemFontFamily);
    }
    if (!airside::persona::Off("scrollbars")) {
      std::string enabled =
          cmd.GetSwitchValueASCII(::switches::kEnableFeatures);
      enabled += std::string(enabled.empty() ? "" : ",") +
                 "OverlayScrollbar:mode/overlay";
      base::CommandLine::ForCurrentProcess()->AppendSwitchASCII(
          ::switches::kEnableFeatures, enabled);
    }
    // What Chrome turns on for macOS only: Secure Payment Confirmation (it
    // needs a platform authenticator: Touch ID) and the Shape Detection
    // API's BarcodeDetector.
    if (!airside::persona::Off("macapis")) {
      std::string enabled =
          base::CommandLine::ForCurrentProcess()->GetSwitchValueASCII(
              ::switches::kEnableFeatures);
      enabled += std::string(enabled.empty() ? "" : ",") +
                 "SecurePaymentConfirmationBrowser";
      base::CommandLine::ForCurrentProcess()->AppendSwitchASCII(
          ::switches::kEnableFeatures, enabled);
      std::string blink_enabled =
          cmd.GetSwitchValueASCII(::switches::kEnableBlinkFeatures);
      blink_enabled +=
          std::string(blink_enabled.empty() ? "" : ",") + "BarcodeDetector";
      base::CommandLine::ForCurrentProcess()->AppendSwitchASCII(
          ::switches::kEnableBlinkFeatures, blink_enabled);
    }
#endif
#if BUILDFLAG(AIRSIDE_PERSONA)
    // Task 71's ablation runs: more switches (airside/persona/ablate.h).
    if (const char* extra = getenv("AIRSIDE_PERSONA_SWITCHES")) {
      for (const std::string& arg : base::SplitString(
               extra, " ", base::TRIM_WHITESPACE, base::SPLIT_WANT_NONEMPTY)) {
        const std::string_view sw = std::string_view(arg).substr(
            arg.starts_with("--") ? 2 : 0);
        const size_t eq = sw.find('=');
        base::CommandLine::ForCurrentProcess()->AppendSwitchASCII(
            std::string(sw.substr(0, eq)),
            eq == std::string_view::npos ? std::string()
                                         : std::string(sw.substr(eq + 1)));
      }
    }
#endif
  }
#if BUILDFLAG(IS_MAC)
  if (cmd.GetSwitchValueASCII(::switches::kUtilitySubType) ==
      video_capture::mojom::VideoCaptureService::Name_) {
    FilterContinuityCamerasAsForChrome();
  }
  // A renderer's macOS region is its install's.
  SetRendererMacRegion(cmd.GetSwitchValueASCII(switches::kMacRegion));
#endif
  // A renderer runs as its profile's install's machine (browser/install.h),
  // set before anything reads processors or memory.
  int cores = 0;
  int64_t memory_mb = 0;
  const bool has_cores =
      base::StringToInt(cmd.GetSwitchValueASCII(switches::kMachineCores), &cores);
  const bool has_memory = base::StringToInt64(
      cmd.GetSwitchValueASCII(switches::kMachineMemoryMb), &memory_mb);
  if (has_cores || has_memory) {
    base::SysInfo::SetMachineForEmbedder(
        cores > 0 ? std::optional<int>(cores) : std::nullopt,
        memory_mb > 0 ? std::optional<base::ByteSize>(base::MiB(static_cast<uint64_t>(memory_mb)))
                      : std::nullopt);
  }
  return std::nullopt;
}

void MainDelegate::PreSandboxStartup() {
  // As Chrome: the locale's strings (<locale>.lproj/locale.pak), which also
  // makes it ICU's default locale, then the common resources. A renderer gets
  // its profile's locale as --lang; the browser's own UI is en-US.
  const std::string locale =
      base::CommandLine::ForCurrentProcess()->GetSwitchValueASCII(
          ::switches::kLang);
  ui::ResourceBundle::InitSharedInstanceWithLocale(
      locale.empty() ? "en-US" : locale, /*delegate=*/nullptr,
      ui::ResourceBundle::DO_NOT_LOAD_COMMON_RESOURCES);
  ui::ResourceBundle::GetSharedInstance().AddDataPackFromPath(
      GetResourcesPakPath(), ui::kScaleFactorNone);
}

std::optional<int> MainDelegate::PreBrowserMain() {
  if (std::optional<int> exit_code =
          content::ContentMainDelegate::PreBrowserMain()) {
    return exit_code;
  }
  base::CurrentProcess::GetInstance().SetProcessType(
      base::CurrentProcessType::PROCESS_BROWSER);
#if BUILDFLAG(IS_MAC)
  // Chromium's Mac event handling needs an NSApplication that implements
  // CrAppProtocol; it must exist before anything touches NSApp.
  RegisterApplication();
  PinStockAppearance();
#endif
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

#if BUILDFLAG(AIRSIDE_WIN_TEXT)
void MainDelegate::ZygoteStarting(
    std::vector<std::unique_ptr<content::ZygoteForkDelegate>>* delegates) {
  // Windows text (airside/text/README.md): DWriteCore and the Windows fonts,
  // loaded while files can still be opened; renderers draw with them.
  airside::win_text::InitBeforeSandbox();
}
#endif

}  // namespace airframe

#include "airside/browser/browser_main_parts.h"

#include <fcntl.h>
#include <signal.h>
#include <unistd.h>

#include "base/check.h"
#include "base/location.h"
#include "base/posix/eintr_wrapper.h"
#include "base/task/current_thread.h"
#include "components/dbus/thread_linux/dbus_thread_linux.h"
#include "dbus/bus.h"
#include "device/bluetooth/dbus/bluez_dbus_manager.h"
#include "airside/browser/app.h"
#include "airside/browser/quit_signals_linux.h"
#include "airside/browser/screen_linux.h"
#include "ui/display/screen.h"
#include "airside/text/buildflags.h"
#if BUILDFLAG(AIRSIDE_PERSONA)
#include "airside/persona/ablate.h"
#include "base/functional/bind.h"
#include "third_party/skia/include/core/SkColor.h"
#include "ui/color/color_id.h"
#include "ui/color/color_mixer.h"
#include "ui/color/color_provider.h"
#include "ui/color/color_provider_key.h"
#include "ui/color/color_provider_manager.h"
#include "ui/color/color_recipe.h"
#endif

namespace airframe {

namespace {

// The signal handler's end of the pipe; written from the handler, so a
// plain int (async-signal-safe).
int g_quit_signal_fd = -1;

void OnQuitSignal(int) {
  const char byte = 0;
  // Nothing to do if the pipe is full: a quit is already pending.
  [[maybe_unused]] ssize_t written = HANDLE_EINTR(write(g_quit_signal_fd, &byte, 1));
}

#if BUILDFLAG(AIRSIDE_PERSONA_MAC)
// The Mac persona's CSS system colors (task 75): what Chrome on macOS maps
// (ui/color/mac/css_system_color_mixer_mac.mm: macOS's default selection
// blue, black text, in both modes); the rest are Chrome's defaults there
// too. Blink blends Highlight as LayoutThemeMac (patch 0038).
void AddMacCssSystemColors(ui::ColorProvider* provider,
                           const ui::ColorProviderKey& key) {
  if (key.forced_colors != ui::ColorProviderKey::ForcedColors::kNone) {
    return;
  }
  ui::ColorMixer& mixer = provider->AddMixer();
  mixer[ui::kColorCssSystemHighlight] = {SkColorSetRGB(0xb3, 0xd7, 0xff)};
  mixer[ui::kColorCssSystemHighlightText] = {SK_ColorBLACK};
}
#endif

#if BUILDFLAG(AIRSIDE_WIN_TEXT)
// The Windows persona's CSS system colors: in light mode Chrome on Windows
// maps them from Windows' own (GetSysColor; ui/color/win/
// css_system_color_mixer_win.cc), here Windows 11's defaults (measured:
// ButtonFace, GrayText, Highlight, LinkText ... on Chrome on Windows 11). In
// dark mode Windows uses Chrome's defaults, as Linux does.
void AddWindowsCssSystemColors(ui::ColorProvider* provider,
                               const ui::ColorProviderKey& key) {
  if (key.forced_colors != ui::ColorProviderKey::ForcedColors::kNone ||
      key.color_mode != ui::ColorProviderKey::ColorMode::kLight) {
    return;
  }
  ui::ColorMixer& mixer = provider->AddMixer();
  mixer[ui::kColorCssSystemBtnFace] = {SkColorSetRGB(0xF0, 0xF0, 0xF0)};
  mixer[ui::kColorCssSystemBtnText] = {SK_ColorBLACK};
  mixer[ui::kColorCssSystemGrayText] = {SkColorSetRGB(0x6D, 0x6D, 0x6D)};
  mixer[ui::kColorCssSystemHighlight] = {SkColorSetRGB(0x00, 0x78, 0xD7)};
  mixer[ui::kColorCssSystemHighlightText] = {SK_ColorWHITE};
  mixer[ui::kColorCssSystemHotlight] = {SkColorSetRGB(0x00, 0x66, 0xCC)};
  mixer[ui::kColorCssSystemMenuHilight] = {SkColorSetRGB(0x00, 0x78, 0xD7)};
  mixer[ui::kColorCssSystemScrollbar] = {SK_ColorWHITE};
  mixer[ui::kColorCssSystemWindow] = {SK_ColorWHITE};
  mixer[ui::kColorCssSystemWindowText] = {SK_ColorBLACK};
  mixer[ui::kColorCssSystemField] = {ui::kColorCssSystemWindow};
  mixer[ui::kColorCssSystemFieldText] = {ui::kColorCssSystemWindowText};
  mixer[ui::kColorCssSystemActiveText] = {ui::kColorCssSystemHotlight};
  mixer[ui::kColorCssSystemLinkText] = {ui::kColorCssSystemHotlight};
  mixer[ui::kColorCssSystemVisitedText] = {ui::kColorCssSystemHotlight};
}
#endif

}  // namespace

QuitSignals::QuitSignals(base::WeakPtr<App> app) : app_(std::move(app)) {
  int fds[2];
  CHECK_EQ(pipe2(fds, O_CLOEXEC | O_NONBLOCK), 0);
  read_fd_ = fds[0];
  g_quit_signal_fd = fds[1];
  CHECK(base::CurrentUIThread::Get()->WatchFileDescriptor(
      read_fd_, /*persistent=*/true, base::MessagePumpForUI::WATCH_READ, &controller_,
      this));
  struct sigaction action = {};
  action.sa_handler = OnQuitSignal;
  sigemptyset(&action.sa_mask);
  action.sa_flags = SA_RESTART;
  for (int sig : {SIGTERM, SIGINT, SIGHUP}) {
    CHECK_EQ(sigaction(sig, &action, nullptr), 0);
  }
}

QuitSignals::~QuitSignals() {
  for (int sig : {SIGTERM, SIGINT, SIGHUP}) {
    signal(sig, SIG_DFL);
  }
  controller_.StopWatchingFileDescriptor();
  close(read_fd_);
  close(g_quit_signal_fd);
  g_quit_signal_fd = -1;
}

void QuitSignals::OnFileCanReadWithoutBlocking(int fd) {
  char bytes[16];
  while (HANDLE_EINTR(read(fd, bytes, sizeof(bytes))) > 0) {
  }
  if (app_) {
    app_->Quit();
  }
}

void QuitSignals::OnFileCanWriteWithoutBlocking(int fd) {}

void BrowserMainParts::PreCreateMainMessageLoop() {
  // Our screen before anything asks for one (screen_linux.h).
  own_screen_ = std::make_unique<LinuxScreen>();
  display::Screen::SetScreenInstance(own_screen_.get());
#if BUILDFLAG(AIRSIDE_WIN_TEXT)
  if (!airside::persona::Off("colors")) {
    ui::ColorProviderManager::Get().AppendColorProviderInitializer(
        base::BindRepeating(&AddWindowsCssSystemColors));
  }
#elif BUILDFLAG(AIRSIDE_PERSONA_MAC)
  if (!airside::persona::Off("colors")) {
    ui::ColorProviderManager::Get().AppendColorProviderInitializer(
        base::BindRepeating(&AddMacCssSystemColors));
  }
#endif
}

// As ChromeBrowserMainPartsLinux: BlueZ over the system bus, for Web
// Bluetooth and WebAuthn's hybrid transport (no bus or no BlueZ: no adapter).
void BrowserMainParts::PostCreateMainMessageLoop() {
  bluez::BluezDBusManager::Initialize(dbus_thread_linux::GetSharedSystemBus().get());
}

void BrowserMainParts::PostDestroyThreads() {
  bluez::BluezDBusManager::Shutdown();
}

void BrowserMainParts::WatchQuitSignals() {
  quit_signals_ = std::make_unique<QuitSignals>(app_->AsWeakPtr());
}

}  // namespace airframe

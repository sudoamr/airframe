#include "tewaza/browser/browser_main_parts.h"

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
#include "tewaza/browser/engine.h"
#include "tewaza/browser/quit_signals_linux.h"
#include "tewaza/browser/screen_linux.h"
#include "ui/display/screen.h"

namespace tewaza {

namespace {

// The signal handler's end of the pipe; written from the handler, so a
// plain int (async-signal-safe).
int g_quit_signal_fd = -1;

void OnQuitSignal(int) {
  const char byte = 0;
  // Nothing to do if the pipe is full: a quit is already pending.
  [[maybe_unused]] ssize_t written = HANDLE_EINTR(write(g_quit_signal_fd, &byte, 1));
}

}  // namespace

QuitSignals::QuitSignals(base::WeakPtr<Engine> engine) : engine_(std::move(engine)) {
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
  if (engine_) {
    engine_->Quit();
  }
}

void QuitSignals::OnFileCanWriteWithoutBlocking(int fd) {}

void BrowserMainParts::PreCreateMainMessageLoop() {
  // Our screen before anything asks for one (screen_linux.h).
  own_screen_ = std::make_unique<LinuxScreen>();
  display::Screen::SetScreenInstance(own_screen_.get());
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
  quit_signals_ = std::make_unique<QuitSignals>(engine_->AsWeakPtr());
}

}  // namespace tewaza

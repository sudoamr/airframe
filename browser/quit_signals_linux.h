#ifndef TEWAZA_BROWSER_QUIT_SIGNALS_LINUX_H_
#define TEWAZA_BROWSER_QUIT_SIGNALS_LINUX_H_

#include "base/memory/weak_ptr.h"
#include "base/message_loop/message_pump_for_ui.h"

namespace tewaza {

class Engine;

// SIGTERM, SIGINT, SIGHUP quit the engine cleanly. The handler writes to a
// pipe whose read end is watched on the UI thread, as Chrome's
// ShutdownDetector does it (chrome_browser_main_posix.cc), without its thread.
class QuitSignals : public base::MessagePumpForUI::FdWatcher {
 public:
  explicit QuitSignals(base::WeakPtr<Engine> engine);
  QuitSignals(const QuitSignals&) = delete;
  QuitSignals& operator=(const QuitSignals&) = delete;
  ~QuitSignals() override;

 private:
  // base::MessagePumpForUI::FdWatcher:
  void OnFileCanReadWithoutBlocking(int fd) override;
  void OnFileCanWriteWithoutBlocking(int fd) override;

  base::WeakPtr<Engine> engine_;
  int read_fd_ = -1;
  base::MessagePumpForUI::FdWatchController controller_{FROM_HERE};
};

}  // namespace tewaza

#endif  // TEWAZA_BROWSER_QUIT_SIGNALS_LINUX_H_

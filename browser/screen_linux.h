#ifndef AIRSIDE_BROWSER_SCREEN_LINUX_H_
#define AIRSIDE_BROWSER_SCREEN_LINUX_H_

#include "ui/display/screen_base.h"

namespace airframe {

// The display a Linux server's tabs are on: there is none, so this is the
// machine's desktop as pages see it (screen.width/height, availWidth/Height,
// colorDepth, devicePixelRatio): a 1920×1080 monitor at 1× with 24-bit
// color, the whole of it available (as a Wayland session reports it: no
// _NET_WORKAREA). AIRSIDE_SCREEN=WIDTHxHEIGHT picks another size.
class LinuxScreen : public display::ScreenBase {
 public:
  LinuxScreen();
  LinuxScreen(const LinuxScreen&) = delete;
  LinuxScreen& operator=(const LinuxScreen&) = delete;
  ~LinuxScreen() override;
};

}  // namespace airframe

#endif  // AIRSIDE_BROWSER_SCREEN_LINUX_H_

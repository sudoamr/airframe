#include "airside/browser/screen_linux.h"

#include <cstdlib>
#include <string>

#include "airside/text/buildflags.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_split.h"
#include "ui/display/display.h"
#include "ui/display/display_list.h"

#if BUILDFLAG(AIRSIDE_PERSONA)
#include "airside/persona/ablate.h"
#include "airside/persona/platform.h"
#endif
#if BUILDFLAG(AIRSIDE_PERSONA_MAC)
#include "ui/gfx/color_space.h"
#include "ui/gfx/display_color_spaces.h"
#include "ui/gfx/geometry/insets.h"
#include "ui/gfx/geometry/size_conversions.h"
#endif

namespace airframe {

namespace {

constexpr int64_t kDisplayId = 1;

gfx::Size ScreenSize() {
  const char* env = getenv("AIRSIDE_SCREEN");
  if (env) {
    std::vector<std::string> parts = base::SplitString(
        env, "x", base::TRIM_WHITESPACE, base::SPLIT_WANT_NONEMPTY);
    int width = 0;
    int height = 0;
    if (parts.size() == 2 && base::StringToInt(parts[0], &width) &&
        base::StringToInt(parts[1], &height) && width >= 800 && height >= 600) {
      return gfx::Size(width, height);
    }
  }
  return gfx::Size(1920, 1080);
}

}  // namespace

LinuxScreen::LinuxScreen() {
  display::Display display(kDisplayId, gfx::Rect(ScreenSize()));
#if BUILDFLAG(AIRSIDE_WIN_TEXT)
  // The Windows persona: Windows 11's taskbar at the bottom. (The Mac
  // persona's screen is below.)
  gfx::Rect work_area = display.bounds();
  if (!airside::persona::Off("screen")) {
    work_area.Inset(
        gfx::Insets::TLBR(0, 0, airside::persona::kTaskbarHeight, 0));
  }
  display.set_work_area(work_area);
#else
  display.set_work_area(display.bounds());
#endif
#if BUILDFLAG(AIRSIDE_PERSONA_MAC)
  // The Mac persona (task 75): the MacBook Pro's built-in Retina display, as
  // Chrome on macOS reports it (measured): 1728x1117 points at 2x, 30-bit,
  // Display P3 with EDR headroom (color-gamut: p3, dynamic-range: high), the
  // menu bar at the top. AIRSIDE_SCREEN still sets the size.
  if (!airside::persona::Off("screen")) {
    const gfx::Size points = getenv("AIRSIDE_SCREEN")
                                 ? ScreenSize()
                                 : gfx::Size(airside::persona::kScreenWidth,
                                             airside::persona::kScreenHeight);
    display.set_bounds(gfx::Rect(points));
    display.set_size_in_pixels(gfx::ScaleToCeiledSize(
        points, airside::persona::kScreenScale));
    display.set_device_scale_factor(airside::persona::kScreenScale);
    gfx::Rect work_area = display.bounds();
    work_area.Inset(
        gfx::Insets::TLBR(airside::persona::kMenuBarHeight, 0, 0, 0));
    display.set_work_area(work_area);
    display.set_color_depth(airside::persona::kScreenColorDepth);
    display.set_depth_per_component(10);
    if (!airside::persona::Off("gamut")) {
      gfx::DisplayColorSpaces color_spaces(
          gfx::ColorSpace::CreateDisplayP3D65());
      color_spaces.SetHDRMaxLuminanceRelative(
          airside::persona::kScreenHdrHeadroom);
      display.SetColorSpaces(color_spaces);
    }
    display_list().AddDisplay(display, display::DisplayList::Type::PRIMARY);
    return;
  }
#endif
  display.set_device_scale_factor(1.0f);
  display.set_color_depth(24);
  display.set_depth_per_component(8);
  display_list().AddDisplay(display, display::DisplayList::Type::PRIMARY);
}

LinuxScreen::~LinuxScreen() = default;

}  // namespace airframe

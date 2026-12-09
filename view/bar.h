#ifndef AIRSIDE_VIEW_BAR_H_
#define AIRSIDE_VIEW_BAR_H_

#include <string>
#include <vector>

#include "third_party/skia/include/core/SkColor.h"

namespace airside::view {

// What the bar above the page shows (one of: the page, editing the
// address, a dialog, a permission prompt).
struct BarModel {
  SkColor background = SK_ColorWHITE;  // the page's (theme color or canvas)

  // The page.
  std::string domain;
  std::string title;
  bool can_go_back = false;
  bool can_go_forward = false;
  bool loading = false;
  std::string status;    // who has the page, what the agent does
  bool agent = false;    // the agent has the page (status in the accent)
  bool paused = false;   // the person took it (status: Let agent continue)

  // Editing the address.
  bool editing = false;
  std::string edit_text;

  // A dialog (alert, confirm, prompt, "Leave site?"...).
  bool dialog = false;
  std::string dialog_text;
  bool prompt = false;
  std::string prompt_text;
  std::string accept;
  std::string cancel;  // empty: none

  // A permission prompt.
  bool permission = false;
  std::string permission_text;
  std::string allow;
  std::string allow_once;  // empty: not offered
  std::string block;
};

// A clickable part of the bar: device pixels [x0, x1) across its height.
struct BarHit {
  int x0 = 0;
  int x1 = 0;
  std::string action;  // back forward reload stop url status accept cancel
                       // allow allow_once block
};

struct BarImage {
  std::string rgba;  // width * height RGBA
  int width = 0;
  int height = 0;
  std::vector<BarHit> hits;
};

// The bar is this tall (points; device pixels = points * scale).
inline constexpr double kBarHeight = 42;

// Draws the bar `width` x `height` device pixels at `scale` device pixels
// per point: the page's color, Chrome-like back / forward / reload, the
// site and the title (the site brighter), and on the right who has the
// page. Light text on dark pages, dark on light ones.
BarImage DrawBar(const BarModel& model, int width, int height, double scale);

}  // namespace airside::view

#endif  // AIRSIDE_VIEW_BAR_H_

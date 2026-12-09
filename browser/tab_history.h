#ifndef AIRSIDE_BROWSER_TAB_HISTORY_H_
#define AIRSIDE_BROWSER_TAB_HISTORY_H_

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "base/containers/span.h"

namespace content {
class BrowserContext;
class NavigationEntry;
class WebContents;
}  // namespace content

namespace airframe {

// A tab's history as Chrome's session restore keeps it
// (//components/sessions): its back/forward entries, each with its page
// state (scroll position, form fields), as many as Chrome keeps (6 on each
// side of the current one), which one is current, and the id of its
// sessionStorage. airframe_tab_history's bytes.
std::vector<uint8_t> EncodeTabHistory(content::WebContents* contents);

struct RestoredHistory {
  RestoredHistory();
  RestoredHistory(RestoredHistory&&);
  RestoredHistory& operator=(RestoredHistory&&);
  ~RestoredHistory();

  // For NavigationController::Restore.
  std::vector<std::unique_ptr<content::NavigationEntry>> entries;
  int selected = 0;
  std::string session_storage_id;
  // What they were decoded from (EncodeTabHistory's bytes).
  std::vector<uint8_t> bytes;
};

// Bytes EncodeTabHistory wrote; nullopt if they aren't. `entries` may be
// empty (a tab that never left its first blank page).
std::optional<RestoredHistory> DecodeTabHistory(
    base::span<const uint8_t> bytes,
    content::BrowserContext* context);

}  // namespace airframe

#endif  // AIRSIDE_BROWSER_TAB_HISTORY_H_

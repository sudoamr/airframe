#include "tewaza/browser/browser_import.h"

namespace tewaza {

// Importing another browser's profile is Mac-only for now: a Linux server
// has no browser of its person's to import from.
const KnownBrowser* FindKnownBrowser(const std::string& id) {
  return nullptr;
}

std::string HostAppearance() {
  return "light";
}

std::vector<InstalledBrowser> FindBrowsers() {
  return {};
}

base::Value BrowsersJson(const std::vector<InstalledBrowser>& browsers) {
  return base::Value(base::ListValue());
}

base::expected<ImportResult, std::string> ImportBrowserProfile(
    const std::string& browser_id,
    const std::string& profile_dir,
    const base::FilePath& dest,
    const base::FilePath& tewaza_home) {
  return base::unexpected("importing browser profiles is Mac-only");
}

}  // namespace tewaza

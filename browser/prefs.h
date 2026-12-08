#ifndef AIRSIDE_BROWSER_PREFS_H_
#define AIRSIDE_BROWSER_PREFS_H_

#include <memory>

class PrefService;

namespace base {
class FilePath;
}

namespace airframe {

// A profile's preferences, with the registrations of the //components we use
// (content settings, cookie settings, permissions), as Chrome registers them.
// Persistent profiles keep them in <profile>/Preferences (JSON, like Chrome);
// temporary profiles keep them in memory.
std::unique_ptr<PrefService> CreateProfilePrefs(const base::FilePath& profile_path,
                                                bool temporary);

}  // namespace airframe

#endif  // AIRSIDE_BROWSER_PREFS_H_

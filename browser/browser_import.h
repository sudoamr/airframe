#ifndef TEWAZA_BROWSER_BROWSER_IMPORT_H_
#define TEWAZA_BROWSER_BROWSER_IMPORT_H_

#include <optional>
#include <string>
#include <vector>

#include "base/files/file_path.h"
#include "base/memory/raw_ptr.h"
#include "base/types/expected.h"
#include "base/values.h"
#include "ui/gfx/geometry/rect.h"

namespace tewaza {

// The Chromium browsers on this Mac and their profiles, so a person can
// bring one into Tewaza: its cookies (signed-in sites), site storage and
// HSTS, as a Tewaza profile. A copy, not shared: two browsers writing one
// profile corrupt it.

// A browser Tewaza knows how to read: where it keeps its profiles, and the
// keychain item holding the password its cookies are encrypted with.
struct KnownBrowser {
  const char* id;
  const char* name;
  const char* user_data;  // under ~/Library/Application Support
  const char* keychain_service;
  const char* keychain_account;
  const char* bundle_id;
};

struct BrowserProfile {
  std::string dir;    // "Default", "Profile 3"
  std::string name;   // as the browser shows it
  std::string email;  // its signed-in account, if any
};

struct InstalledBrowser {
  raw_ptr<const KnownBrowser> browser;
  base::FilePath user_data;
  bool running = false;
  std::vector<BrowserProfile> profiles;
};

// The known browsers on this Mac that have profiles (from their Local
// State). Blocking (small reads).
std::vector<InstalledBrowser> FindBrowsers();
base::Value BrowsersJson(const std::vector<InstalledBrowser>& browsers);

// What the source browser's profile says about its install, for the Tewaza
// profile's: its languages and window.
struct ImportedInstall {
  std::string accept_languages;
  gfx::Rect window;
};

struct ImportResult {
  int cookies = 0;
  ImportedInstall install;
  // The browser was open: what it changed in its last moments may not be in
  // the copy.
  bool browser_was_running = false;
  // Site storage databases that copied mid-write and didn't open: left out
  // (those sites start with empty storage in the copy).
  int stores_skipped = 0;
};

// Copies `profile_dir` of browser `browser_id` into `dest` (a new, empty
// profile directory): cookies (re-encrypted with Tewaza's key: reading the
// browser's needs the person's OK in a keychain prompt), Local Storage,
// IndexedDB, WebStorage, Network Persistent State, TransportSecurity.
// The browser may be open: the cookies are a consistent snapshot (VACUUM
// INTO, without locking the browser out), and each site storage database
// (LevelDB, which the browser keeps open) is checked after copying, copied
// again once if it caught a write, and left out if it still doesn't open.
// Blocking: run on a worker.
base::expected<ImportResult, std::string> ImportBrowserProfile(
    const std::string& browser_id,
    const std::string& profile_dir,
    const base::FilePath& dest,
    const base::FilePath& tewaza_home);

const KnownBrowser* FindKnownBrowser(const std::string& id);

// This Mac's appearance as its person set it ("light" or "dark"): an
// imported profile's browser followed it.
std::string HostAppearance();

}  // namespace tewaza

#endif  // TEWAZA_BROWSER_BROWSER_IMPORT_H_

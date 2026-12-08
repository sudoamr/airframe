#ifndef AIRSIDE_SERVER_BROWSER_IMPORT_H_
#define AIRSIDE_SERVER_BROWSER_IMPORT_H_

#include <string>
#include <vector>

#include "base/files/file_path.h"
#include "base/memory/raw_ptr.h"
#include "base/types/expected.h"
#include "base/values.h"

namespace airside::server {

// The Chromium browsers on this Mac and their profiles, so a person can
// bring one into Airside: its cookies (signed-in sites), site storage and
// HSTS, as an Airside profile. A copy, not shared: two browsers writing one
// profile corrupt it.
//
// For tests, AIRSIDE_TEST_BROWSER names a folder that is one more browser
// ("test"): a user data dir (Local State, profile folders) whose cookie
// password is in its file "Safe Storage" rather than the keychain.

// A browser Airside knows how to read: where it keeps its profiles, and the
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
// browsers.list's answer.
base::Value BrowsersJson(const std::vector<InstalledBrowser>& browsers);

struct ImportResult {
  int cookies = 0;
  // What the source browser's profile says about its install, for the
  // Airside profile's: its languages and window (none: 0 width).
  std::string accept_languages;
  int window_x = 0;
  int window_y = 0;
  int window_width = 0;
  int window_height = 0;
  // The browser profile's name, as the browser shows it.
  std::string profile_name;
  // The browser was open: what it changed in its last moments may not be in
  // the copy.
  bool browser_was_running = false;
  // Site storage databases that copied mid-write and didn't open: left out
  // (those sites start with empty storage in the copy).
  int stores_skipped = 0;
};

// Copies `profile_dir` of browser `browser_id` into `dest` (a new, empty
// profile directory): cookies (re-encrypted with Airside's Safe Storage
// password, `safe_storage_password`; reading the browser's needs the
// person's OK in a keychain prompt), Local Storage, IndexedDB, WebStorage,
// Network Persistent State, TransportSecurity. The browser may be open:
// the cookies are a consistent snapshot (VACUUM INTO, without locking the
// browser out), and each site storage database (LevelDB, which the browser
// keeps open) is checked after copying, copied again once if it caught a
// write, and left out if it still doesn't open. Blocking: run on a worker.
base::expected<ImportResult, std::string> ImportBrowserProfile(
    const std::string& browser_id,
    const std::string& profile_dir,
    const base::FilePath& dest,
    const std::string& safe_storage_password);

const KnownBrowser* FindKnownBrowser(const std::string& id);

// This Mac's appearance as its person set it ("light" or "dark"): an
// imported profile's browser followed it.
std::string HostAppearance();

}  // namespace airside::server

#endif  // AIRSIDE_SERVER_BROWSER_IMPORT_H_

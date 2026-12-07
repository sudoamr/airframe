#ifndef TEWAZA_SERVER_LEGACY_BRIDGE_H_
#define TEWAZA_SERVER_LEGACY_BRIDGE_H_

#include <optional>
#include <string>
#include <vector>

#include "base/files/file_path.h"
#include "base/functional/callback.h"
#include "base/types/expected.h"
#include "base/values.h"
#include "tewaza/public/tewaza.h"

namespace tewaza::server {

// TODO(split): what the server's sessions (sessions.h) still ask of the
// old code inside the lib, through the legacy adapter
// (legacy/legacy_server.cc). Tabs are still the Engine's (task 11); install
// generation, exit lookup and browser import are still the lib's (task 12).
// Each method goes when its part moves here, then the whole interface.
class LegacyBridge {
 public:
  virtual ~LegacyBridge() = default;

  // ---- The Engine's tabs ----

  // The session's tabs' ids, in order.
  virtual std::vector<std::string> TabIds(const std::string& session_id) = 0;
  // Closes the session's tabs now (tab.closed for each).
  virtual void CloseSessionTabs(const std::string& session_id) = 0;
  // Closes every tab open in `profile` now, whatever its session.
  virtual void CloseProfileTabs(tewaza_profile_t* profile) = 0;

  // ---- Installs, exits, import ----

  // A new install (docs/api.md, "Installs"): `given`'s fields, the rest
  // generated. Install JSON as the API shows it, or nullopt with `error`.
  virtual std::optional<base::DictValue> NewInstall(
      const base::DictValue* given,
      std::string* error) = 0;
  // Where `profile`'s traffic exits: {ip, country, timezone, os,
  // os_matches}, or nullopt if no location service answered.
  virtual void LocateExit(
      tewaza_profile_t* profile,
      base::OnceCallback<void(std::optional<base::DictValue>)> done) = 0;
  // Tries exits of a {session} proxy until one's device runs this
  // machine's OS: that exit's URL, or nullopt.
  virtual void ScreenExits(
      const std::string& proxy_template,
      base::OnceCallback<void(std::optional<std::string>)> done) = 0;
  // `proxy_template` with a fresh {session} token.
  virtual std::string FillSessionToken(const std::string& proxy_template) = 0;

  // browsers.list.
  virtual void ListBrowsers(base::OnceCallback<void(base::Value)> done) = 0;
  // A browser's name by its browsers.list id; nullopt if unknown.
  virtual std::optional<std::string> BrowserName(const std::string& id) = 0;
  // Copies the browser's profile into `dest` (empty): {"install",
  // "imported_from"} for the new profile, or the error's message.
  using ImportCallback =
      base::OnceCallback<void(base::expected<base::DictValue, std::string>)>;
  virtual void ImportBrowserProfile(const std::string& browser,
                                    const std::string& browser_profile,
                                    const base::FilePath& dest,
                                    ImportCallback done) = 0;
};

}  // namespace tewaza::server

#endif  // TEWAZA_SERVER_LEGACY_BRIDGE_H_

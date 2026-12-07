#ifndef TEWAZA_SERVER_LEGACY_BRIDGE_H_
#define TEWAZA_SERVER_LEGACY_BRIDGE_H_

#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "base/files/file_path.h"
#include "base/functional/callback.h"
#include "base/types/expected.h"
#include "base/values.h"
#include "tewaza/public/tewaza.h"

namespace tewaza::server {

// TODO(split): what the server still asks of old code inside the lib,
// through the legacy adapter (legacy/legacy_server.cc): install generation,
// exit lookup and browser import (task 12 moves them here), and the lib's
// tab window (it goes when Desktop's viewer shows tabs, docs/architecture.md
// step 4). Each method goes when its part moves, then the whole interface.
class LegacyBridge {
 public:
  virtual ~LegacyBridge() = default;

  // ---- The lib's tab window ----

  // Shows the tab in a real window on this machine (the person's own mouse
  // and keyboard reach it), or sends it back to the background.
  virtual void SetTabWindowOpen(tewaza_tab_t* tab, bool open) = 0;
  virtual bool TabWindowOpen(tewaza_tab_t* tab) = 0;
  // Watching a tab's window: `changed` runs (soon) when it opens or closes,
  // the person's own close button included. Ends when this goes.
  class WindowWatch {
   public:
    virtual ~WindowWatch() = default;
  };
  virtual std::unique_ptr<WindowWatch> WatchTabWindow(
      tewaza_tab_t* tab,
      base::RepeatingClosure changed) = 0;
  // What the agent is doing ("Typing …"), over the page in its window;
  // empty: nothing.
  virtual void SetTabActivity(tewaza_tab_t* tab, const std::string& text) = 0;
  // While the tab is shown to the person (tab.show): `message` and a Done
  // button in its window, and the person has the page (the agent's input
  // waits). `done` runs (soon, once) when they press Done or close the
  // window. An empty message takes it away.
  virtual void SetTabRequest(tewaza_tab_t* tab,
                             const std::string& message,
                             base::OnceClosure done) = 0;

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

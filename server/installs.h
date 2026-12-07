#ifndef TEWAZA_SERVER_INSTALLS_H_
#define TEWAZA_SERVER_INSTALLS_H_

#include <optional>
#include <string>

#include "base/values.h"
#include "tewaza/public/tewaza.h"

namespace tewaza::server {

// A new Chrome install for a session or profile (docs/api.md, "Installs"),
// made with the lib's parity queries so it looks like a real one on this
// machine: a configuration this machine's chip was sold in, a window a
// person might have left their Chrome in, light or dark, and the time zone
// and language of this machine (the exit's, once located: sessions.cc).
// `given`'s fields are kept, checked against this machine first. Install
// JSON as the API shows it, or nullopt with `error` (a bad_request message).
std::optional<base::DictValue> NewInstall(tewaza_app_t* app,
                                          const base::DictValue* given,
                                          std::string* error);

}  // namespace tewaza::server

#endif  // TEWAZA_SERVER_INSTALLS_H_

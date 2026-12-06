#ifndef TEWAZA_BROWSER_EXIT_SCREEN_H_
#define TEWAZA_BROWSER_EXIT_SCREEN_H_

#include <optional>
#include <string>

#include "base/functional/callback.h"

namespace tewaza {

// The token in a proxy URL that providers keep one exit per
// (Apify "session-{session}", Bright Data "-session-{session}", Oxylabs
// "sessid-{session}").
inline constexpr char kSessionToken[] = "{session}";

// `proxy` with its {session} token filled with a fresh one.
std::string FillSessionToken(const std::string& proxy);

// Tries exits of a proxy URL with a {session} token, several at a time, each
// in a throwaway network context through a relay of its own, until one's
// device runs this machine's OS (ExitOsMatchesBrowser, read from its TCP
// SYN): sites then see the same OS in the connection as in the browser.
// Answers that exit's URL, or nullopt if none of `max_attempts` does.
void FindExitMatchingOs(const std::string& proxy_template,
                        int max_attempts,
                        base::OnceCallback<void(std::optional<std::string>)> done);

}  // namespace tewaza

#endif  // TEWAZA_BROWSER_EXIT_SCREEN_H_

#ifndef AIRSIDE_BROWSER_NETWORK_TAB_NETWORK_H_
#define AIRSIDE_BROWSER_NETWORK_TAB_NETWORK_H_

#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "base/containers/span.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/time/time.h"
#include "base/timer/timer.h"
#include "base/unguessable_token.h"
#include "base/values.h"
#include "airside/browser/network/edits.h"
#include "airside/browser/tools.h"
#include "url/gurl.h"

namespace content {
class StoragePartition;
}  // namespace content

namespace airframe {

class NetworkFetch;
class Tab;

// A request a breakpoint holds (a loader, a WebSocket): the agent answers
// it through TabNetwork.
class HeldRequest {
 public:
  // {"id", "stage", "request": {...}, "response": {...}}.
  virtual base::DictValue PausedJson() const = 0;
  // Goes on with `edits` (empty: as it was): `by` is "continue", "timeout"
  // or "tab" (it closed).
  virtual void Resume(Edits edits, const std::string& by) = 0;

 protected:
  virtual ~HeldRequest() = default;
};

// What applies to one request, from the tab's rules: `request` edits it
// before it leaves (and fails, throttles), `response` edits what comes back
// (or mocks it).
struct NetworkPlan {
  NetworkPlan();
  NetworkPlan(NetworkPlan&&);
  NetworkPlan& operator=(NetworkPlan&&);
  ~NetworkPlan();
  // Adds `edits`, each half where it acts.
  void Add(const Edits& edits);

  Edits request;
  Edits response;
  std::vector<std::string> rules;  // their ids
};

// One tab's network debugging (public/airframe.h, "Network"): its rules,
// breakpoints and held requests, the bodies it keeps, and its network.*
// tools. Everything is the tab's own: ids are unique in the app, and an id
// from another tab is not_found here. The tab owns it; requests (proxy.h)
// find it through their frame (or worker) and hold a weak pointer.
class TabNetwork {
 public:
  explicit TabNetwork(Tab* tab);
  TabNetwork(const TabNetwork&) = delete;
  TabNetwork& operator=(const TabNetwork&) = delete;
  // Its held requests go on as they were.
  ~TabNetwork();

  base::WeakPtr<TabNetwork> GetWeakPtr() { return weak_factory_.GetWeakPtr(); }
  Tab* tab() const { return tab_; }

  // Every tab's (for workers serving tabs: proxy.cc).
  static const std::set<TabNetwork*>& All();

  // It has rules or breakpoints, or holds a request (Memory Saver keeps
  // the tab).
  bool InUse() const {
    return !rules_.empty() || !breakpoints_.empty() || !held_.empty();
  }

  // A new id: "r_12" (requests), "n_3" (rules), "b_2" (breakpoints).
  static std::string NewId(const char* prefix);

  // The tab's rules for a request.
  NetworkPlan PlanFor(const GURL& url,
                      const std::string& method,
                      const std::string& type) const;
  // The breakpoint that holds it at that stage, if any; its timeout.
  std::optional<base::TimeDelta> BreakpointFor(const GURL& url,
                                               const std::string& method,
                                               const std::string& type,
                                               bool response) const;

  // Holds `held` until the agent answers or `timeout` passes
  // (network.paused). Call Unhold if it ends first.
  void Hold(const std::string& id, HeldRequest* held, base::TimeDelta timeout);
  void Unhold(const std::string& id);

  // Bodies kept for network.body, up to a size per body and per tab (the
  // oldest go first).
  void AppendBody(const std::string& id,
                  bool request,
                  base::span<const uint8_t> bytes,
                  const std::string& mime_type);
  void SetBody(const std::string& id,
               bool request,
               std::string bytes,
               const std::string& mime_type);

  // A kept body, if there is one.
  std::optional<std::string> KeptBody(const std::string& id, bool request) const;

  // A network.* or console.* event for the host.
  void Emit(base::DictValue event);

  // The token that throttles a request as `preset` (ThrottlePresetNamed)
  // in this tab's profile, its conditions set in the network service.
  base::UnguessableToken ThrottleToken(const std::string& preset);

  // The tools (tools.cc): network.rule, network.rules, network.unrule,
  // network.break, network.breakpoints, network.unbreak, network.wait,
  // network.continue, network.fulfill, network.fail, network.body,
  // network.fetch. Errors come as "<code>: <message>".
  using Done = base::OnceCallback<void(base::expected<base::Value, std::string>)>;
  void Call(const std::string& tool, const base::DictValue& args, Done done);

 private:
  struct Rule {
    std::string id;
    UrlPattern url;
    std::string method;
    std::string type;
    Edits edits;
  };
  struct Breakpoint {
    std::string id;
    UrlPattern url;
    std::string method;
    std::string type;
    bool response = false;
    base::TimeDelta timeout;
  };
  struct Held {
    raw_ptr<HeldRequest> request;
    std::unique_ptr<base::OneShotTimer> timer;
  };
  struct Body {
    std::string bytes;
    std::string mime_type;
    bool truncated = false;
  };
  struct Waiter {
    Done done;
    std::unique_ptr<base::OneShotTimer> timer;
  };

  base::expected<base::Value, std::string> AddRule(const base::DictValue& args);
  base::expected<base::Value, std::string> AddBreakpoint(
      const base::DictValue& args);
  base::expected<base::Value, std::string> Answer(const std::string& tool,
                                                  const base::DictValue& args);
  base::expected<base::Value, std::string> GetBody(const base::DictValue& args);
  void Wait(const base::DictValue& args, Done done);
  void OnWaitTimeout(int waiter);
  void OnHoldTimeout(const std::string& id);
  void Fetch(const base::DictValue& args, Done done);
  void OnFetched(NetworkFetch* fetch,
                 Done done,
                 base::expected<base::Value, std::string> result);
  Body& BodyFor(const std::string& key);
  void Trim();
  base::DictValue RuleJson(const Rule& rule) const;
  base::DictValue BreakpointJson(const Breakpoint& breakpoint) const;
  content::StoragePartition* Partition() const;

  const raw_ptr<Tab> tab_;
  std::vector<Rule> rules_;
  std::vector<Breakpoint> breakpoints_;
  std::map<std::string, Held> held_;
  std::vector<std::string> held_order_;
  std::map<int, Waiter> waiters_;
  int next_waiter_ = 1;
  // By "<id>" (response) or "<id>:request", oldest first.
  std::map<std::string, Body> bodies_;
  std::deque<std::string> body_order_;
  size_t body_bytes_ = 0;
  std::vector<std::unique_ptr<NetworkFetch>> fetches_;
  base::WeakPtrFactory<TabNetwork> weak_factory_{this};
};

// The DevTools-like name of a request's type (document, script, fetch,
// xhr...), from its ResourceRequest's resource_type, destination and
// is_fetch_like_api.
std::string RequestTypeName(int resource_type,
                            int destination,
                            bool fetch_like);

}  // namespace airframe

#endif  // AIRSIDE_BROWSER_NETWORK_TAB_NETWORK_H_

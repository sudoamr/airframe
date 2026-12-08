#include "airside/browser/network/tab_network.h"

#include <algorithm>
#include <utility>

#include "base/base64.h"
#include "base/functional/bind.h"
#include "base/no_destructor.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_util.h"
#include "base/strings/string_view_util.h"
#include "base/task/sequenced_task_runner.h"
#include "net/base/net_errors.h"
#include "content/public/browser/browser_context.h"
#include "content/public/browser/storage_partition.h"
#include "content/public/browser/web_contents.h"
#include "services/network/public/mojom/fetch_api.mojom-shared.h"
#include "services/network/public/mojom/network_context.mojom.h"
#include "airside/browser/network/network_fetch.h"
#include "airside/browser/tab.h"
#include "third_party/blink/public/mojom/loader/resource_load_info.mojom-shared.h"

namespace airframe {

namespace {

constexpr base::TimeDelta kDefaultHold = base::Seconds(60);
constexpr size_t kMaxBody = 10 * 1024 * 1024;
constexpr size_t kMaxTabBodies = 64 * 1024 * 1024;

std::string Lower(const std::string* text) {
  return text ? base::ToLowerASCII(*text) : std::string();
}

base::unexpected<std::string> Error(const std::string& code,
                                    const std::string& message) {
  return base::unexpected(code + ": " + message);
}

}  // namespace

// ---- NetworkPlan -------------------------------------------------------------

NetworkPlan::NetworkPlan() = default;
NetworkPlan::NetworkPlan(NetworkPlan&&) = default;
NetworkPlan& NetworkPlan::operator=(NetworkPlan&&) = default;
NetworkPlan::~NetworkPlan() = default;

void NetworkPlan::Add(const Edits& edits) {
  Edits to_request;
  to_request.request = true;
  Edits to_response;
  if (edits.request) {
    to_request.set = edits.set;
    to_request.replace = edits.replace;
    to_request.headers = edits.headers;
    to_request.body = edits.body;
  } else {
    to_response.set = edits.set;
    to_response.replace = edits.replace;
    to_response.headers = edits.headers;
    to_response.body = edits.body;
  }
  to_response.status = edits.status;
  to_request.block = edits.block;
  to_request.fail = edits.fail;
  to_request.throttle = edits.throttle;
  to_request.url = edits.url;
  to_request.method = edits.method;
  request.request = true;
  request.Merge(to_request);
  response.Merge(to_response);
}

// ---- TabNetwork --------------------------------------------------------------

namespace {
std::set<TabNetwork*>& Registry() {
  static base::NoDestructor<std::set<TabNetwork*>> all;
  return *all;
}
}  // namespace

// static
const std::set<TabNetwork*>& TabNetwork::All() {
  return Registry();
}

TabNetwork::TabNetwork(Tab* tab) : tab_(tab) {
  Registry().insert(this);
}

TabNetwork::~TabNetwork() {
  Registry().erase(this);
  // A closing tab doesn't leave its requests hanging.
  weak_factory_.InvalidateWeakPtrs();
  std::map<std::string, Held> held = std::move(held_);
  held_.clear();
  for (auto& [id, h] : held) {
    h.request->Resume(Edits(), "tab");
  }
}

// static
std::string TabNetwork::NewId(const char* prefix) {
  static int next = 1;
  return prefix + base::NumberToString(next++);
}

NetworkPlan TabNetwork::PlanFor(const GURL& url,
                                const std::string& method,
                                const std::string& type) const {
  NetworkPlan plan;
  for (const Rule& rule : rules_) {
    if (rule.url.Matches(url) &&
        (rule.method.empty() || base::EqualsCaseInsensitiveASCII(rule.method, method)) &&
        (rule.type.empty() || rule.type == type)) {
      plan.Add(rule.edits);
      plan.rules.push_back(rule.id);
    }
  }
  return plan;
}

std::optional<base::TimeDelta> TabNetwork::BreakpointFor(
    const GURL& url,
    const std::string& method,
    const std::string& type,
    bool response) const {
  for (const Breakpoint& breakpoint : breakpoints_) {
    if (breakpoint.response == response && breakpoint.url.Matches(url) &&
        (breakpoint.method.empty() ||
         base::EqualsCaseInsensitiveASCII(breakpoint.method, method)) &&
        (breakpoint.type.empty() || breakpoint.type == type)) {
      return breakpoint.timeout;
    }
  }
  return std::nullopt;
}

void TabNetwork::Hold(const std::string& id,
                      HeldRequest* held,
                      base::TimeDelta timeout) {
  Held& entry = held_[id];
  entry.request = held;
  entry.timer = std::make_unique<base::OneShotTimer>();
  entry.timer->Start(FROM_HERE, timeout,
                     base::BindOnce(&TabNetwork::OnHoldTimeout,
                                    base::Unretained(this), id));
  held_order_.push_back(id);
  base::DictValue paused = held->PausedJson();
  paused.Set("timeout_ms", static_cast<int>(timeout.InMilliseconds()));
  base::DictValue event = paused.Clone();
  event.Set("type", "network.paused");
  Emit(std::move(event));
  // The oldest waiter gets it.
  if (!waiters_.empty()) {
    auto first = waiters_.begin();
    Done done = std::move(first->second.done);
    waiters_.erase(first);
    std::move(done).Run(base::Value(std::move(paused)));
  }
}

void TabNetwork::Unhold(const std::string& id) {
  if (held_.erase(id)) {
    std::erase(held_order_, id);
    Emit(base::DictValue()
             .Set("type", "network.resumed")
             .Set("id", id)
             .Set("by", "page"));
  }
}

void TabNetwork::OnHoldTimeout(const std::string& id) {
  auto it = held_.find(id);
  if (it == held_.end()) {
    return;
  }
  HeldRequest* request = it->second.request;
  held_.erase(it);
  std::erase(held_order_, id);
  Emit(base::DictValue()
           .Set("type", "network.resumed")
           .Set("id", id)
           .Set("by", "timeout"));
  request->Resume(Edits(), "timeout");
}

// ---- Bodies ------------------------------------------------------------------

TabNetwork::Body& TabNetwork::BodyFor(const std::string& key) {
  auto [it, made] = bodies_.try_emplace(key);
  if (made) {
    body_order_.push_back(key);
  }
  return it->second;
}

void TabNetwork::AppendBody(const std::string& id,
                            bool request,
                            base::span<const uint8_t> bytes,
                            const std::string& mime_type) {
  Body& body = BodyFor(request ? id + ":request" : id);
  body.mime_type = mime_type;
  const size_t room = kMaxBody - std::min(kMaxBody, body.bytes.size());
  const size_t take = std::min(room, bytes.size());
  body.bytes.append(base::as_string_view(bytes.first(take)));
  body.truncated = body.truncated || take < bytes.size();
  body_bytes_ += take;
  Trim();
}

void TabNetwork::SetBody(const std::string& id,
                         bool request,
                         std::string bytes,
                         const std::string& mime_type) {
  Body& body = BodyFor(request ? id + ":request" : id);
  body_bytes_ -= body.bytes.size();
  body.truncated = bytes.size() > kMaxBody;
  if (body.truncated) {
    bytes.resize(kMaxBody);
  }
  body.bytes = std::move(bytes);
  body.mime_type = mime_type;
  body_bytes_ += body.bytes.size();
  Trim();
}

std::optional<std::string> TabNetwork::KeptBody(const std::string& id,
                                               bool request) const {
  auto it = bodies_.find(request ? id + ":request" : id);
  if (it == bodies_.end()) {
    return std::nullopt;
  }
  return it->second.bytes;
}

void TabNetwork::Trim() {
  while (body_bytes_ > kMaxTabBodies && body_order_.size() > 1) {
    auto it = bodies_.find(body_order_.front());
    body_order_.pop_front();
    if (it != bodies_.end()) {
      body_bytes_ -= it->second.bytes.size();
      bodies_.erase(it);
    }
  }
}

// ---- Events, throttling --------------------------------------------------------

void TabNetwork::Emit(base::DictValue event) {
  if (Tab::Owner* owner = tab_->owner()) {
    owner->OnTabEvent(tab_, std::move(event));
  }
}

content::StoragePartition* TabNetwork::Partition() const {
  return tab_->contents()->GetBrowserContext()->GetDefaultStoragePartition();
}

base::UnguessableToken TabNetwork::ThrottleToken(const std::string& preset) {
  // One token per preset: the network service's ThrottlingController is
  // the process's, keyed by it (as DevTools' per-frame tokens are).
  static base::NoDestructor<std::map<std::string, base::UnguessableToken>>
      tokens;
  auto [it, made] = tokens->try_emplace(preset, base::UnguessableToken::Create());
  std::optional<ThrottlePreset> conditions = ThrottlePresetNamed(preset);
  if (conditions) {
    // Again each time (cheap): a restarted network service has none.
    auto network_conditions = network::mojom::NetworkConditions::New();
    network_conditions->offline = conditions->offline;
    network_conditions->latency = base::Milliseconds(conditions->latency_ms);
    network_conditions->download_throughput = conditions->download_bytes_per_s;
    network_conditions->upload_throughput = conditions->upload_bytes_per_s;
    std::vector<network::mojom::MatchedNetworkConditionsPtr> list;
    list.push_back(network::mojom::MatchedNetworkConditions::New(
        std::string(), std::move(network_conditions)));
    Partition()->GetNetworkContext()->SetNetworkConditions(
        it->second, it->second, std::move(list));
  }
  return it->second;
}

// ---- Tools ---------------------------------------------------------------------

void TabNetwork::Call(const std::string& tool,
                      const base::DictValue& args,
                      Done done) {
  if (tool == "network.rule") {
    std::move(done).Run(AddRule(args));
  } else if (tool == "network.rules") {
    base::ListValue list;
    for (const Rule& rule : rules_) {
      list.Append(RuleJson(rule));
    }
    std::move(done).Run(base::Value(std::move(list)));
  } else if (tool == "network.unrule" || tool == "network.unbreak") {
    const bool rules = tool == "network.unrule";
    const std::string* id = args.FindString("id");
    if (args.FindBool("all").value_or(false)) {
      base::ListValue removed;
      if (rules) {
        for (const Rule& rule : rules_) {
          removed.Append(rule.id);
        }
        rules_.clear();
      } else {
        for (const Breakpoint& breakpoint : breakpoints_) {
          removed.Append(breakpoint.id);
        }
        breakpoints_.clear();
      }
      std::move(done).Run(
          base::Value(base::DictValue().Set("removed", std::move(removed))));
      return;
    }
    if (!id) {
      std::move(done).Run(Error("bad_request", "id (or all: true)"));
      return;
    }
    const size_t erased =
        rules ? std::erase_if(rules_, [&](const Rule& r) { return r.id == *id; })
              : std::erase_if(breakpoints_, [&](const Breakpoint& b) {
                  return b.id == *id;
                });
    if (!erased) {
      std::move(done).Run(
          Error("not_found", "no " + std::string(rules ? "rule " : "breakpoint ") +
                                 *id + " on this tab"));
      return;
    }
    std::move(done).Run(base::Value(
        base::DictValue().Set("removed", base::ListValue().Append(*id))));
  } else if (tool == "network.break") {
    std::move(done).Run(AddBreakpoint(args));
  } else if (tool == "network.breakpoints") {
    base::ListValue list;
    for (const Breakpoint& breakpoint : breakpoints_) {
      list.Append(BreakpointJson(breakpoint));
    }
    base::ListValue held;
    for (const std::string& id : held_order_) {
      held.Append(held_.at(id).request->PausedJson());
    }
    std::move(done).Run(base::Value(base::DictValue()
                                        .Set("breakpoints", std::move(list))
                                        .Set("held", std::move(held))));
  } else if (tool == "network.wait") {
    Wait(args, std::move(done));
  } else if (tool == "network.continue" || tool == "network.fulfill" ||
             tool == "network.fail") {
    std::move(done).Run(Answer(tool, args));
  } else if (tool == "network.body") {
    std::move(done).Run(GetBody(args));
  } else if (tool == "network.fetch") {
    Fetch(args, std::move(done));
  } else {
    std::move(done).Run(Error("not_found", "no tool " + tool));
  }
}

base::expected<base::Value, std::string> TabNetwork::AddRule(
    const base::DictValue& args) {
  const std::string* url = args.FindString("url");
  base::expected<UrlPattern, std::string> pattern =
      UrlPattern::Parse(url ? *url : std::string());
  if (!pattern.has_value()) {
    return Error("bad_request", pattern.error());
  }
  base::expected<Edits, std::string> edits = Edits::FromArgs(args);
  if (!edits.has_value()) {
    return Error("bad_request", edits.error());
  }
  if (edits->empty()) {
    return Error("bad_request",
                 "a rule needs an edit: set, replace, headers, status, body, "
                 "block, fail or throttle");
  }
  if (edits->url || edits->method) {
    return Error("bad_request", "new_url and method_to go with continue");
  }
  Rule rule;
  rule.id = NewId("n_");
  rule.url = std::move(pattern).value();
  rule.method = base::ToUpperASCII(Lower(args.FindString("method")));
  rule.type = Lower(args.FindString("type"));
  rule.edits = std::move(edits).value();
  if (!rule.edits.throttle.empty()) {
    ThrottleToken(rule.edits.throttle);  // its conditions, before requests
  }
  base::DictValue json = RuleJson(rule);
  rules_.push_back(std::move(rule));
  return base::Value(std::move(json));
}

base::expected<base::Value, std::string> TabNetwork::AddBreakpoint(
    const base::DictValue& args) {
  const std::string* url = args.FindString("url");
  base::expected<UrlPattern, std::string> pattern =
      UrlPattern::Parse(url ? *url : std::string());
  if (!pattern.has_value()) {
    return Error("bad_request", pattern.error());
  }
  const std::string stage = Lower(args.FindString("stage"));
  if (!stage.empty() && stage != "request" && stage != "response") {
    return Error("bad_request", "stage: request or response");
  }
  Breakpoint breakpoint;
  breakpoint.id = NewId("b_");
  breakpoint.url = std::move(pattern).value();
  breakpoint.method = base::ToUpperASCII(Lower(args.FindString("method")));
  breakpoint.type = Lower(args.FindString("type"));
  breakpoint.response = stage == "response";
  breakpoint.timeout = kDefaultHold;
  if (std::optional<int> timeout = args.FindInt("timeout_ms")) {
    if (*timeout <= 0 || *timeout > 3600 * 1000) {
      return Error("bad_request", "timeout_ms: 1 to 3600000");
    }
    breakpoint.timeout = base::Milliseconds(*timeout);
  }
  base::DictValue json = BreakpointJson(breakpoint);
  breakpoints_.push_back(std::move(breakpoint));
  return base::Value(std::move(json));
}

base::expected<base::Value, std::string> TabNetwork::Answer(
    const std::string& tool,
    const base::DictValue& args) {
  const std::string* id = args.FindString("id");
  if (!id) {
    return Error("bad_request", "id: the held request's");
  }
  auto it = held_.find(*id);
  if (it == held_.end()) {
    return Error("not_found", "no request " + *id + " held on this tab");
  }
  base::expected<Edits, std::string> parsed = Edits::FromArgs(args);
  if (!parsed.has_value()) {
    return Error("bad_request", parsed.error());
  }
  Edits edits = std::move(parsed).value();
  if (tool == "network.fulfill") {
    edits.request = false;
    if (!edits.status) {
      edits.status = 200;
    }
    if (!edits.body) {
      edits.body = std::string();
    }
  } else if (tool == "network.fail") {
    if (!edits.fail) {
      const std::string* reason = args.FindString("reason");
      std::optional<int> error =
          reason ? NetErrorFromName(*reason) : std::optional<int>(net::ERR_FAILED);
      if (!error || *error >= 0) {
        return Error("bad_request", "reason: one of Chrome's net errors");
      }
      edits.fail = error;
    }
  }
  HeldRequest* request = it->second.request;
  held_.erase(it);
  std::erase(held_order_, *id);
  Emit(base::DictValue()
           .Set("type", "network.resumed")
           .Set("id", *id)
           .Set("by", tool.substr(sizeof("network.") - 1)));
  request->Resume(std::move(edits), "continue");
  return base::Value(base::DictValue().Set("id", *id));
}

base::expected<base::Value, std::string> TabNetwork::GetBody(
    const base::DictValue& args) {
  const std::string* id = args.FindString("id");
  if (!id) {
    return Error("bad_request", "id: a request's");
  }
  const bool request = args.FindBool("request").value_or(false);
  auto it = bodies_.find(request ? *id + ":request" : *id);
  if (it == bodies_.end()) {
    return Error("not_found", "no " + std::string(request ? "request " : "") +
                                  "body for " + *id +
                                  " on this tab (none, not yet, or dropped)");
  }
  const Body& body = it->second;
  base::DictValue result;
  result.Set("id", *id);
  result.Set("mime_type", body.mime_type);
  result.Set("size", static_cast<int>(body.bytes.size()));
  result.Set("truncated", body.truncated);
  if (base::IsStringUTF8(body.bytes)) {
    result.Set("body", body.bytes);
  } else {
    result.Set("body_base64", base::Base64Encode(body.bytes));
  }
  return base::Value(std::move(result));
}

void TabNetwork::Wait(const base::DictValue& args, Done done) {
  if (!held_order_.empty()) {
    std::move(done).Run(
        base::Value(held_.at(held_order_.front()).request->PausedJson()));
    return;
  }
  const int id = next_waiter_++;
  Waiter& waiter = waiters_[id];
  waiter.done = std::move(done);
  if (std::optional<int> timeout = args.FindInt("timeout_ms");
      timeout && *timeout > 0) {
    waiter.timer = std::make_unique<base::OneShotTimer>();
    waiter.timer->Start(FROM_HERE, base::Milliseconds(*timeout),
                        base::BindOnce(&TabNetwork::OnWaitTimeout,
                                       base::Unretained(this), id));
  }
}

void TabNetwork::OnWaitTimeout(int id) {
  auto it = waiters_.find(id);
  if (it == waiters_.end()) {
    return;
  }
  Done done = std::move(it->second.done);
  waiters_.erase(it);
  std::move(done).Run(Error("timeout", "no request was held in time"));
}

void TabNetwork::Fetch(const base::DictValue& args, Done done) {
  base::expected<std::unique_ptr<NetworkFetch>, std::string> fetch =
      NetworkFetch::Create(this, args);
  if (!fetch.has_value()) {
    std::move(done).Run(base::unexpected(fetch.error()));
    return;
  }
  NetworkFetch* raw = fetch->get();
  fetches_.push_back(std::move(fetch).value());
  raw->Start(base::BindOnce(&TabNetwork::OnFetched, weak_factory_.GetWeakPtr(),
                            raw, std::move(done)));
}

void TabNetwork::OnFetched(NetworkFetch* fetch,
                           Done done,
                           base::expected<base::Value, std::string> result) {
  // Not from inside its own callback.
  auto it = std::ranges::find_if(
      fetches_, [&](const auto& f) { return f.get() == fetch; });
  if (it != fetches_.end()) {
    base::SequencedTaskRunner::GetCurrentDefault()->DeleteSoon(
        FROM_HERE, std::move(*it));
    fetches_.erase(it);
  }
  std::move(done).Run(std::move(result));
}

base::DictValue TabNetwork::RuleJson(const Rule& rule) const {
  base::DictValue json;
  json.Set("id", rule.id);
  json.Set("url", rule.url.text());
  if (!rule.method.empty()) {
    json.Set("method", rule.method);
  }
  if (!rule.type.empty()) {
    json.Set("type", rule.type);
  }
  rule.edits.AddTo(json);
  return json;
}

base::DictValue TabNetwork::BreakpointJson(const Breakpoint& breakpoint) const {
  base::DictValue json;
  json.Set("id", breakpoint.id);
  json.Set("url", breakpoint.url.text());
  if (!breakpoint.method.empty()) {
    json.Set("method", breakpoint.method);
  }
  if (!breakpoint.type.empty()) {
    json.Set("type", breakpoint.type);
  }
  json.Set("stage", breakpoint.response ? "response" : "request");
  json.Set("timeout_ms", static_cast<int>(breakpoint.timeout.InMilliseconds()));
  return json;
}

// ---- Types ----------------------------------------------------------------------

std::string RequestTypeName(int resource_type, int destination, bool fetch_like) {
  using blink::mojom::ResourceType;
  using network::mojom::RequestDestination;
  switch (static_cast<ResourceType>(resource_type)) {
    case ResourceType::kMainFrame:
    case ResourceType::kSubFrame:
    case ResourceType::kNavigationPreloadMainFrame:
    case ResourceType::kNavigationPreloadSubFrame:
      return "document";
    case ResourceType::kStylesheet:
      return "stylesheet";
    case ResourceType::kScript:
    case ResourceType::kWorker:
    case ResourceType::kSharedWorker:
    case ResourceType::kServiceWorker:
    case ResourceType::kJson:
      return "script";
    case ResourceType::kImage:
    case ResourceType::kFavicon:
      return "image";
    case ResourceType::kFontResource:
      return "font";
    case ResourceType::kMedia:
      return "media";
    case ResourceType::kPrefetch:
      return "prefetch";
    case ResourceType::kXhr:
      return fetch_like ? "fetch" : "xhr";
    case ResourceType::kPing:
      return "ping";
    case ResourceType::kCspReport:
      return "csp_report";
    case ResourceType::kSubResource:
    case ResourceType::kObject:
    case ResourceType::kPluginResource:
      break;
  }
  switch (static_cast<RequestDestination>(destination)) {
    case RequestDestination::kDocument:
    case RequestDestination::kIframe:
    case RequestDestination::kFrame:
    case RequestDestination::kFencedframe:
      return "document";
    case RequestDestination::kStyle:
      return "stylesheet";
    case RequestDestination::kScript:
    case RequestDestination::kWorker:
    case RequestDestination::kSharedWorker:
    case RequestDestination::kServiceWorker:
      return "script";
    case RequestDestination::kImage:
      return "image";
    case RequestDestination::kFont:
      return "font";
    case RequestDestination::kAudio:
    case RequestDestination::kVideo:
      return "media";
    case RequestDestination::kTrack:
      return "texttrack";
    case RequestDestination::kManifest:
      return "manifest";
    default:
      break;
  }
  return fetch_like ? "fetch" : "other";
}

}  // namespace airframe

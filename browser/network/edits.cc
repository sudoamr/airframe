#include "airside/browser/network/edits.h"

#include <algorithm>
#include <utility>

#include "base/base64.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_split.h"
#include "base/strings/string_util.h"
#include "base/strings/stringprintf.h"
#include "net/base/net_errors.h"
#include "net/http/http_request_headers.h"
#include "net/http/http_response_headers.h"
#include "net/http/http_status_code.h"
#include "net/http/http_util.h"
#include "third_party/re2/src/re2/re2.h"

namespace airframe {

// ---- UrlPattern -------------------------------------------------------------

UrlPattern::UrlPattern() = default;
UrlPattern::UrlPattern(const UrlPattern&) = default;
UrlPattern& UrlPattern::operator=(const UrlPattern&) = default;
UrlPattern::~UrlPattern() = default;

// static
base::expected<UrlPattern, std::string> UrlPattern::Parse(std::string text) {
  if (text.empty()) {
    return base::unexpected("url: a pattern (a part of the URL, a glob, or "
                            "/regex/)");
  }
  UrlPattern pattern;
  pattern.text_ = text;
  std::string regex;
  if (text.size() > 2 && text.front() == '/' && text.back() == '/') {
    regex = text.substr(1, text.size() - 2);
  } else if (text.find_first_of("*?") != std::string::npos) {
    for (const char c : text) {
      if (c == '*') {
        regex += ".*";
      } else if (c == '?') {
        regex += ".";
      } else {
        regex += RE2::QuoteMeta(std::string(1, c));
      }
    }
  } else {
    return pattern;  // a part of the URL
  }
  auto re = std::make_shared<const re2::RE2>(regex, RE2::Quiet);
  if (!re->ok()) {
    return base::unexpected("url: not a regex: " + re->error());
  }
  pattern.re_ = std::move(re);
  return pattern;
}

bool UrlPattern::Matches(const GURL& url) const {
  const std::string& spec = url.possibly_invalid_spec();
  if (!re_) {
    return spec.find(text_) != std::string::npos;
  }
  return RE2::PartialMatch(spec, *re_);
}

// ---- JSON paths ---------------------------------------------------------------

namespace {

// One step of a path: a key, an index, every child (*), or every key so
// named at any depth (..name).
struct Step {
  enum Kind { kKey, kAny, kDeep } kind = kKey;
  std::string key;
};

std::optional<std::vector<Step>> ParsePath(std::string_view path) {
  std::vector<Step> steps;
  if (path.starts_with("$")) {
    path.remove_prefix(1);
  }
  bool deep = false;
  std::string current;
  bool have = false;
  auto flush = [&] {
    if (!have) {
      return;
    }
    Step step;
    step.kind = deep ? Step::kDeep : (current == "*" ? Step::kAny : Step::kKey);
    step.key = current;
    steps.push_back(std::move(step));
    current.clear();
    have = false;
    deep = false;
  };
  for (size_t i = 0; i < path.size(); ++i) {
    const char c = path[i];
    if (c == '.') {
      flush();
      if (i + 1 < path.size() && path[i + 1] == '.') {
        deep = true;
        ++i;
      }
    } else if (c == '[') {
      flush();
      const size_t end = path.find(']', i);
      if (end == std::string_view::npos) {
        return std::nullopt;
      }
      std::string_view inside = path.substr(i + 1, end - i - 1);
      if (inside.size() >= 2 && (inside.front() == '"' || inside.front() == '\'') &&
          inside.back() == inside.front()) {
        inside = inside.substr(1, inside.size() - 2);
      }
      current = std::string(inside);
      have = true;
      flush();
      i = end;
    } else {
      current += c;
      have = true;
    }
  }
  flush();
  if (steps.empty()) {
    return std::nullopt;
  }
  return steps;
}

// A scanner over JSON text that finds where values are, without parsing
// numbers (so nothing else in the body changes, big ids included).
class JsonScanner {
 public:
  explicit JsonScanner(std::string_view text) : text_(text) {}

  // The spans (begin, end) of the values `steps` lead to.
  bool Find(const std::vector<Step>& steps,
            std::vector<std::pair<size_t, size_t>>& spans) {
    size_t pos = 0;
    SkipSpace(pos);
    size_t end = 0;
    if (!Value(pos, steps, 0, spans, end)) {
      return false;
    }
    SkipSpace(end);
    return end == text_.size();
  }

 private:
  void SkipSpace(size_t& pos) const {
    while (pos < text_.size() && (text_[pos] == ' ' || text_[pos] == '\n' ||
                                  text_[pos] == '\r' || text_[pos] == '\t')) {
      ++pos;
    }
  }

  // A string at `pos`: its end, and its value (escapes decoded, as far as
  // keys need).
  bool String(size_t pos, size_t& end, std::string* value) const {
    if (pos >= text_.size() || text_[pos] != '"') {
      return false;
    }
    for (size_t i = pos + 1; i < text_.size(); ++i) {
      const char c = text_[i];
      if (c == '"') {
        end = i + 1;
        if (value) {
          const std::string quoted(text_.substr(pos, end - pos));
          std::optional<base::Value> parsed = base::JSONReader::Read(
              quoted, base::JSON_PARSE_RFC);
          *value = parsed && parsed->is_string() ? parsed->GetString()
                                                 : quoted.substr(1);
        }
        return true;
      }
      if (c == '\\') {
        ++i;
      }
    }
    return false;
  }

  // The value at `pos` (where steps[depth...] still apply): its end.
  bool Value(size_t pos,
             const std::vector<Step>& steps,
             size_t depth,
             std::vector<std::pair<size_t, size_t>>& spans,
             size_t& end) {
    if (pos >= text_.size()) {
      return false;
    }
    const char c = text_[pos];
    const bool more = depth < steps.size();
    if (c == '{' || c == '[') {
      const bool object = c == '{';
      size_t i = pos + 1;
      SkipSpace(i);
      size_t index = 0;
      if (i < text_.size() && text_[i] == (object ? '}' : ']')) {
        end = i + 1;
        return true;
      }
      while (i < text_.size()) {
        std::string key;
        if (object) {
          size_t key_end = 0;
          if (!String(i, key_end, &key)) {
            return false;
          }
          i = key_end;
          SkipSpace(i);
          if (i >= text_.size() || text_[i] != ':') {
            return false;
          }
          ++i;
          SkipSpace(i);
        } else {
          key = base::NumberToString(index++);
        }
        const size_t value_begin = i;
        size_t value_end = 0;
        // Which steps apply inside this child.
        bool hit = false;
        bool keep_deep = false;
        if (more) {
          const Step& step = steps[depth];
          if (step.kind == Step::kAny) {
            hit = true;
          } else if (step.kind == Step::kKey) {
            hit = key == step.key;
          } else {
            hit = object && key == step.key;
            keep_deep = true;
          }
        }
        if (hit && depth + 1 == steps.size()) {
          if (!Value(value_begin, steps, steps.size() + 1, spans, value_end)) {
            return false;
          }
          spans.emplace_back(value_begin, value_end);
        } else if (hit) {
          if (!Value(value_begin, steps, depth + 1, spans, value_end)) {
            return false;
          }
        } else if (keep_deep) {
          // ..name looks further down.
          if (!Value(value_begin, steps, depth, spans, value_end)) {
            return false;
          }
        } else {
          if (!Value(value_begin, steps, steps.size() + 1, spans, value_end)) {
            return false;
          }
        }
        i = value_end;
        SkipSpace(i);
        if (i < text_.size() && text_[i] == ',') {
          ++i;
          SkipSpace(i);
          continue;
        }
        if (i < text_.size() && text_[i] == (object ? '}' : ']')) {
          end = i + 1;
          return true;
        }
        return false;
      }
      return false;
    }
    if (c == '"') {
      return String(pos, end, nullptr);
    }
    // A number, true, false or null.
    size_t i = pos;
    while (i < text_.size() && text_[i] != ',' && text_[i] != '}' &&
           text_[i] != ']' && text_[i] != ' ' && text_[i] != '\n' &&
           text_[i] != '\r' && text_[i] != '\t') {
      ++i;
    }
    if (i == pos) {
      return false;
    }
    end = i;
    return true;
  }

  std::string_view text_;
};

}  // namespace

std::optional<std::string> SetJsonPath(std::string_view body,
                                       std::string_view path,
                                       std::string_view json) {
  std::optional<std::vector<Step>> steps = ParsePath(path);
  if (!steps) {
    return std::nullopt;
  }
  std::vector<std::pair<size_t, size_t>> spans;
  JsonScanner scanner(body);
  if (!scanner.Find(*steps, spans) || spans.empty()) {
    return std::nullopt;
  }
  // Inner spans of a ..name inside another one's value: the outer wins.
  std::ranges::sort(spans);
  std::string out;
  size_t at = 0;
  for (const auto& [begin, end] : spans) {
    if (begin < at) {
      continue;
    }
    out.append(body.substr(at, begin - at));
    out.append(json);
    at = end;
  }
  out.append(body.substr(at));
  return out;
}

// ---- Net errors and presets ---------------------------------------------------

std::optional<int> NetErrorFromName(std::string_view name) {
  std::string upper = base::ToUpperASCII(name);
  if (upper.starts_with("NET::")) {
    upper = upper.substr(5);
  }
  if (!upper.starts_with("ERR_")) {
    upper = "ERR_" + upper;
  }
#define NET_ERROR(label, value) \
  if (upper == "ERR_" #label) { \
    return value;               \
  }
#include "net/base/net_error_list.h"
#undef NET_ERROR
  return std::nullopt;
}

std::optional<ThrottlePreset> ThrottlePresetNamed(std::string_view name) {
  // DevTools' presets (front_end/core/sdk/NetworkManager.ts).
  if (name == "offline") {
    return ThrottlePreset{.offline = true};
  }
  if (name == "slow-3g" || name == "3g") {
    return ThrottlePreset{.latency_ms = 400 * 5,
                          .download_bytes_per_s = 500 * 1000 / 8 * .8,
                          .upload_bytes_per_s = 500 * 1000 / 8 * .8};
  }
  if (name == "fast-3g" || name == "slow-4g") {
    return ThrottlePreset{.latency_ms = 150 * 3.75,
                          .download_bytes_per_s = 1.6 * 1000 * 1000 / 8 * .9,
                          .upload_bytes_per_s = 750 * 1000 / 8 * .9};
  }
  if (name == "fast-4g") {
    return ThrottlePreset{.latency_ms = 60 * 2.75,
                          .download_bytes_per_s = 9 * 1000 * 1000 / 8 * .9,
                          .upload_bytes_per_s = 1.5 * 1000 * 1000 / 8 * .9};
  }
  return std::nullopt;
}

// ---- Edits ----------------------------------------------------------------------

Edits::Edits() = default;
Edits::Edits(const Edits&) = default;
Edits& Edits::operator=(const Edits&) = default;
Edits::Edits(Edits&&) = default;
Edits& Edits::operator=(Edits&&) = default;
Edits::~Edits() = default;

namespace {

// A value given for --set: JSON as it is, anything else as a string.
std::string JsonText(const base::Value& value) {
  if (value.is_string()) {
    std::optional<base::Value> parsed =
        base::JSONReader::Read(value.GetString(), base::JSON_PARSE_RFC);
    if (parsed) {
      return value.GetString();
    }
  }
  return base::WriteJson(value).value_or("null");
}

// [[a, b], ...], [{"<first>": a, "<second>": b}] or {a: b}: the pairs.
std::optional<std::vector<std::pair<std::string, const base::Value*>>> Pairs(
    const base::Value& value,
    const char* first,
    const char* second) {
  std::vector<std::pair<std::string, const base::Value*>> pairs;
  if (const base::DictValue* dict = value.GetIfDict()) {
    for (const auto [key, item] : *dict) {
      pairs.emplace_back(key, &item);
    }
    return pairs;
  }
  const base::ListValue* list = value.GetIfList();
  if (!list) {
    return std::nullopt;
  }
  for (const base::Value& item : *list) {
    if (const base::ListValue* pair = item.GetIfList();
        pair && pair->size() == 2 && (*pair)[0].is_string()) {
      pairs.emplace_back((*pair)[0].GetString(), &(*pair)[1]);
    } else if (const base::DictValue* dict = item.GetIfDict()) {
      const std::string* key = dict->FindString(first);
      const base::Value* v = dict->Find(second);
      if (!key || !v) {
        return std::nullopt;
      }
      pairs.emplace_back(*key, v);
    } else {
      return std::nullopt;
    }
  }
  return pairs;
}

}  // namespace

// static
base::expected<Edits, std::string> Edits::FromArgs(const base::DictValue& args) {
  Edits edits;
  edits.request = args.FindBool("request").value_or(false);
  if (const base::Value* set = args.Find("set")) {
    auto pairs = Pairs(*set, "path", "value");
    if (!pairs) {
      return base::unexpected("set: [{\"path\", \"value\"}] or {path: value}");
    }
    for (const auto& [path, value] : *pairs) {
      if (!ParsePath(path)) {
        return base::unexpected("set: not a path: " + path);
      }
      edits.set.emplace_back(path, JsonText(*value));
    }
  }
  if (const base::Value* replace = args.Find("replace")) {
    auto pairs = Pairs(*replace, "old", "new");
    if (!pairs) {
      return base::unexpected("replace: [{\"old\", \"new\"}] or {old: new}");
    }
    for (const auto& [from, to] : *pairs) {
      if (from.empty() || !to->is_string()) {
        return base::unexpected("replace: text for text");
      }
      edits.replace.emplace_back(from, to->GetString());
    }
  }
  if (const base::Value* headers = args.Find("headers")) {
    auto pairs = Pairs(*headers, "name", "value");
    if (!pairs) {
      return base::unexpected("headers: {name: value|null}");
    }
    for (const auto& [name, value] : *pairs) {
      if (!net::HttpUtil::IsValidHeaderName(name) ||
          !(value->is_none() || (value->is_string() &&
                                 net::HttpUtil::IsValidHeaderValue(
                                     value->GetString())))) {
        return base::unexpected("headers: not a valid header: " + name);
      }
      edits.headers.emplace_back(
          name, value->is_string() ? std::optional(value->GetString())
                                   : std::nullopt);
    }
  }
  if (const base::Value* status = args.Find("status")) {
    if (!status->is_int() || status->GetInt() < 100 ||
        status->GetInt() > 999) {
      return base::unexpected("status: an HTTP status, 100-999");
    }
    edits.status = status->GetInt();
  }
  if (const base::Value* body = args.Find("body")) {
    if (!body->is_string()) {
      return base::unexpected("body: text (or body_base64)");
    }
    edits.body = body->GetString();
  }
  if (const std::string* body = args.FindString("body_base64")) {
    std::string bytes;
    if (!base::Base64Decode(*body, &bytes)) {
      return base::unexpected("body_base64: not base64");
    }
    edits.body = std::move(bytes);
  }
  edits.block = args.FindBool("block").value_or(false);
  if (const std::string* fail = args.FindString("fail")) {
    edits.fail = NetErrorFromName(*fail);
    if (!edits.fail || *edits.fail >= 0) {
      return base::unexpected("fail: one of Chrome's net errors, e.g. "
                              "ERR_CONNECTION_REFUSED, ERR_TIMED_OUT, "
                              "ERR_NAME_NOT_RESOLVED");
    }
  }
  if (const std::string* throttle = args.FindString("throttle")) {
    if (!ThrottlePresetNamed(*throttle)) {
      return base::unexpected(
          "throttle: offline, slow-3g, fast-3g, slow-4g or fast-4g");
    }
    edits.throttle = *throttle;
  }
  if (const std::string* url = args.FindString("new_url")) {
    GURL gurl(*url);
    if (!gurl.is_valid() || !gurl.SchemeIsHTTPOrHTTPS()) {
      return base::unexpected("new_url: an http(s) URL");
    }
    edits.url = gurl;
  }
  if (const std::string* method = args.FindString("method_to")) {
    if (!net::HttpUtil::IsToken(*method)) {
      return base::unexpected("method_to: an HTTP method");
    }
    edits.method = *method;
  }
  return edits;
}

void Edits::AddTo(base::DictValue& dict) const {
  if (request) {
    dict.Set("request", true);
  }
  if (!set.empty()) {
    base::ListValue list;
    for (const auto& [path, json] : set) {
      list.Append(base::DictValue().Set("path", path).Set("value", json));
    }
    dict.Set("set", std::move(list));
  }
  if (!replace.empty()) {
    base::ListValue list;
    for (const auto& [from, to] : replace) {
      list.Append(base::DictValue().Set("old", from).Set("new", to));
    }
    dict.Set("replace", std::move(list));
  }
  if (!headers.empty()) {
    base::ListValue list;
    for (const auto& [name, value] : headers) {
      base::DictValue header;
      header.Set("name", name);
      header.Set("value", value ? base::Value(*value) : base::Value());
      list.Append(std::move(header));
    }
    dict.Set("headers", std::move(list));
  }
  if (status) {
    dict.Set("status", *status);
  }
  if (body) {
    if (base::IsStringUTF8(*body)) {
      dict.Set("body", *body);
    } else {
      dict.Set("body_base64", base::Base64Encode(*body));
    }
  }
  if (block) {
    dict.Set("block", true);
  }
  if (fail) {
    dict.Set("fail", net::ErrorToShortString(*fail));
  }
  if (!throttle.empty()) {
    dict.Set("throttle", throttle);
  }
  if (url) {
    dict.Set("new_url", url->spec());
  }
  if (method) {
    dict.Set("method_to", *method);
  }
}

bool Edits::empty() const {
  return set.empty() && replace.empty() && headers.empty() && !status &&
         !body && !block && !fail && throttle.empty() && !url && !method;
}

int Edits::net_error() const {
  return fail ? *fail : net::ERR_BLOCKED_BY_CLIENT;
}

void Edits::Merge(const Edits& later) {
  // Each edit keeps its own side: a request edit merged into response edits
  // is kept apart by the callers (they merge request rules and response
  // rules separately).
  request = request || later.request;
  set.insert(set.end(), later.set.begin(), later.set.end());
  replace.insert(replace.end(), later.replace.begin(), later.replace.end());
  headers.insert(headers.end(), later.headers.begin(), later.headers.end());
  if (later.status) {
    status = later.status;
  }
  if (later.body) {
    body = later.body;
  }
  block = block || later.block;
  if (later.fail) {
    fail = later.fail;
  }
  if (!later.throttle.empty()) {
    throttle = later.throttle;
  }
  if (later.url) {
    url = later.url;
  }
  if (later.method) {
    method = later.method;
  }
}

std::string Edits::EditBody(std::string text) const {
  if (body) {
    text = *body;
  }
  for (const auto& [path, json] : set) {
    if (std::optional<std::string> edited = SetJsonPath(text, path, json)) {
      text = std::move(*edited);
    }
  }
  for (const auto& [from, to] : replace) {
    base::ReplaceSubstringsAfterOffset(&text, 0, from, to);
  }
  return text;
}

void Edits::EditRequestHeaders(net::HttpRequestHeaders& request_headers) const {
  for (const auto& [name, value] : headers) {
    if (value) {
      request_headers.SetHeader(name, *value);
    } else {
      request_headers.RemoveHeader(name);
    }
  }
}

scoped_refptr<net::HttpResponseHeaders> Edits::EditResponseHeaders(
    const net::HttpResponseHeaders& original) const {
  auto edited =
      base::MakeRefCounted<net::HttpResponseHeaders>(original.raw_headers());
  if (status) {
    edited->ReplaceStatusLine(base::StringPrintf(
        "HTTP/%d.%d %d %s", original.GetHttpVersion().major_value(),
        original.GetHttpVersion().minor_value(), *status,
        std::string(net::GetHttpReasonPhrase(*status, "")).c_str()));
  }
  for (const auto& [name, value] : headers) {
    if (value) {
      edited->SetHeader(name, *value);
    } else {
      edited->RemoveHeader(name);
    }
  }
  return edited;
}

scoped_refptr<net::HttpResponseHeaders> MockHeaders(
    int status,
    const std::vector<std::pair<std::string, std::optional<std::string>>>&
        headers,
    std::string_view body) {
  auto mock = base::MakeRefCounted<net::HttpResponseHeaders>(
      net::HttpUtil::AssembleRawHeaders(base::StringPrintf(
          "HTTP/1.1 %d %s\r\n\r\n", status,
          std::string(net::GetHttpReasonPhrase(status, "")).c_str())));
  bool typed = false;
  for (const auto& [name, value] : headers) {
    if (value) {
      mock->SetHeader(name, *value);
      typed = typed || base::EqualsCaseInsensitiveASCII(name, "content-type");
    }
  }
  if (!typed && !body.empty()) {
    // What a person mocking JSON or HTML means, else text.
    const std::string_view start =
        base::TrimWhitespaceASCII(body, base::TRIM_LEADING);
    mock->SetHeader("Content-Type",
                    start.starts_with("{") || start.starts_with("[")
                        ? "application/json"
                        : start.starts_with("<") ? "text/html; charset=utf-8"
                                                 : "text/plain; charset=utf-8");
  }
  mock->SetHeader("Content-Length", base::NumberToString(body.size()));
  return mock;
}

}  // namespace airframe

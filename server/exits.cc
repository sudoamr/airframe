#include "airside/server/exits.h"

#include <algorithm>
#include <array>
#include <memory>
#include <utility>

#include "base/functional/bind.h"
#include "base/json/json_writer.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/ref_counted.h"
#include "base/rand_util.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_util.h"
#include "build/build_config.h"
#include "third_party/icu/source/common/unicode/unistr.h"
#include "third_party/icu/source/i18n/unicode/calendar.h"
#include "third_party/icu/source/i18n/unicode/timezone.h"
#include "airside/server/lib_json.h"

namespace airside::server {

namespace {

constexpr int kTimeoutMs = 15000;
// Exits screened at once.
constexpr int kParallel = 8;
constexpr char kClassifyUrl[] = "https://tcpip.incolumitas.com/classify";

struct Service {
  const char* url;
  const char* country_key;
  const char* timezone_key;
  const char* ip_key;
};
constexpr auto kServices = std::to_array<Service>({
    {"https://ipinfo.io/json", "country", "timezone", "ip"},
    {"https://ipapi.co/json/", "country_code", "timezone", "ip"},
});

void OnFetched(void* userdata, bool ok, const char* json) {
  std::unique_ptr<FetchCallback> done(static_cast<FetchCallback*>(userdata));
  if (!ok) {
    std::move(*done).Run(
        base::unexpected(ErrorFromJson(json ? json : "", "fetch failed")));
    return;
  }
  std::optional<base::Value> reply = ReadJson(json ? json : "");
  if (!reply || !reply->is_dict()) {
    std::move(*done).Run(base::unexpected(Error{"internal", "bad fetch reply"}));
    return;
  }
  std::move(*done).Run(std::move(reply->GetDict()));
}

// A successful reply's body as a JSON object.
std::optional<base::DictValue> JsonBody(
    const base::expected<base::DictValue, Error>& reply) {
  if (!reply.has_value()) {
    return std::nullopt;
  }
  const int status = reply->FindInt("status").value_or(0);
  const std::string* body = reply->FindString("body");
  if (status < 200 || status >= 300 || !body) {
    return std::nullopt;
  }
  std::optional<base::Value> json = ReadJson(*body);
  if (!json || !json->is_dict()) {
    return std::nullopt;
  }
  return std::move(json->GetDict());
}

// The OS tcpip.incolumitas.com scored highest for the connection
// ({"avg_score_os_class": {"Linux": 5.9, "Mac OS": 16.2, ...}}), or empty.
std::string ClassifiedOs(const base::expected<base::DictValue, Error>& reply) {
  std::optional<base::DictValue> dict = JsonBody(reply);
  const base::DictValue* scores =
      dict ? dict->FindDict("avg_score_os_class") : nullptr;
  std::string os;
  double best = 0;
  if (scores) {
    for (const auto [name, score] : *scores) {
      if (score.is_double() && score.GetDouble() > best) {
        best = score.GetDouble();
        os = name;
      }
    }
  }
  return os;
}

base::DictValue JsonRequest(const char* url) {
  return base::DictValue()
      .Set("url", url)
      .Set("headers", base::DictValue().Set("Accept", "application/json"))
      .Set("timeout_ms", kTimeoutMs);
}

std::optional<int32_t> OffsetNow(const std::string& id);

// LocateExit: a location service, then optionally the classifier.
class Lookup {
 public:
  Lookup(airframe_profile_t* profile, bool region_only,
         base::OnceCallback<void(std::optional<base::DictValue>)> done)
      : profile_(profile), region_only_(region_only), done_(std::move(done)) {}

  void Try(size_t index) {
    if (index >= kServices.size()) {
      Finish(std::nullopt);
      return;
    }
    auto request = JsonRequest(kServices[index].url);
    if (region_only_) {
      request.Set("timeout_ms", 2500);
    }
    Fetch(profile_, request,
          base::BindOnce(&Lookup::OnLocated, base::Unretained(this), index));
  }

 private:
  void OnLocated(size_t index, base::expected<base::DictValue, Error> reply) {
    const Service& service = kServices[index];
    std::optional<base::DictValue> dict = JsonBody(reply);
    const std::string* country =
        dict ? dict->FindString(service.country_key) : nullptr;
    const std::string* timezone =
        dict ? dict->FindString(service.timezone_key) : nullptr;
    if (!country || !timezone || country->size() != 2 ||
        !std::ranges::all_of(*country, [](char c) { return c >= 'A' && c <= 'Z'; }) ||
        timezone->empty() || !OffsetNow(*timezone)) {
      Try(index + 1);
      return;
    }
    const std::string* ip = dict->FindString(service.ip_key);
    exit_.Set("ip", ip ? *ip : std::string());
    exit_.Set("country", *country);
    exit_.Set("timezone", *timezone);
    if (region_only_) {
      Finish(std::move(exit_));
      return;
    }
    Fetch(profile_, JsonRequest(kClassifyUrl),
          base::BindOnce(&Lookup::OnClassified, base::Unretained(this)));
  }

  void OnClassified(base::expected<base::DictValue, Error> reply) {
    const std::string os = ClassifiedOs(reply);
    exit_.Set("os", os);
    // Whether sites see the same OS in its connections as in the browser
    // (fingerprinting services flag os_mismatch otherwise).
    exit_.Set("os_matches", ExitOsMatchesBrowser(os));
    Finish(std::move(exit_));
  }

  void Finish(std::optional<base::DictValue> exit) {
    std::move(done_).Run(std::move(exit));
    delete this;
  }

  const raw_ptr<airframe_profile_t> profile_;
  const bool region_only_;
  base::OnceCallback<void(std::optional<base::DictValue>)> done_;
  base::DictValue exit_;
};

// ScreenExits. Each fetch holds a reference, so it lives until the last
// one replies (after `done`, those end with "closed" as the probe closes).
class Screen : public base::RefCounted<Screen> {
 public:
  Screen(airframe_profile_t* probe,
         std::string proxy_template,
         int max_attempts,
         base::OnceCallback<void(std::optional<std::string>)> done)
      : probe_(probe),
        template_(std::move(proxy_template)),
        attempts_left_(max_attempts),
        done_(std::move(done)) {}

  void Start() {
    for (int i = 0; i < kParallel; ++i) {
      Next();
    }
    MaybeFinish();
  }

 private:
  friend class base::RefCounted<Screen>;
  ~Screen() = default;

  void Next() {
    if (!done_ || attempts_left_ <= 0) {
      return;
    }
    --attempts_left_;
    ++pending_;
    std::string url = FillSessionToken(template_);
    // A relay and network context of its own for this exit (the lib's),
    // fresh connections through it.
    base::DictValue request = base::DictValue()
                                  .Set("url", kClassifyUrl)
                                  .Set("proxy", url)
                                  .Set("timeout_ms", kTimeoutMs);
    Fetch(probe_, request,
          base::BindOnce(&Screen::OnClassified, base::WrapRefCounted(this),
                         std::move(url)));
  }

  void OnClassified(std::string url,
                    base::expected<base::DictValue, Error> reply) {
    --pending_;
    if (done_ && ExitOsMatchesBrowser(ClassifiedOs(reply))) {
      std::move(done_).Run(std::move(url));
    }
    Next();
    MaybeFinish();
  }

  void MaybeFinish() {
    if (pending_ == 0 && done_) {
      std::move(done_).Run(std::nullopt);
    }
  }

  const raw_ptr<airframe_profile_t> probe_;
  const std::string template_;
  int attempts_left_;
  int pending_ = 0;
  base::OnceCallback<void(std::optional<std::string>)> done_;
};

// The zone's offset from UTC now, in ms; nullopt for an unknown id.
std::optional<int32_t> OffsetNow(const std::string& id) {
  std::unique_ptr<icu::TimeZone> zone(
      id.empty() ? icu::TimeZone::detectHostTimeZone()
                 : icu::TimeZone::createTimeZone(
                       icu::UnicodeString::fromUTF8(id)));
  if (!zone || *zone == icu::TimeZone::getUnknown()) {
    return std::nullopt;
  }
  int32_t raw = 0;
  int32_t dst = 0;
  UErrorCode status = U_ZERO_ERROR;
  zone->getOffset(icu::Calendar::getNow(), /*local=*/false, raw, dst, status);
  if (U_FAILURE(status)) {
    return std::nullopt;
  }
  return raw + dst;
}

}  // namespace

bool TimeZonesMatch(const std::string& a, const std::string& b) {
  if (a == b) {
    return true;
  }
  const std::optional<int32_t> offset_a = OffsetNow(a);
  return offset_a && offset_a == OffsetNow(b);
}

std::string FillSessionToken(const std::string& proxy) {
  std::string url = proxy;
  const size_t at = url.find(kSessionToken);
  if (at != std::string::npos) {
    url.replace(at, std::size(kSessionToken) - 1,
                "tw" + base::ToLowerASCII(
                           base::HexEncode(base::RandBytesAsVector(6))));
  }
  return url;
}

bool ExitOsMatchesBrowser(const std::string& os) {
#if BUILDFLAG(IS_MAC)
  return os == "Mac OS" || os == "iOS";
#elif BUILDFLAG(IS_LINUX)
  return os == "Linux";
#else
  return false;
#endif
}

void Fetch(airframe_profile_t* profile,
           const base::DictValue& request,
           FetchCallback done) {
  const std::string json = base::WriteJson(request).value_or("{}");
  airframe_profile_fetch(profile, json.c_str(), &OnFetched,
                       new FetchCallback(std::move(done)));
}

void LocateExit(airframe_profile_t* profile, bool region_only,
                base::OnceCallback<void(std::optional<base::DictValue>)> done) {
  (new Lookup(profile, region_only, std::move(done)))->Try(0);
}

void ScreenExits(airframe_profile_t* probe,
                 const std::string& proxy_template,
                 int max_attempts,
                 base::OnceCallback<void(std::optional<std::string>)> done) {
  base::MakeRefCounted<Screen>(probe, proxy_template, max_attempts,
                               std::move(done))
      ->Start();
}

}  // namespace airside::server

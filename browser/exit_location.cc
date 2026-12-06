#include "tewaza/browser/exit_location.h"

#include <array>
#include <memory>
#include <utility>

#include "base/functional/bind.h"
#include "base/json/json_reader.h"
#include "base/values.h"
#include "content/public/browser/storage_partition.h"
#include "net/traffic_annotation/network_traffic_annotation.h"
#include "services/network/public/cpp/resource_request.h"
#include "services/network/public/cpp/simple_url_loader.h"
#include "services/network/public/mojom/url_loader_factory.mojom.h"
#include "tewaza/browser/profile.h"
#include "url/gurl.h"

namespace tewaza {

namespace {

constexpr net::NetworkTrafficAnnotationTag kTrafficAnnotation =
    net::DefineNetworkTrafficAnnotation("tewaza_exit_location", R"(
      semantics {
        sender: "Tewaza exit location"
        description:
          "Where a profile's traffic leaves (its proxy's exit), so its time "
          "zone and language match what sites geolocate."
        trigger: "A session or profile created with a proxy."
        data: "None; the service sees the exit address."
        destination: OTHER
      }
      policy {
        cookies_allowed: NO
        setting: "Give the install's timezone and locale explicitly."
        policy_exception_justification: "Not a Chrome feature."
      })");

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

class Lookup {
 public:
  Lookup(Profile* profile,
         base::OnceCallback<void(std::optional<ExitLocation>)> callback)
      : factory_(profile->GetDefaultStoragePartition()
                     ->GetURLLoaderFactoryForBrowserProcess()),
        callback_(std::move(callback)) {}

  void Start() { Try(0); }

 private:
  void Try(size_t index) {
    if (index >= kServices.size()) {
      std::move(callback_).Run(std::nullopt);
      delete this;
      return;
    }
    auto request = std::make_unique<network::ResourceRequest>();
    request->url = GURL(kServices[index].url);
    request->credentials_mode = network::mojom::CredentialsMode::kOmit;
    request->headers.SetHeader("Accept", "application/json");
    loader_ = network::SimpleURLLoader::Create(std::move(request),
                                               kTrafficAnnotation);
    loader_->SetTimeoutDuration(base::Seconds(15));
    loader_->DownloadToString(
        factory_.get(),
        base::BindOnce(&Lookup::OnBody, base::Unretained(this), index),
        64 * 1024);
  }

  void OnBody(size_t index, std::optional<std::string> body) {
    const Service& service = kServices[index];
    std::optional<base::Value> json =
        body ? base::JSONReader::Read(*body, base::JSON_PARSE_RFC)
             : std::nullopt;
    const base::DictValue* dict = json ? json->GetIfDict() : nullptr;
    const std::string* country =
        dict ? dict->FindString(service.country_key) : nullptr;
    const std::string* timezone =
        dict ? dict->FindString(service.timezone_key) : nullptr;
    if (!country || !timezone || country->size() != 2 || timezone->empty()) {
      Try(index + 1);
      return;
    }
    ExitLocation location;
    location.country = *country;
    location.timezone = *timezone;
    if (const std::string* ip = dict->FindString(service.ip_key)) {
      location.ip = *ip;
    }
    std::move(callback_).Run(std::move(location));
    delete this;
  }

  scoped_refptr<network::SharedURLLoaderFactory> factory_;
  base::OnceCallback<void(std::optional<ExitLocation>)> callback_;
  std::unique_ptr<network::SimpleURLLoader> loader_;
};

}  // namespace

void LookUpExitLocation(
    Profile* profile,
    base::OnceCallback<void(std::optional<ExitLocation>)> callback) {
  (new Lookup(profile, std::move(callback)))->Start();
}

}  // namespace tewaza

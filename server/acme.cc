#include "airside/server/acme.h"

#include <array>
#include <optional>
#include <utility>

#include "base/base64url.h"
#include "base/compiler_specific.h"
#include "base/containers/span.h"
#include "base/functional/bind.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/logging.h"
#include "base/memory/scoped_refptr.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_util.h"
#include "base/task/sequenced_task_runner.h"
#include "crypto/hash.h"
#include "net/base/elements_upload_data_stream.h"
#include "net/base/io_buffer.h"
#include "net/base/net_errors.h"
#include "net/base/network_handle.h"
#include "net/base/upload_bytes_element_reader.h"
#include "net/cert/x509_certificate.h"
#include "net/proxy_resolution/proxy_config_service_fixed.h"
#include "net/proxy_resolution/proxy_config_with_annotation.h"
#include "net/traffic_annotation/network_traffic_annotation.h"
#include "net/url_request/url_request.h"
#include "net/url_request/url_request_context.h"
#include "net/url_request/url_request_context_builder.h"
#include "third_party/boringssl/src/include/openssl/bio.h"
#include "third_party/boringssl/src/include/openssl/bn.h"
#include "third_party/boringssl/src/include/openssl/bytestring.h"
#include "third_party/boringssl/src/include/openssl/ec.h"
#include "third_party/boringssl/src/include/openssl/ec_key.h"
#include "third_party/boringssl/src/include/openssl/ecdsa.h"
#include "third_party/boringssl/src/include/openssl/evp.h"
#include "third_party/boringssl/src/include/openssl/mem.h"
#include "third_party/boringssl/src/include/openssl/nid.h"
#include "third_party/boringssl/src/include/openssl/pem.h"
#include "third_party/boringssl/src/include/openssl/x509.h"

namespace airside::server {

namespace {

constexpr net::NetworkTrafficAnnotationTag kAnnotation =
    net::DefineNetworkTrafficAnnotation("airside_acme", R"(
      semantics {
        sender: "airside share links"
        description:
          "Gets and renews the certificate for the person's own share "
          "hostname from Let's Encrypt (ACME), so links to a tab open over "
          "HTTPS."
        trigger: "Sharing is set up, or the certificate is near its end."
        data: "The hostname, an account key's public half, a CSR."
        destination: OTHER
        destination_other: "The ACME certificate authority (Let's Encrypt)."
      }
      policy {
        cookies_allowed: NO
        setting: "Airside > Settings > Sharing, or airside server relay."
        policy_exception_justification: "Not a browser feature."
      })");

// The whole order, at most.
constexpr base::TimeDelta kDeadline = base::Minutes(4);
constexpr base::TimeDelta kPoll = base::Seconds(2);

std::string B64(base::span<const uint8_t> bytes) {
  std::string out;
  base::Base64UrlEncode(bytes, base::Base64UrlEncodePolicy::OMIT_PADDING, &out);
  return out;
}

std::string B64(std::string_view text) {
  return B64(base::as_byte_span(text));
}

bssl::UniquePtr<EVP_PKEY> NewKey() {
  bssl::UniquePtr<EC_KEY> ec(EC_KEY_new_by_curve_name(NID_X9_62_prime256v1));
  if (!ec || !EC_KEY_generate_key(ec.get())) {
    return nullptr;
  }
  bssl::UniquePtr<EVP_PKEY> key(EVP_PKEY_new());
  if (!key || !EVP_PKEY_set1_EC_KEY(key.get(), ec.get())) {
    return nullptr;
  }
  return key;
}

std::string ToPem(EVP_PKEY* key) {
  bssl::UniquePtr<BIO> bio(BIO_new(BIO_s_mem()));
  if (!PEM_write_bio_PrivateKey(bio.get(), key, nullptr, nullptr, 0, nullptr,
                                nullptr)) {
    return std::string();
  }
  const uint8_t* data = nullptr;
  size_t size = 0;
  BIO_mem_contents(bio.get(), &data, &size);
  // SAFETY: BIO_mem_contents gives the buffer and its size.
  return std::string(base::as_string_view(UNSAFE_BUFFERS(base::span(data, size))));
}

bssl::UniquePtr<EVP_PKEY> FromPem(const std::string& pem) {
  bssl::UniquePtr<BIO> bio(BIO_new_mem_buf(pem.data(), pem.size()));
  bssl::UniquePtr<EVP_PKEY> key(
      PEM_read_bio_PrivateKey(bio.get(), nullptr, nullptr, nullptr));
  if (!key || EVP_PKEY_id(key.get()) != EVP_PKEY_EC) {
    return nullptr;
  }
  return key;
}

// The account key's JWK, members in the order RFC 7638's thumbprint wants.
std::string Jwk(EVP_PKEY* key) {
  const EC_KEY* ec = EVP_PKEY_get0_EC_KEY(key);
  std::array<uint8_t, 65> point = {};
  if (EC_POINT_point2oct(EC_KEY_get0_group(ec), EC_KEY_get0_public_key(ec),
                         POINT_CONVERSION_UNCOMPRESSED, point.data(),
                         point.size(), nullptr) != point.size()) {
    return std::string();
  }
  const base::span<const uint8_t> all(point);
  return "{\"crv\":\"P-256\",\"kty\":\"EC\",\"x\":\"" +
         B64(all.subspan(1u, 32u)) + "\",\"y\":\"" + B64(all.subspan(33u, 32u)) +
         "\"}";
}

// ES256: r and s, 32 bytes each.
std::string Sign(EVP_PKEY* key, std::string_view input) {
  const auto digest = crypto::hash::Sha256(base::as_byte_span(input));
  bssl::UniquePtr<ECDSA_SIG> sig(ECDSA_do_sign(
      digest.data(), digest.size(), EVP_PKEY_get0_EC_KEY(key)));
  if (!sig) {
    return std::string();
  }
  std::array<uint8_t, 64> raw = {};
  const base::span<uint8_t> all(raw);
  if (!BN_bn2bin_padded(all.first(32u).data(), 32, ECDSA_SIG_get0_r(sig.get())) ||
      !BN_bn2bin_padded(all.last(32u).data(), 32, ECDSA_SIG_get0_s(sig.get()))) {
    return std::string();
  }
  return B64(raw);
}

// A CSR for `hostname`, DER.
std::string Csr(EVP_PKEY* key, const std::string& hostname) {
  bssl::UniquePtr<X509_REQ> req(X509_REQ_new());
  bssl::UniquePtr<X509_NAME> name(X509_NAME_new());
  if (!req || !name ||
      !X509_NAME_add_entry_by_txt(
          name.get(), "CN", MBSTRING_UTF8,
          reinterpret_cast<const uint8_t*>(hostname.c_str()), -1, -1, 0) ||
      !X509_REQ_set_subject_name(req.get(), name.get()) ||
      !X509_REQ_set_pubkey(req.get(), key)) {
    return std::string();
  }
  bssl::UniquePtr<GENERAL_NAMES> names(GENERAL_NAMES_new());
  GENERAL_NAME* dns = GENERAL_NAME_new();
  ASN1_IA5STRING* text = ASN1_IA5STRING_new();
  if (!names || !dns || !text ||
      !ASN1_STRING_set(text, hostname.data(),
                       static_cast<ossl_ssize_t>(hostname.size()))) {
    GENERAL_NAME_free(dns);
    ASN1_IA5STRING_free(text);
    return std::string();
  }
  GENERAL_NAME_set0_value(dns, GEN_DNS, text);
  if (!sk_GENERAL_NAME_push(names.get(), dns)) {
    GENERAL_NAME_free(dns);
    return std::string();
  }
  bssl::UniquePtr<X509_EXTENSION> extension(
      X509V3_EXT_i2d(NID_subject_alt_name, 0, names.get()));
  bssl::UniquePtr<STACK_OF(X509_EXTENSION)> extensions(
      sk_X509_EXTENSION_new_null());
  if (!extension || !extensions ||
      !sk_X509_EXTENSION_push(extensions.get(), extension.get())) {
    return std::string();
  }
  const bool added = X509_REQ_add_extensions(req.get(), extensions.get());
  sk_X509_EXTENSION_zero(extensions.get());  // `extension` frees itself
  if (!added || !X509_REQ_sign(req.get(), key, EVP_sha256())) {
    return std::string();
  }
  uint8_t* der = nullptr;
  const int size = i2d_X509_REQ(req.get(), &der);
  if (size <= 0) {
    return std::string();
  }
  bssl::UniquePtr<uint8_t> owned(der);
  // SAFETY: i2d_X509_REQ wrote `size` bytes there.
  return std::string(base::as_string_view(
      UNSAFE_BUFFERS(base::span(der, static_cast<size_t>(size)))));
}

std::optional<base::DictValue> ReadDict(const std::string& body) {
  return base::JSONReader::ReadDict(body, base::JSON_PARSE_RFC);
}

}  // namespace

// One HTTP request on Acme's context.
class Acme::Fetch : public net::URLRequest::Delegate {
 public:
  Fetch(net::URLRequestContext* context,
        const GURL& url,
        const std::string& method,
        const std::string& body,
        base::OnceCallback<void(Fetch*, Response)> done)
      : done_(std::move(done)),
        buffer_(base::MakeRefCounted<net::IOBufferWithSize>(16 * 1024)) {
    request_ = context->CreateRequest(url, net::DEFAULT_PRIORITY, this,
                                      kAnnotation,
                                      net::handles::kInvalidNetworkHandle);
    request_->set_method(method);
    if (method == "POST") {
      request_->SetExtraRequestHeaderByName("Content-Type",
                                            "application/jose+json", true);
      request_->set_upload(net::ElementsUploadDataStream::CreateWithReader(
          net::UploadOwnedBytesElementReader::CreateWithString(body)));
    }
    request_->Start();
  }

  // net::URLRequest::Delegate:
  void OnResponseStarted(net::URLRequest* request, int net_error) override {
    if (net_error != net::OK) {
      Done(net::ErrorToString(net_error));
      return;
    }
    response_.status = request->GetResponseCode();
    response_.location = request->GetResponseHeaderByName("Location");
    response_.nonce = request->GetResponseHeaderByName("Replay-Nonce");
    ReadMore();
  }

  void OnReadCompleted(net::URLRequest* request, int bytes_read) override {
    if (bytes_read < 0) {
      Done(net::ErrorToString(bytes_read));
      return;
    }
    if (bytes_read == 0) {
      Done(std::string());
      return;
    }
    Append(bytes_read);
    ReadMore();
  }

 private:
  void ReadMore() {
    while (done_) {
      const int n = request_->Read(buffer_.get(), buffer_->size());
      if (n == net::ERR_IO_PENDING) {
        return;
      }
      if (n <= 0) {
        Done(n < 0 ? net::ErrorToString(n) : std::string());
        return;
      }
      Append(n);
    }
  }

  void Append(int n) {
    response_.body.append(base::as_string_view(
        buffer_->span().first(static_cast<size_t>(n))));
    if (response_.body.size() > 1024 * 1024) {
      Done("the answer was too big");
    }
  }

  void Done(std::string error) {
    if (!done_) {
      return;
    }
    response_.error = std::move(error);
    // Not from inside the request's own callback.
    base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE, base::BindOnce(std::move(done_), this, std::move(response_)));
  }

  base::OnceCallback<void(Fetch*, Response)> done_;
  scoped_refptr<net::IOBufferWithSize> buffer_;
  std::unique_ptr<net::URLRequest> request_;
  Response response_;
};

struct Acme::Order {
  GURL directory;
  std::string hostname;
  ChallengeCallback challenge;
  DoneCallback done;

  bssl::UniquePtr<EVP_PKEY> account_key;
  std::string account_key_pem;
  std::string jwk;
  std::string thumbprint;
  std::string kid;
  std::string nonce;

  GURL new_nonce;
  GURL new_account;
  GURL new_order;
  GURL order;
  GURL finalize;
  GURL authorization;
  GURL challenge_url;
  GURL certificate;
  std::string token;
  bssl::UniquePtr<EVP_PKEY> key;
};

Acme::Acme() {
  net::URLRequestContextBuilder builder;
  builder.set_user_agent("Airside/0.1 (share links; ACME)");
  builder.DisableHttpCache();
  builder.set_proxy_config_service(std::make_unique<net::ProxyConfigServiceFixed>(
      net::ProxyConfigWithAnnotation::CreateDirect()));
  context_ = builder.Build();
}

Acme::~Acme() {
  fetches_.clear();
  if (order_ && order_->challenge && !order_->token.empty()) {
    order_->challenge.Run(order_->token, std::string());
  }
}

void Acme::Obtain(std::string directory,
                  std::string hostname,
                  std::string account_key_pem,
                  ChallengeCallback challenge,
                  DoneCallback done) {
  if (order_) {
    std::move(done).Run({.error = "a certificate is being requested already"});
    return;
  }
  order_ = std::make_unique<Order>();
  order_->directory = GURL(directory);
  order_->hostname = std::move(hostname);
  order_->challenge = std::move(challenge);
  order_->done = std::move(done);
  if (!account_key_pem.empty()) {
    order_->account_key = FromPem(account_key_pem);
    order_->account_key_pem = account_key_pem;
  }
  if (!order_->account_key) {
    order_->account_key = NewKey();
    order_->account_key_pem =
        order_->account_key ? ToPem(order_->account_key.get()) : std::string();
  }
  order_->jwk = order_->account_key ? Jwk(order_->account_key.get()) : "";
  if (order_->jwk.empty() || order_->account_key_pem.empty()) {
    Finish("can't make an account key");
    return;
  }
  order_->thumbprint =
      B64(crypto::hash::Sha256(base::as_byte_span(order_->jwk)));
  deadline_.Start(FROM_HERE, kDeadline,
                  base::BindOnce(&Acme::Finish, base::Unretained(this),
                                 "the certificate authority took too long"));
  Get("GET", order_->directory,
      base::BindOnce(&Acme::OnDirectory, weak_factory_.GetWeakPtr()));
}

void Acme::Start(const GURL& url,
                 const std::string& method,
                 const std::string& body,
                 ResponseCallback done) {
  fetches_.push_back(std::make_unique<Fetch>(
      context_.get(), url, method, body,
      base::BindOnce(
          [](base::WeakPtr<Acme> self, ResponseCallback done, Fetch* fetch,
             Response response) {
            if (!self) {
              return;
            }
            std::erase_if(self->fetches_,
                          [&](const auto& f) { return f.get() == fetch; });
            if (!self->order_) {
              return;  // it ended meanwhile
            }
            if (!response.nonce.empty()) {
              self->order_->nonce = response.nonce;
            }
            std::move(done).Run(std::move(response));
          },
          weak_factory_.GetWeakPtr(), std::move(done))));
}

void Acme::Get(const std::string& method,
               const GURL& url,
               ResponseCallback done) {
  Start(url, method, std::string(), std::move(done));
}

void Acme::Post(const GURL& url,
                std::optional<base::Value> payload,
                ResponseCallback done,
                bool retried) {
  if (!order_) {
    return;
  }
  base::DictValue header;
  header.Set("alg", "ES256");
  header.Set("nonce", order_->nonce);
  header.Set("url", url.spec());
  if (order_->kid.empty()) {
    std::optional<base::DictValue> jwk = ReadDict(order_->jwk);
    header.Set("jwk", std::move(*jwk));
  } else {
    header.Set("kid", order_->kid);
  }
  const std::string protected_part =
      B64(base::WriteJson(base::Value(std::move(header))).value_or("{}"));
  const std::string payload_part =
      payload ? B64(base::WriteJson(*payload).value_or("{}")) : std::string();
  const std::string signature = Sign(order_->account_key.get(),
                                     protected_part + "." + payload_part);
  base::DictValue body;
  body.Set("protected", protected_part);
  body.Set("payload", payload_part);
  body.Set("signature", signature);
  std::optional<base::Value> copy =
      payload ? std::optional<base::Value>(payload->Clone()) : std::nullopt;
  Start(url, "POST",
        base::WriteJson(base::Value(std::move(body))).value_or("{}"),
        base::BindOnce(&Acme::OnPosted, weak_factory_.GetWeakPtr(), url,
                       std::move(copy), retried, std::move(done)));
}

void Acme::OnPosted(GURL url,
                    std::optional<base::Value> payload,
                    bool retried,
                    ResponseCallback done,
                    Response response) {
  if (!retried && response.status == 400) {
    std::optional<base::DictValue> problem = ReadDict(response.body);
    const std::string* type = problem ? problem->FindString("type") : nullptr;
    if (type && type->ends_with(":badNonce")) {
      Post(url, std::move(payload), std::move(done), /*retried=*/true);
      return;
    }
  }
  std::move(done).Run(std::move(response));
}

std::string Acme::Problem(const std::string& what,
                          const Response& response) const {
  if (!response.error.empty()) {
    return "can't " + what + ": " + response.error;
  }
  std::string detail;
  if (std::optional<base::DictValue> problem = ReadDict(response.body)) {
    if (const std::string* d = problem->FindString("detail")) {
      detail = ": " + *d;
    }
  }
  return "can't " + what + " (" + base::NumberToString(response.status) + ")" +
         detail;
}

void Acme::OnDirectory(Response response) {
  std::optional<base::DictValue> directory = ReadDict(response.body);
  const std::string* new_nonce =
      directory ? directory->FindString("newNonce") : nullptr;
  const std::string* new_account =
      directory ? directory->FindString("newAccount") : nullptr;
  const std::string* new_order =
      directory ? directory->FindString("newOrder") : nullptr;
  if (response.status != 200 || !new_nonce || !new_account || !new_order) {
    Finish(Problem("reach the certificate authority", response));
    return;
  }
  order_->new_nonce = GURL(*new_nonce);
  order_->new_account = GURL(*new_account);
  order_->new_order = GURL(*new_order);
  Get("HEAD", order_->new_nonce,
      base::BindOnce(&Acme::OnNonce, weak_factory_.GetWeakPtr()));
}

void Acme::OnNonce(Response response) {
  if (order_->nonce.empty()) {
    Finish(Problem("get a nonce", response));
    return;
  }
  Post(order_->new_account,
       base::Value(base::DictValue().Set("termsOfServiceAgreed", true)),
       base::BindOnce(&Acme::OnAccount, weak_factory_.GetWeakPtr()));
}

void Acme::OnAccount(Response response) {
  if ((response.status != 200 && response.status != 201) ||
      response.location.empty()) {
    Finish(Problem("make an account", response));
    return;
  }
  order_->kid = response.location;
  base::ListValue identifiers;
  identifiers.Append(base::DictValue()
                         .Set("type", "dns")
                         .Set("value", order_->hostname));
  Post(order_->new_order,
       base::Value(base::DictValue().Set("identifiers", std::move(identifiers))),
       base::BindOnce(&Acme::OnOrder, weak_factory_.GetWeakPtr()));
}

void Acme::OnOrder(Response response) {
  std::optional<base::DictValue> order = ReadDict(response.body);
  const base::ListValue* authorizations =
      order ? order->FindList("authorizations") : nullptr;
  const std::string* finalize = order ? order->FindString("finalize") : nullptr;
  if (response.status != 201 || response.location.empty() || !authorizations ||
      authorizations->empty() || !(*authorizations)[0].is_string() ||
      !finalize) {
    Finish(Problem("order a certificate", response));
    return;
  }
  order_->order = GURL(response.location);
  order_->finalize = GURL(*finalize);
  order_->authorization = GURL((*authorizations)[0].GetString());
  Post(order_->authorization, std::nullopt,
       base::BindOnce(&Acme::OnAuthorization, weak_factory_.GetWeakPtr()));
}

void Acme::OnAuthorization(Response response) {
  std::optional<base::DictValue> authorization = ReadDict(response.body);
  const std::string* status =
      authorization ? authorization->FindString("status") : nullptr;
  if (response.status != 200 || !status) {
    Finish(Problem("read the authorization", response));
    return;
  }
  if (*status == "valid") {
    Finalize();  // proven already (a recent order)
    return;
  }
  if (!order_->challenge_url.is_empty()) {
    // Waiting for the CA to check.
    if (*status == "pending") {
      timer_.Start(FROM_HERE, kPoll,
                   base::BindOnce(&Acme::PollAuthorization,
                                  weak_factory_.GetWeakPtr()));
      return;
    }
    std::string detail;
    if (const base::ListValue* challenges =
            authorization->FindList("challenges")) {
      for (const base::Value& c : *challenges) {
        if (const base::DictValue* error = c.GetDict().FindDict("error")) {
          if (const std::string* d = error->FindString("detail")) {
            detail = ": " + *d;
          }
        }
      }
    }
    Finish("the certificate authority couldn't reach " + order_->hostname +
           " through the relay (" + *status + ")" + detail);
    return;
  }
  const base::ListValue* challenges = authorization->FindList("challenges");
  if (challenges) {
    for (const base::Value& c : *challenges) {
      const base::DictValue& challenge = c.GetDict();
      const std::string* type = challenge.FindString("type");
      const std::string* url = challenge.FindString("url");
      const std::string* token = challenge.FindString("token");
      if (type && *type == "http-01" && url && token) {
        order_->challenge_url = GURL(*url);
        order_->token = *token;
      }
    }
  }
  if (order_->challenge_url.is_empty()) {
    Finish("the certificate authority offered no http-01 challenge");
    return;
  }
  order_->challenge.Run(order_->token,
                        order_->token + "." + order_->thumbprint);
  // The answer reaches the server's listener first (another thread).
  timer_.Start(FROM_HERE, base::Seconds(1),
               base::BindOnce(
                   [](base::WeakPtr<Acme> self) {
                     if (self && self->order_) {
                       self->Post(self->order_->challenge_url,
                                  base::Value(base::DictValue()),
                                  base::BindOnce(&Acme::OnChallenge, self));
                     }
                   },
                   weak_factory_.GetWeakPtr()));
}

void Acme::OnChallenge(Response response) {
  if (response.status != 200) {
    Finish(Problem("start the challenge", response));
    return;
  }
  timer_.Start(FROM_HERE, kPoll,
               base::BindOnce(&Acme::PollAuthorization,
                              weak_factory_.GetWeakPtr()));
}

void Acme::PollAuthorization() {
  Post(order_->authorization, std::nullopt,
       base::BindOnce(&Acme::OnAuthorization, weak_factory_.GetWeakPtr()));
}

void Acme::Finalize() {
  order_->key = NewKey();
  const std::string csr =
      order_->key ? Csr(order_->key.get(), order_->hostname) : std::string();
  if (csr.empty()) {
    Finish("can't make a certificate request");
    return;
  }
  Post(order_->finalize,
       base::Value(base::DictValue().Set("csr", B64(csr))),
       base::BindOnce(&Acme::OnFinalized, weak_factory_.GetWeakPtr()));
}

void Acme::OnFinalized(Response response) {
  if (response.status != 200) {
    Finish(Problem("finalize the order", response));
    return;
  }
  OnOrderPolled(std::move(response));
}

void Acme::PollOrder() {
  Post(order_->order, std::nullopt,
       base::BindOnce(&Acme::OnOrderPolled, weak_factory_.GetWeakPtr()));
}

void Acme::OnOrderPolled(Response response) {
  std::optional<base::DictValue> order = ReadDict(response.body);
  const std::string* status = order ? order->FindString("status") : nullptr;
  if (response.status != 200 || !status) {
    Finish(Problem("read the order", response));
    return;
  }
  if (*status == "valid") {
    const std::string* certificate = order->FindString("certificate");
    if (!certificate) {
      Finish("the order has no certificate");
      return;
    }
    order_->certificate = GURL(*certificate);
    Post(order_->certificate, std::nullopt,
         base::BindOnce(&Acme::OnCertificate, weak_factory_.GetWeakPtr()));
    return;
  }
  if (*status == "processing" || *status == "pending" || *status == "ready") {
    timer_.Start(FROM_HERE, kPoll,
                 base::BindOnce(&Acme::PollOrder, weak_factory_.GetWeakPtr()));
    return;
  }
  Finish("the order failed (" + *status + ")");
}

void Acme::OnCertificate(Response response) {
  if (response.status != 200 || response.body.find("BEGIN CERTIFICATE") ==
                                    std::string::npos) {
    Finish(Problem("download the certificate", response));
    return;
  }
  net::CertificateList chain =
      net::X509Certificate::CreateCertificateListFromBytes(
          base::as_byte_span(response.body),
          net::X509Certificate::FORMAT_PEM_CERT_SEQUENCE);
  if (chain.empty()) {
    Finish("the certificate didn't parse");
    return;
  }
  Result result;
  result.chain_pem = response.body;
  result.key_pem = ToPem(order_->key.get());
  result.account_key_pem = order_->account_key_pem;
  result.expires = chain[0]->valid_expiry();
  timer_.Stop();
  deadline_.Stop();
  if (!order_->token.empty()) {
    order_->challenge.Run(order_->token, std::string());
  }
  std::unique_ptr<Order> order = std::move(order_);
  std::move(order->done).Run(std::move(result));
}

void Acme::Finish(std::string error) {
  if (!order_) {
    return;
  }
  timer_.Stop();
  deadline_.Stop();
  std::unique_ptr<Order> order = std::move(order_);
  if (!order->token.empty()) {
    order->challenge.Run(order->token, std::string());
  }
  LOG(WARNING) << "airside: certificate for " << order->hostname << ": "
               << error;
  Result result;
  result.error = std::move(error);
  result.account_key_pem = order->account_key_pem;
  std::move(order->done).Run(std::move(result));
}

}  // namespace airside::server

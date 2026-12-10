#include "airside/server/shares.h"

#include <algorithm>
#include <utility>
#include <vector>

#include "base/base64url.h"
#include "base/files/file_util.h"
#include "base/files/important_file_writer.h"
#include "base/functional/bind.h"
#include "base/functional/callback_helpers.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/logging.h"
#include "base/rand_util.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_util.h"
#include "base/task/bind_post_task.h"
#include "base/task/thread_pool.h"
#include "net/base/ip_address.h"
#include "net/cert/x509_certificate.h"
#include "airside/relay/protocol.h"
#include "airside/relay/websocket.h"
#include "airside/server/acme.h"
#include "airside/server/clients.h"
#include "airside/server/server.h"
#include "airside/server/tab_stream.h"
#include "airside/server/tabs.h"

namespace airside::server {

namespace {

constexpr int kDefaultTtl = 15 * 60;
constexpr int kMinTtl = 30;
constexpr int kMaxTtl = 24 * 60 * 60;
constexpr int kMaxUses = 10;
// Renew a certificate this long before it ends.
constexpr base::TimeDelta kRenewBefore = base::Days(30);
// A failed certificate request is tried again after this long (Let's
// Encrypt allows 5 failed validations an hour).
constexpr base::TimeDelta kRetryAfter = base::Hours(1);
constexpr size_t kMaxEnded = 200;

double Now() {
  return base::Time::Now().InSecondsFSinceUnixEpoch();
}

std::string RandomToken(size_t bytes) {
  std::string out;
  base::Base64UrlEncode(base::RandBytesAsVector(bytes),
                        base::Base64UrlEncodePolicy::OMIT_PADDING, &out);
  return out;
}

// What people read when a link doesn't open, by why it ended.
std::string EndedMessage(const std::string& reason) {
  if (reason == "expired") {
    return "This link has expired. Ask for a new one.";
  }
  if (reason == "revoked") {
    return "This link was turned off.";
  }
  if (reason == "closed") {
    return "The tab this link showed is closed.";
  }
  if (reason == "stopped") {
    return "This link ended (its server restarted). Ask for a new one.";
  }
  return "This link is done.";
}

// "relay://host:443/", "https://host" → "host:443", "host". A WebSocket
// relay (through Cloudflare) keeps its scheme and path:
// "wss://live.example.com/.tunnel".
std::string NormalizeRelay(std::string text) {
  text = std::string(base::TrimWhitespaceASCII(text, base::TRIM_ALL));
  for (std::string_view scheme : {"wss://", "ws://"}) {
    if (base::StartsWith(text, scheme, base::CompareCase::INSENSITIVE_ASCII)) {
      std::string rest = text.substr(scheme.size());
      const size_t slash = rest.find('/');
      std::string host = base::ToLowerASCII(rest.substr(0, slash));
      std::string path =
          slash == std::string::npos ? std::string() : rest.substr(slash);
      if (path.empty() || path == "/") {
        path = relay::kTunnelPath;
      }
      return std::string(scheme) + host + path;
    }
  }
  for (std::string_view scheme : {"relay://", "https://", "http://"}) {
    if (base::StartsWith(text, scheme, base::CompareCase::INSENSITIVE_ASCII)) {
      text = text.substr(scheme.size());
    }
  }
  while (!text.empty() && text.back() == '/') {
    text.pop_back();
  }
  return text;
}

// The relay's host, without a scheme, path, port or brackets.
std::string RelayHost(std::string relay) {
  for (std::string_view scheme : {"wss://", "ws://"}) {
    if (relay.starts_with(scheme)) {
      relay = relay.substr(scheme.size());
      relay = relay.substr(0, relay.find('/'));
    }
  }
  if (relay.starts_with("[")) {
    const size_t close = relay.find(']');
    return relay.substr(1, close == std::string::npos ? std::string::npos
                                                      : close - 1);
  }
  const size_t colon = relay.find(':');
  if (colon != std::string::npos && relay.find(':', colon + 1) ==
                                        std::string::npos) {
    return relay.substr(0, colon);
  }
  return relay;
}

void WritePrivate(const base::FilePath& path, std::string contents) {
  if (contents.empty()) {
    base::DeleteFile(path);
    return;
  }
  if (!base::ImportantFileWriter::WriteFileAtomically(path, contents)) {
    LOG(ERROR) << "airside: can't write " << path;
    return;
  }
  base::SetPosixFilePermissions(path, 0600);
}

std::string ReadText(const base::FilePath& path) {
  std::string text;
  base::ReadFileToString(path, &text);
  return text;
}

}  // namespace

// ---- A link's view of its tab ----------------------------------------------

// /s/<token>/stream: the link's tab as /stream gives it (tab_stream.h),
// for a browser somewhere else, so less: its viewer is a client of its own
// ("Shared link"); `rpc` reaches only the tab's prompts (tab.dialog,
// tab.permission, tab.menu, on this tab); the toolbar can't go to an
// address, and windows don't move. {t: "done"} is the page's Done.
class ShareStream : public Stream {
 public:
  ShareStream(Shares* shares,
              std::string share_id,
              std::string tab_id,
              const std::string& peer,
              RequestHandler::SendCallback send,
              base::OnceClosure ended)
      : shares_(shares->AsWeakPtrForStream()),
        share_id_(std::move(share_id)),
        tab_id_(std::move(tab_id)),
        send_(send),
        ended_(std::move(ended)),
        tabs_(shares->tabs()->AsWeakPtr()) {
    // The browser's address without its port, as the client's host.
    std::string host = peer.substr(0, peer.rfind(':'));
    base::TrimString(host, "[]", &host);
    client_ = shares->clients()->ConnectViewer("share", "Shared link",
                                               std::string(), host);
    tab_stream_ = std::make_unique<TabStream>(
        shares->tabs(), tab_id_,
        base::BindRepeating(&ShareStream::Call, weak_factory_.GetWeakPtr()),
        std::move(send),
        base::BindOnce(&ShareStream::OnTabStreamEnded,
                       weak_factory_.GetWeakPtr()));
  }

  ~ShareStream() override {
    tab_stream_.reset();
    if (tabs_) {
      tabs_->clients()->Drop(client_);
    }
    if (shares_) {
      shares_->OnStreamGone(share_id_, this);
    }
  }

  const std::string& client() const { return client_; }
  base::WeakPtr<ShareStream> AsWeakPtr() { return weak_factory_.GetWeakPtr(); }

  // Stream:
  void OnMessage(const std::string& message) override {
    std::optional<base::DictValue> event =
        base::JSONReader::ReadDict(message, base::JSON_PARSE_RFC);
    const std::string* type = event ? event->FindString("t") : nullptr;
    if (!type || !tab_stream_) {
      return;
    }
    if (*type == "done") {
      if (shares_) {
        shares_->OnStreamDone(share_id_);
      }
      return;
    }
    if (*type == "move") {
      return;  // its window is a phone's screen, not one placed on a Mac
    }
    if (*type == "ping") {
      return;  // the page's keepalive (Cloudflare closes quiet WebSockets)
    }
    if (*type == "hello") {
      // It's this link's own client, whatever it says.
      event->Set("client", client_);
      tab_stream_->OnMessage(base::WriteJson(*event).value_or("{}"));
      if (!said_hello_ && shares_) {
        said_hello_ = true;
        shares_->OnStreamHello(share_id_);
      }
      return;
    }
    tab_stream_->OnMessage(message);
  }

  // The link ended: the browser hears why, then the stream closes.
  void End(const std::string& reason) {
    if (!ended_) {
      return;
    }
    send_.Run("E" + base::WriteJson(base::DictValue().Set("reason", reason))
                        .value_or("{}"),
              /*binary=*/false);
    tab_stream_.reset();
    std::move(ended_).Run();
  }

 private:
  // The viewer's rpc: only the tab's prompts, only on this tab.
  void Call(const std::string& method,
            const base::DictValue& params,
            ResultCallback callback) {
    if (!tabs_ || (method != "tab.dialog" && method != "tab.permission" &&
                   method != "tab.menu")) {
      std::move(callback).Run(base::unexpected(
          Error{"forbidden", "a share link can't call " + method}));
      return;
    }
    base::DictValue p = params.Clone();
    p.Set("tab", tab_id_);
    tabs_->Call(method, p, std::move(callback));
  }

  void OnTabStreamEnded() {
    if (ended_) {
      std::move(ended_).Run();
    }
  }

  base::WeakPtr<Shares> shares_;
  const std::string share_id_;
  const std::string tab_id_;
  RequestHandler::SendCallback send_;
  base::OnceClosure ended_;
  base::WeakPtr<Tabs> tabs_;
  std::string client_;
  std::unique_ptr<TabStream> tab_stream_;
  bool said_hello_ = false;
  base::WeakPtrFactory<ShareStream> weak_factory_{this};
};

struct Shares::Share {
  std::string id;
  std::string token;
  std::string tab_id;
  std::string show_id;
  double created = 0;
  double expires = 0;
  int uses = 1;
  int used = 0;
  // The browser it's bound to: its cookie's value.
  std::string binding;
  std::string peer;
  bool opened = false;
  // It took the page from the agent: Done gives it back.
  bool paused_by_share = false;
  base::WeakPtr<ShareStream> stream;
  base::OneShotTimer expiry;
};

// ---- Shares ---------------------------------------------------------------

Shares::Shares(const base::FilePath& home,
               Tabs* tabs,
               Clients* clients,
               EmitCallback emit)
    : dir_(home.Append("sharing")),
      tabs_(tabs),
      clients_(clients),
      emit_(std::move(emit)),
      file_runner_(base::ThreadPool::CreateSequencedTaskRunner(
          {base::MayBlock(), base::TaskShutdownBehavior::BLOCK_SHUTDOWN})),
      acme_thread_("airside-acme") {
  acme_thread_.StartWithOptions(
      base::Thread::Options(base::MessagePumpType::IO, 0));
  acme_ = base::SequenceBound<Acme>(acme_thread_.task_runner());
  Load();
}

Shares::~Shares() {
  Shutdown();
  acme_.Reset();
  acme_thread_.Stop();
}

void Shares::Shutdown() {
  renew_timer_.Stop();
  std::vector<std::string> ids;
  for (const auto& [id, share] : shares_) {
    ids.push_back(id);
  }
  for (const std::string& id : ids) {
    End(id, "stopped");
  }
  link_.reset();
  server_ = nullptr;
}

base::WeakPtr<Shares> Shares::AsWeakPtrForStream() {
  return weak_factory_.GetWeakPtr();
}

void Shares::SetServer(Server* server) {
  server_ = server;
  Apply();
  // Renewals: checked twice a day.
  renew_timer_.Start(FROM_HERE, base::Hours(12),
                     base::BindRepeating(&Shares::MaybeRenew,
                                         base::Unretained(this), false));
}

// static
bool Shares::Handles(const std::string& method) {
  return method.starts_with("share.") || method.starts_with("sharing.");
}

void Shares::Call(const std::string& method,
                  const base::DictValue& params,
                  ResultCallback callback) {
  Result result =
      base::unexpected(Error{"unsupported", "unknown method " + method});
  if (method == "sharing.status") {
    result = base::Value(Status());
  } else if (method == "sharing.configure") {
    result = Configure(params);
  } else if (method == "sharing.renew") {
    if (const std::string why = NotReady();
        !settings_.enabled || Hostname().empty()) {
      result = base::unexpected(Error{"unavailable", why});
    } else {
      next_try_ = base::Time();
      MaybeRenew(/*force=*/true);
      result = base::Value(Status());
    }
  } else if (method == "share.create") {
    result = Create(params, std::string());
  } else if (method == "share.list") {
    result = base::Value(List());
  } else if (method == "share.revoke") {
    result = Revoke(params);
  }
  std::move(callback).Run(std::move(result));
}

std::string Shares::Hostname() const {
  if (!settings_.hostname.empty()) {
    return settings_.hostname;
  }
  // The relay's name; an address has none (set one with --hostname).
  const std::string host = RelayHost(settings_.relay);
  net::IPAddress address;
  if (address.AssignFromIPLiteral(host)) {
    return std::string();
  }
  return relay::NormalizeHost(host);
}

std::string Shares::NotReady() const {
  if (settings_.enabled && !settings_.relay.empty() && Hostname().empty()) {
    return "the relay is an address: give the links' hostname "
           "(`airside server relay --hostname <name>`)";
  }
  if (!settings_.enabled || settings_.relay.empty() ||
      settings_.token.empty() || Hostname().empty()) {
    return "Sharing isn't set up: it needs a relay of your own "
           "(https://airside.run/docs/sharing). Airside > Settings > "
           "Sharing, or `airside server relay --url <relay> --token <token>`";
  }
  if (certificate_.state != "valid") {
    std::string why = "the certificate for " + Hostname() + " isn't ready";
    if (certificate_.state == "requesting") {
      why += " (it's being requested; try again in a minute)";
    } else if (!certificate_.error.empty()) {
      why += ": " + certificate_.error;
    } else if (link_state_ != "connected") {
      why += " (the relay isn't connected: " +
             (link_message_.empty() ? link_state_ : link_message_) + ")";
    }
    return why;
  }
  return std::string();
}

base::DictValue Shares::Status() const {
  base::DictValue status;
  status.Set("enabled", settings_.enabled);
  status.Set("relay", settings_.relay);
  status.Set("token", !settings_.token.empty());
  status.Set("hostname", Hostname());
  status.Set("hostname_set", !settings_.hostname.empty());
  status.Set("acme", settings_.staging ? "staging" : "production");
  base::DictValue link;
  link.Set("state", link_state_);
  if (!link_message_.empty()) {
    link.Set("message", link_message_);
  }
  if (link_since_ > 0) {
    link.Set("since", link_since_);
  }
  status.Set("link", std::move(link));
  base::DictValue certificate;
  certificate.Set("state", certificate_.state);
  if (!certificate_.hostname.empty()) {
    certificate.Set("hostname", certificate_.hostname);
    certificate.Set("staging", certificate_.staging);
  }
  if (!certificate_.expires.is_null()) {
    certificate.Set("expires", certificate_.expires.InSecondsFSinceUnixEpoch());
  }
  if (!certificate_.error.empty()) {
    certificate.Set("error", certificate_.error);
  }
  status.Set("certificate", std::move(certificate));
  const std::string why = NotReady();
  status.Set("ready", why.empty() && link_state_ == "connected");
  if (!why.empty()) {
    status.Set("why", why);
  }
  status.Set("shares", List());
  return status;
}

Result Shares::Configure(const base::DictValue& params) {
  Settings next = settings_;
  if (std::optional<bool> enabled = params.FindBool("enabled")) {
    next.enabled = *enabled;
  }
  if (const std::string* relay = params.FindString("relay")) {
    next.relay = NormalizeRelay(*relay);
  }
  if (const std::string* token = params.FindString("token")) {
    const std::string trimmed(base::TrimWhitespaceASCII(*token, base::TRIM_ALL));
    if (!trimmed.empty() && !relay::ParseToken(trimmed)) {
      return base::unexpected(BadRequest(
          "that isn't a relay token (they look like ar1.<id>.<secret>: "
          "`airside relay token` on the relay prints one)"));
    }
    next.token = trimmed;
  }
  if (const std::string* hostname = params.FindString("hostname")) {
    const std::string trimmed(
        base::TrimWhitespaceASCII(*hostname, base::TRIM_ALL));
    next.hostname = relay::NormalizeHost(trimmed);
    if (!trimmed.empty() && next.hostname.empty()) {
      return base::unexpected(BadRequest("bad hostname " + trimmed));
    }
  }
  if (const std::string* acme = params.FindString("acme")) {
    if (*acme != "staging" && *acme != "production") {
      return base::unexpected(BadRequest("acme: staging or production"));
    }
    next.staging = *acme == "staging";
  }
  if (next.enabled && (next.relay.empty() || next.token.empty())) {
    return base::unexpected(
        BadRequest("sharing needs the relay's address and a token"));
  }
  const bool link_changed = next.enabled != settings_.enabled ||
                            next.relay != settings_.relay ||
                            next.token != settings_.token ||
                            next.hostname != settings_.hostname;
  const bool ca_changed = next.staging != settings_.staging;
  settings_ = next;
  Save();
  if (link_changed || ca_changed) {
    next_try_ = base::Time();
    if (link_changed) {
      link_.reset();
    }
    Apply();
  }
  EmitStatus();
  return base::Value(Status());
}

void Shares::Load() {
  base::CreateDirectory(dir_);
  base::SetPosixFilePermissions(dir_, 0700);
  std::optional<base::DictValue> settings = base::JSONReader::ReadDict(
      ReadText(dir_.Append("settings.json")), base::JSON_PARSE_RFC);
  if (settings) {
    settings_.enabled = settings->FindBool("enabled").value_or(false);
    if (const std::string* s = settings->FindString("relay")) {
      settings_.relay = *s;
    }
    if (const std::string* s = settings->FindString("token")) {
      settings_.token = *s;
    }
    if (const std::string* s = settings->FindString("hostname")) {
      settings_.hostname = *s;
    }
    if (const std::string* s = settings->FindString("acme")) {
      settings_.staging = *s == "staging";
    }
  }
  account_key_[0] = ReadText(dir_.Append("account-production.pem"));
  account_key_[1] = ReadText(dir_.Append("account-staging.pem"));
  std::optional<base::DictValue> cert = base::JSONReader::ReadDict(
      ReadText(dir_.Append("certificate.json")), base::JSON_PARSE_RFC);
  const std::string chain = ReadText(dir_.Append("certificate.pem"));
  const std::string key = ReadText(dir_.Append("certificate-key.pem"));
  if (cert && !chain.empty() && !key.empty()) {
    net::CertificateList list =
        net::X509Certificate::CreateCertificateListFromBytes(
            base::as_byte_span(chain),
            net::X509Certificate::FORMAT_PEM_CERT_SEQUENCE);
    if (!list.empty()) {
      const std::string* host = cert->FindString("hostname");
      certificate_.hostname = host ? *host : std::string();
      certificate_.staging = cert->FindBool("staging").value_or(false);
      certificate_.expires = list[0]->valid_expiry();
      certificate_.chain_pem = chain;
      certificate_.key_pem = key;
      certificate_.state = "valid";
    }
  }
}

void Shares::Save() {
  base::DictValue settings;
  settings.Set("enabled", settings_.enabled);
  settings.Set("relay", settings_.relay);
  settings.Set("token", settings_.token);
  settings.Set("hostname", settings_.hostname);
  settings.Set("acme", settings_.staging ? "staging" : "production");
  file_runner_->PostTask(
      FROM_HERE,
      base::BindOnce(&WritePrivate, dir_.Append("settings.json"),
                     base::WriteJsonWithOptions(
                         settings, base::JSONWriter::OPTIONS_PRETTY_PRINT)
                         .value_or("{}")));
}

void Shares::Apply() {
  if (!server_) {
    return;
  }
  const std::string hostname = Hostname();
  server_->SetShareHost(hostname);
  // The certificate on disk, if it's this hostname's from this CA.
  const bool matches = certificate_.hostname == hostname &&
                       certificate_.staging == settings_.staging &&
                       !certificate_.chain_pem.empty();
  if (matches && certificate_.expires > base::Time::Now()) {
    certificate_.state = "valid";
    certificate_.error.clear();
    server_->SetShareCertificate(certificate_.chain_pem, certificate_.key_pem);
  } else if (certificate_.state != "requesting") {
    certificate_.state = "none";
  }
  if (!settings_.enabled || settings_.relay.empty() ||
      settings_.token.empty() || hostname.empty()) {
    link_.reset();
    link_state_ = "off";
    link_message_.clear();
    link_since_ = 0;
    EmitStatus();
    return;
  }
  if (!link_) {
    std::optional<relay::Token> token = relay::ParseToken(settings_.token);
    if (!token) {
      link_state_ = "refused";
      link_message_ = "the token isn't a relay token";
      EmitStatus();
      return;
    }
    link_state_ = "connecting";
    link_message_.clear();
    link_ = std::make_unique<RelayLink>(
        settings_.relay, *token, std::vector<std::string>{hostname},
        server_->ShareConnections(),
        base::BindRepeating(&Shares::OnLinkState, weak_factory_.GetWeakPtr()));
  }
  MaybeRenew(/*force=*/false);
  EmitStatus();
}

void Shares::OnLinkState(RelayLink::State state, std::string message) {
  const char* name = "connecting";
  switch (state) {
    case RelayLink::State::kConnecting:
      name = "connecting";
      break;
    case RelayLink::State::kConnected:
      name = "connected";
      break;
    case RelayLink::State::kRetrying:
      name = "retrying";
      break;
    case RelayLink::State::kRefused:
      name = "refused";
      break;
  }
  if (!link_) {
    return;  // a link that went already
  }
  if (name == link_state_ && message == link_message_) {
    return;
  }
  // "connecting" between tries says nothing new.
  if (state == RelayLink::State::kConnecting && link_state_ != "off" &&
      link_state_ != "connected") {
    return;
  }
  if (state == RelayLink::State::kConnected || link_state_ == "connected") {
    link_since_ = Now();
  }
  link_state_ = name;
  link_message_ = std::move(message);
  LOG(INFO) << "airside: relay " << settings_.relay << ": " << link_state_
            << (link_message_.empty() ? "" : ": ") << link_message_;
  if (state == RelayLink::State::kConnected) {
    MaybeRenew(/*force=*/false);
  }
  EmitStatus();
}

void Shares::MaybeRenew(bool force) {
  const std::string hostname = Hostname();
  if (!server_ || !settings_.enabled || hostname.empty() ||
      certificate_.state == "requesting") {
    return;
  }
  const bool matches = certificate_.hostname == hostname &&
                       certificate_.staging == settings_.staging &&
                       !certificate_.chain_pem.empty();
  if (!force && matches &&
      certificate_.expires - base::Time::Now() > kRenewBefore) {
    return;
  }
  // http-01 comes through the relay: wait for it.
  if (link_state_ != "connected") {
    return;
  }
  if (!force && !next_try_.is_null() && base::Time::Now() < next_try_) {
    return;
  }
  certificate_.state = "requesting";
  certificate_.error.clear();
  const bool staging = settings_.staging;
  LOG(INFO) << "airside: asking " << (staging ? "Let's Encrypt (staging)"
                                              : "Let's Encrypt")
            << " for a certificate for " << hostname;
  auto done = base::BindPostTaskToCurrentDefault(base::BindOnce(
      [](base::WeakPtr<Shares> self, std::string hostname, bool staging,
         Acme::Result result) {
        if (self) {
          self->OnCertificate(hostname, staging, std::move(result.error),
                              std::move(result.chain_pem),
                              std::move(result.key_pem),
                              std::move(result.account_key_pem),
                              result.expires);
        }
      },
      weak_factory_.GetWeakPtr(), hostname, staging));
  acme_.AsyncCall(&Acme::Obtain)
      .WithArgs(std::string(staging ? Acme::kStaging : Acme::kProduction),
                hostname, account_key_[staging ? 1 : 0],
                base::BindPostTaskToCurrentDefault(base::BindRepeating(
                    &Shares::OnChallenge, weak_factory_.GetWeakPtr())),
                std::move(done));
  EmitStatus();
}

void Shares::OnChallenge(std::string token, std::string key_authorization) {
  if (server_) {
    server_->SetAcmeChallenge(std::move(token), std::move(key_authorization));
  }
}

void Shares::OnCertificate(std::string hostname,
                           bool staging,
                           std::string error,
                           std::string chain_pem,
                           std::string key_pem,
                           std::string account_key_pem,
                           base::Time expires) {
  if (!account_key_pem.empty() && account_key_[staging ? 1 : 0].empty()) {
    account_key_[staging ? 1 : 0] = account_key_pem;
    file_runner_->PostTask(
        FROM_HERE,
        base::BindOnce(&WritePrivate,
                       dir_.Append(staging ? "account-staging.pem"
                                           : "account-production.pem"),
                       account_key_pem));
  }
  if (!error.empty()) {
    LOG(WARNING) << "airside: no certificate for " << hostname << ": "
                 << error;
    // The old one still serves while it's good.
    const bool keep = certificate_.hostname == hostname &&
                      certificate_.staging == staging &&
                      certificate_.expires > base::Time::Now();
    certificate_.state = keep ? "valid" : "error";
    certificate_.error = std::move(error);
    next_try_ = base::Time::Now() + kRetryAfter;
    EmitStatus();
    return;
  }
  LOG(INFO) << "airside: a certificate for " << hostname << " until "
            << expires;
  certificate_.state = "valid";
  certificate_.error.clear();
  certificate_.hostname = hostname;
  certificate_.staging = staging;
  certificate_.expires = expires;
  certificate_.chain_pem = chain_pem;
  certificate_.key_pem = key_pem;
  next_try_ = base::Time();
  base::DictValue info;
  info.Set("hostname", hostname);
  info.Set("staging", staging);
  info.Set("expires", expires.InSecondsFSinceUnixEpoch());
  file_runner_->PostTask(
      FROM_HERE, base::BindOnce(&WritePrivate, dir_.Append("certificate.pem"),
                                chain_pem));
  file_runner_->PostTask(
      FROM_HERE,
      base::BindOnce(&WritePrivate, dir_.Append("certificate-key.pem"),
                     key_pem));
  file_runner_->PostTask(
      FROM_HERE,
      base::BindOnce(&WritePrivate, dir_.Append("certificate.json"),
                     base::WriteJson(info).value_or("{}")));
  if (server_ && hostname == Hostname() && staging == settings_.staging) {
    server_->SetShareCertificate(chain_pem, key_pem);
  }
  EmitStatus();
}

void Shares::EmitStatus() {
  emit_.Run(base::DictValue()
                .Set("type", "sharing.updated")
                .Set("sharing", Status()));
}

// ---- Links ------------------------------------------------------------------

base::DictValue Shares::ShareJson(const Share& share) const {
  base::DictValue d;
  d.Set("id", share.id);
  d.Set("url", "https://" + Hostname() + "/s/" + share.token);
  d.Set("tab_id", share.tab_id);
  if (!share.show_id.empty()) {
    d.Set("show_id", share.show_id);
  }
  d.Set("created", share.created);
  d.Set("expires", share.expires);
  d.Set("uses", share.uses);
  d.Set("used", share.used);
  d.Set("state", share.stream ? "open" : share.opened ? "opened" : "waiting");
  if (!share.peer.empty()) {
    d.Set("opened_from", share.peer.substr(0, share.peer.rfind(':')));
  }
  return d;
}

base::ListValue Shares::List() const {
  base::ListValue list;
  for (const auto& [id, share] : shares_) {
    list.Append(ShareJson(*share));
  }
  return list;
}

Result Shares::Create(const base::DictValue& params,
                      const std::string& show_id) {
  const std::string* tab_id = params.FindString("tab");
  if (!tab_id || !tabs_->Handle(*tab_id)) {
    return base::unexpected(NotFound("tab"));
  }
  if (const std::string why = NotReady(); !why.empty()) {
    return base::unexpected(Error{"unavailable", why});
  }
  const int ttl = params.FindInt("ttl").value_or(
      static_cast<int>(params.FindDouble("ttl").value_or(kDefaultTtl)));
  const int uses = params.FindInt("uses").value_or(1);
  if (ttl < kMinTtl || ttl > kMaxTtl) {
    return base::unexpected(BadRequest("ttl: 30 seconds to a day"));
  }
  if (uses < 1 || uses > kMaxUses) {
    return base::unexpected(BadRequest("uses: 1 to 10"));
  }
  auto share = std::make_unique<Share>();
  share->id = "sh_" + base::NumberToString(next_id_++);
  share->token = RandomToken(32);
  share->tab_id = *tab_id;
  share->show_id = show_id;
  share->created = Now();
  share->expires = share->created + ttl;
  share->uses = uses;
  share->expiry.Start(FROM_HERE, base::Seconds(ttl),
                      base::BindOnce(&Shares::End, base::Unretained(this),
                                     share->id, "expired"));
  base::DictValue json = ShareJson(*share);
  if (link_state_ != "connected") {
    json.Set("warning", "the relay isn't connected right now (" +
                            (link_message_.empty() ? link_state_
                                                   : link_message_) +
                            "); the link works once it is");
  }
  const std::string id = share->id;
  shares_[id] = std::move(share);
  LOG(INFO) << "airside: share link " << id << " for " << *tab_id;
  emit_.Run(base::DictValue()
                .Set("type", "share.created")
                .Set("share", ShareJson(*shares_[id])));
  return base::Value(std::move(json));
}

Result Shares::Revoke(const base::DictValue& params) {
  const std::string* id = params.FindString("id");
  if (!id || !shares_.contains(*id)) {
    return base::unexpected(NotFound("share"));
  }
  End(*id, "revoked");
  return base::Value(base::DictValue().Set("id", *id));
}

void Shares::ShowWithLink(const base::DictValue& params,
                          ResultCallback callback) {
  const std::string* tab_id = params.FindString("tab");
  if (!tab_id || !tabs_->Handle(*tab_id)) {
    std::move(callback).Run(base::unexpected(NotFound("tab")));
    return;
  }
  if (const std::string why = NotReady(); !why.empty()) {
    std::move(callback).Run(base::unexpected(Error{"unavailable", why}));
    return;
  }
  base::DictValue show_params = params.Clone();
  show_params.Remove("link");
  const bool wait = show_params.FindBool("wait").value_or(true);
  show_params.Set("wait", false);
  base::DictValue link_params;
  if (const base::DictValue* link = params.FindDict("link")) {
    link_params = link->Clone();
  }
  link_params.Set("tab", *tab_id);
  tabs_->Call(
      "tab.show", show_params,
      base::BindOnce(
          [](base::WeakPtr<Shares> self, base::DictValue link_params,
             bool wait, ResultCallback callback, Result show) {
            if (!self || !show.has_value()) {
              std::move(callback).Run(std::move(show));
              return;
            }
            const std::string show_id =
                *show->GetDict().FindString("id");
            Result share = self->Create(link_params, show_id);
            if (!share.has_value()) {
              self->tabs_->Call("show.dismiss",
                                base::DictValue().Set("id", show_id),
                                base::DoNothing());
              std::move(callback).Run(std::move(share));
              return;
            }
            base::DictValue link;
            link.Set("id", *share->GetDict().FindString("id"));
            link.Set("url", *share->GetDict().FindString("url"));
            link.Set("expires", *share->GetDict().FindDouble("expires"));
            if (const std::string* warning =
                    share->GetDict().FindString("warning")) {
              link.Set("warning", *warning);
            }
            self->tabs_->SetShowLink(show_id, link.Clone());
            if (wait) {
              self->tabs_->WaitForShow(show_id, std::move(callback));
              return;
            }
            base::DictValue result = show->GetDict().Clone();
            result.Set("link", std::move(link));
            std::move(callback).Run(base::Value(std::move(result)));
          },
          weak_factory_.GetWeakPtr(), std::move(link_params), wait,
          std::move(callback)));
}

Shares::Share* Shares::FindByToken(const std::string& token) {
  for (auto& [id, share] : shares_) {
    if (share->token == token) {
      return share.get();
    }
  }
  return nullptr;
}

RequestHandler::ShareAccess Shares::Open(const std::string& token,
                                         const std::string& cookie,
                                         bool page,
                                         const std::string& peer) {
  RequestHandler::ShareAccess access;
  Share* share = FindByToken(token);
  if (!share) {
    auto it = ended_.find(token);
    access.status = it == ended_.end() ? 404 : 410;
    access.message = it == ended_.end()
                         ? "This link isn't valid. Ask for a new one."
                         : EndedMessage(it->second);
    return access;
  }
  if (!share->binding.empty() && cookie == share->binding) {
    access.status = 200;
    return access;
  }
  if (!page) {
    access.status = 403;
    access.message = "Open the link itself.";
    return access;
  }
  if (share->used >= share->uses) {
    access.status = 403;
    access.message =
        "This link was opened in another browser already. Ask for a new one.";
    LOG(INFO) << "airside: share " << share->id << ": refused " << peer
              << " (used)";
    return access;
  }
  // This browser has it now; one that had it before can't come back.
  share->used++;
  share->binding = RandomToken(24);
  share->peer = peer;
  if (ShareStream* old = share->stream.get()) {
    old->End("moved");
  }
  access.status = 200;
  const int64_t max_age = std::max<int64_t>(
      1, static_cast<int64_t>(share->expires - Now()) + 60);
  access.set_cookie = "airside_share=" + share->binding + "; Path=/s/" +
                      token + "; Max-Age=" + base::NumberToString(max_age) +
                      "; Secure; HttpOnly; SameSite=Strict";
  LOG(INFO) << "airside: share " << share->id << " opened from " << peer;
  emit_.Run(base::DictValue()
                .Set("type", "share.updated")
                .Set("share", ShareJson(*share)));
  return access;
}

std::unique_ptr<Stream> Shares::OpenStream(const std::string& token,
                                           const std::string& cookie,
                                           const std::string& peer,
                                           RequestHandler::SendCallback send,
                                           base::OnceClosure ended) {
  Share* share = FindByToken(token);
  if (!share || share->binding.empty() || cookie != share->binding ||
      !tabs_->Handle(share->tab_id)) {
    return nullptr;
  }
  // The same browser again (a reload): the new view replaces the old.
  if (ShareStream* old = share->stream.get()) {
    old->End("replaced");
  }
  auto stream = std::make_unique<ShareStream>(
      this, share->id, share->tab_id, peer, std::move(send), std::move(ended));
  share->stream = stream->AsWeakPtr();
  return stream;
}

void Shares::OnStreamHello(const std::string& share_id) {
  auto it = shares_.find(share_id);
  if (it == shares_.end() || !it->second->stream) {
    return;
  }
  Share& share = *it->second;
  const bool first = !share.opened;
  share.opened = true;
  // The person takes the tab here, as at Airside: the show is opened (its
  // card says so), and the page fits the browser.
  if (!share.show_id.empty()) {
    tabs_->OpenShowHere(share.show_id);
  } else if (first) {
    share.paused_by_share = !tabs_->PersonHasPage(share.tab_id);
  }
  tabs_->Own(share.tab_id, share.stream->client());
  emit_.Run(base::DictValue()
                .Set("type", "share.updated")
                .Set("share", ShareJson(share)));
}

void Shares::OnStreamDone(const std::string& share_id) {
  End(share_id, "done");
}

void Shares::OnStreamGone(const std::string& share_id, ShareStream* stream) {
  auto it = shares_.find(share_id);
  if (it == shares_.end()) {
    return;
  }
  // (The weak pointer is already null: it's being destroyed.)
  emit_.Run(base::DictValue()
                .Set("type", "share.updated")
                .Set("share", ShareJson(*it->second)));
}

void Shares::End(const std::string& share_id, const std::string& reason) {
  auto it = shares_.find(share_id);
  if (it == shares_.end()) {
    return;
  }
  std::unique_ptr<Share> share = std::move(it->second);
  shares_.erase(it);
  share->expiry.Stop();
  ended_[share->token] = reason;
  if (ended_.size() > kMaxEnded) {
    ended_.erase(ended_.begin());
  }
  LOG(INFO) << "airside: share link " << share->id << " ended: " << reason;
  if (ShareStream* stream = share->stream.get()) {
    stream->End(reason);
  }
  if (!share->show_id.empty()) {
    const std::string state = tabs_->ShowState(share->show_id);
    if (reason == "done" && !state.empty()) {
      // The page's Done is the show's.
      tabs_->Call("show.done", base::DictValue().Set("id", share->show_id),
                  base::DoNothing());
    } else if (!state.empty()) {
      tabs_->SetShowLink(share->show_id, std::nullopt);
    }
  } else if (share->paused_by_share && reason != "closed" &&
             reason != "stopped" && tabs_->Handle(share->tab_id) &&
             tabs_->PersonHasPage(share->tab_id)) {
    // The link took the page from the agent; it gets it back.
    tabs_->Call("tab.control",
                base::DictValue().Set("tab", share->tab_id).Set("paused", false),
                base::DoNothing());
  }
  emit_.Run(base::DictValue()
                .Set("type", "share.ended")
                .Set("id", share->id)
                .Set("reason", reason));
}

void Shares::OnEvent(const base::DictValue& event) {
  const std::string* type = event.FindString("type");
  if (!type) {
    return;
  }
  std::vector<std::pair<std::string, std::string>> ending;  // id, reason
  if (*type == "tab.closed") {
    const std::string* tab = event.FindString("id");
    for (const auto& [id, share] : shares_) {
      if (tab && share->tab_id == *tab) {
        ending.emplace_back(id, "closed");
      }
    }
  } else if (*type == "show.updated") {
    const base::DictValue* show = event.FindDict("show");
    const std::string* show_id = show ? show->FindString("id") : nullptr;
    const std::string* state = show ? show->FindString("state") : nullptr;
    if (show_id && state && (*state == "done" || *state == "dismissed")) {
      for (const auto& [id, share] : shares_) {
        if (share->show_id == *show_id) {
          ending.emplace_back(id, *state);
        }
      }
    }
  }
  for (const auto& [id, reason] : ending) {
    End(id, reason);
  }
}

}  // namespace airside::server

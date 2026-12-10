#include "airside/server/server.h"

#include <unistd.h>

#include <algorithm>
#include <array>
#include <map>
#include <optional>
#include <set>
#include <string_view>
#include <utility>

#include "base/base64.h"
#include "base/base_paths.h"
#include "base/files/file_util.h"
#include "base/functional/bind.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/logging.h"
#include "base/path_service.h"
#include "base/process/process_handle.h"
#include "base/rand_util.h"
#include "base/strings/escape.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_split.h"
#include "base/strings/strcat.h"
#include "base/strings/string_util.h"
#include "base/task/bind_post_task.h"
#include "base/task/sequenced_task_runner.h"
#include "base/task/thread_pool.h"
#include "base/time/time.h"
#include "net/base/ip_address.h"
#include "net/base/net_errors.h"
#include "net/server/http_server.h"
#include "net/server/http_server_request_info.h"
#include "net/server/http_server_response_info.h"
#include "net/socket/unix_domain_server_socket_posix.h"
#include "net/traffic_annotation/network_traffic_annotation.h"
#include "third_party/zlib/google/compression_utils.h"
#include "airside/server/lib_json.h"
#include "airside/server/share_socket.h"

namespace airside::server {

namespace {

constexpr net::NetworkTrafficAnnotationTag kAnnotation =
    net::DefineNetworkTrafficAnnotation("airside_api_server", R"(
      semantics {
        sender: "airside server API"
        description: "Local API on a Unix socket for the user's own clients."
        trigger: "A local client connects to the socket."
        data: "Profile and tab state; thumbnails."
        destination: LOCAL
      }
      policy {
        cookies_allowed: NO
        setting: "None."
        policy_exception_justification: "Local only."
      })");

std::string ToJson(const base::Value& value) {
  return base::WriteJson(value).value_or("null");
}

std::string ErrorJson(const std::string& code, const std::string& message) {
  base::DictValue error;
  error.Set("code", code);
  error.Set("message", message);
  base::DictValue root;
  root.Set("error", std::move(error));
  return ToJson(base::Value(std::move(root)));
}

constexpr net::NetworkTrafficAnnotationTag kShareAnnotation =
    net::DefineNetworkTrafficAnnotation("airside_share_links", R"(
      semantics {
        sender: "airside share links"
        description:
          "Serves a one-time link's page and its tab, live, to the browser "
          "the person opened the link in, through their own relay."
        trigger: "The person opens a share link an agent gave them."
        data: "The shared tab's drawing, and the person's input to it."
        destination: OTHER
        destination_other: "The person's browser, through their relay."
      }
      policy {
        cookies_allowed: NO
        setting: "Airside > Settings > Sharing."
        policy_exception_justification: "Not a browser feature."
      })");

// The files a link's page loads: the same for every link, at
// /s/static/<hash>/<file> (hashes.json, from the build), so a browser keeps
// them for good.
constexpr auto kViewerFiles =
    std::to_array<std::pair<std::string_view, std::string_view>>({
        {"viewer.js", "text/javascript"},
        {"share.js", "text/javascript"},
        {"airside_viewer.js", "text/javascript"},
        {"airside_viewer.wasm", "application/wasm"},
    });

// /s/<token> or /s/<token>/stream: a link's token is 43 base64url
// characters.
bool ParseSharePath(std::string_view path,
                    std::string* token,
                    std::string* file) {
  path = path.substr(0, path.find('?'));
  if (!path.starts_with("/s/")) {
    return false;
  }
  path.remove_prefix(3);
  const size_t slash = path.find('/');
  *token = std::string(path.substr(0, slash));
  *file = slash == std::string_view::npos ? std::string()
                                          : std::string(path.substr(slash + 1));
  if (token->size() < 20 || token->size() > 64 ||
      !std::ranges::all_of(*token, [](char c) {
        return base::IsAsciiAlphaNumeric(c) || c == '-' || c == '_';
      })) {
    return false;
  }
  return file->empty() || *file == "stream";
}

// /s/static/<hash>/<file>: one of kViewerFiles, `hash` 16 hex digits.
bool ParseStaticPath(std::string_view path,
                     std::string* hash,
                     std::string* file) {
  constexpr std::string_view kPrefix = "/s/static/";
  path = path.substr(0, path.find('?'));
  if (!path.starts_with(kPrefix)) {
    return false;
  }
  path.remove_prefix(kPrefix.size());
  const size_t slash = path.find('/');
  if (slash != 16 || !std::ranges::all_of(path.substr(0, slash), [](char c) {
        return base::IsHexDigit(c);
      })) {
    return false;
  }
  *hash = std::string(path.substr(0, slash));
  *file = std::string(path.substr(slash + 1));
  return std::ranges::any_of(kViewerFiles,
                             [&](const auto& f) { return f.first == *file; });
}

// What a browser takes: "br", "gzip" or "" (from Accept-Encoding).
std::string Encoding(const std::string& accept) {
  for (std::string_view part : base::SplitStringPiece(
           accept, ",", base::TRIM_WHITESPACE, base::SPLIT_WANT_NONEMPTY)) {
    if (part.substr(0, part.find(';')) == "br") {
      return "br";
    }
  }
  return accept.find("gzip") != std::string::npos ? "gzip" : "";
}

// One of the viewer's files (viewer/, BUILD.gn's :viewer_files), from the
// lib's resources; nullopt if it isn't there. Blocks.
std::optional<std::string> ReadViewerAsset(const std::string& name) {
  base::FilePath dir;
  base::PathService::Get(base::DIR_ASSETS, &dir);
  std::string bytes;
  if (!base::ReadFileToString(dir.Append("viewer").AppendASCII(name),
                              &bytes)) {
    return std::nullopt;
  }
  return bytes;
}

// The link's cookie (shares.cc sets it) from a Cookie header.
std::string ShareCookie(const std::string& header) {
  constexpr std::string_view kName = "airside_share=";
  for (std::string_view part : base::SplitStringPiece(
           header, ";", base::TRIM_WHITESPACE, base::SPLIT_WANT_NONEMPTY)) {
    if (part.starts_with(kName)) {
      return std::string(part.substr(kName.size()));
    }
  }
  return std::string();
}

// `nonce`: the page's one inline script's (share.html). no-transform: a
// proxy in front (Cloudflare) leaves the page as it is, and adds no
// scripts of its own (its analytics beacon would take the nonce).
void AddShareHeaders(net::HttpServerResponseInfo& response,
                     const std::string& nonce = std::string()) {
  response.AddHeader("Cache-Control", "no-store, no-transform");
  response.AddHeader("Referrer-Policy", "no-referrer");
  response.AddHeader("X-Content-Type-Options", "nosniff");
  response.AddHeader("X-Frame-Options", "DENY");
  response.AddHeader(
      "Content-Security-Policy",
      "default-src 'self'; script-src 'self' " +
          (nonce.empty() ? std::string() : "'nonce-" + nonce + "' ") +
          "'wasm-unsafe-eval'; style-src 'self' 'unsafe-inline'; img-src "
          "'self' blob: data:; connect-src 'self'; worker-src 'self' blob:; "
          "frame-ancestors 'none'; base-uri 'self'");
}

// A page for people: why a link didn't open.
std::string SharePage(const std::string& message) {
  return "<!doctype html><meta charset=\"utf-8\"><meta name=\"viewport\" "
         "content=\"width=device-width, initial-scale=1\"><title>Airside"
         "</title><style>body{font:17px -apple-system,system-ui,sans-serif;"
         "color:#333;display:flex;align-items:center;justify-content:center;"
         "height:90vh;margin:0 24px;text-align:center}</style><p>" +
         base::EscapeForHTML(message) + "</p>";
}

// /tab/<id>/shot?format=jpeg|png|webp&quality=80&scale=css|device&max=1568
ShotOptions ParseShotOptions(const std::string& target) {
  ShotOptions options;
  const size_t q = target.find('?');
  if (q == std::string::npos) {
    return options;
  }
  for (const std::string& pair :
       base::SplitString(target.substr(q + 1), "&", base::TRIM_WHITESPACE,
                         base::SPLIT_WANT_NONEMPTY)) {
    const size_t eq = pair.find('=');
    const std::string key = pair.substr(0, eq);
    const std::string value =
        eq == std::string::npos ? std::string() : pair.substr(eq + 1);
    int number = 0;
    if (key == "format") {
      options.format = value;
    } else if (key == "quality" && base::StringToInt(value, &number)) {
      options.quality = std::clamp(number, 1, 100);
    } else if (key == "scale") {
      options.full = value == "device";
    } else if (key == "max" && base::StringToInt(value, &number)) {
      options.max_side = std::max(0, number);
    }
  }
  return options;
}

}  // namespace

class ServerCore;

// The share listener's connections, for net::HttpServer: they go to
// ServerCore with which listener they came on.
class ShareDelegate : public net::HttpServer::Delegate {
 public:
  ShareDelegate(ServerCore* core, bool https) : core_(core), https_(https) {}
  void OnConnect(int connection) override;
  void OnHttpRequest(int connection,
                     const net::HttpServerRequestInfo& info) override;
  void OnWebSocketRequest(int connection,
                          const net::HttpServerRequestInfo& info) override;
  void OnWebSocketMessage(int connection, std::string data) override;
  void OnClose(int connection) override;

 private:
  const raw_ptr<ServerCore> core_;
  const bool https_;
};

// Lives on the server's IO thread.
class ServerCore : public net::HttpServer::Delegate {
 public:
  ServerCore(base::FilePath socket_path,
             scoped_refptr<base::SequencedTaskRunner> ui,
             base::WeakPtr<Server> server)
      : socket_path_(std::move(socket_path)),
        ui_(std::move(ui)),
        server_(std::move(server)) {
    auto socket = std::make_unique<net::UnixDomainServerSocket>(
        base::BindRepeating(
            [](const net::UnixDomainServerSocket::Credentials& peer) {
              // Only this user's own processes, and root (who can
              // reach any socket anyway: a server's admin and agents).
              return peer.user_id == geteuid() || peer.user_id == 0;
            }),
        /*use_abstract_namespace=*/false);
    unlink(socket_path_.value().c_str());  // a stale socket from a crash
    if (socket->BindAndListen(socket_path_.value(), /*backlog=*/16) !=
        net::OK) {
      LOG(ERROR) << "airside: can't listen on " << socket_path_;
      return;
    }
    base::SetPosixFilePermissions(socket_path_, 0600);
    http_ = std::make_unique<net::HttpServer>(std::move(socket), this);
    LOG(INFO) << "airside: serving on " << socket_path_;
  }

  ~ServerCore() override {
    share_tls_ = nullptr;
    share_plain_ = nullptr;
    share_https_.reset();
    share_http_.reset();
    http_.reset();
    unlink(socket_path_.value().c_str());
  }

  void SendJson(int connection, std::string json) {
    if (http_) {
      if (json.size() > kMaxReply) {
        json = ErrorJson("too_large", "the result is too large to send (" +
                                          base::NumberToString(json.size()) +
                                          " bytes)");
      }
      Fit(connection, json.size());
      http_->Send200(connection, json, "application/json", kAnnotation);
    }
  }

  void SendImage(int connection,
                 std::optional<std::vector<uint8_t>> bytes,
                 std::string type) {
    if (!http_) {
      return;
    }
    if (!bytes || bytes->size() > kMaxReply) {
      http_->Send404(connection, kAnnotation);
      return;
    }
    Fit(connection, bytes->size());
    http_->Send200(connection,
                   std::string_view(reinterpret_cast<const char*>(bytes->data()),
                                    bytes->size()),
                   type, kAnnotation);
  }

  // GET /tab/<id>/shot: the image, or a JSON error ({"error"}, as /rpc's)
  // with 404 (no such tab) or 503 (nothing to show yet).
  void SendShot(int connection, base::expected<Shot, Error> shot) {
    if (!http_) {
      return;
    }
    if (!shot.has_value()) {
      const std::string json =
          ErrorJson(shot.error().code, shot.error().message);
      http_->Send(connection,
                  shot.error().code == "not_found"
                      ? net::HTTP_NOT_FOUND
                      : net::HTTP_SERVICE_UNAVAILABLE,
                  json, "application/json", kAnnotation);
      return;
    }
    Fit(connection, shot->bytes.size());
    net::HttpServerResponseInfo response(net::HTTP_OK);
    response.SetBody(
        std::string(reinterpret_cast<const char*>(shot->bytes.data()),
                    shot->bytes.size()),
        shot->type);
    response.AddHeader("Cache-Control", "no-store");
    response.AddHeader("X-Airside-Size",
                       base::NumberToString(shot->width) + "x" +
                           base::NumberToString(shot->height));
    response.AddHeader("Server-Timing",
                       "capture;dur=" + base::NumberToString(shot->capture_ms));
    http_->SendResponse(connection, response, kAnnotation);
  }

  void StartEvents(int connection, std::string hello) {
    // Gone already (OnClose told the server).
    if (!http_ || !pending_events_.erase(connection)) {
      return;
    }
    http_->SendRaw(connection,
                   "HTTP/1.1 200 OK\r\n"
                   "Content-Type: text/event-stream\r\n"
                   "Cache-Control: no-store\r\n"
                   "Connection: keep-alive\r\n\r\n",
                   kAnnotation);
    // Events wait here while a client is slow to read them; past this the
    // client is stuck, and dropping one would leave it wrong for good.
    Fit(connection, kEventsBuffer);
    streams_.insert(connection);
    SendEvent(connection, hello);
  }

  void SendTo(int connection, std::string event) {
    if (streams_.contains(connection)) {
      SendEvent(connection, event);
    }
  }

  void SendStream(int connection, std::string message, bool binary) {
    if (!websockets_.contains(connection)) {
      return;
    }
    net::HttpServer* http = For(connection);
    if (!http) {
      return;
    }
    if (!binary) {
      http->SendOverWebSocket(connection, message, kAnnotation);
      return;
    }
    // net::HttpServer only sends text frames, which a browser closes the
    // socket over unless they're UTF-8: a binary frame, unmasked and
    // uncompressed (allowed with permessage-deflate too), by hand.
    std::string header(1, static_cast<char>(0x82));  // FIN, binary
    const uint64_t size = message.size();
    if (size < 126) {
      header.push_back(static_cast<char>(size));
    } else if (size <= 0xffff) {
      header.push_back(126);
      header.push_back(static_cast<char>(size >> 8));
      header.push_back(static_cast<char>(size & 0xff));
    } else {
      header.push_back(127);
      for (int shift = 56; shift >= 0; shift -= 8) {
        header.push_back(static_cast<char>((size >> shift) & 0xff));
      }
    }
    http->SendRaw(connection, header, kAnnotation);
    http->SendRaw(connection, message, kAnnotation);
  }

  void CloseConnection(int connection) {
    if (net::HttpServer* http = For(connection)) {
      http->Close(connection);
    }
  }

  // ---- Share links (Server::ShareConnections) ----

  void AddShareConnection(base::ScopedFD fd, bool https, std::string peer) {
    EnsureShareListeners();
    (https ? share_tls_ : share_plain_)->Add(std::move(fd), std::move(peer));
  }

  void SetShareCertificate(std::string chain_pem, std::string key_pem) {
    EnsureShareListeners();
    if (!share_tls_->SetCertificate(chain_pem, key_pem)) {
      LOG(ERROR) << "airside: the share certificate doesn't load";
    }
  }

  void SetShareHost(std::string host) { share_host_ = std::move(host); }

  void SetAcmeChallenge(std::string token, std::string key_authorization) {
    if (key_authorization.empty()) {
      challenges_.erase(token);
    } else {
      challenges_[token] = std::move(key_authorization);
    }
  }

  // Who opened it: the connection's address, or through Cloudflare (whose
  // address that is) the browser's, as Cloudflare says. It only labels the
  // link's client and the log.
  std::string SharePeer(int connection, const net::HttpServerRequestInfo& info) {
    net::IPAddress address;
    if (address.AssignFromIPLiteral(info.GetHeaderValue("cf-connecting-ip"))) {
      return address.IsIPv6() ? "[" + address.ToString() + "]:0"
                              : address.ToString() + ":0";
    }
    return share_peers_[{true, connection}];
  }

  void OnShareConnect(bool https, int connection) {
    ShareServerSocket* socket = https ? share_tls_ : share_plain_;
    share_peers_[{https, connection}] = socket->TakeAcceptedPeer();
  }

  void OnShareRequest(bool https, int connection,
                      const net::HttpServerRequestInfo& info) {
    net::HttpServer* http = https ? share_https_.get() : share_http_.get();
    if (!https) {
      // Port 80: ACME's challenge, else on to HTTPS.
      constexpr std::string_view kChallenge = "/.well-known/acme-challenge/";
      if (info.path.starts_with(kChallenge)) {
        auto it = challenges_.find(info.path.substr(kChallenge.size()));
        if (it != challenges_.end()) {
          http->Send200(connection, it->second, "text/plain", kShareAnnotation);
          return;
        }
      } else if (!share_host_.empty() && info.method == "GET" &&
                 info.path.starts_with("/s/")) {
        net::HttpServerResponseInfo response(net::HTTP_MOVED_PERMANENTLY);
        response.AddHeader("Location", "https://" + share_host_ +
                                           info.path.substr(0, 512));
        response.SetBody(std::string(), "text/plain");
        http->SendResponse(connection, response, kShareAnnotation);
        return;
      }
      http->Send404(connection, kShareAnnotation);
      return;
    }
    std::string token;
    std::string file;
    const std::string encoding =
        Encoding(info.GetHeaderValue("accept-encoding"));
    if (info.method == "GET" && ParseStaticPath(info.path, &token, &file)) {
      // The page's code, the same for every link: no link needed.
      ServeShareStatic(-connection, token, file, encoding);
      return;
    }
    if (info.method != "GET" || !ParseSharePath(info.path, &token, &file) ||
        file == "stream") {
      http->Send404(connection, kShareAnnotation);
      return;
    }
    const bool gzip = !encoding.empty();
    ui_->PostTask(FROM_HERE,
                  base::BindOnce(&Server::HandleSharePage, server_, -connection,
                                 token, file,
                                 ShareCookie(info.GetHeaderValue("cookie")),
                                 SharePeer(connection, info), gzip));
  }

  void OnShareWebSocket(bool https, int connection,
                        const net::HttpServerRequestInfo& info) {
    net::HttpServer* http = https ? share_https_.get() : share_http_.get();
    std::string token;
    std::string file;
    // Only the page's own origin (no other site's page can open it with
    // the browser's cookie).
    const std::string origin = info.GetHeaderValue("origin");
    const std::string own = "https://" + share_host_;
    if (!https || !ParseSharePath(info.path, &token, &file) ||
        file != "stream" || share_host_.empty() ||
        (origin != own && !origin.starts_with(own + ":"))) {
      http->Send404(connection, kShareAnnotation);
      return;
    }
    http->AcceptWebSocket(connection, info, kShareAnnotation);
    http->SetSendBufferSize(connection, 64 * 1024 * 1024);
    websockets_.insert(-connection);
    ui_->PostTask(FROM_HERE,
                  base::BindOnce(&Server::HandleShareStreamOpen, server_,
                                 -connection, token,
                                 ShareCookie(info.GetHeaderValue("cookie")),
                                 SharePeer(connection, info)));
  }

  void OnShareWebSocketMessage(int connection, std::string data) {
    ui_->PostTask(FROM_HERE, base::BindOnce(&Server::HandleStreamMessage,
                                            server_, -connection,
                                            std::move(data)));
  }

  void OnShareClose(bool https, int connection) {
    share_peers_.erase({https, connection});
    if (https && websockets_.erase(-connection)) {
      ui_->PostTask(FROM_HERE, base::BindOnce(&Server::HandleStreamClosed,
                                              server_, -connection));
    }
  }

  // A link's page or file (`access` from the handler), or why not.
  void SendShare(int connection,
                 RequestHandler::ShareAccess access,
                 std::string token,
                 std::string file,
                 bool gzip) {
    net::HttpServer* http = For(connection);
    if (!http) {
      return;
    }
    if (access.status != 200) {
      net::HttpServerResponseInfo response(
          static_cast<net::HttpStatusCode>(access.status));
      response.SetBody(SharePage(access.message), "text/html; charset=utf-8");
      AddShareHeaders(response);
      http->SendResponse(connection, response, kShareAnnotation);
      return;
    }
    if (!file.empty()) {
      http->Send404(connection, kShareAnnotation);
      return;
    }
    // The page, and the hashes its files' URLs need.
    base::ThreadPool::PostTaskAndReplyWithResult(
        FROM_HERE, {base::MayBlock(), base::TaskPriority::USER_BLOCKING},
        base::BindOnce([] {
          return std::make_pair(ReadViewerAsset("share.html"),
                                ReadViewerAsset("hashes.json"));
        }),
        base::BindOnce(&ServerCore::SendSharePage, weak_factory_.GetWeakPtr(),
                       -connection, gzip, std::move(access.set_cookie)));
  }

  // /s/static/<hash>/<file>: one of the page's files, if `hash` is its
  // hash now; br or gzip as the browser takes them.
  void ServeShareStatic(int connection,
                        std::string hash,
                        std::string file,
                        std::string encoding) {
    base::ThreadPool::PostTaskAndReplyWithResult(
        FROM_HERE, {base::MayBlock(), base::TaskPriority::USER_BLOCKING},
        base::BindOnce(
            [](std::string hash, std::string file, std::string encoding)
                -> std::optional<std::pair<std::string, std::string>> {
              std::optional<std::string> hashes =
                  ReadViewerAsset("hashes.json");
              std::optional<base::DictValue> dict =
                  hashes ? base::JSONReader::ReadDict(*hashes,
                                                      base::JSON_PARSE_RFC)
                         : std::nullopt;
              const std::string* want = dict ? dict->FindString(file) : nullptr;
              if (!want || *want != hash) {
                return std::nullopt;
              }
              const std::string suffix = encoding == "br"     ? ".br"
                                         : encoding == "gzip" ? ".gz"
                                                              : "";
              if (std::optional<std::string> bytes =
                      ReadViewerAsset(file + suffix)) {
                return std::make_pair(std::move(*bytes), encoding);
              }
              std::optional<std::string> bytes = ReadViewerAsset(file);
              if (!bytes) {
                return std::nullopt;
              }
              return std::make_pair(std::move(*bytes), std::string());
            },
            std::move(hash), file, std::move(encoding)),
        base::BindOnce(&ServerCore::SendShareStatic,
                       weak_factory_.GetWeakPtr(), connection,
                       std::move(file)));
  }

  void Broadcast(std::string event) {
    for (int connection : streams_) {
      SendEvent(connection, event);
    }
  }

  // GET /download/<id>: the file, read off the loop.
  void SendDownload(int connection,
                    std::optional<RequestHandler::DownloadFile> file) {
    if (!file) {
      http_->Send404(connection, kAnnotation);
      return;
    }
    base::ThreadPool::PostTaskAndReplyWithResult(
        FROM_HERE, {base::MayBlock(), base::TaskPriority::USER_VISIBLE},
        base::BindOnce(
            [](const base::FilePath& path) -> std::optional<std::string> {
              std::string bytes;
              if (!base::ReadFileToString(path, &bytes)) {
                return std::nullopt;
              }
              return bytes;
            },
            file->path),
        base::BindOnce(&ServerCore::SendDownloadBytes,
                       weak_factory_.GetWeakPtr(), connection,
                       std::move(*file)));
  }

  void SendDownloadBytes(int connection,
                         RequestHandler::DownloadFile file,
                         std::optional<std::string> bytes) {
    if (!http_) {
      return;
    }
    if (!bytes) {
      http_->Send404(connection, kAnnotation);
      return;
    }
    if (bytes->size() > kMaxReply) {
      http_->Send500(
          connection,
          "too large to send over the API: read it at " + file.path.value(),
          kAnnotation);
      return;
    }
    Fit(connection, bytes->size());
    net::HttpServerResponseInfo response(net::HTTP_OK);
    response.SetBody(*bytes, file.mime_type);
    // Its name, as RFC 6266 says to give a UTF-8 one.
    response.AddHeader(
        "Content-Disposition",
        "attachment; filename*=UTF-8''" +
            base::EscapeQueryParamValue(file.filename, /*use_plus=*/false));
    http_->SendResponse(connection, response, kAnnotation);
  }

  // net::HttpServer::Delegate:
  void OnConnect(int connection) override {
    // Requests may be large too (a mock's body, a long script).
    http_->SetReceiveBufferSize(connection, 64 * 1024 * 1024);
  }

  void OnHttpRequest(int connection,
                     const net::HttpServerRequestInfo& info) override {
    const std::string path = info.path.substr(0, info.path.find('?'));
    if (path == "/rpc" && info.method == "POST") {
      ui_->PostTask(FROM_HERE, base::BindOnce(&Server::HandleRpc, server_,
                                              connection, info.data));
    } else if (path == "/events" && info.method == "GET") {
      // A client: who it is comes in the query (clients.h).
      const size_t q = info.path.find('?');
      pending_events_.insert(connection);
      ui_->PostTask(
          FROM_HERE,
          base::BindOnce(&Server::HandleEvents, server_, connection,
                         q == std::string::npos ? std::string()
                                                : info.path.substr(q + 1)));
    } else if (base::StartsWith(path, "/thumb/") && info.method == "GET") {
      int width = 320;
      if (size_t q = info.path.find("?w="); q != std::string::npos) {
        base::StringToInt(info.path.substr(q + 3), &width);
      }
      width = std::clamp(width, 16, 1600);
      ui_->PostTask(FROM_HERE,
                    base::BindOnce(&Server::HandleThumb, server_, connection,
                                   path.substr(7), width));
    } else if (base::StartsWith(path, "/tab/") && path.ends_with("/shot") &&
               info.method == "GET") {
      ui_->PostTask(FROM_HERE,
                    base::BindOnce(&Server::HandleShot, server_, connection,
                                   path.substr(5, path.size() - 10),
                                   ParseShotOptions(info.path)));
    } else if (base::StartsWith(path, "/shot/") && info.method == "GET") {
      ui_->PostTask(FROM_HERE, base::BindOnce(&Server::HandlePageShot, server_,
                                              connection, path.substr(6)));
    } else if (base::StartsWith(path, "/favicon/") && info.method == "GET") {
      ui_->PostTask(FROM_HERE, base::BindOnce(&Server::HandleFavicon, server_,
                                              connection, path.substr(9)));
    } else if (base::StartsWith(path, "/download/") && info.method == "GET") {
      ui_->PostTask(FROM_HERE, base::BindOnce(&Server::HandleDownload, server_,
                                              connection, path.substr(10)));
    } else if (base::StartsWith(path, "/viewer/") && info.method == "GET") {
      ServeViewer(connection, path.substr(8), info);
    } else {
      http_->Send404(connection, kAnnotation);
    }
  }

  void OnWebSocketRequest(int connection,
                          const net::HttpServerRequestInfo& info) override {
    // /stream/<id> (or /stream?tab=<id>): the tab live
    // (RequestHandler::OpenStream).
    const std::string path = info.path.substr(0, info.path.find('?'));
    const size_t q = info.path.find("?tab=");
    std::string tab_id;
    if (base::StartsWith(path, "/stream/")) {
      tab_id = path.substr(8);
    } else if (path == "/stream" && q != std::string::npos) {
      tab_id = info.path.substr(q + 5);
    }
    if (tab_id.empty()) {
      http_->Send404(connection, kAnnotation);
      return;
    }
    http_->AcceptWebSocket(connection, info, kAnnotation);
    // Room for a whole frame of a large page (8K BGRA is 128 MB; the
    // viewer acks each frame, so there is never more than one).
    http_->SetSendBufferSize(connection, 160 * 1024 * 1024);
    websockets_.insert(connection);
    ui_->PostTask(FROM_HERE, base::BindOnce(&Server::HandleStreamOpen, server_,
                                            connection, std::move(tab_id)));
  }

  void OnWebSocketMessage(int connection, std::string data) override {
    ui_->PostTask(FROM_HERE, base::BindOnce(&Server::HandleStreamMessage, server_,
                                            connection, std::move(data)));
  }

  void OnClose(int connection) override {
    send_buffers_.erase(connection);
    if (pending_events_.erase(connection) || streams_.erase(connection)) {
      ui_->PostTask(FROM_HERE, base::BindOnce(&Server::HandleEventsClosed,
                                              server_, connection));
    }
    if (websockets_.erase(connection)) {
      ui_->PostTask(FROM_HERE,
                    base::BindOnce(&Server::HandleStreamClosed, server_, connection));
    }
  }

 private:
  // The most a connection's queue holds for one reply (or a lagging
  // /events client).
  static constexpr size_t kMaxReply = 1536u * 1024 * 1024;
  static constexpr size_t kEventsBuffer = 64u * 1024 * 1024;
  // net::HttpConnection's own cap.
  static constexpr size_t kDefaultBuffer = 1024 * 1024;

  // net::HttpServer queues what a connection hasn't taken yet up to a cap
  // (1 MB), and drops anything past it without a word: the client would
  // wait for ever. So the cap grows to fit each reply (a screenshot, a big
  // eval, a body), which is in memory already; the socket's own pace is the
  // backpressure. Only grows: a reply before it may still be queued.
  void Fit(int connection, size_t bytes) {
    const size_t want = std::min(bytes, kMaxReply) + 64 * 1024 + kDefaultBuffer;
    size_t& have = send_buffers_[connection];
    if (want > have) {
      have = want;
      http_->SetSendBufferSize(connection, static_cast<int32_t>(want));
    }
  }

  // GET /viewer/<tab>: the viewer's page, which streams <tab> from
  // /stream/<tab>; GET /viewer/<file>: its scripts and WebAssembly Skia
  // (viewer/, BUILD.gn's :viewer_files), from the lib's resources.
  void ServeViewer(int connection,
                   const std::string& name,
                   const net::HttpServerRequestInfo& info) {
    static constexpr auto kFiles =
        std::to_array<std::pair<std::string_view, std::string_view>>({
            {"viewer.js", "text/javascript"},
            {"airside_viewer.js", "text/javascript"},
            {"airside_viewer.wasm", "application/wasm"},
        });
    std::string file = "viewer.html";
    std::string type = "text/html; charset=utf-8";
    if (name.find('.') != std::string::npos) {
      auto it = std::ranges::find(kFiles, name, [](const auto& f) {
        return f.first;
      });
      if (it == kFiles.end()) {
        http_->Send404(connection, kAnnotation);
        return;
      }
      file = std::string(it->first);
      type = std::string(it->second);
    } else if (name.empty()) {
      http_->Send404(connection, kAnnotation);
      return;
    }
    // The wasm also comes gzipped (BUILD.gn), for a viewer far away.
    const bool gzip = type == "application/wasm" &&
                      info.GetHeaderValue("accept-encoding").find("gzip") !=
                          std::string::npos;
    ReadViewerFile(file, gzip,
                   base::BindOnce(&ServerCore::SendFile,
                                  weak_factory_.GetWeakPtr(), connection, type,
                                  gzip));
  }

  // One of the viewer's files (viewer/), read off the loop.
  void ReadViewerFile(
      std::string file,
      bool gzip,
      base::OnceCallback<void(std::optional<std::string>)> done) {
    base::ThreadPool::PostTaskAndReplyWithResult(
        FROM_HERE, {base::MayBlock(), base::TaskPriority::USER_VISIBLE},
        base::BindOnce(&ReadViewerAsset, file + (gzip ? ".gz" : "")),
        std::move(done));
  }

  // A link's page: its files' URLs with their hashes, and a nonce for its
  // one inline script.
  void SendSharePage(
      int connection,
      bool gzip,
      std::string set_cookie,
      std::pair<std::optional<std::string>, std::optional<std::string>>
          files) {
    net::HttpServer* http = For(connection);
    if (!http) {
      return;
    }
    std::optional<std::string>& page = files.first;
    std::optional<base::DictValue> hashes =
        files.second ? base::JSONReader::ReadDict(*files.second,
                                                  base::JSON_PARSE_RFC)
                     : std::nullopt;
    if (!page || !hashes) {
      LOG(ERROR) << "airside: the share page's files are missing";
      http->Send404(connection, kShareAnnotation);
      return;
    }
    const std::string nonce = base::Base64Encode(base::RandBytesAsVector(16));
    base::ReplaceSubstringsAfterOffset(&*page, 0, "{{nonce}}", nonce);
    for (const auto& f : kViewerFiles) {
      const std::string_view name = f.first;
      const std::string* hash = hashes->FindString(name);
      base::ReplaceSubstringsAfterOffset(
          &*page, 0, base::StrCat({"{{", name, "}}"}),
          base::StrCat({"/s/static/", hash ? *hash : "", "/", name}));
    }
    std::string body = std::move(*page);
    if (gzip) {
      std::string gzipped;
      if (compression::GzipCompress(base::span(body), &gzipped)) {
        body = std::move(gzipped);
      } else {
        gzip = false;
      }
    }
    net::HttpServerResponseInfo response(net::HTTP_OK);
    response.SetBody(body, "text/html; charset=utf-8");
    AddShareHeaders(response, nonce);
    if (gzip) {
      response.AddHeader("Content-Encoding", "gzip");
    }
    if (!set_cookie.empty()) {
      response.AddHeader("Set-Cookie", set_cookie);
    }
    http->SendResponse(connection, response, kShareAnnotation);
  }

  // One of the page's files (ServeShareStatic): {bytes, encoding}, or
  // nullopt (no such file, or not with that hash).
  void SendShareStatic(
      int connection,
      std::string file,
      std::optional<std::pair<std::string, std::string>> found) {
    net::HttpServer* http = For(connection);
    if (!http) {
      return;
    }
    auto it = std::ranges::find(kViewerFiles, file,
                                [](const auto& f) { return f.first; });
    if (!found || it == kViewerFiles.end()) {
      http->Send404(connection, kShareAnnotation);
      return;
    }
    auto& [bytes, encoding] = *found;
    http->SetSendBufferSize(connection,
                            static_cast<int>(bytes.size()) + 64 * 1024);
    net::HttpServerResponseInfo response(net::HTTP_OK);
    response.SetBody(bytes, std::string(it->second));
    // Its URL has its hash: it never changes.
    response.AddHeader("Cache-Control", "public, max-age=31536000, immutable");
    response.AddHeader("Vary", "Accept-Encoding");
    response.AddHeader("X-Content-Type-Options", "nosniff");
    response.AddHeader("Cross-Origin-Resource-Policy", "same-origin");
    if (!encoding.empty()) {
      response.AddHeader("Content-Encoding", encoding);
    }
    http->SendResponse(connection, response, kShareAnnotation);
  }

  void SendFile(int connection,
                std::string type,
                bool gzip,
                std::optional<std::string> bytes) {
    if (!http_) {
      return;
    }
    if (!bytes) {
      http_->Send404(connection, kAnnotation);
      return;
    }
    // The wasm is more than a connection buffers by default (1 MB).
    Fit(connection, bytes->size());
    net::HttpServerResponseInfo response(net::HTTP_OK);
    response.SetBody(*bytes, type);
    // Always the server's own: never a stale copy from before an update.
    response.AddHeader("Cache-Control", "no-cache");
    if (gzip) {
      response.AddHeader("Content-Encoding", "gzip");
    }
    http_->SendResponse(connection, response, kAnnotation);
  }

  void SendEvent(int connection, const std::string& event) {
    http_->SendRaw(connection, "data: " + event + "\n\n", kAnnotation);
  }

  // The server a connection id is on: negative ids are the share
  // listener's (made positive here); null if it isn't there.
  net::HttpServer* For(int& connection) {
    if (connection < 0) {
      connection = -connection;
      return share_https_.get();
    }
    return http_.get();
  }

  void EnsureShareListeners() {
    if (share_https_) {
      return;
    }
    auto tls = std::make_unique<ShareServerSocket>(/*tls=*/true);
    auto plain = std::make_unique<ShareServerSocket>(/*tls=*/false);
    share_tls_ = tls.get();
    share_plain_ = plain.get();
    share_https_delegate_ = std::make_unique<ShareDelegate>(this, true);
    share_http_delegate_ = std::make_unique<ShareDelegate>(this, false);
    share_https_ = std::make_unique<net::HttpServer>(
        std::move(tls), share_https_delegate_.get());
    share_http_ = std::make_unique<net::HttpServer>(
        std::move(plain), share_http_delegate_.get());
  }

  const base::FilePath socket_path_;
  const scoped_refptr<base::SequencedTaskRunner> ui_;
  const base::WeakPtr<Server> server_;
  std::unique_ptr<net::HttpServer> http_;
  // Share links: HTTPS (with TLS done by share_tls_) and plain HTTP, both
  // fed by the relay link, and their sockets (owned by the servers).
  std::unique_ptr<ShareDelegate> share_https_delegate_;
  std::unique_ptr<ShareDelegate> share_http_delegate_;
  std::unique_ptr<net::HttpServer> share_https_;
  std::unique_ptr<net::HttpServer> share_http_;
  raw_ptr<ShareServerSocket> share_tls_ = nullptr;
  raw_ptr<ShareServerSocket> share_plain_ = nullptr;
  std::map<std::pair<bool, int>, std::string> share_peers_;
  std::string share_host_;
  std::map<std::string, std::string> challenges_;  // ACME token → answer
  std::map<int, size_t> send_buffers_;             // Fit's caps, by connection
  std::set<int> pending_events_;  // /events, before their hello
  std::set<int> streams_;  // /events
  std::set<int> websockets_;  // /stream
  base::WeakPtrFactory<ServerCore> weak_factory_{this};
};

void ShareDelegate::OnConnect(int connection) {
  core_->OnShareConnect(https_, connection);
}

void ShareDelegate::OnHttpRequest(int connection,
                                  const net::HttpServerRequestInfo& info) {
  core_->OnShareRequest(https_, connection, info);
}

void ShareDelegate::OnWebSocketRequest(int connection,
                                       const net::HttpServerRequestInfo& info) {
  core_->OnShareWebSocket(https_, connection, info);
}

void ShareDelegate::OnWebSocketMessage(int connection, std::string data) {
  if (https_) {
    core_->OnShareWebSocketMessage(connection, std::move(data));
  }
}

void ShareDelegate::OnClose(int connection) {
  core_->OnShareClose(https_, connection);
}

Server::Server(RequestHandler* handler, const base::FilePath& home)
    : handler_(handler), home_(home), thread_("airside-server") {
  // Made where blocking is still allowed (before the loop's first task).
  base::CreateDirectory(home_);
  // Only this user: the home holds the socket, profiles and secrets. One
  // made by the installer or the CLI before 0.1.3 could be 0755.
  int mode = 0;
  if (base::GetPosixFilePermissions(home_, &mode) && (mode & 0077)) {
    base::SetPosixFilePermissions(home_, mode & 0700);
  }
  thread_.StartWithOptions(base::Thread::Options(base::MessagePumpType::IO, 0));
  core_ = base::SequenceBound<ServerCore>(
      thread_.task_runner(), home_.Append("server.sock"),
      base::SequencedTaskRunner::GetCurrentDefault(),
      weak_factory_.GetWeakPtr());
  base::DeleteFile(home_.Append("server.stopped"));
  WriteInfoFile();
}

Server::~Server() {
  core_.Reset();
  thread_.Stop();
  // Gone at will_quit only: a clean stop (server.quit, Quit, SIGTERM), which
  // clients must not undo by starting the server again (docs/api.md). The
  // marker is written before server.json goes, so a client that sees
  // server.json gone also sees the marker. A crash leaves neither change,
  // nor does a restart (it's back in a moment).
  if (restarting_) {
    base::ThreadPool::PostTask(
        FROM_HERE,
        {base::MayBlock(), base::TaskShutdownBehavior::BLOCK_SHUTDOWN},
        base::BindOnce(
            [](const base::FilePath& home) {
              base::DeleteFile(home.Append("server.json"));
            },
            home_));
    return;
  }
  base::DictValue stopped;
  stopped.Set("pid", static_cast<int>(base::GetCurrentProcId()));
  stopped.Set("time", base::Time::Now().InSecondsFSinceUnixEpoch());
  base::ThreadPool::PostTask(
      FROM_HERE, {base::MayBlock(), base::TaskShutdownBehavior::BLOCK_SHUTDOWN},
      base::BindOnce(
          [](const base::FilePath& home, const std::string& stopped) {
            base::WriteFile(home.Append("server.stopped"), stopped);
            base::DeleteFile(home.Append("server.json"));
          },
          home_, ToJson(base::Value(std::move(stopped)))));
}

void Server::WriteInfoFile() {
  base::DictValue info;
  info.Set("pid", static_cast<int>(base::GetCurrentProcId()));
  info.Set("version", LibVersion());
  info.Set("build", LibBuild());
  info.Set("api", kApiVersion);
  info.Set("socket", home_.Append("server.sock").value());
  base::WriteFile(home_.Append("server.json"), ToJson(base::Value(std::move(info))));
}

void Server::Broadcast(const base::DictValue& event) {
  core_.AsyncCall(&ServerCore::Broadcast)
      .WithArgs(ToJson(base::Value(event.Clone())));
}

void Server::Send(int connection, const base::DictValue& event) {
  core_.AsyncCall(&ServerCore::SendTo)
      .WithArgs(connection, ToJson(base::Value(event.Clone())));
}

void Server::HandleRpc(int connection, std::string body) {
  std::optional<base::DictValue> request =
      base::JSONReader::ReadDict(body, base::JSON_PARSE_RFC);
  const std::string* method = request ? request->FindString("method") : nullptr;
  if (!method) {
    core_.AsyncCall(&ServerCore::SendJson)
        .WithArgs(connection, ErrorJson("bad_request", "expected {\"method\": ...}"));
    return;
  }
  base::DictValue params;
  if (const base::DictValue* p = request->FindDict("params")) {
    params = p->Clone();
  }
  handler_->Call(*method, params,
                 base::BindOnce(&Server::OnRpcResult,
                                weak_factory_.GetWeakPtr(), connection));
}

void Server::OnRpcResult(int connection, Result result) {
  std::string json;
  if (result.has_value()) {
    base::DictValue root;
    root.Set("result", std::move(result).value());
    json = ToJson(base::Value(std::move(root)));
  } else {
    json = ErrorJson(result.error().code, result.error().message);
  }
  core_.AsyncCall(&ServerCore::SendJson).WithArgs(connection, std::move(json));
}

void Server::HandleEvents(int connection, std::string query) {
  core_.AsyncCall(&ServerCore::StartEvents)
      .WithArgs(connection, ToJson(base::Value(
                                handler_->OpenEvents(connection, query))));
}

void Server::HandleEventsClosed(int connection) {
  handler_->CloseEvents(connection);
}

void Server::HandleThumb(int connection, std::string tab_id, int width) {
  handler_->Thumbnail(tab_id, width,
                      base::BindOnce(&Server::OnThumbnail,
                                     weak_factory_.GetWeakPtr(), connection));
}

void Server::OnThumbnail(int connection,
                         std::optional<std::vector<uint8_t>> jpeg) {
  core_.AsyncCall(&ServerCore::SendImage)
      .WithArgs(connection, std::move(jpeg), std::string("image/jpeg"));
}

void Server::HandleShot(int connection,
                        std::string tab_id,
                        ShotOptions options) {
  handler_->TakeShot(
      tab_id, options,
      base::BindOnce(&Server::OnShot, weak_factory_.GetWeakPtr(), connection));
}

void Server::OnShot(int connection, base::expected<Shot, Error> shot) {
  core_.AsyncCall(&ServerCore::SendShot).WithArgs(connection, std::move(shot));
}

void Server::HandlePageShot(int connection, std::string node_id) {
  // "<node>.pdf": its vector shot.
  const std::string type =
      node_id.ends_with(".pdf") ? "application/pdf" : "image/jpeg";
  handler_->PageShot(
      node_id,
      base::BindOnce(
          [](base::WeakPtr<Server> self, int connection, std::string type,
             std::optional<std::vector<uint8_t>> bytes) {
            if (self) {
              self->core_.AsyncCall(&ServerCore::SendImage)
                  .WithArgs(connection, std::move(bytes), std::move(type));
            }
          },
          weak_factory_.GetWeakPtr(), connection, type));
}

void Server::HandleFavicon(int connection, std::string tab_id) {
  core_.AsyncCall(&ServerCore::SendImage)
      .WithArgs(connection, handler_->Favicon(tab_id), std::string("image/png"));
}

void Server::HandleDownload(int connection, std::string id) {
  core_.AsyncCall(&ServerCore::SendDownload)
      .WithArgs(connection, handler_->Download(id));
}

void Server::HandleStreamOpen(int connection, std::string tab_id) {
  std::unique_ptr<Stream> stream = handler_->OpenStream(
      tab_id,
      base::BindRepeating(&Server::SendStream, weak_factory_.GetWeakPtr(),
                          connection),
      base::BindOnce(&Server::EndStream, weak_factory_.GetWeakPtr(),
                     connection));
  if (!stream) {
    core_.AsyncCall(&ServerCore::CloseConnection).WithArgs(connection);
    return;
  }
  streams_[connection] = std::move(stream);
}

void Server::HandleStreamMessage(int connection, std::string message) {
  if (auto it = streams_.find(connection); it != streams_.end()) {
    it->second->OnMessage(message);
  }
}

void Server::HandleStreamClosed(int connection) {
  streams_.erase(connection);
}

Server::ShareConnectionCallback Server::ShareConnections() {
  return base::BindPostTaskToCurrentDefault(base::BindRepeating(
      &Server::AddShareConnection, weak_factory_.GetWeakPtr()));
}

void Server::AddShareConnection(base::ScopedFD fd,
                                bool https,
                                std::string peer) {
  core_.AsyncCall(&ServerCore::AddShareConnection)
      .WithArgs(std::move(fd), https, std::move(peer));
}

void Server::SetShareCertificate(std::string chain_pem, std::string key_pem) {
  core_.AsyncCall(&ServerCore::SetShareCertificate)
      .WithArgs(std::move(chain_pem), std::move(key_pem));
}

void Server::SetShareHost(std::string host) {
  core_.AsyncCall(&ServerCore::SetShareHost).WithArgs(std::move(host));
}

void Server::SetAcmeChallenge(std::string token,
                              std::string key_authorization) {
  core_.AsyncCall(&ServerCore::SetAcmeChallenge)
      .WithArgs(std::move(token), std::move(key_authorization));
}

void Server::HandleSharePage(int connection,
                             std::string token,
                             std::string file,
                             std::string cookie,
                             std::string peer,
                             bool gzip) {
  core_.AsyncCall(&ServerCore::SendShare)
      .WithArgs(connection,
                handler_->OpenShare(token, cookie, file.empty(), peer), token,
                file, gzip);
}

void Server::HandleShareStreamOpen(int connection,
                                   std::string token,
                                   std::string cookie,
                                   std::string peer) {
  std::unique_ptr<Stream> stream = handler_->OpenShareStream(
      token, cookie, peer,
      base::BindRepeating(&Server::SendStream, weak_factory_.GetWeakPtr(),
                          connection),
      base::BindOnce(&Server::EndStream, weak_factory_.GetWeakPtr(),
                     connection));
  if (!stream) {
    core_.AsyncCall(&ServerCore::CloseConnection).WithArgs(connection);
    return;
  }
  streams_[connection] = std::move(stream);
}

void Server::SendStream(int connection, std::string message, bool binary) {
  core_.AsyncCall(&ServerCore::SendStream)
      .WithArgs(connection, std::move(message), binary);
}

void Server::EndStream(int connection) {
  // The tab went away: let the viewer know by closing. `ended` may run
  // from inside the stream, so it goes soon, not now.
  base::SequencedTaskRunner::GetCurrentDefault()->DeleteSoon(
      FROM_HERE, std::move(streams_[connection]));
  streams_.erase(connection);
  core_.AsyncCall(&ServerCore::CloseConnection).WithArgs(connection);
}

}  // namespace airside::server

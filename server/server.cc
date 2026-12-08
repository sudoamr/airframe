#include "airside/server/server.h"

#include <unistd.h>

#include <algorithm>
#include <array>
#include <optional>
#include <set>
#include <string_view>
#include <utility>

#include "base/base_paths.h"
#include "base/files/file_util.h"
#include "base/functional/bind.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/logging.h"
#include "base/path_service.h"
#include "base/process/process_handle.h"
#include "base/strings/escape.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_util.h"
#include "base/task/sequenced_task_runner.h"
#include "base/task/thread_pool.h"
#include "base/time/time.h"
#include "net/base/net_errors.h"
#include "net/server/http_server.h"
#include "net/server/http_server_request_info.h"
#include "net/server/http_server_response_info.h"
#include "net/socket/unix_domain_server_socket_posix.h"
#include "net/traffic_annotation/network_traffic_annotation.h"
#include "airside/server/lib_json.h"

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

}  // namespace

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
    http_.reset();
    unlink(socket_path_.value().c_str());
  }

  void SendJson(int connection, std::string json) {
    if (http_) {
      http_->Send200(connection, json, "application/json", kAnnotation);
    }
  }

  void SendImage(int connection,
                 std::optional<std::vector<uint8_t>> bytes,
                 std::string type) {
    if (!http_) {
      return;
    }
    if (!bytes) {
      http_->Send404(connection, kAnnotation);
      return;
    }
    http_->Send200(connection,
                   std::string_view(reinterpret_cast<const char*>(bytes->data()),
                                    bytes->size()),
                   type, kAnnotation);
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
    streams_.insert(connection);
    SendEvent(connection, hello);
  }

  void SendTo(int connection, std::string event) {
    if (streams_.contains(connection)) {
      SendEvent(connection, event);
    }
  }

  void SendStream(int connection, std::string message, bool binary) {
    if (!http_ || !websockets_.contains(connection)) {
      return;
    }
    if (!binary) {
      http_->SendOverWebSocket(connection, message, kAnnotation);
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
    http_->SendRaw(connection, header, kAnnotation);
    http_->SendRaw(connection, message, kAnnotation);
  }

  void CloseConnection(int connection) {
    if (http_) {
      http_->Close(connection);
    }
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
    http_->SetSendBufferSize(connection,
                             static_cast<int>(bytes->size()) + 64 * 1024);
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
  void OnConnect(int connection) override {}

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
    base::ThreadPool::PostTaskAndReplyWithResult(
        FROM_HERE, {base::MayBlock(), base::TaskPriority::USER_VISIBLE},
        base::BindOnce(
            [](std::string file, bool gzip) -> std::optional<std::string> {
              base::FilePath dir;
              base::PathService::Get(base::DIR_ASSETS, &dir);
              std::string bytes;
              if (!base::ReadFileToString(
                      dir.Append("viewer").AppendASCII(file + (gzip ? ".gz" : "")),
                      &bytes)) {
                return std::nullopt;
              }
              return bytes;
            },
            file, gzip),
        base::BindOnce(&ServerCore::SendFile, weak_factory_.GetWeakPtr(),
                       connection, type, gzip));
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
    http_->SetSendBufferSize(connection,
                             static_cast<int>(bytes->size()) + 64 * 1024);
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

  const base::FilePath socket_path_;
  const scoped_refptr<base::SequencedTaskRunner> ui_;
  const base::WeakPtr<Server> server_;
  std::unique_ptr<net::HttpServer> http_;
  std::set<int> pending_events_;  // /events, before their hello
  std::set<int> streams_;  // /events
  std::set<int> websockets_;  // /stream
  base::WeakPtrFactory<ServerCore> weak_factory_{this};
};

Server::Server(RequestHandler* handler, const base::FilePath& home)
    : handler_(handler), home_(home), thread_("airside-server") {
  // Made where blocking is still allowed (before the loop's first task).
  base::CreateDirectory(home_);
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
  // server.json gone also sees the marker. A crash leaves neither change.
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

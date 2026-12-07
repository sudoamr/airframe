#include "tewaza/browser/server.h"

#include <unistd.h>

#include <set>

#include "base/files/file_util.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/logging.h"
#include "base/process/process_handle.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_split.h"
#include "base/strings/string_util.h"
#include "base/task/sequenced_task_runner.h"
#include "base/task/thread_pool.h"
#include "net/base/net_errors.h"
#include "net/server/http_server.h"
#include "net/server/http_server_request_info.h"
#include "net/socket/unix_domain_server_socket_posix.h"
#include "net/traffic_annotation/network_traffic_annotation.h"
#include "tewaza/browser/tab_stream.h"
#include "tewaza/common/version.h"

namespace tewaza {

namespace {

constexpr net::NetworkTrafficAnnotationTag kAnnotation =
    net::DefineNetworkTrafficAnnotation("tewaza_api_server", R"(
      semantics {
        sender: "tewaza server API"
        description: "Local API on a Unix socket for the user's own clients."
        trigger: "A local client connects to the socket."
        data: "Session, tab and profile state; thumbnails."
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
      LOG(ERROR) << "tewaza: can't listen on " << socket_path_;
      return;
    }
    base::SetPosixFilePermissions(socket_path_, 0600);
    http_ = std::make_unique<net::HttpServer>(std::move(socket), this);
    LOG(INFO) << "tewaza: serving on " << socket_path_;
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

  void SendJpeg(int connection, std::optional<std::vector<uint8_t>> jpeg) {
    SendImage(connection, std::move(jpeg), "image/jpeg");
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
    if (!http_) {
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

  void SendStream(int connection, std::string message) {
    if (http_ && websockets_.contains(connection)) {
      http_->SendOverWebSocket(connection, message, kAnnotation);
    }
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

  // net::HttpServer::Delegate:
  void OnConnect(int connection) override {}

  void OnHttpRequest(int connection,
                     const net::HttpServerRequestInfo& info) override {
    const std::string path = info.path.substr(0, info.path.find('?'));
    if (path == "/rpc" && info.method == "POST") {
      ui_->PostTask(FROM_HERE, base::BindOnce(&Server::HandleRpc, server_,
                                              connection, info.data));
    } else if (path == "/events" && info.method == "GET") {
      ui_->PostTask(FROM_HERE,
                    base::BindOnce(&Server::HandleEvents, server_, connection));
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
    } else {
      http_->Send404(connection, kAnnotation);
    }
  }

  void OnWebSocketRequest(int connection,
                          const net::HttpServerRequestInfo& info) override {
    // /stream?tab=<id>: the tab live (tab_stream.h).
    const std::string path = info.path.substr(0, info.path.find('?'));
    const size_t q = info.path.find("?tab=");
    if (path != "/stream" || q == std::string::npos) {
      http_->Send404(connection, kAnnotation);
      return;
    }
    http_->AcceptWebSocket(connection, info, kAnnotation);
    // Room for a whole frame of a large page (8K BGRA is 128 MB; the
    // viewer acks each frame, so there is never more than one).
    http_->SetSendBufferSize(connection, 160 * 1024 * 1024);
    websockets_.insert(connection);
    ui_->PostTask(FROM_HERE, base::BindOnce(&Server::HandleStreamOpen, server_, connection,
                                            info.path.substr(q + 5)));
  }

  void OnWebSocketMessage(int connection, std::string data) override {
    ui_->PostTask(FROM_HERE, base::BindOnce(&Server::HandleStreamMessage, server_,
                                            connection, std::move(data)));
  }

  void OnClose(int connection) override {
    streams_.erase(connection);
    if (websockets_.erase(connection)) {
      ui_->PostTask(FROM_HERE,
                    base::BindOnce(&Server::HandleStreamClosed, server_, connection));
    }
  }

 private:
  void SendEvent(int connection, const std::string& event) {
    http_->SendRaw(connection, "data: " + event + "\n\n", kAnnotation);
  }

  const base::FilePath socket_path_;
  const scoped_refptr<base::SequencedTaskRunner> ui_;
  const base::WeakPtr<Server> server_;
  std::unique_ptr<net::HttpServer> http_;
  std::set<int> streams_;
  std::set<int> websockets_;
};

Server::Server(Engine* engine, const base::FilePath& home)
    : engine_(engine), home_(home), thread_("tewaza-server") {
  // Constructed during PreMainMessageLoopRun, where blocking is still allowed.
  base::CreateDirectory(home_);
  thread_.StartWithOptions(base::Thread::Options(base::MessagePumpType::IO, 0));
  core_ = base::SequenceBound<ServerCore>(
      thread_.task_runner(), home_.Append("server.sock"),
      base::SequencedTaskRunner::GetCurrentDefault(),
      weak_factory_.GetWeakPtr());
  engine_->AddObserver(this);
  WriteInfoFile();
}

Server::~Server() {
  engine_->RemoveObserver(this);
  core_.Reset();
  thread_.Stop();
  base::ThreadPool::PostTask(
      FROM_HERE, {base::MayBlock(), base::TaskShutdownBehavior::BLOCK_SHUTDOWN},
      base::BindOnce(base::IgnoreResult(&base::DeleteFile),
                     home_.Append("server.json")));
}

void Server::WriteInfoFile() {
  base::DictValue info;
  info.Set("pid", static_cast<int>(base::GetCurrentProcId()));
  info.Set("version", kVersion);
  info.Set("api", kApiVersion);
  info.Set("socket", home_.Append("server.sock").value());
  base::WriteFile(home_.Append("server.json"), ToJson(base::Value(std::move(info))));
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
  engine_->Call(*method, params,
                base::BindOnce(&Server::OnRpcResult, weak_factory_.GetWeakPtr(),
                               connection));
}

void Server::OnRpcResult(int connection, Engine::Result result) {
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

void Server::HandleEvents(int connection) {
  base::DictValue hello;
  hello.Set("type", "hello");
  hello.Set("state", engine_->State());
  core_.AsyncCall(&ServerCore::StartEvents)
      .WithArgs(connection, ToJson(base::Value(std::move(hello))));
}

void Server::HandleThumb(int connection, std::string tab_id, int width) {
  engine_->CaptureThumbnail(
      tab_id, width,
      base::BindOnce(&Server::OnThumbnail, weak_factory_.GetWeakPtr(),
                     connection));
}

void Server::HandleFavicon(int connection, std::string tab_id) {
  core_.AsyncCall(&ServerCore::SendImage)
      .WithArgs(connection, engine_->Favicon(tab_id), std::string("image/png"));
}

void Server::HandleStreamOpen(int connection, std::string tab_id) {
  Tab* tab = engine_->GetTab(tab_id);
  if (!tab) {
    core_.AsyncCall(&ServerCore::CloseConnection).WithArgs(connection);
    return;
  }
  tab_streams_[connection] = std::make_unique<TabStream>(
      engine_, tab,
      base::BindRepeating(
          [](base::WeakPtr<Server> server, int connection, std::string message) {
            if (server) {
              server->core_.AsyncCall(&ServerCore::SendStream)
                  .WithArgs(connection, std::move(message));
            }
          },
          weak_factory_.GetWeakPtr(), connection),
      base::BindOnce(&Server::EndStream, weak_factory_.GetWeakPtr(), connection));
}

void Server::HandleStreamMessage(int connection, std::string message) {
  if (auto it = tab_streams_.find(connection); it != tab_streams_.end()) {
    it->second->OnMessage(message);
  }
}

void Server::HandleStreamClosed(int connection) {
  tab_streams_.erase(connection);
}

void Server::EndStream(int connection) {
  // The tab went away: let the viewer know by closing.
  base::SequencedTaskRunner::GetCurrentDefault()->DeleteSoon(
      FROM_HERE, std::move(tab_streams_[connection]));
  tab_streams_.erase(connection);
  core_.AsyncCall(&ServerCore::CloseConnection).WithArgs(connection);
}

void Server::OnThumbnail(int connection,
                         std::optional<std::vector<uint8_t>> jpeg) {
  core_.AsyncCall(&ServerCore::SendJpeg).WithArgs(connection, std::move(jpeg));
}

void Server::OnEvent(const base::DictValue& event) {
  core_.AsyncCall(&ServerCore::Broadcast)
      .WithArgs(ToJson(base::Value(event.Clone())));
}

}  // namespace tewaza

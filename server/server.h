#ifndef AIRSIDE_SERVER_SERVER_H_
#define AIRSIDE_SERVER_SERVER_H_

#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "base/files/file_path.h"
#include "base/files/scoped_file.h"
#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/threading/sequence_bound.h"
#include "base/threading/thread.h"
#include "base/values.h"
#include "airside/server/request_handler.h"

namespace airside::server {

class ServerCore;

// Serves docs/api.md on a Unix socket in the home directory (owner-only),
// and writes <home>/server.json while it runs, and <home>/server.stopped
// when it stops cleanly. The sockets run on their
// own IO thread (ServerCore): HTTP, /rpc's JSON, /events as server-sent
// events, /stream as a WebSocket. Every request goes to the handler on
// the thread that made the Server.
class Server {
 public:
  Server(RequestHandler* handler, const base::FilePath& home);
  Server(const Server&) = delete;
  Server& operator=(const Server&) = delete;
  ~Server();

  // Sends one event of docs/api.md (e.g. {"type": "tab.updated", ...}) to
  // every /events client.
  void Broadcast(const base::DictValue& event);
  // Sends one event to the /events client on `connection` alone.
  void Send(int connection, const base::DictValue& event);
  // It stops to start again (server.restart): no server.stopped marker,
  // so clients wait for it rather than take it for stopped.
  void SetRestarting() { restarting_ = true; }

  // Share links (docs/sharing.md): a second listener, fed by the relay
  // link, that serves /s/<token> pages and their tab's stream over HTTPS
  // and nothing else (everything else is 404), and ACME's http-01
  // challenges on plain HTTP. Its connections are negative ids here.
  //
  // A browser's connection from the relay (any thread).
  using ShareConnectionCallback = base::RepeatingCallback<
      void(base::ScopedFD fd, bool https, std::string peer)>;
  ShareConnectionCallback ShareConnections();
  void SetShareCertificate(std::string chain_pem, std::string key_pem);
  // The hostname links use (a WebSocket's Origin must be it).
  void SetShareHost(std::string host);
  // /.well-known/acme-challenge/<token>; an empty answer removes it.
  void SetAcmeChallenge(std::string token, std::string key_authorization);

  // Called by ServerCore.
  void HandleRpc(int connection, std::string body);
  void HandleEvents(int connection, std::string query);
  void HandleEventsClosed(int connection);
  void HandleThumb(int connection, std::string tab_id, int width);
  void HandleFavicon(int connection, std::string tab_id);
  void HandlePageShot(int connection, std::string node_id);
  void HandleShot(int connection, std::string tab_id, ShotOptions options);
  void HandleDownload(int connection, std::string id);
  void HandleStreamOpen(int connection, std::string tab_id);
  void HandleStreamMessage(int connection, std::string message);
  void HandleStreamClosed(int connection);
  void HandleSharePage(int connection,
                       std::string token,
                       std::string file,
                       std::string cookie,
                       std::string peer,
                       bool gzip);
  void HandleShareStreamOpen(int connection,
                             std::string token,
                             std::string cookie,
                             std::string peer);

 private:
  void WriteInfoFile();
  void AddShareConnection(base::ScopedFD fd, bool https, std::string peer);
  void OnRpcResult(int connection, Result result);
  void OnThumbnail(int connection, std::optional<std::vector<uint8_t>> jpeg);
  void OnShot(int connection, base::expected<Shot, Error> shot);
  void SendStream(int connection, std::string message, bool binary);
  void EndStream(int connection);

  const raw_ptr<RequestHandler> handler_;
  const base::FilePath home_;
  base::Thread thread_;
  base::SequenceBound<ServerCore> core_;
  std::map<int, std::unique_ptr<Stream>> streams_;
  bool restarting_ = false;
  base::WeakPtrFactory<Server> weak_factory_{this};
};

}  // namespace airside::server

#endif  // AIRSIDE_SERVER_SERVER_H_

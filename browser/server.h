#ifndef TEWAZA_BROWSER_SERVER_H_
#define TEWAZA_BROWSER_SERVER_H_

#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "base/files/file_path.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/threading/sequence_bound.h"
#include "base/threading/thread.h"
#include "base/values.h"
#include "tewaza/browser/engine.h"

namespace tewaza {

class ServerCore;
class TabStream;

// Serves docs/api.md on a Unix socket in the home directory (owner-only). The
// sockets run on their own IO thread (ServerCore); every request is handled
// by the Engine on the UI thread.
class Server : public Engine::Observer {
 public:
  Server(Engine* engine, const base::FilePath& home);
  Server(const Server&) = delete;
  Server& operator=(const Server&) = delete;
  ~Server() override;

  // Called on the UI thread by ServerCore.
  void HandleRpc(int connection, std::string body);
  void HandleEvents(int connection);
  void HandleThumb(int connection, std::string tab_id, int width);
  void HandleFavicon(int connection, std::string tab_id);
  // A tab streamed over a WebSocket (tab_stream.h).
  void HandleStreamOpen(int connection, std::string tab_id);
  void HandleStreamMessage(int connection, std::string message);
  void HandleStreamClosed(int connection);

  // Engine::Observer:
  void OnEvent(const base::DictValue& event) override;

 private:
  void WriteInfoFile();
  void OnRpcResult(int connection, Engine::Result result);
  void OnThumbnail(int connection, std::optional<std::vector<uint8_t>> jpeg);
  void EndStream(int connection);

  const raw_ptr<Engine> engine_;
  const base::FilePath home_;
  base::Thread thread_;
  base::SequenceBound<ServerCore> core_;
  std::map<int, std::unique_ptr<TabStream>> tab_streams_;
  base::WeakPtrFactory<Server> weak_factory_{this};
};

}  // namespace tewaza

#endif  // TEWAZA_BROWSER_SERVER_H_

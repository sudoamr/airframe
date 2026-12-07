#include "tewaza/legacy/legacy_server.h"

#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "base/files/file_path.h"
#include "base/functional/bind.h"
#include "base/values.h"
#include "tewaza/app/paths.h"
#include "tewaza/browser/app.h"
#include "tewaza/browser/engine.h"
#include "tewaza/browser/tab.h"
#include "tewaza/browser/tab_stream.h"
#include "tewaza/server/request_handler.h"
#include "tewaza/server/server.h"

namespace tewaza {

namespace {

// TODO(split): /stream on today's TabStream (an Engine tab).
class EngineStream : public server::Stream {
 public:
  explicit EngineStream(std::unique_ptr<TabStream> stream)
      : stream_(std::move(stream)) {}

  void OnMessage(const std::string& message) override {
    stream_->OnMessage(message);
  }

 private:
  std::unique_ptr<TabStream> stream_;
};

// TODO(split): the server's requests, answered by today's Engine, and its
// events sent to the server's /events clients. The server's own code on
// tewaza.h takes its place.
class EngineServer : public App::LegacyServer,
                     public server::RequestHandler,
                     public Engine::Observer {
 public:
  explicit EngineServer(const base::FilePath& home)
      : engine_(std::make_unique<Engine>(home)),
        server_(std::make_unique<server::Server>(this, home)) {
    engine_->AddObserver(this);
  }

  ~EngineServer() override {
    engine_->RemoveObserver(this);
    // The server (and its streams) before the engine.
    server_.reset();
    engine_.reset();
  }

  // server::RequestHandler:
  void Call(const std::string& method,
            const base::DictValue& params,
            server::ResultCallback callback) override {
    engine_->Call(method, params,
                  base::BindOnce(
                      [](server::ResultCallback callback, Engine::Result result) {
                        if (result.has_value()) {
                          std::move(callback).Run(std::move(result).value());
                        } else {
                          std::move(callback).Run(base::unexpected(server::Error{
                              result.error().code, result.error().message}));
                        }
                      },
                      std::move(callback)));
  }

  base::DictValue State() override { return engine_->State(); }

  void Thumbnail(const std::string& tab_id,
                 int width,
                 server::ImageCallback callback) override {
    engine_->CaptureThumbnail(tab_id, width, std::move(callback));
  }

  std::optional<std::vector<uint8_t>> Favicon(
      const std::string& tab_id) override {
    return engine_->Favicon(tab_id);
  }

  std::unique_ptr<server::Stream> OpenStream(const std::string& tab_id,
                                             SendCallback send,
                                             base::OnceClosure ended) override {
    Tab* tab = engine_->GetTab(tab_id);
    if (!tab) {
      return nullptr;
    }
    return std::make_unique<EngineStream>(std::make_unique<TabStream>(
        engine_.get(), tab, std::move(send), std::move(ended)));
  }

  // Engine::Observer:
  void OnEvent(const base::DictValue& event) override {
    server_->Broadcast(event);
  }

 private:
  std::unique_ptr<Engine> engine_;
  std::unique_ptr<server::Server> server_;
};

}  // namespace

}  // namespace tewaza

void tewaza_legacy_server_start(tewaza_app_t* app) {
  tewaza::App::From(app)->SetLegacyServer(
      std::make_unique<tewaza::EngineServer>(tewaza::GetHomeDir()));
}

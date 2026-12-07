#include "tewaza/browser/legacy_server.h"

#include "tewaza/app/paths.h"
#include "tewaza/browser/app.h"
#include "tewaza/browser/engine.h"
#include "tewaza/browser/server.h"

namespace tewaza {

LegacyServer::LegacyServer() = default;
LegacyServer::~LegacyServer() = default;

}  // namespace tewaza

void tewaza_legacy_server_start(tewaza_app_t* app) {
  auto legacy = std::make_unique<tewaza::LegacyServer>();
  legacy->engine = std::make_unique<tewaza::Engine>(tewaza::GetHomeDir());
  legacy->server = std::make_unique<tewaza::Server>(legacy->engine.get(),
                                                    tewaza::GetHomeDir());
  tewaza::App::From(app)->SetLegacyServer(std::move(legacy));
}

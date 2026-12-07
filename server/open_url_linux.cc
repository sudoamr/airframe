#include "tewaza/server/open_url.h"

#include "base/logging.h"

namespace tewaza::server {

bool OpenUrlHere(const std::string& url) {
  LOG(WARNING) << "tewaza: no client can open links; not opened: "
               << url.substr(0, url.find(':'));
  return false;
}

}  // namespace tewaza::server

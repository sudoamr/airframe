#include "airside/server/open_url.h"

#include "base/logging.h"

namespace airside::server {

bool OpenUrlHere(const std::string& url) {
  LOG(WARNING) << "airside: no client can open links; not opened: "
               << url.substr(0, url.find(':'));
  return false;
}

}  // namespace airside::server

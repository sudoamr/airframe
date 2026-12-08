#ifndef AIRSIDE_SERVER_OPEN_URL_H_
#define AIRSIDE_SERVER_OPEN_URL_H_

#include <string>

namespace airside::server {

// Opens `url` (mailto:, zoommtg:...) in its app on this machine, when no
// client can open it where the person is (service.h). A Mac hands it to
// the app LaunchServices picks, as Chrome does; a Linux server has no one
// at it, so it refuses. False if nothing opens.
bool OpenUrlHere(const std::string& url);

}  // namespace airside::server

#endif  // AIRSIDE_SERVER_OPEN_URL_H_

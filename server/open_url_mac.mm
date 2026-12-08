#include "airside/server/open_url.h"

#import <AppKit/AppKit.h>

#include "net/base/apple/url_conversions.h"
#include "url/gurl.h"

namespace airside::server {

bool OpenUrlHere(const std::string& url) {
  // As the lib did (platform_util::OpenExternal).
  NSURL* ns_url = net::NSURLWithGURL(GURL(url));
  if (!ns_url) {
    return false;
  }
  [NSWorkspace.sharedWorkspace openURL:ns_url];
  return true;
}

}  // namespace airside::server

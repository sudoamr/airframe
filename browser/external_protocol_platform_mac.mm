#include "airside/browser/external_protocol_platform.h"

#import <AppKit/AppKit.h>

#include "base/apple/bundle_locations.h"
#include "base/apple/foundation_util.h"
#include "base/strings/sys_string_conversions.h"
#include "net/base/apple/url_conversions.h"
#include "url/gurl.h"

namespace airframe {

// shell_integration::GetApplicationNameForScheme (shell_integration_mac.mm).
std::u16string ApplicationNameForScheme(const GURL& url) {
  NSURL* ns_url = net::NSURLWithGURL(url);
  NSURL* app_url =
      ns_url ? [NSWorkspace.sharedWorkspace URLForApplicationToOpenURL:ns_url] : nil;
  if (!app_url) {
    return {};
  }
  return base::SysNSStringToUTF16(
      [NSFileManager.defaultManager displayNameAtPath:app_url.path]);
}

bool WeAreDefaultHandler(const GURL& url) {
  NSURL* ns_url = net::NSURLWithGURL(url);
  NSURL* app_url =
      ns_url ? [NSWorkspace.sharedWorkspace URLForApplicationToOpenURL:ns_url] : nil;
  NSURL* ours = base::apple::OuterBundleURL();
  return app_url && ours &&
         [app_url.URLByStandardizingPath isEqual:ours.URLByStandardizingPath];
}

void OpenExternally(const GURL& url) {
  if (NSURL* ns_url = net::NSURLWithGURL(url)) {
    [NSWorkspace.sharedWorkspace openURL:ns_url];
  }
}

}  // namespace airframe

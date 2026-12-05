#ifndef TEWAZA_BROWSER_APPLICATION_MAC_H_
#define TEWAZA_BROWSER_APPLICATION_MAC_H_

#if defined(__OBJC__)
#import <AppKit/AppKit.h>

#include "base/mac/scoped_sending_event.h"
#include "base/message_loop/message_pump_apple.h"

// The server's NSApplication. Chromium's Mac event handling requires one that
// implements CrAppProtocol / CrAppControlProtocol.
@interface TewazaApplication : NSApplication <CrAppProtocol, CrAppControlProtocol>
@end
#endif  // defined(__OBJC__)

namespace tewaza {
// Creates the shared TewazaApplication. Call before anything touches NSApp.
void RegisterApplication();
}  // namespace tewaza

#endif  // TEWAZA_BROWSER_APPLICATION_MAC_H_

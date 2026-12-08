#include "airside/browser/clipboard.h"

#import <AppKit/AppKit.h>

#include "ui/base/clipboard/clipboard_mac.h"

namespace airframe {

namespace {

// The lib's own pasteboard: Chrome's clipboard code on it, never the
// person's (the general pasteboard). Its name is random, so no other app
// finds it.
NSPasteboard* g_pasteboard = nil;

}  // namespace

void InstallClipboard() {
  g_pasteboard = [NSPasteboard pasteboardWithUniqueName];
  ui::ClipboardMac::SetPasteboard(g_pasteboard);
}

void ShutdownClipboard() {
  ui::ClipboardMac::SetPasteboard(nil);
  [g_pasteboard releaseGlobally];
  g_pasteboard = nil;
}

}  // namespace airframe

#include "airside/browser/browser_main_parts.h"

#import <AppKit/AppKit.h>
#include <dispatch/dispatch.h>
#include <signal.h>

#include "base/memory/weak_ptr.h"
#include "airside/browser/app.h"

namespace airframe {

namespace {

NSMenuItem* Item(NSString* title, SEL action, NSString* key) {
  return [[NSMenuItem alloc] initWithTitle:title action:action keyEquivalent:key];
}

// Quit and the edit commands, as when a tab window was shown here (tab
// windows aren't now). Kept as it was: what pages see of the app stays the
// same.
NSMenu* BuildMainMenu() {
  NSMenu* main_menu = [[NSMenu alloc] initWithTitle:@""];

  NSMenu* app_menu = [[NSMenu alloc] initWithTitle:@""];
  [app_menu addItem:Item(@"Quit Airside", @selector(terminate:), @"q")];
  NSMenuItem* app_item = [[NSMenuItem alloc] init];
  app_item.submenu = app_menu;
  [main_menu addItem:app_item];

  NSMenu* edit = [[NSMenu alloc] initWithTitle:@"Edit"];
  [edit addItem:Item(@"Undo", @selector(undo:), @"z")];
  [edit addItem:Item(@"Redo", @selector(redo:), @"Z")];
  [edit addItem:[NSMenuItem separatorItem]];
  [edit addItem:Item(@"Cut", @selector(cut:), @"x")];
  [edit addItem:Item(@"Copy", @selector(copy:), @"c")];
  [edit addItem:Item(@"Paste", @selector(paste:), @"v")];
  [edit addItem:Item(@"Select All", @selector(selectAll:), @"a")];
  NSMenuItem* edit_item = [[NSMenuItem alloc] init];
  edit_item.submenu = edit;
  [main_menu addItem:edit_item];

  NSMenu* window = [[NSMenu alloc] initWithTitle:@"Window"];
  [window addItem:Item(@"Close", @selector(performClose:), @"w")];
  [window addItem:Item(@"Minimize", @selector(performMiniaturize:), @"m")];
  NSMenuItem* window_item = [[NSMenuItem alloc] init];
  window_item.submenu = window;
  [main_menu addItem:window_item];
  return main_menu;
}

}  // namespace

void BrowserMainParts::PreCreateMainMessageLoop() {
  // A background server: no Dock icon, and nothing on screen.
  [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
  NSApp.mainMenu = BuildMainMenu();
}

void BrowserMainParts::WatchQuitSignals() {
  // So what's pending reaches the disk. The sources live as long as the
  // process: under ARC a dispatch source is cancelled when released.
  static NSMutableArray* sources = [NSMutableArray array];
  for (int sig : {SIGTERM, SIGINT, SIGHUP}) {
    signal(sig, SIG_IGN);
    dispatch_source_t source =
        dispatch_source_create(DISPATCH_SOURCE_TYPE_SIGNAL, sig, 0, dispatch_get_main_queue());
    base::WeakPtr<App> app = app_->AsWeakPtr();
    dispatch_source_set_event_handler(source, ^{
      if (app) {
        app->Quit();
      }
    });
    dispatch_resume(source);
    [sources addObject:source];
  }
}

}  // namespace airframe

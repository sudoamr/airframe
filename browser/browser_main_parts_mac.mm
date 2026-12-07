#include "tewaza/browser/browser_main_parts.h"

#import <AppKit/AppKit.h>
#include <dispatch/dispatch.h>
#include <signal.h>

#include "base/memory/weak_ptr.h"
#include "tewaza/browser/engine.h"

namespace tewaza {

namespace {

NSMenuItem* Item(NSString* title, SEL action, NSString* key) {
  return [[NSMenuItem alloc] initWithTitle:title action:action keyEquivalent:key];
}

// Only what a page shown in a tab window needs: Quit and the edit commands,
// so ⌘C / ⌘V / ⌘A work in it.
NSMenu* BuildMainMenu() {
  NSMenu* main_menu = [[NSMenu alloc] initWithTitle:@""];

  NSMenu* app_menu = [[NSMenu alloc] initWithTitle:@""];
  [app_menu addItem:Item(@"Quit Tewaza Server", @selector(terminate:), @"q")];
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
  // A background server: no Dock icon, no menu bar of its own until a tab
  // window is shown.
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
    base::WeakPtr<Engine> engine = engine_->AsWeakPtr();
    dispatch_source_set_event_handler(source, ^{
      if (engine) {
        engine->Quit();
      }
    });
    dispatch_resume(source);
    [sources addObject:source];
  }
}

}  // namespace tewaza

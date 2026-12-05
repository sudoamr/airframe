#include "tewaza/browser/tab_window_mac.h"

#import <AppKit/AppKit.h>

#include "base/strings/sys_string_conversions.h"
#include "content/public/browser/web_contents.h"
#include "tewaza/browser/tab.h"
#include "ui/gfx/native_ui_types.h"

@interface TewazaTabWindowController : NSObject <NSWindowDelegate>
- (instancetype)initWithTab:(tewaza::Tab*)tab;
- (NSWindow*)window;
- (BOOL)closing;
@end

@implementation TewazaTabWindowController {
  raw_ptr<tewaza::Tab> _tab;
  NSWindow* __strong _window;
  BOOL _closing;
}

- (instancetype)initWithTab:(tewaza::Tab*)tab {
  if ((self = [super init])) {
    _tab = tab;
    const gfx::Size size = tewaza::Tab::kDefaultSize;
    _window = [[NSWindow alloc]
        initWithContentRect:NSMakeRect(0, 0, size.width(), size.height())
                  styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                            NSWindowStyleMaskMiniaturizable |
                            NSWindowStyleMaskResizable
                    backing:NSBackingStoreBuffered
                      defer:NO];
    _window.releasedWhenClosed = NO;
    _window.delegate = self;
    _window.tabbingMode = NSWindowTabbingModeDisallowed;
    NSView* page = tab->contents()->GetNativeView().GetNativeNSView();
    page.frame = _window.contentView.bounds;
    page.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    [_window.contentView addSubview:page];
    [_window center];
  }
  return self;
}

- (NSWindow*)window {
  return _window;
}

- (BOOL)closing {
  return _closing;
}

- (void)windowWillClose:(NSNotification*)notification {
  _closing = YES;
  if (_tab) {
    tewaza::Tab* tab = _tab;
    _tab = nullptr;
    tab->OnWindowClosed();  // destroys the TabWindow
  }
}

@end

namespace tewaza {

TabWindow::TabWindow(Tab* tab)
    : tab_(tab),
      controller_([[TewazaTabWindowController alloc] initWithTab:tab]) {
  UpdateTitle();
}

TabWindow::~TabWindow() {
  if (controller_) {
    NSView* page = tab_->contents()->GetNativeView().GetNativeNSView();
    [page removeFromSuperview];
    [controller_ window].delegate = nil;
    if (![controller_ closing]) {
      [[controller_ window] close];
    }
    controller_ = nil;
  }
}

void TabWindow::Show() {
  [NSApp activateIgnoringOtherApps:YES];
  [[controller_ window] makeKeyAndOrderFront:nil];
  tab_->contents()->Focus();
}

void TabWindow::UpdateTitle() {
  std::u16string title = tab_->contents()->GetTitle();
  [controller_ window].title = base::SysUTF16ToNSString(title);
}

}  // namespace tewaza

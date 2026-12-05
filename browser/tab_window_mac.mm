#include "tewaza/browser/tab_window_mac.h"

#import <AppKit/AppKit.h>

#include <algorithm>

#include "base/strings/sys_string_conversions.h"
#include "content/public/browser/web_contents.h"
#include "tewaza/browser/tab.h"
#include "ui/gfx/native_ui_types.h"

namespace {

// Chrome's WindowSizer on macOS (window_sizer_mac.mm): new windows sit
// kTilePixels from the work area's corner, at most kMaxDefaultWidth wide.
constexpr CGFloat kTilePixels = 22;
constexpr CGFloat kMaxDefaultWidth = 1200;
// Chrome 158 on macOS: outerHeight - innerHeight with the tab strip and
// toolbar (no bookmarks bar). Measured with parity/collect.html.
constexpr CGFloat kChromeTopInset = 87;

NSRect ChromeDefaultFrame() {
  NSScreen* screen = NSScreen.screens.firstObject ?: NSScreen.mainScreen;
  const NSRect work = screen.visibleFrame;
  CGFloat width = std::min(work.size.width - 2 * kTilePixels, kMaxDefaultWidth);
  CGFloat height = work.size.height - 2 * kTilePixels;
  if (height > width && work.size.width < work.size.height) {
    height = std::floor(width / 4) * 3;  // portrait screens, as Chrome does
  }
  // Cocoa's origin is bottom-left: the top edge is kTilePixels below the
  // work area's top.
  return NSMakeRect(work.origin.x + kTilePixels,
                    NSMaxY(work) - kTilePixels - height, width, height);
}

}  // namespace

@interface TewazaTabWindowController : NSObject <NSWindowDelegate>
- (instancetype)initWithTab:(tewaza::Tab*)tab;
- (NSWindow*)window;
- (NSSize)pageSize;
- (void)setURLText:(NSString*)text;
- (void)tearDown;
@end

@implementation TewazaTabWindowController {
  raw_ptr<tewaza::Tab> _tab;
  NSWindow* __strong _window;
  NSTextField* __strong _url;
  NSView* __strong _page;
}

- (instancetype)initWithTab:(tewaza::Tab*)tab {
  if ((self = [super init])) {
    _tab = tab;
    const NSWindowStyleMask style =
        NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
        NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable;
    const NSRect frame = ChromeDefaultFrame();
    const NSRect content_rect = [NSWindow contentRectForFrameRect:frame
                                                         styleMask:style];
    _window = [[NSWindow alloc] initWithContentRect:content_rect
                                          styleMask:style
                                            backing:NSBackingStoreBuffered
                                              defer:NO];
    _window.releasedWhenClosed = NO;
    _window.delegate = self;
    _window.tabbingMode = NSWindowTabbingModeDisallowed;
    [_window setFrame:frame display:NO];

    // The toolbar band: Chrome's top inset minus our title bar.
    NSView* content = _window.contentView;
    const CGFloat title_bar =
        frame.size.height - content.bounds.size.height;
    const CGFloat toolbar = std::max<CGFloat>(0, kChromeTopInset - title_bar);
    const NSRect bounds = content.bounds;

    _url = [NSTextField labelWithString:@""];
    _url.frame = NSMakeRect(12, bounds.size.height - toolbar + (toolbar - 18) / 2,
                            bounds.size.width - 24, 18);
    _url.autoresizingMask = NSViewWidthSizable | NSViewMinYMargin;
    _url.textColor = NSColor.secondaryLabelColor;
    _url.lineBreakMode = NSLineBreakByTruncatingMiddle;
    [content addSubview:_url];

    _page = tab->contents()->GetNativeView().GetNativeNSView();
    _page.frame =
        NSMakeRect(0, 0, bounds.size.width, bounds.size.height - toolbar);
    _page.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    [content addSubview:_page];
  }
  return self;
}

- (NSWindow*)window {
  return _window;
}

- (NSSize)pageSize {
  return _page.frame.size;
}

- (void)setURLText:(NSString*)text {
  _url.stringValue = text;
}

- (void)tearDown {
  _window.delegate = nil;
  [_page removeFromSuperview];
  [_window orderOut:nil];
  [_window close];
  _tab = nullptr;
}

// Closing the window sends the tab back to the background; it keeps its
// window (and the geometry the page sees).
- (BOOL)windowShouldClose:(NSWindow*)sender {
  if (_tab) {
    _tab->CloseWindow();
  }
  return NO;
}

@end

namespace tewaza {

TabWindow::TabWindow(Tab* tab)
    : tab_(tab),
      controller_([[TewazaTabWindowController alloc] initWithTab:tab]) {
  UpdateTitle();
}

TabWindow::~TabWindow() {
  [controller_ tearDown];
  controller_ = nil;
}

void TabWindow::Show() {
  [NSApp activateIgnoringOtherApps:YES];
  [[controller_ window] makeKeyAndOrderFront:nil];
  tab_->contents()->Focus();
}

void TabWindow::Hide() {
  [[controller_ window] orderOut:nil];
}

bool TabWindow::visible() const {
  return [controller_ window].visible;
}

void TabWindow::UpdateTitle() {
  [controller_ window].title =
      base::SysUTF16ToNSString(tab_->contents()->GetTitle());
  [controller_ setURLText:base::SysUTF8ToNSString(
                              tab_->contents()->GetVisibleURL().spec())];
}

gfx::Size TabWindow::page_size() const {
  const NSSize size = [controller_ pageSize];
  return gfx::Size(size.width, size.height);
}

}  // namespace tewaza

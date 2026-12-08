#include "airside/browser/tab_window.h"

#import <AppKit/AppKit.h>

#include <algorithm>

#include "content/public/browser/web_contents.h"
#include "airside/browser/tab_window_state.h"
#include "airside/browser/install.h"
#include "airside/browser/profile.h"
#include "airside/browser/tab.h"

namespace {

// Chrome's WindowSizer on macOS (window_sizer_mac.mm): new windows sit
// kTilePixels from the work area's corner, at most kMaxDefaultWidth wide.
constexpr CGFloat kTilePixels = 22;
constexpr CGFloat kMaxDefaultWidth = 1200;

NSScreen* PrimaryScreen() {
  return NSScreen.screens.firstObject ?: NSScreen.mainScreen;
}

// Cocoa's screen coordinates (origin bottom-left of the primary screen) and
// the web's (origin top-left), as Chrome converts them.
gfx::Rect ToWeb(NSRect rect) {
  const CGFloat primary_height = PrimaryScreen().frame.size.height;
  return gfx::Rect(rect.origin.x, primary_height - NSMaxY(rect),
                   rect.size.width, rect.size.height);
}
NSRect FromWeb(const gfx::Rect& rect) {
  const CGFloat primary_height = PrimaryScreen().frame.size.height;
  return NSMakeRect(rect.x(), primary_height - rect.bottom(), rect.width(),
                    rect.height());
}

NSRect ChromeDefaultFrame() {
  NSScreen* screen = PrimaryScreen();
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

// The tab's window. It is never on screen, and always the person's
// foreground window: key, as Chrome's window is when its tab is in front
// (the page is focused and active, and content treats the view as focused).
//
// The page is told Chrome's window, not this one (tab_window_state.h):
// -frameForWebContent is the page's own rect on screen with the mode's
// reported inset on top (Chromium patch 0008 reads it). The page fills the
// window, so the window's frame is the page's rect.
@interface AirframeTabNSWindow : NSWindow
@property(nonatomic) BOOL fullscreen;
@property(nonatomic) airframe::WindowMode mode;
@property(nonatomic, weak) NSView* pageView;
- (NSRect)frameForWebContent;
@end

@implementation AirframeTabNSWindow
@synthesize fullscreen = _fullscreen;
@synthesize mode = _mode;
@synthesize pageView = _pageView;

- (NSRect)frameForWebContent {
  NSView* page = _pageView;
  if (!page || !page.window) {
    return self.frame;
  }
  NSRect frame = [self convertRectToScreen:[page convertRect:page.bounds toView:nil]];
  // Cocoa's origin is bottom-left: the inset goes on top.
  frame.size.height += airframe::RowFor(_mode).reported_top_inset;
  return frame;
}

// Fullscreen covers the whole screen, menu bar area included.
- (NSRect)constrainFrameRect:(NSRect)frameRect toScreen:(NSScreen*)screen {
  return _fullscreen ? frameRect : [super constrainFrameRect:frameRect toScreen:screen];
}

- (BOOL)isKeyWindow {
  return YES;
}

- (BOOL)canBecomeKeyWindow {
  return YES;
}
@end

@interface AirframeTabWindowController : NSObject
- (instancetype)initWithTab:(airframe::Tab*)tab webFrame:(gfx::Rect)webFrame;
- (AirframeTabNSWindow*)window;
- (NSSize)pageSize;
- (void)setPageSize:(NSSize)size;
- (airframe::WindowMode)mode;
- (void)setWebFrame:(NSRect)frame;
- (void)setFullscreen:(BOOL)fullscreen;
- (void)tearDown;
@end

@implementation AirframeTabWindowController {
  AirframeTabNSWindow* __strong _window;
  NSView* __strong _page;
  airframe::WindowMode _mode;
  NSRect _windowedFrame;
  NSWindowStyleMask _windowedStyle;
}

- (instancetype)initWithTab:(airframe::Tab*)tab webFrame:(gfx::Rect)webFrame {
  if ((self = [super init])) {
    _mode = airframe::WindowMode::kWindowed;
    const NSWindowStyleMask style =
        NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
        NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable |
        NSWindowStyleMaskFullSizeContentView;
    // The window pages see: the one asked for, else the install's
    // (install.h), else where Chrome opens one.
    const gfx::Rect& bounds_in_web =
        !webFrame.IsEmpty() ? webFrame
                            : airframe::Profile::FromBrowserContext(
                                  tab->contents()->GetBrowserContext())
                                  ->install()
                                  .window;
    const NSRect web_frame = bounds_in_web.IsEmpty() ? ChromeDefaultFrame()
                                                     : FromWeb(bounds_in_web);
    // The page sits where Chrome's would in `web_frame`: the web frame less
    // Chrome's inset on top. It fills the window (full-size content).
    const CGFloat inset = airframe::RowFor(_mode).reported_top_inset;
    const NSRect page_on_screen =
        NSMakeRect(NSMinX(web_frame), NSMinY(web_frame), web_frame.size.width,
                   web_frame.size.height - inset);
    _window = [[AirframeTabNSWindow alloc] initWithContentRect:page_on_screen
                                                    styleMask:style
                                                      backing:NSBackingStoreBuffered
                                                        defer:NO];
    _window.releasedWhenClosed = NO;
    _window.tabbingMode = NSWindowTabbingModeDisallowed;
    _window.mode = _mode;

    NSView* content = _window.contentView;
    _page = tab->contents()->GetNativeView().GetNativeNSView();
    [_window setFrame:page_on_screen display:NO];
    _page.frame = content.bounds;
    _page.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    [content addSubview:_page];
    _window.pageView = _page;
  }
  return self;
}

- (AirframeTabNSWindow*)window {
  return _window;
}

- (void)setPageSize:(NSSize)size {
  if (_mode != airframe::WindowMode::kWindowed) {
    return;
  }
  const NSSize current = _page.frame.size;
  const CGFloat dw = size.width - current.width;
  const CGFloat dh = size.height - current.height;
  if (dw == 0 && dh == 0) {
    return;
  }
  // Cocoa's origin is bottom-left: growing downward keeps the top edge.
  NSRect frame = _window.frame;
  frame.origin.y -= dh;
  frame.size.width += dw;
  frame.size.height += dh;
  [_window setFrame:frame display:NO];
  [_window.contentView layoutSubtreeIfNeeded];
}

- (NSSize)pageSize {
  return _page.frame.size;
}

- (airframe::WindowMode)mode {
  return _mode;
}

// `frame` (Cocoa's screen coordinates) is what the page is to be told: the
// page goes to `frame` less the reported inset on top, and the window
// moves and resizes with it by as much.
- (void)setWebFrame:(NSRect)frame {
  if (_mode != airframe::WindowMode::kWindowed) {
    return;
  }
  const CGFloat inset = airframe::RowFor(_mode).reported_top_inset;
  const NSRect target =
      NSMakeRect(NSMinX(frame), NSMinY(frame), frame.size.width,
                 std::max<CGFloat>(1, frame.size.height - inset));
  const NSRect current =
      [_window convertRectToScreen:[_page convertRect:_page.bounds toView:nil]];
  if (NSEqualRects(target, current)) {
    return;
  }
  NSRect window = _window.frame;
  window.origin.x += NSMinX(target) - NSMinX(current);
  window.origin.y += NSMinY(target) - NSMinY(current);
  window.size.width += target.size.width - current.size.width;
  window.size.height += target.size.height - current.size.height;
  [_window setFrame:window display:NO];
  [_window.contentView layoutSubtreeIfNeeded];
}

- (void)setFullscreen:(BOOL)fullscreen {
  const airframe::WindowMode mode =
      fullscreen ? airframe::WindowMode::kFullscreen : airframe::WindowMode::kWindowed;
  if (_mode == mode) {
    return;
  }
  _mode = mode;
  _window.mode = _mode;
  if (fullscreen) {
    _windowedFrame = _window.frame;
    _windowedStyle = _window.styleMask;
    NSScreen* screen = _window.screen ?: NSScreen.screens.firstObject;
    _window.styleMask = NSWindowStyleMaskBorderless;
    _window.fullscreen = YES;
    [_window setFrame:screen.frame display:NO];
  } else {
    _window.styleMask = _windowedStyle;
    _window.fullscreen = NO;
    [_window setFrame:_windowedFrame display:NO];
  }
  [_window.contentView layoutSubtreeIfNeeded];
}

- (void)tearDown {
  [_page removeFromSuperview];
  [_window close];
}

@end

namespace airframe {

gfx::Rect WorkArea() {
  return ToWeb(PrimaryScreen().visibleFrame);
}

gfx::Rect ChromeDefaultWindowBounds() {
  return ToWeb(ChromeDefaultFrame());
}

struct TabWindow::Platform {
  AirframeTabWindowController* __strong controller;
};

TabWindow::TabWindow(Tab* tab, const gfx::Rect& web_frame)
    : tab_(tab),
      platform_(std::make_unique<Platform>(
          [[AirframeTabWindowController alloc] initWithTab:tab
                                                webFrame:web_frame])) {}

TabWindow::~TabWindow() {
  [platform_->controller tearDown];
  platform_->controller = nil;
}

void TabWindow::SetFullscreen(bool fullscreen) {
  [platform_->controller setFullscreen:fullscreen];
}

void TabWindow::SetPageSize(const gfx::Size& size) {
  [platform_->controller setPageSize:NSMakeSize(size.width(), size.height())];
}

gfx::Size TabWindow::page_size() const {
  const NSSize size = [platform_->controller pageSize];
  return gfx::Size(size.width, size.height);
}

gfx::Rect TabWindow::web_frame() const {
  return ToWeb([[platform_->controller window] frameForWebContent]);
}

int TabWindow::web_top_inset() const {
  return RowFor([platform_->controller mode]).reported_top_inset;
}

void TabWindow::SetWebFrame(const gfx::Rect& frame) {
  if (frame.IsEmpty()) {
    return;
  }
  [platform_->controller setWebFrame:FromWeb(frame)];
}

}  // namespace airframe

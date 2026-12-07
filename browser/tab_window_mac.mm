#include "tewaza/browser/tab_window.h"

#import <AppKit/AppKit.h>

#include <algorithm>

#include "base/strings/sys_string_conversions.h"
#include "base/strings/string_util.h"
#include "components/url_formatter/url_fixer.h"
#include "content/public/browser/navigation_controller.h"
#include "content/public/browser/web_contents.h"
#include "net/base/url_util.h"
#include "skia/ext/skia_utils_mac.h"
#include "tewaza/browser/dialogs.h"
#include "tewaza/browser/agent_overlay_mac.h"
#include "tewaza/browser/tab_chrome_mac.h"
#include "tewaza/browser/tab_window_state.h"
#include "tewaza/browser/install.h"
#include "tewaza/browser/profile.h"
#include "tewaza/browser/tab.h"
#include "ui/gfx/native_ui_types.h"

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

// The tab's window. In the background it is the person's foreground window:
// key, as Chrome's window is when its tab is in front (the page is focused
// and active, and content treats the view as focused). Shown to the user, it
// is key exactly when AppKit says so.
//
// The page is told Chrome's window, not this one (tab_window_state.h):
// -frameForWebContent is the page's own rect on screen with the mode's
// reported inset on top, whatever the person's chrome is (Chromium patch
// 0008 reads it).
@interface TewazaTabNSWindow : NSWindow
@property(nonatomic) BOOL shownToUser;
@property(nonatomic) BOOL fullscreen;
// The person's input to the page is held back (ControlRow::hold_input).
@property(nonatomic) BOOL holdInput;
// Esc does the trailing button's action (ControlRow::escape_triggers_trailing).
@property(nonatomic) BOOL escapeTriggersTrailing;
@property(nonatomic) tewaza::WindowMode mode;
@property(nonatomic, weak) NSView* pageView;
@property(nonatomic, copy) void (^onEscape)(void);
- (NSRect)frameForWebContent;
@end

@implementation TewazaTabNSWindow
@synthesize shownToUser = _shownToUser;
@synthesize fullscreen = _fullscreen;
@synthesize holdInput = _holdInput;
@synthesize escapeTriggersTrailing = _escapeTriggersTrailing;
@synthesize mode = _mode;
@synthesize pageView = _pageView;
@synthesize onEscape = _onEscape;

- (NSRect)frameForWebContent {
  NSView* page = _pageView;
  if (!page || !page.window) {
    return self.frame;
  }
  NSRect frame = [self convertRectToScreen:[page convertRect:page.bounds toView:nil]];
  // Cocoa's origin is bottom-left: the inset goes on top.
  frame.size.height += tewaza::RowFor(_mode).reported_top_inset;
  return frame;
}

// The person's own events arrive here; the agent's hand delivers its events
// to the page view directly (native_input_mac.mm), so holding these back
// stops only the person. The bar (Pause) and the title bar still work.
- (void)sendEvent:(NSEvent*)event {
  if (_holdInput && _shownToUser && [self isForPage:event]) {
    if (event.type == NSEventTypeKeyDown && event.keyCode == 53 /* Esc */ &&
        _escapeTriggersTrailing && _onEscape) {
      _onEscape();
    }
    return;
  }
  [super sendEvent:event];
}

- (BOOL)isForPage:(NSEvent*)event {
  switch (event.type) {
    case NSEventTypeKeyDown:
    case NSEventTypeKeyUp:
    case NSEventTypeFlagsChanged:
      return YES;  // the page has the keyboard focus
    case NSEventTypeLeftMouseDown:
    case NSEventTypeLeftMouseUp:
    case NSEventTypeLeftMouseDragged:
    case NSEventTypeRightMouseDown:
    case NSEventTypeRightMouseUp:
    case NSEventTypeRightMouseDragged:
    case NSEventTypeOtherMouseDown:
    case NSEventTypeOtherMouseUp:
    case NSEventTypeOtherMouseDragged:
    case NSEventTypeMouseMoved:
    case NSEventTypeScrollWheel:
    case NSEventTypeMagnify:
    case NSEventTypeRotate:
    case NSEventTypeSwipe:
    case NSEventTypeSmartMagnify:
    case NSEventTypePressure:
    case NSEventTypeBeginGesture:
    case NSEventTypeEndGesture: {
      NSView* page = _pageView;
      if (!page) {
        return NO;
      }
      const NSPoint in_page = [page convertPoint:event.locationInWindow fromView:nil];
      return NSPointInRect(in_page, page.bounds);
    }
    default:
      return NO;
  }
}

// Fullscreen covers the whole screen, menu bar area included.
- (NSRect)constrainFrameRect:(NSRect)frameRect toScreen:(NSScreen*)screen {
  return _fullscreen ? frameRect : [super constrainFrameRect:frameRect toScreen:screen];
}

- (BOOL)isKeyWindow {
  return _shownToUser ? [super isKeyWindow] : YES;
}

- (BOOL)canBecomeKeyWindow {
  return YES;
}

- (void)setShownToUser:(BOOL)shown {
  if (_shownToUser == shown) {
    return;
  }
  _shownToUser = shown;
  if (!shown) {
    // Views track key state through these notifications.
    [NSNotificationCenter.defaultCenter
        postNotificationName:NSWindowDidBecomeKeyNotification
                      object:self];
  }
}
@end

@interface TewazaTabWindowController : NSObject <NSWindowDelegate, TewazaTabChromeActions>
- (instancetype)initWithTab:(tewaza::Tab*)tab webFrame:(gfx::Rect)webFrame;
- (TewazaTabNSWindow*)window;
- (NSSize)pageSize;
- (void)setPageSize:(NSSize)size;
- (tewaza::WindowMode)mode;
- (void)setWebFrame:(NSRect)frame;
- (void)setURL:(NSString*)url title:(NSString*)title;
- (void)updateNavigation;
- (void)setPageColor:(NSColor*)color;
- (void)setRequest:(NSString*)message;
- (void)setDialog:(tewaza::Dialog*)dialog;
- (void)setFullscreen:(BOOL)fullscreen;
- (void)setPermissionAsk:(tewaza::PermissionAsk*)ask;
- (void)setAgentHasPage:(BOOL)agent paused:(BOOL)paused;
- (void)setActivity:(NSString*)text;
- (void)moveHandX:(double)x y:(double)y pressed:(BOOL)pressed;
- (void)tearDown;
@end

@implementation TewazaTabWindowController {
  raw_ptr<tewaza::Tab> _tab;
  TewazaTabNSWindow* __strong _window;
  TewazaTabChromeView* __strong _chrome;
  NSView* __strong _page;
  NSAlert* __strong _alert;  // the dialog's sheet
  raw_ptr<tewaza::Dialog> _sheetDialog;  // a dialog showing its own sheet
  raw_ptr<tewaza::Dialog> _dialog;        // the tab's dialog, if any
  raw_ptr<tewaza::PermissionAsk> _ask;    // the tab's permission prompt
  NSAlert* __strong _askAlert;
  TewazaAgentOverlay* __strong _overlay;
  // The tab's inputs; the window shows the rows they select.
  BOOL _agentHasPage;
  BOOL _paused;
  BOOL _request;
  tewaza::WindowMode _mode;
  NSRect _windowedFrame;
  NSWindowStyleMask _windowedStyle;
}

- (instancetype)initWithTab:(tewaza::Tab*)tab webFrame:(gfx::Rect)webFrame {
  if ((self = [super init])) {
    _tab = tab;
    _mode = tewaza::WindowMode::kWindowed;
    const NSWindowStyleMask style =
        NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
        NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable |
        NSWindowStyleMaskFullSizeContentView;
    // The window pages see: the one asked for, else the install's
    // (install.h), else where Chrome opens one.
    const gfx::Rect& bounds_in_web =
        !webFrame.IsEmpty() ? webFrame
                            : tewaza::Profile::FromBrowserContext(
                                  tab->contents()->GetBrowserContext())
                                  ->install()
                                  .window;
    const NSRect web_frame = bounds_in_web.IsEmpty() ? ChromeDefaultFrame()
                                                     : FromWeb(bounds_in_web);
    _window = [[TewazaTabNSWindow alloc] initWithContentRect:web_frame
                                          styleMask:style
                                            backing:NSBackingStoreBuffered
                                              defer:NO];
    _window.releasedWhenClosed = NO;
    _window.delegate = self;
    _window.tabbingMode = NSWindowTabbingModeDisallowed;
    _window.mode = _mode;
    // Dia's look: no title, a transparent title bar over the bar, and a
    // unified toolbar's height so the traffic lights sit in the bar's middle.
    _window.titleVisibility = NSWindowTitleHidden;
    _window.titlebarAppearsTransparent = YES;
    _window.toolbar = [[NSToolbar alloc] initWithIdentifier:@"tewaza.tab"];
    _window.toolbarStyle = NSWindowToolbarStyleUnified;
    _window.opaque = NO;
    _window.backgroundColor = NSColor.clearColor;
    _window.hasShadow = YES;

    NSView* content = _window.contentView;
    _chrome = [[TewazaTabChromeView alloc] initWithFrame:content.bounds actions:self];
    [content addSubview:_chrome];

    _page = tab->contents()->GetNativeView().GetNativeNSView();
    NSView* container = _chrome.pageContainer;
    _page.frame = container.bounds;
    _page.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    [container addSubview:_page];
    _window.pageView = _page;

    // Over the page: the glow, the hand, what's going on.
    _overlay = [[TewazaAgentOverlay alloc] initWithFrame:container.bounds];
    _overlay.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    [container addSubview:_overlay positioned:NSWindowAbove relativeTo:_page];

    __weak TewazaTabWindowController* weak_self = self;
    _window.onEscape = ^{
      [weak_self chromeTrailing];
    };

    // Place the real window so the page sits where Chrome's would in
    // `web_frame`: the page is the web frame less Chrome's inset on top, and
    // our chrome goes around it. The glass frame goes on an edge only if it
    // still fits on the screen there: a window as big as the screen keeps
    // the page flush with the edge instead, so AppKit has nothing to adjust
    // when the window is shown (the page would see that).
    const CGFloat inset = tewaza::RowFor(_mode).reported_top_inset;
    const NSRect page_on_screen =
        NSMakeRect(NSMinX(web_frame), NSMinY(web_frame), web_frame.size.width,
                   web_frame.size.height - inset);
    const NSRect visible = PrimaryScreen().visibleFrame;
    const CGFloat glass = [TewazaTabChromeView frameWidth];
    [_chrome setFramedLeft:NSMinX(page_on_screen) - glass >= NSMinX(visible)
                    bottom:NSMinY(page_on_screen) - glass >= NSMinY(visible)
                     right:NSMaxX(page_on_screen) + glass <= NSMaxX(visible)];
    [_window setFrame:web_frame display:NO];
    [content layoutSubtreeIfNeeded];
    const NSRect page_in_window = [_page convertRect:_page.bounds toView:nil];
    const NSRect frame = _window.frame;
    const CGFloat left = NSMinX(page_in_window);
    const CGFloat bottom = NSMinY(page_in_window);
    const CGFloat right = frame.size.width - NSMaxX(page_in_window);
    const CGFloat top = frame.size.height - NSMaxY(page_in_window);
    [_window setFrame:NSMakeRect(NSMinX(page_on_screen) - left,
                                 NSMinY(page_on_screen) - bottom,
                                 page_on_screen.size.width + left + right,
                                 page_on_screen.size.height + top + bottom)
              display:NO];
    [content layoutSubtreeIfNeeded];
    [self render];
  }
  return self;
}

// The window as the rows for the tab's state say (tab_window_state.h).
- (void)render {
  const tewaza::ControlRow& row =
      tewaza::RowFor(tewaza::ControlFor(_request, _paused, _agentHasPage));
  const tewaza::ModeRow& mode = tewaza::RowFor(_mode);
  _window.mode = _mode;
  _window.holdInput = row.hold_input;
  _window.escapeTriggersTrailing = row.escape_triggers_trailing;
  _overlay.active = row.glow && mode.overlay;
  [_chrome setShowsChrome:mode.chrome];
  [_chrome applyRow:row];
}

- (void)chromeTrailing {
  if (!_tab) {
    return;
  }
  switch (tewaza::RowFor(tewaza::ControlFor(_request, _paused, _agentHasPage)).trailing) {
    case tewaza::TrailingButton::kPause:
    case tewaza::TrailingButton::kResume:
      _tab->SetPaused(!_paused);
      break;
    case tewaza::TrailingButton::kDone:
      _tab->FinishRequest();
      break;
    case tewaza::TrailingButton::kNone:
      break;
  }
}

- (void)chromeBack {
  if (_tab && _tab->contents()->GetController().CanGoBack()) {
    _tab->contents()->GetController().GoBack();
  }
}

- (void)chromeForward {
  if (_tab && _tab->contents()->GetController().CanGoForward()) {
    _tab->contents()->GetController().GoForward();
  }
}

- (void)chromeReloadOrStop {
  if (!_tab) {
    return;
  }
  content::WebContents* contents = _tab->contents();
  if (contents->IsLoading()) {
    contents->Stop();
  } else {
    contents->GetController().Reload(content::ReloadType::NORMAL,
                                     /*check_for_repost=*/true);
    contents->Focus();
  }
}

// What the person typed: an address (fixed up as Chrome's omnibox does), or
// words to search for with Chrome's default engine.
- (void)chromeNavigate:(NSString*)text {
  if (!_tab) {
    return;
  }
  const std::string input = base::SysNSStringToUTF8(text);
  const bool words = input.find(' ') != std::string::npos ||
                     (input.find('.') == std::string::npos &&
                      input.find(':') == std::string::npos &&
                      input.find('/') == std::string::npos && input != "localhost");
  GURL url;
  if (!words) {
    url = url_formatter::FixupURL(input, std::string());
  }
  if (words || !url.is_valid()) {
    url = net::AppendQueryParameter(GURL("https://www.google.com/search"), "q", input);
  }
  _tab->Navigate(url);
}

- (void)setAgentHasPage:(BOOL)agent paused:(BOOL)paused {
  _agentHasPage = agent;
  _paused = paused;
  [self render];
}

- (void)setActivity:(NSString*)text {
  [_overlay setActivity:text];
}

- (void)moveHandX:(double)x y:(double)y pressed:(BOOL)pressed {
  // CSS px from the viewport's top-left, to the overlay's coordinates.
  const NSPoint in_page = _page.isFlipped
                              ? NSMakePoint(x, y)
                              : NSMakePoint(x, _page.bounds.size.height - y);
  const NSPoint in_window = [_page convertPoint:in_page toView:nil];
  [_overlay moveHandTo:[_overlay convertPoint:in_window fromView:nil] pressed:pressed];
}

- (TewazaTabNSWindow*)window {
  return _window;
}

- (void)setPageSize:(NSSize)size {
  if (_mode != tewaza::WindowMode::kWindowed) {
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
  [_window setFrame:frame display:_window.visible];
  [_window.contentView layoutSubtreeIfNeeded];
}

- (NSSize)pageSize {
  return _page.frame.size;
}

- (tewaza::WindowMode)mode {
  return _mode;
}

// `frame` (Cocoa's screen coordinates) is what the page is to be told: the
// page goes to `frame` less the reported inset on top, and the real window
// moves and resizes with it by as much.
- (void)setWebFrame:(NSRect)frame {
  if (_mode != tewaza::WindowMode::kWindowed) {
    return;
  }
  const CGFloat inset = tewaza::RowFor(_mode).reported_top_inset;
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
  [_window setFrame:window display:_window.visible];
  [_window.contentView layoutSubtreeIfNeeded];
}

- (void)setURL:(NSString*)url title:(NSString*)title {
  [_chrome setURL:url title:title];
  [self updateNavigation];
}

- (void)updateNavigation {
  if (!_tab) {
    return;
  }
  content::WebContents* contents = _tab->contents();
  [_chrome setCanGoBack:contents->GetController().CanGoBack()
                forward:contents->GetController().CanGoForward()
                loading:contents->IsLoading()];
}

- (void)setPageColor:(NSColor*)color {
  [_chrome setPageColor:color];
}

- (void)setRequest:(NSString*)message {
  _request = message.length > 0;
  [_chrome setRequest:message];
  [self render];
}

- (void)setFullscreen:(BOOL)fullscreen {
  const tewaza::WindowMode mode =
      fullscreen ? tewaza::WindowMode::kFullscreen : tewaza::WindowMode::kWindowed;
  if (_mode == mode) {
    return;
  }
  _mode = mode;
  if (fullscreen) {
    _windowedFrame = _window.frame;
    _windowedStyle = _window.styleMask;
    NSScreen* screen = _window.screen ?: NSScreen.screens.firstObject;
    _window.styleMask = NSWindowStyleMaskBorderless;
    _window.fullscreen = YES;
    [self render];
    [_window setFrame:screen.frame display:NO];
  } else {
    _window.styleMask = _windowedStyle;
    _window.fullscreen = NO;
    [self render];
    [_window setFrame:_windowedFrame display:NO];
  }
  [_window.contentView layoutSubtreeIfNeeded];
}

- (void)setPermissionAsk:(tewaza::PermissionAsk*)ask {
  _ask = ask;
  [self showAsk];
}

// The permission prompt as a sheet, while no dialog has the window.
- (void)showAsk {
  if (_askAlert) {
    NSAlert* alert = _askAlert;
    _askAlert = nil;
    [_window endSheet:alert.window];
  }
  if (!_ask || _dialog || !_window.visible) {
    return;
  }
  const base::DictValue json = _ask->ToJson();
  NSAlert* alert = [[NSAlert alloc] init];
  alert.messageText = base::SysUTF8ToNSString(*json.FindString("title"));
  NSMutableArray<NSString*>* lines = [NSMutableArray array];
  for (const base::Value& r : *json.FindList("requests")) {
    [lines addObject:base::SysUTF8ToNSString(r.GetString())];
  }
  alert.informativeText = [lines componentsJoinedByString:@"\n"];
  std::vector<std::string> decisions;
  [alert addButtonWithTitle:base::SysUTF8ToNSString(*json.FindString("allow"))];
  decisions.push_back("allow");
  if (const std::string* once = json.FindString("allow_once")) {
    [alert addButtonWithTitle:base::SysUTF8ToNSString(*once)];
    decisions.push_back("allow_once");
  }
  [alert addButtonWithTitle:base::SysUTF8ToNSString(*json.FindString("block"))];
  decisions.push_back("block");
  _askAlert = alert;
  [alert beginSheetModalForWindow:_window
                completionHandler:^(NSModalResponse response) {
                  if (self->_askAlert != alert) {
                    return;
                  }
                  self->_askAlert = nil;
                  const size_t index =
                      static_cast<size_t>(response - NSAlertFirstButtonReturn);
                  if (self->_ask && index < decisions.size()) {
                    self->_ask->Answer(decisions[index]);
                  }
                }];
}

- (void)setDialog:(tewaza::Dialog*)dialog {
  _dialog = dialog;
  if (dialog && dialog == _sheetDialog) {
    return;
  }
  if (_askAlert) {
    NSAlert* alert = _askAlert;
    _askAlert = nil;
    [_window endSheet:alert.window];
  }
  if (_alert) {
    NSAlert* alert = _alert;
    _alert = nil;
    [_window endSheet:alert.window];
  }
  if (_sheetDialog) {
    _sheetDialog->HideSheet();
    _sheetDialog = nullptr;
    while (NSWindow* sheet = _window.attachedSheet) {
      [_window endSheet:sheet];
    }
  }
  if (!dialog || !_window.visible) {
    [self showAsk];
    return;
  }
  if (dialog->ShowSheet(gfx::NativeWindow(_window))) {
    _sheetDialog = dialog;
    return;
  }
  NSAlert* alert = [[NSAlert alloc] init];
  alert.messageText = base::SysUTF16ToNSString(dialog->title());
  alert.informativeText = base::SysUTF16ToNSString(dialog->message());
  // The first button is the default (Return).
  const bool cancel_first = dialog->cancel_is_default() && !dialog->cancel_label().empty();
  if (cancel_first) {
    [alert addButtonWithTitle:base::SysUTF16ToNSString(dialog->cancel_label())];
  }
  [alert addButtonWithTitle:base::SysUTF16ToNSString(dialog->accept_label())];
  if (!cancel_first && !dialog->cancel_label().empty()) {
    [alert addButtonWithTitle:base::SysUTF16ToNSString(dialog->cancel_label())];
  }
  const NSModalResponse accept_response =
      cancel_first ? NSAlertSecondButtonReturn : NSAlertFirstButtonReturn;
  // "Always allow ..." (external protocols).
  const base::DictValue json = dialog->ToJson();
  if (const std::string* remember = json.FindString("remember")) {
    alert.showsSuppressionButton = YES;
    alert.suppressionButton.title = base::SysUTF8ToNSString(*remember);
  }
  NSTextField* field = nil;
  NSSecureTextField* password = nil;
  if (dialog->kind() == "prompt") {
    field = [NSTextField textFieldWithString:base::SysUTF16ToNSString(
                                                 dialog->default_text())];
    field.frame = NSMakeRect(0, 0, 260, 24);
    alert.accessoryView = field;
  } else if (dialog->kind() == "auth") {
    // Chrome's sign-in prompt: username and password.
    field = [NSTextField textFieldWithString:@""];
    field.placeholderString = @"Username";
    field.frame = NSMakeRect(0, 32, 260, 24);
    password = [[NSSecureTextField alloc] initWithFrame:NSMakeRect(0, 0, 260, 24)];
    password.placeholderString = @"Password";
    NSView* fields = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, 260, 56)];
    [fields addSubview:field];
    [fields addSubview:password];
    field.nextKeyView = password;
    alert.accessoryView = fields;
  }
  _alert = alert;
  [alert beginSheetModalForWindow:_window
                completionHandler:^(NSModalResponse response) {
                  // Ended by setDialog (answered elsewhere): nothing to say.
                  if (self->_alert != alert) {
                    return;
                  }
                  self->_alert = nil;
                  if (self->_tab) {
                    tewaza::DialogAnswer answer;
                    answer.accept = response == accept_response;
                    answer.remember = alert.showsSuppressionButton &&
                                      alert.suppressionButton.state == NSControlStateValueOn;
                    if (password) {
                      answer.username = base::SysNSStringToUTF16(field.stringValue);
                      answer.password = base::SysNSStringToUTF16(password.stringValue);
                    } else if (field) {
                      answer.text = base::SysNSStringToUTF16(field.stringValue);
                    }
                    self->_tab->AnswerDialog(answer);
                  }
                }];
  if (field) {
    [alert.window makeFirstResponder:field];
  }
}

- (void)tearDown {
  [self setPermissionAsk:nullptr];
  [self setDialog:nullptr];
  _window.delegate = nil;
  [_page removeFromSuperview];
  [_window orderOut:nil];
  [_window close];
  _tab = nullptr;
}

// Closing the window sends the tab back to the background; it keeps its
// window (and the geometry the page sees). With a request showing, closing
// the window means the user is done with it.
- (BOOL)windowShouldClose:(NSWindow*)sender {
  if (_tab) {
    _tab->CloseWindow();
    _tab->FinishRequest();
  }
  return NO;
}

@end

namespace tewaza {

gfx::Rect WorkArea() {
  return ToWeb(PrimaryScreen().visibleFrame);
}

gfx::Rect ChromeDefaultWindowBounds() {
  return ToWeb(ChromeDefaultFrame());
}

struct TabWindow::Platform {
  TewazaTabWindowController* __strong controller;
};

TabWindow::TabWindow(Tab* tab, const gfx::Rect& web_frame)
    : tab_(tab),
      platform_(std::make_unique<Platform>(
          [[TewazaTabWindowController alloc] initWithTab:tab
                                                webFrame:web_frame])) {
  UpdateTitle();
}

TabWindow::~TabWindow() {
  [platform_->controller tearDown];
  platform_->controller = nil;
}

void TabWindow::SetControl(bool agent_has_page, bool paused) {
  [platform_->controller setAgentHasPage:agent_has_page paused:paused];
}

void TabWindow::SetActivity(const std::string& text) {
  [platform_->controller setActivity:base::SysUTF8ToNSString(text)];
}

void TabWindow::MoveHand(double x, double y, bool pressed) {
  [platform_->controller moveHandX:x y:y pressed:pressed];
}

void TabWindow::Show() {
  [platform_->controller window].shownToUser = YES;
  [NSApp activateIgnoringOtherApps:YES];
  [[platform_->controller window] makeKeyAndOrderFront:nil];
  tab_->contents()->Focus();
}

void TabWindow::Hide() {
  [[platform_->controller window] orderOut:nil];
  [platform_->controller window].shownToUser = NO;
}

bool TabWindow::visible() const {
  return [platform_->controller window].visible;
}

void TabWindow::SetRequest(const std::string& message) {
  [platform_->controller setRequest:base::SysUTF8ToNSString(message)];
}

void TabWindow::SetDialog(Dialog* dialog) {
  [platform_->controller setDialog:dialog];
}

void TabWindow::SetFullscreen(bool fullscreen) {
  [platform_->controller setFullscreen:fullscreen];
}

void TabWindow::SetPermissionAsk(PermissionAsk* ask) {
  [platform_->controller setPermissionAsk:ask];
}

void TabWindow::UpdateTitle() {
  content::WebContents* contents = tab_->contents();
  NSString* title = base::SysUTF16ToNSString(contents->GetTitle());
  [platform_->controller window].title = title;
  [platform_->controller setURL:base::SysUTF8ToNSString(contents->GetVisibleURL().spec())
                          title:title];
  // The bar takes the page's color, as Dia's: its theme color, else its
  // background.
  std::optional<SkColor> color = contents->GetThemeColor();
  if (!color) {
    color = contents->GetBackgroundColor();
  }
  [platform_->controller
      setPageColor:color && SkColorGetA(*color) == SK_AlphaOPAQUE
                       ? skia::SkColorToSRGBNSColor(*color)
                       : nil];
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

}  // namespace tewaza

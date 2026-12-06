#include "tewaza/browser/tab_window.h"

#import <AppKit/AppKit.h>

#include <algorithm>

#include "base/strings/sys_string_conversions.h"
#include "content/public/browser/web_contents.h"
#include "tewaza/browser/dialogs.h"
#include "tewaza/browser/agent_overlay_mac.h"
#include "tewaza/browser/install.h"
#include "tewaza/browser/profile.h"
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
@interface TewazaTabNSWindow : NSWindow
@property(nonatomic) BOOL shownToUser;
@property(nonatomic) BOOL fullscreen;
// While the agent has the page: the person's input to it is held back.
@property(nonatomic) BOOL agentHasPage;
@property(nonatomic, weak) NSView* pageView;
// Esc while the agent has the page: pause it.
@property(nonatomic, copy) void (^onPause)(void);
@end

@implementation TewazaTabNSWindow
@synthesize shownToUser = _shownToUser;
@synthesize fullscreen = _fullscreen;
@synthesize agentHasPage = _agentHasPage;
@synthesize pageView = _pageView;
@synthesize onPause = _onPause;

// The person's own events arrive here; the agent's hand delivers its events
// to the page view directly (native_input_mac.mm), so holding these back
// stops only the person. The toolbar (Pause) and the title bar still work.
- (void)sendEvent:(NSEvent*)event {
  if (_agentHasPage && _shownToUser && [self isForPage:event]) {
    if (event.type == NSEventTypeKeyDown && event.keyCode == 53 /* Esc */ &&
        _onPause) {
      _onPause();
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

@interface TewazaTabWindowController : NSObject <NSWindowDelegate>
- (instancetype)initWithTab:(tewaza::Tab*)tab;
- (TewazaTabNSWindow*)window;
- (NSSize)pageSize;
- (void)setURLText:(NSString*)text;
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
  NSTextField* __strong _url;
  NSTextField* __strong _message;
  NSButton* __strong _done;
  NSView* __strong _page;
  NSAlert* __strong _alert;  // the dialog's sheet
  raw_ptr<tewaza::Dialog> _sheetDialog;  // a dialog showing its own sheet
  raw_ptr<tewaza::Dialog> _dialog;        // the tab's dialog, if any
  raw_ptr<tewaza::PermissionAsk> _ask;    // the tab's permission prompt
  NSAlert* __strong _askAlert;
  BOOL _fullscreen;
  TewazaAgentOverlay* __strong _overlay;
  NSButton* __strong _pause;  // Pause / Resume
  BOOL _agentHasPage;
  BOOL _paused;
  NSRect _windowedFrame;
  NSWindowStyleMask _windowedStyle;
}

- (instancetype)initWithTab:(tewaza::Tab*)tab {
  if ((self = [super init])) {
    _tab = tab;
    const NSWindowStyleMask style =
        NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
        NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable;
    // The install's window (install.h), else where Chrome opens one.
    const gfx::Rect& bounds_in_web =
        tewaza::Profile::FromBrowserContext(
            tab->contents()->GetBrowserContext())
            ->install()
            .window;
    const NSRect frame = bounds_in_web.IsEmpty() ? ChromeDefaultFrame()
                                                  : FromWeb(bounds_in_web);
    const NSRect content_rect = [NSWindow contentRectForFrameRect:frame
                                                         styleMask:style];
    _window = [[TewazaTabNSWindow alloc] initWithContentRect:content_rect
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

    // The request bar (hidden until the tab is shown to the user).
    const CGFloat button_width = 76;
    _done = [NSButton buttonWithTitle:@"Done" target:self action:@selector(done:)];
    _done.bezelStyle = NSBezelStylePush;
    _done.controlSize = NSControlSizeLarge;
    [_done sizeToFit];
    const NSSize done_size = NSMakeSize(std::max(button_width, _done.frame.size.width),
                                        _done.frame.size.height);
    _done.frame = NSMakeRect(bounds.size.width - 12 - done_size.width,
                             bounds.size.height - toolbar + (toolbar - done_size.height) / 2,
                             done_size.width, done_size.height);
    _done.autoresizingMask = NSViewMinXMargin | NSViewMinYMargin;
    _done.hidden = YES;
    [content addSubview:_done];

    _message = [NSTextField labelWithString:@""];
    _message.font = [NSFont systemFontOfSize:NSFont.systemFontSize weight:NSFontWeightSemibold];
    _message.lineBreakMode = NSLineBreakByTruncatingTail;
    _message.maximumNumberOfLines = 2;
    _message.frame = NSMakeRect(12, bounds.size.height - toolbar + 6,
                                bounds.size.width - 36 - done_size.width, toolbar - 12);
    _message.autoresizingMask = NSViewWidthSizable | NSViewMinYMargin;
    _message.hidden = YES;
    [content addSubview:_message];

    _page = tab->contents()->GetNativeView().GetNativeNSView();
    _page.frame =
        NSMakeRect(0, 0, bounds.size.width, bounds.size.height - toolbar);
    _page.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    [content addSubview:_page];
    _window.pageView = _page;

    // Over the page: the glow, the hand, what's going on.
    _overlay = [[TewazaAgentOverlay alloc] initWithFrame:_page.frame];
    _overlay.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    [content addSubview:_overlay positioned:NSWindowAbove relativeTo:_page];

    // Pause / Resume, where Done goes for a request.
    _pause = [NSButton buttonWithTitle:@"Pause" target:self action:@selector(togglePause:)];
    _pause.bezelStyle = NSBezelStylePush;
    _pause.controlSize = NSControlSizeLarge;
    _pause.image = [NSImage imageWithSystemSymbolName:@"pause.fill"
                             accessibilityDescription:nil];
    _pause.imagePosition = NSImageLeading;
    _pause.toolTip = @"Take over the page (Esc). The agent waits until you resume.";
    [_pause sizeToFit];
    const NSSize pause_size = NSMakeSize(std::max<CGFloat>(96, _pause.frame.size.width),
                                         _pause.frame.size.height);
    _pause.frame = NSMakeRect(bounds.size.width - 12 - pause_size.width,
                              bounds.size.height - toolbar + (toolbar - pause_size.height) / 2,
                              pause_size.width, pause_size.height);
    _pause.autoresizingMask = NSViewMinXMargin | NSViewMinYMargin;
    _pause.hidden = YES;
    [content addSubview:_pause];
    __weak TewazaTabWindowController* weak_self = self;
    _window.onPause = ^{
      [weak_self togglePause:nil];
    };
  }
  return self;
}

- (void)togglePause:(id)sender {
  if (_tab) {
    _tab->SetPaused(!_paused);
  }
}

- (void)setAgentHasPage:(BOOL)agent paused:(BOOL)paused {
  _agentHasPage = agent;
  _paused = paused;
  _window.agentHasPage = agent;
  _overlay.active = agent && !_fullscreen;
  [self layoutPause];
}

// Pause while the agent has the page, Resume once the person paused it;
// none during a request (Done is there).
- (void)layoutPause {
  const BOOL request = !_done.hidden;
  _pause.hidden = request || _fullscreen || (!_agentHasPage && !_paused);
  _pause.title = _paused ? @"Resume" : @"Pause";
  _pause.image = [NSImage imageWithSystemSymbolName:_paused ? @"play.fill" : @"pause.fill"
                           accessibilityDescription:nil];
  _pause.keyEquivalent = _paused ? @"" : @"\x1b";
  NSRect url = _url.frame;
  url.size.width = (_pause.hidden ? NSMaxX(_pause.frame) : NSMinX(_pause.frame) - 12) -
                   url.origin.x;
  _url.frame = url;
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

- (NSSize)pageSize {
  return _page.frame.size;
}

- (void)setURLText:(NSString*)text {
  _url.stringValue = text;
}

- (void)setRequest:(NSString*)message {
  const BOOL show = message.length > 0;
  _message.stringValue = message ?: @"";
  // Centred in the toolbar band, on the Done button's line.
  NSRect frame = _message.frame;
  const CGFloat band_mid = NSMidY(_done.frame);
  const CGFloat height =
      [_message sizeThatFits:NSMakeSize(frame.size.width, CGFLOAT_MAX)].height;
  frame.size.height = height;
  frame.origin.y = std::round(band_mid - height / 2);
  _message.frame = frame;
  _message.hidden = !show;
  _done.hidden = !show;
  _url.hidden = show;
  [self layoutPause];
}

- (void)setFullscreen:(BOOL)fullscreen {
  if (_fullscreen == fullscreen) {
    return;
  }
  _fullscreen = fullscreen;
  NSView* content = _window.contentView;
  if (fullscreen) {
    _windowedFrame = _window.frame;
    _windowedStyle = _window.styleMask;
    NSScreen* screen = _window.screen ?: NSScreen.screens.firstObject;
    _window.styleMask = NSWindowStyleMaskBorderless;
    _window.fullscreen = YES;
    [_window setFrame:screen.frame display:NO];
    _page.frame = content.bounds;
    _overlay.frame = _page.frame;
  } else {
    _window.styleMask = _windowedStyle;
    _window.fullscreen = NO;
    [_window setFrame:_windowedFrame display:NO];
    const CGFloat title_bar =
        _windowedFrame.size.height - content.bounds.size.height;
    const CGFloat toolbar = std::max<CGFloat>(0, kChromeTopInset - title_bar);
    NSRect bounds = content.bounds;
    _page.frame = NSMakeRect(0, 0, bounds.size.width, bounds.size.height - toolbar);
    _overlay.frame = _page.frame;
  }
  _url.hidden = fullscreen || !_done.hidden;
  _overlay.active = _agentHasPage && !fullscreen;
  [self layoutPause];
  if (fullscreen) {
    _message.hidden = YES;
    _done.hidden = YES;
  }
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

- (void)done:(id)sender {
  if (_tab) {
    _tab->FinishRequest();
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

TabWindow::TabWindow(Tab* tab)
    : tab_(tab),
      platform_(std::make_unique<Platform>(
          [[TewazaTabWindowController alloc] initWithTab:tab])) {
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
  [platform_->controller window].title =
      base::SysUTF16ToNSString(tab_->contents()->GetTitle());
  [platform_->controller setURLText:base::SysUTF8ToNSString(
                              tab_->contents()->GetVisibleURL().spec())];
}

gfx::Size TabWindow::page_size() const {
  const NSSize size = [platform_->controller pageSize];
  return gfx::Size(size.width, size.height);
}

}  // namespace tewaza

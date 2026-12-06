#include "tewaza/browser/tab_window_mac.h"

#import <AppKit/AppKit.h>

#include <algorithm>

#include "base/strings/sys_string_conversions.h"
#include "content/public/browser/web_contents.h"
#include "tewaza/browser/dialogs.h"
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
@end

@implementation TewazaTabNSWindow
@synthesize shownToUser = _shownToUser;
@synthesize fullscreen = _fullscreen;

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
  }
  return self;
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
  } else {
    _window.styleMask = _windowedStyle;
    _window.fullscreen = NO;
    [_window setFrame:_windowedFrame display:NO];
    const CGFloat title_bar =
        _windowedFrame.size.height - content.bounds.size.height;
    const CGFloat toolbar = std::max<CGFloat>(0, kChromeTopInset - title_bar);
    NSRect bounds = content.bounds;
    _page.frame = NSMakeRect(0, 0, bounds.size.width, bounds.size.height - toolbar);
  }
  _url.hidden = fullscreen || !_done.hidden;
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
  [controller_ window].shownToUser = YES;
  [NSApp activateIgnoringOtherApps:YES];
  [[controller_ window] makeKeyAndOrderFront:nil];
  tab_->contents()->Focus();
}

void TabWindow::Hide() {
  [[controller_ window] orderOut:nil];
  [controller_ window].shownToUser = NO;
}

bool TabWindow::visible() const {
  return [controller_ window].visible;
}

void TabWindow::SetRequest(const std::string& message) {
  [controller_ setRequest:base::SysUTF8ToNSString(message)];
}

void TabWindow::SetDialog(Dialog* dialog) {
  [controller_ setDialog:dialog];
}

void TabWindow::SetFullscreen(bool fullscreen) {
  [controller_ setFullscreen:fullscreen];
}

void TabWindow::SetPermissionAsk(PermissionAsk* ask) {
  [controller_ setPermissionAsk:ask];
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

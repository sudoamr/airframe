#import "tewaza/browser/tab_chrome_mac.h"

#include <algorithm>
#include <cmath>

namespace {

// Dia's proportions. The window's frame is a thin band of glass; inside it
// the card. The bar runs from the card's top to the hairline, its middle
// level with the traffic lights (26 pt down with a unified toolbar).
constexpr CGFloat kFrame = 5;
constexpr CGFloat kCardRadius = 11;
constexpr CGFloat kBarHeight = 42;
constexpr CGFloat kGlyphSize = 26;
constexpr CGFloat kGlyphGap = 6;
constexpr CGFloat kPillHeight = 24;

BOOL IsDark(NSColor* color) {
  NSColor* rgb = [color colorUsingColorSpace:NSColorSpace.sRGBColorSpace];
  if (!rgb) {
    return NO;
  }
  const CGFloat luma =
      0.2126 * rgb.redComponent + 0.7152 * rgb.greenComponent + 0.0722 * rgb.blueComponent;
  return luma < 0.5;
}

// The bar's color when the page gives none: Dia's graphite, or white.
NSColor* NeutralBarColor(BOOL dark) {
  return dark ? [NSColor colorWithSRGBRed:0.125 green:0.129 blue:0.141 alpha:1]
              : NSColor.whiteColor;
}

// The trailing pill for each TrailingButton (none: no pill).
// (String literals live forever: unretained, so the table needs no
// destructor.)
struct PillLook {
  tewaza::TrailingButton button;
  NSString* __unsafe_unretained title;
  NSString* __unsafe_unretained symbol;
  NSString* __unsafe_unretained tooltip;
  BOOL prominent;  // filled with the accent color
};
const PillLook kPillLooks[] = {
    {tewaza::TrailingButton::kNone, nil, nil, nil, NO},
    {tewaza::TrailingButton::kPause, @"Pause", @"pause.fill",
     @"Take over the page (Esc). The agent waits until you resume.", NO},
    {tewaza::TrailingButton::kResume, @"Resume", @"play.fill",
     @"Hand the page back to the agent.", NO},
    {tewaza::TrailingButton::kDone, @"Done", @"checkmark", @"Tell the agent you're done.", YES},
};

const PillLook& PillFor(tewaza::TrailingButton button) {
  for (const PillLook& look : kPillLooks) {
    if (look.button == button) {
      return look;
    }
  }
  return kPillLooks[0];
}

NSImage* Symbol(NSString* name, CGFloat size, NSFontWeight weight) {
  NSImageSymbolConfiguration* config =
      [NSImageSymbolConfiguration configurationWithPointSize:size weight:weight];
  return [[NSImage imageWithSystemSymbolName:name accessibilityDescription:nil]
      imageWithSymbolConfiguration:config];
}

// Draws a template symbol image in `color`.
void DrawSymbol(NSImage* image, NSRect rect, NSColor* dynamic_color) {
  // Resolve a dynamic color (labelColor…) for the view being drawn now; in
  // the image's own drawing it would follow the app's appearance instead.
  NSColor* color = [dynamic_color colorUsingColorSpace:NSColorSpace.sRGBColorSpace]
                       ?: dynamic_color;
  NSImage* tinted = [NSImage imageWithSize:image.size
                                   flipped:NO
                            drawingHandler:^BOOL(NSRect dst) {
                              [image drawInRect:dst];
                              [color set];
                              NSRectFillUsingOperation(dst, NSCompositingOperationSourceAtop);
                              return YES;
                            }];
  [tinted drawInRect:rect];
}

}  // namespace

// A button the bar draws itself: a glyph (back, forward, reload) or a pill
// (Pause, Resume, Done). Hover and press show as a soft highlight.
@interface TewazaBarButton : NSControl
@property(nonatomic, copy) NSString* symbol;
@property(nonatomic, copy) NSString* text;  // nil: a glyph
@property(nonatomic) BOOL prominent;
@property(nonatomic, copy) NSString* keyEquivalent;
- (NSSize)fittingSize;
@end

@implementation TewazaBarButton {
  BOOL _hovering;
  BOOL _pressed;
  NSTrackingArea* __strong _tracking;
}
@synthesize symbol = _symbol;
@synthesize text = _text;
@synthesize prominent = _prominent;
@synthesize keyEquivalent = _keyEquivalent;

// The cell keeps target, action and enabled (an NSControl has none of its
// own).
+ (Class)cellClass {
  return [NSActionCell class];
}

- (BOOL)isFlipped {
  return YES;
}

- (BOOL)mouseDownCanMoveWindow {
  return NO;
}

- (BOOL)acceptsFirstMouse:(NSEvent*)event {
  return YES;
}

- (NSSize)fittingSize {
  if (!_text) {
    return NSMakeSize(kGlyphSize, kGlyphSize);
  }
  const NSSize text = [_text sizeWithAttributes:@{
    NSFontAttributeName : [NSFont systemFontOfSize:12 weight:NSFontWeightMedium]
  }];
  return NSMakeSize(std::ceil(text.width + 12 + 5 + 22), kPillHeight);
}

- (void)setEnabled:(BOOL)enabled {
  [super setEnabled:enabled];
  if (!enabled) {
    _hovering = NO;
  }
  self.needsDisplay = YES;
}

- (void)updateTrackingAreas {
  [super updateTrackingAreas];
  if (_tracking) {
    [self removeTrackingArea:_tracking];
  }
  _tracking = [[NSTrackingArea alloc]
      initWithRect:NSZeroRect
           options:NSTrackingMouseEnteredAndExited | NSTrackingActiveAlways |
                   NSTrackingInVisibleRect
             owner:self
          userInfo:nil];
  [self addTrackingArea:_tracking];
}

- (void)mouseEntered:(NSEvent*)event {
  _hovering = YES;
  self.needsDisplay = YES;
}

- (void)mouseExited:(NSEvent*)event {
  _hovering = NO;
  self.needsDisplay = YES;
}

- (void)mouseDown:(NSEvent*)event {
  if (!self.enabled) {
    return;
  }
  _pressed = YES;
  self.needsDisplay = YES;
  // Track until the button goes up; act if it's still over us.
  while (true) {
    NSEvent* next = [self.window
        nextEventMatchingMask:NSEventMaskLeftMouseUp | NSEventMaskLeftMouseDragged];
    const NSPoint point = [self convertPoint:next.locationInWindow fromView:nil];
    const BOOL inside = NSPointInRect(point, self.bounds);
    if (next.type == NSEventTypeLeftMouseUp) {
      _pressed = NO;
      self.needsDisplay = YES;
      if (inside) {
        [self sendAction:self.action to:self.target];
      }
      return;
    }
    if (_pressed != inside) {
      _pressed = inside;
      self.needsDisplay = YES;
    }
  }
}

- (BOOL)performKeyEquivalent:(NSEvent*)event {
  if (self.enabled && !self.hidden && _keyEquivalent.length &&
      [event.charactersIgnoringModifiers isEqualToString:_keyEquivalent] &&
      (event.modifierFlags & NSEventModifierFlagDeviceIndependentFlagsMask) == 0) {
    [self sendAction:self.action to:self.target];
    return YES;
  }
  return [super performKeyEquivalent:event];
}

- (void)drawRect:(NSRect)dirty {
  const NSRect bounds = self.bounds;
  NSColor* ink = self.enabled ? NSColor.labelColor : NSColor.tertiaryLabelColor;
  if (!_text) {
    if (self.enabled && (_hovering || _pressed)) {
      [[NSColor.labelColor colorWithAlphaComponent:_pressed ? 0.14 : 0.08] setFill];
      [[NSBezierPath bezierPathWithRoundedRect:bounds xRadius:6 yRadius:6] fill];
    }
    NSColor* glyph = self.enabled ? NSColor.secondaryLabelColor : NSColor.quaternaryLabelColor;
    NSImage* image = Symbol(_symbol, 13, NSFontWeightMedium);
    const NSSize size = image.size;
    DrawSymbol(image,
               NSMakeRect(std::round(NSMidX(bounds) - size.width / 2),
                          std::round(NSMidY(bounds) - size.height / 2), size.width, size.height),
               glyph);
    return;
  }
  NSColor* fill;
  if (_prominent) {
    fill = NSColor.controlAccentColor;
    if (_hovering || _pressed) {
      fill = [fill blendedColorWithFraction:_pressed ? 0.25 : 0.12 ofColor:NSColor.whiteColor];
    }
    ink = NSColor.whiteColor;
  } else {
    fill = [NSColor.labelColor colorWithAlphaComponent:_pressed ? 0.18 : _hovering ? 0.13 : 0.08];
  }
  [fill setFill];
  [[NSBezierPath bezierPathWithRoundedRect:bounds xRadius:7 yRadius:7] fill];

  NSImage* image = Symbol(_symbol, 10, NSFontWeightSemibold);
  NSDictionary* attributes = @{
    NSFontAttributeName : [NSFont systemFontOfSize:12 weight:NSFontWeightMedium],
    NSForegroundColorAttributeName : ink,
  };
  const NSSize text = [_text sizeWithAttributes:attributes];
  const CGFloat width = image.size.width + 5 + text.width;
  CGFloat x = std::round(NSMidX(bounds) - width / 2);
  DrawSymbol(image,
             NSMakeRect(x, std::round(NSMidY(bounds) - image.size.height / 2), image.size.width,
                        image.size.height),
             ink);
  x += image.size.width + 5;
  [_text drawAtPoint:NSMakePoint(x, std::round(NSMidY(bounds) - text.height / 2))
      withAttributes:attributes];
}

@end

// Text in the bar that never takes the mouse.
@interface TewazaBarLabel : NSTextField
@end

@implementation TewazaBarLabel
- (NSView*)hitTest:(NSPoint)point {
  return nil;
}
@end

// The address, as Dia's: at rest the site and the page's title; under the
// mouse the address in a soft field; a click makes it editable (Return
// goes there, Esc or clicking away puts it back).
enum class AddressState { kResting, kHover, kEditing };

@interface TewazaAddressView : NSView <NSTextFieldDelegate>
@property(nonatomic) BOOL editable;
@property(nonatomic, copy) void (^onSubmit)(NSString* text);
- (void)setResting:(NSAttributedString*)resting
             hover:(NSAttributedString*)hover
           address:(NSString*)address;
@end

@implementation TewazaAddressView {
  TewazaBarLabel* __strong _label;
  NSTextField* __strong _field;
  NSAttributedString* __strong _resting;
  NSAttributedString* __strong _hover;
  NSString* __strong _address;
  NSTrackingArea* __strong _tracking;
  AddressState _state;
  BOOL _inside;
}
@synthesize editable = _editable;
@synthesize onSubmit = _onSubmit;

constexpr CGFloat kAddressPadding = 8;

- (instancetype)initWithFrame:(NSRect)frame {
  if ((self = [super initWithFrame:frame])) {
    _label = [TewazaBarLabel labelWithString:@""];
    _label.lineBreakMode = NSLineBreakByTruncatingTail;
    _label.maximumNumberOfLines = 1;
    [self addSubview:_label];
    _field = [NSTextField textFieldWithString:@""];
    _field.bezeled = NO;
    _field.bordered = NO;
    _field.drawsBackground = NO;
    _field.focusRingType = NSFocusRingTypeNone;
    _field.font = [NSFont systemFontOfSize:13];
    _field.lineBreakMode = NSLineBreakByTruncatingTail;
    _field.cell.scrollable = YES;
    _field.delegate = self;
    _field.hidden = YES;
    [self addSubview:_field];
    _resting = [[NSAttributedString alloc] init];
    _hover = _resting;
    _address = @"";
  }
  return self;
}

- (BOOL)isFlipped {
  return YES;
}

- (BOOL)mouseDownCanMoveWindow {
  return !_editable;
}

- (BOOL)acceptsFirstMouse:(NSEvent*)event {
  return YES;
}

- (void)setResting:(NSAttributedString*)resting
             hover:(NSAttributedString*)hover
           address:(NSString*)address {
  _resting = resting;
  _hover = hover;
  _address = address ?: @"";
  [self render];
}

- (void)setEditable:(BOOL)editable {
  _editable = editable;
  if (!editable && _state == AddressState::kEditing) {
    [self endEditing];
  }
  [self render];
}

- (void)updateTrackingAreas {
  [super updateTrackingAreas];
  if (_tracking) {
    [self removeTrackingArea:_tracking];
  }
  _tracking = [[NSTrackingArea alloc]
      initWithRect:NSZeroRect
           options:NSTrackingMouseEnteredAndExited | NSTrackingActiveAlways |
                   NSTrackingInVisibleRect | NSTrackingCursorUpdate
             owner:self
          userInfo:nil];
  [self addTrackingArea:_tracking];
}

- (void)mouseEntered:(NSEvent*)event {
  _inside = YES;
  if (_state == AddressState::kResting) {
    _state = AddressState::kHover;
  }
  [self render];
}

- (void)mouseExited:(NSEvent*)event {
  _inside = NO;
  if (_state == AddressState::kHover) {
    _state = AddressState::kResting;
  }
  [self render];
}

- (void)cursorUpdate:(NSEvent*)event {
  if (_editable) {
    [NSCursor.IBeamCursor set];
  } else {
    [super cursorUpdate:event];
  }
}

- (void)mouseDown:(NSEvent*)event {
  if (!_editable || _state == AddressState::kEditing) {
    [super mouseDown:event];
    return;
  }
  _state = AddressState::kEditing;
  _field.stringValue = _address;
  [self render];
  [self.window makeFirstResponder:_field];
  [_field.currentEditor selectAll:nil];
}

- (void)endEditing {
  _state = _inside ? AddressState::kHover : AddressState::kResting;
  if (self.window.firstResponder == _field.currentEditor) {
    [self.window makeFirstResponder:nil];
  }
  [self render];
}

- (BOOL)control:(NSControl*)control
               textView:(NSTextView*)textView
    doCommandBySelector:(SEL)command {
  if (command == @selector(insertNewline:)) {
    NSString* text = [_field.stringValue
        stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet];
    [self endEditing];
    if (text.length && _onSubmit) {
      _onSubmit(text);
    }
    return YES;
  }
  if (command == @selector(cancelOperation:)) {
    [self endEditing];
    return YES;
  }
  return NO;
}

- (void)controlTextDidEndEditing:(NSNotification*)notification {
  if (_state == AddressState::kEditing) {
    [self endEditing];
  }
}

- (void)layout {
  [super layout];
  const NSRect bounds = self.bounds;
  const CGFloat height = std::ceil(_label.intrinsicContentSize.height);
  const NSRect text = NSMakeRect(kAddressPadding, std::round(NSMidY(bounds) - height / 2),
                                 std::max<CGFloat>(0, bounds.size.width - 2 * kAddressPadding),
                                 height);
  _label.frame = text;
  // The field editor sits 2 pt in from its frame: line its text up with the label's.
  _field.frame = NSOffsetRect(NSInsetRect(text, -2, 0), 0, 0);
}

- (void)drawRect:(NSRect)dirty {
  if (!_editable || _state == AddressState::kResting) {
    return;
  }
  const CGFloat alpha = _state == AddressState::kEditing ? 0.10 : 0.06;
  [[NSColor.labelColor colorWithAlphaComponent:alpha] setFill];
  [[NSBezierPath bezierPathWithRoundedRect:self.bounds xRadius:8 yRadius:8] fill];
}

- (void)render {
  const BOOL editing = _state == AddressState::kEditing;
  _field.hidden = !editing;
  _label.hidden = editing;
  _label.attributedStringValue = _state == AddressState::kResting ? _resting : _hover;
  self.needsDisplay = YES;
  self.needsLayout = YES;
}

@end

// The card: the bar on the page's color, a hairline, the page.
@interface TewazaCardView : NSView
@property(nonatomic, strong) NSColor* barColor;
@end

@implementation TewazaCardView
@synthesize barColor = _barColor;
- (BOOL)isFlipped {
  return YES;
}
- (BOOL)wantsUpdateLayer {
  return YES;
}
- (void)updateLayer {
  self.layer.backgroundColor = _barColor.CGColor;
}
- (BOOL)mouseDownCanMoveWindow {
  return YES;
}
@end

@implementation TewazaTabChromeView {
  __weak id<TewazaTabChromeActions> _actions;
  NSVisualEffectView* __strong _glass;
  TewazaCardView* __strong _card;
  NSView* __strong _hairline;
  NSView* __strong _page;
  TewazaBarButton* __strong _back;
  TewazaBarButton* __strong _forward;
  TewazaBarButton* __strong _reload;
  TewazaAddressView* __strong _title;
  TewazaBarButton* __strong _pill;
  NSColor* __strong _pageColor;
  NSString* __strong _url;
  NSString* __strong _pageTitle;
  NSString* __strong _request;
  BOOL _canGoBack;
  BOOL _canGoForward;
  BOOL _loading;
  BOOL _chrome;
  BOOL _framedLeft;
  BOOL _framedBottom;
  BOOL _framedRight;
  tewaza::ControlRow _row;
}

+ (CGFloat)frameWidth {
  return kFrame;
}

- (void)setFramedLeft:(BOOL)left bottom:(BOOL)bottom right:(BOOL)right {
  _framedLeft = left;
  _framedBottom = bottom;
  _framedRight = right;
  self.needsLayout = YES;
}

- (instancetype)initWithFrame:(NSRect)frame actions:(id<TewazaTabChromeActions>)actions {
  if ((self = [super initWithFrame:frame])) {
    _actions = actions;
    _row = tewaza::RowFor(tewaza::WindowControl::kPerson);
    _url = @"";
    _pageTitle = @"";
    _request = @"";
    _chrome = YES;
    _framedLeft = _framedBottom = _framedRight = YES;
    self.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;

    // The frame: glass, the desktop blurred through it.
    _glass = [[NSVisualEffectView alloc] initWithFrame:self.bounds];
    _glass.material = NSVisualEffectMaterialHUDWindow;
    _glass.blendingMode = NSVisualEffectBlendingModeBehindWindow;
    _glass.state = NSVisualEffectStateFollowsWindowActiveState;
    _glass.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    [self addSubview:_glass];

    _card = [[TewazaCardView alloc] initWithFrame:NSZeroRect];
    _card.wantsLayer = YES;
    _card.layer.cornerRadius = kCardRadius;
    _card.layer.cornerCurve = kCACornerCurveContinuous;
    _card.layer.masksToBounds = YES;
    [self addSubview:_card];

    _back = [self glyph:@"chevron.left" label:@"Back" action:@selector(back:)];
    _forward = [self glyph:@"chevron.right" label:@"Forward" action:@selector(forward:)];
    _reload = [self glyph:@"arrow.clockwise" label:@"Reload" action:@selector(reload:)];

    _title = [[TewazaAddressView alloc] initWithFrame:NSZeroRect];
    __weak TewazaTabChromeView* weak_self = self;
    _title.onSubmit = ^(NSString* text) {
      [weak_self navigate:text];
    };
    [_card addSubview:_title];

    _pill = [[TewazaBarButton alloc] initWithFrame:NSZeroRect];
    _pill.target = self;
    _pill.action = @selector(trailing:);
    [_card addSubview:_pill];

    _hairline = [[NSView alloc] initWithFrame:NSZeroRect];
    _hairline.wantsLayer = YES;
    [_card addSubview:_hairline];

    _page = [[NSView alloc] initWithFrame:NSZeroRect];
    [_card addSubview:_page];
    [self render];
  }
  return self;
}

- (TewazaBarButton*)glyph:(NSString*)symbol label:(NSString*)label action:(SEL)action {
  TewazaBarButton* button = [[TewazaBarButton alloc] initWithFrame:NSZeroRect];
  button.symbol = symbol;
  button.toolTip = label;
  button.target = self;
  button.action = action;
  [_card addSubview:button];
  return button;
}

- (BOOL)isFlipped {
  return YES;
}

- (BOOL)mouseDownCanMoveWindow {
  return YES;
}

- (void)mouseUp:(NSEvent*)event {
  // Double-click on the bar: what the person set for title bars.
  if (event.clickCount == 2 && _chrome) {
    NSString* action =
        [NSUserDefaults.standardUserDefaults stringForKey:@"AppleActionOnDoubleClick"];
    if ([action isEqualToString:@"Minimize"]) {
      [self.window performMiniaturize:nil];
    } else if (![action isEqualToString:@"None"]) {
      [self.window performZoom:nil];
    }
    return;
  }
  [super mouseUp:event];
}

- (void)viewDidChangeEffectiveAppearance {
  [super viewDidChangeEffectiveAppearance];
  [self render];
}

- (void)viewDidMoveToWindow {
  [super viewDidMoveToWindow];
  self.needsLayout = YES;
}

- (NSView*)pageContainer {
  return _page;
}

// Where the traffic lights end, in the card's coordinates.
- (CGFloat)leadingEdge {
  NSButton* zoom = [self.window standardWindowButton:NSWindowZoomButton];
  if (!zoom || !zoom.superview) {
    return 72;
  }
  const NSRect frame = [_card convertRect:zoom.bounds fromView:zoom];
  return NSMaxX(frame) + 14;
}

- (void)layout {
  [super layout];
  const NSRect bounds = self.bounds;
  if (!_chrome) {
    _card.frame = bounds;
    _page.frame = _card.bounds;
    return;
  }
  // Flipped: y grows down, so the bottom edge is NSMaxY.
  const CGFloat frame_left = _framedLeft ? kFrame : 0;
  const CGFloat frame_right = _framedRight ? kFrame : 0;
  const CGFloat frame_bottom = _framedBottom ? kFrame : 0;
  _card.frame = NSMakeRect(frame_left, kFrame, bounds.size.width - frame_left - frame_right,
                           bounds.size.height - kFrame - frame_bottom);
  const NSRect card = _card.bounds;
  // The bar's middle, level with the traffic lights.
  NSButton* close = [self.window standardWindowButton:NSWindowCloseButton];
  const CGFloat mid = close && close.superview
                          ? std::round(NSMidY([_card convertRect:close.bounds fromView:close]))
                          : kBarHeight / 2;
  const CGFloat bar = std::max(kBarHeight, std::round(mid * 2));
  CGFloat x = [self leadingEdge];
  for (TewazaBarButton* button in @[ _back, _forward, _reload ]) {
    button.frame = NSMakeRect(x, std::round(mid - kGlyphSize / 2), kGlyphSize, kGlyphSize);
    x += kGlyphSize + kGlyphGap;
  }
  x += 6 - kAddressPadding;
  CGFloat right = NSMaxX(card) - 6;
  if (!_pill.hidden) {
    const NSSize pill = [_pill fittingSize];
    _pill.frame = NSMakeRect(right - pill.width, std::round(mid - pill.height / 2), pill.width,
                             pill.height);
    right = NSMinX(_pill.frame) - 12;
  }
  const CGFloat field = 26;
  _title.frame = NSMakeRect(x, std::round(mid - field / 2), std::max<CGFloat>(0, right - x),
                            field);
  // The hairline lies on the bar's last row, so the page starts on a whole
  // point (pages see whole-pixel window geometry).
  const CGFloat hairline = 1.0 / std::max<CGFloat>(1, self.window.backingScaleFactor);
  _hairline.frame = NSMakeRect(0, bar - hairline, card.size.width, hairline);
  _page.frame = NSMakeRect(0, bar, card.size.width, card.size.height - bar);
}

- (void)setURL:(NSString*)url title:(NSString*)title {
  _url = url ?: @"";
  _pageTitle = title ?: @"";
  [self render];
}

- (void)setCanGoBack:(BOOL)back forward:(BOOL)forward loading:(BOOL)loading {
  _canGoBack = back;
  _canGoForward = forward;
  _loading = loading;
  [self render];
}

- (void)setRequest:(NSString*)message {
  _request = message ?: @"";
  [self render];
}

- (void)setPageColor:(NSColor*)color {
  _pageColor = color;
  [self render];
}

- (void)applyRow:(const tewaza::ControlRow&)row {
  _row = row;
  [self render];
}

- (void)setShowsChrome:(BOOL)chrome {
  _chrome = chrome;
  [self render];
}

// Everything the chrome shows, from what it was told.
- (void)render {
  const BOOL system_dark =
      [self.effectiveAppearance bestMatchFromAppearancesWithNames:@[
        NSAppearanceNameAqua, NSAppearanceNameDarkAqua
      ]] == NSAppearanceNameDarkAqua;
  NSColor* bar = _pageColor ?: NeutralBarColor(system_dark);
  const BOOL dark = IsDark(bar);
  // The bar's text and glyphs follow its color, not the system's.
  _card.appearance =
      [NSAppearance appearanceNamed:dark ? NSAppearanceNameDarkAqua : NSAppearanceNameAqua];
  _card.barColor = bar;
  _card.needsDisplay = YES;
  _card.layer.cornerRadius = _chrome ? kCardRadius : 0;
  _glass.hidden = !_chrome;
  _hairline.layer.backgroundColor =
      (dark ? [NSColor colorWithWhite:1 alpha:0.08] : [NSColor colorWithWhite:0 alpha:0.08])
          .CGColor;

  for (NSView* view in @[ _back, _forward, _reload, _title, _hairline ]) {
    view.hidden = !_chrome;
  }
  _back.enabled = _row.navigation && _canGoBack;
  _forward.enabled = _row.navigation && _canGoForward;
  _reload.enabled = _row.navigation;
  _reload.symbol = _loading ? @"xmark" : @"arrow.clockwise";
  _reload.toolTip = _loading ? @"Stop" : @"Reload";
  for (NSView* view in @[ _back, _forward, _reload ]) {
    view.needsDisplay = YES;
  }

  [self renderAddress];

  const PillLook& look = PillFor(_row.trailing);
  _pill.hidden = !_chrome || look.title == nil;
  _pill.text = look.title ?: @"";
  _pill.symbol = look.symbol;
  _pill.prominent = look.prominent;
  _pill.toolTip = look.tooltip;
  _pill.needsDisplay = YES;
  self.needsLayout = YES;
}

// "x.com" and the rest of the address ("/home?q=1"); a URL without a host
// (about:blank, data:) is all site.
- (void)splitURL:(NSString**)site rest:(NSString**)rest {
  NSURLComponents* parts = [NSURLComponents componentsWithString:_url];
  NSString* scheme = parts.scheme.lowercaseString;
  if (!parts.host.length || !([scheme isEqualToString:@"http"] || [scheme isEqualToString:@"https"])) {
    *site = _url;
    *rest = @"";
    return;
  }
  NSString* host = parts.host;
  if ([host hasPrefix:@"www."]) {
    host = [host substringFromIndex:4];
  }
  NSString* tail = parts.percentEncodedPath ?: @"";
  if (parts.percentEncodedQuery.length) {
    tail = [tail stringByAppendingFormat:@"?%@", parts.percentEncodedQuery];
  }
  if ([tail isEqualToString:@"/"]) {
    tail = @"";
  }
  *site = parts.port ? [host stringByAppendingFormat:@":%@", parts.port] : host;
  *rest = tail.stringByRemovingPercentEncoding ?: tail;
}

- (void)renderAddress {
  NSFont* font = [NSFont systemFontOfSize:13];
  NSDictionary* primary = @{NSFontAttributeName : font,
                            NSForegroundColorAttributeName : NSColor.labelColor};
  NSDictionary* dim = @{NSFontAttributeName : font,
                        NSForegroundColorAttributeName : NSColor.tertiaryLabelColor};
  NSString* site;
  NSString* rest;
  [self splitURL:&site rest:&rest];

  NSMutableAttributedString* resting = [[NSMutableAttributedString alloc] init];
  if (_row.show_request && _request.length) {
    [resting appendAttributedString:
                 [[NSAttributedString alloc]
                     initWithString:_request
                         attributes:@{
                           NSFontAttributeName : [NSFont systemFontOfSize:13
                                                                   weight:NSFontWeightSemibold],
                           NSForegroundColorAttributeName : NSColor.labelColor,
                         }]];
  } else {
    [resting appendAttributedString:[[NSAttributedString alloc] initWithString:site
                                                                     attributes:primary]];
    if (_pageTitle.length && ![_pageTitle isEqualToString:site]) {
      [resting appendAttributedString:
                   [[NSAttributedString alloc]
                       initWithString:[@" / " stringByAppendingString:_pageTitle]
                           attributes:dim]];
    }
  }
  NSMutableAttributedString* hover = [[NSMutableAttributedString alloc] init];
  [hover appendAttributedString:[[NSAttributedString alloc] initWithString:site
                                                                attributes:primary]];
  [hover appendAttributedString:[[NSAttributedString alloc] initWithString:rest attributes:dim]];
  // During a request the message stays put; the address shows on hover.
  [_title setResting:resting hover:hover address:_url];
  _title.editable = _row.navigation;
  _title.toolTip = _row.show_request ? _request : nil;
}

- (void)navigate:(NSString*)text {
  [_actions chromeNavigate:text];
}

- (void)back:(id)sender {
  [_actions chromeBack];
}
- (void)forward:(id)sender {
  [_actions chromeForward];
}
- (void)reload:(id)sender {
  [_actions chromeReloadOrStop];
}
- (void)trailing:(id)sender {
  [_actions chromeTrailing];
}

@end

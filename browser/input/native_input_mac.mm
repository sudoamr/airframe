#include "airside/browser/input/native_input.h"

#include "airside/browser/tab.h"

#import <AppKit/AppKit.h>
#import <CoreGraphics/CoreGraphics.h>

#include <objc/runtime.h>
#include <time.h>

#include <algorithm>

#include "base/logging.h"
#include "base/strings/sys_string_conversions.h"
#include "content/public/browser/render_widget_host_view.h"
#include "content/public/browser/web_contents.h"
#include "ui/gfx/native_ui_types.h"

namespace airframe {

namespace {

// Device-dependent modifier bits (IOKit NX_DEVICE*KEYMASK): which physical
// key, left or right, is down. AppKit reports them in modifierFlags.
constexpr uint64_t kDevLeftCtrl = 0x1, kDevLeftShift = 0x2,
                   kDevRightShift = 0x4, kDevLeftCmd = 0x8, kDevRightCmd = 0x10,
                   kDevLeftAlt = 0x20, kDevRightAlt = 0x40,
                   kDevRightCtrl = 0x2000;

struct ModifierBits {
  uint64_t device;
  uint64_t flag;
};

bool ModifierFor(uint16_t code, ModifierBits* bits) {
  switch (code) {
    case 56: *bits = {kDevLeftShift, NSEventModifierFlagShift}; return true;
    case 60: *bits = {kDevRightShift, NSEventModifierFlagShift}; return true;
    case 55: *bits = {kDevLeftCmd, NSEventModifierFlagCommand}; return true;
    case 54: *bits = {kDevRightCmd, NSEventModifierFlagCommand}; return true;
    case 58: *bits = {kDevLeftAlt, NSEventModifierFlagOption}; return true;
    case 61: *bits = {kDevRightAlt, NSEventModifierFlagOption}; return true;
    case 59: *bits = {kDevLeftCtrl, NSEventModifierFlagControl}; return true;
    case 62: *bits = {kDevRightCtrl, NSEventModifierFlagControl}; return true;
  }
  return false;
}

// NSEvent timestamps: seconds since boot, like the event system's.
NSTimeInterval Now() {
  return NSProcessInfo.processInfo.systemUptime;
}

// Chromium reads which mouse buttons are down from +[NSEvent
// pressedMouseButtons]: the physical device's state. While one of our events
// is being delivered it must be our hand instead (and never the
// user's real trackpad). Outside that, the real answer.
NSInteger g_our_buttons = -1;

void InstallButtonStateHook() {
  static bool installed = false;
  if (installed) {
    return;
  }
  installed = true;
  Method method =
      class_getClassMethod([NSEvent class], @selector(pressedMouseButtons));
  using Original = NSUInteger (*)(id, SEL);
  static Original original = reinterpret_cast<Original>(
      method_getImplementation(method));
  method_setImplementation(
      method, imp_implementationWithBlock(^NSUInteger(id self) {
        return g_our_buttons >= 0
                   ? static_cast<NSUInteger>(g_our_buttons)
                   : original(self, @selector(pressedMouseButtons));
      }));
}

// Delivers one synthetic event with our button state.
class ScopedOurButtons {
 public:
  explicit ScopedOurButtons(int buttons) { g_our_buttons = buttons; }
  ~ScopedOurButtons() { g_our_buttons = -1; }
};

NSView* PageView(content::WebContents* contents) {
  content::RenderWidgetHostView* rwhv =
      contents ? contents->GetRenderWidgetHostView() : nullptr;
  return rwhv ? rwhv->GetNativeView().GetNativeNSView() : nil;
}

// CSS px in the viewport -> the view's window coordinates.
NSPoint WindowPoint(NSView* view, person::Point p) {
  NSPoint in_view = view.isFlipped
                        ? NSMakePoint(p.x, p.y)
                        : NSMakePoint(p.x, NSHeight(view.bounds) - p.y);
  return [view convertPoint:in_view toView:nil];
}

}  // namespace

NativeInput::NativeInput(content::WebContents* contents)
    : contents_(contents) {
  InstallButtonStateHook();
}

NativeInput::~NativeInput() = default;

// static
double NativeInput::Uptime() {
  return Now();
}

double NativeInput::EventTime() {
  const double t = next_time_ > 0 ? std::min(next_time_, Now()) : Now();
  next_time_ = -1;
  return t;
}

bool NativeInput::Ready() const {
  NSView* view = PageView(contents_);
  return view && view.window;
}

void NativeInput::FocusPage() {
  NSView* view = PageView(contents_);
  if (!view) {
    return;
  }
  [view.window makeFirstResponder:view];
  contents_->Focus();
}

uint64_t NativeInput::modifier_flags() const {
  return modifiers_;
}

// Where the hand is, for its cursor over the page while a person watches.
void NativeInput::ShowHand(person::Point p) {
  if (!shows_hand_) {
    return;
  }
  if (Tab* tab = Tab::FromWebContents(contents_)) {
    tab->HandMoved(p.x, p.y, buttons_ != 0);
  }
}

void NativeInput::MouseMove(person::Point p, int buttons) {
  NSView* view = PageView(contents_);
  if (!view.window) {
    return;
  }
  const NSEventType type = (buttons & 1)   ? NSEventTypeLeftMouseDragged
                           : (buttons & 2) ? NSEventTypeRightMouseDragged
                                           : NSEventTypeMouseMoved;
  NSEvent* event = [NSEvent mouseEventWithType:type
                                      location:WindowPoint(view, p)
                                 modifierFlags:modifier_flags()
                                     timestamp:EventTime()
                                  windowNumber:view.window.windowNumber
                                       context:nil
                                   eventNumber:++event_number_
                                    clickCount:0
                                      pressure:buttons ? 1.0 : 0.0];
  ShowHand(p);
  ScopedOurButtons scope(buttons_);
  if (type == NSEventTypeMouseMoved) {
    [view mouseMoved:event];
  } else if (type == NSEventTypeLeftMouseDragged) {
    [view mouseDragged:event];
  } else {
    [view rightMouseDragged:event];
  }
}

void NativeInput::MouseDown(person::Point p, Button button, int click_count) {
  NSView* view = PageView(contents_);
  if (!view.window) {
    return;
  }
  const bool left = button == Button::kLeft;
  NSEvent* event = [NSEvent
      mouseEventWithType:left ? NSEventTypeLeftMouseDown
                              : NSEventTypeRightMouseDown
                location:WindowPoint(view, p)
           modifierFlags:modifier_flags()
               timestamp:EventTime()
            windowNumber:view.window.windowNumber
                 context:nil
             eventNumber:++event_number_
              clickCount:click_count
                pressure:1.0];
  buttons_ |= left ? 1 : 2;
  ShowHand(p);
  ScopedOurButtons scope(buttons_);
  left ? [view mouseDown:event] : [view rightMouseDown:event];
}

void NativeInput::MouseUp(person::Point p, Button button, int click_count) {
  NSView* view = PageView(contents_);
  if (!view.window) {
    return;
  }
  const bool left = button == Button::kLeft;
  NSEvent* event = [NSEvent
      mouseEventWithType:left ? NSEventTypeLeftMouseUp : NSEventTypeRightMouseUp
                location:WindowPoint(view, p)
           modifierFlags:modifier_flags()
               timestamp:EventTime()
            windowNumber:view.window.windowNumber
                 context:nil
             eventNumber:++event_number_
              clickCount:click_count
                pressure:0.0];
  buttons_ &= ~(left ? 1 : 2);
  ShowHand(p);
  ScopedOurButtons scope(buttons_);
  left ? [view mouseUp:event] : [view rightMouseUp:event];
}

void NativeInput::Key(const person::Key& key, bool down) {
  NSView* view = PageView(contents_);
  if (!view.window) {
    return;
  }
  ModifierBits bits;
  if (key.modifier && ModifierFor(key.code, &bits)) {
    // A modifier key: AppKit sends flagsChanged with the new state.
    if (down) {
      modifiers_ |= bits.device | bits.flag;
    } else {
      modifiers_ &= ~bits.device;
      // Clear the generic flag only when neither side is still down.
      uint64_t other_side = 0;
      for (uint16_t c : {56, 60, 55, 54, 58, 61, 59, 62}) {
        ModifierBits b;
        if (ModifierFor(c, &b) && b.flag == bits.flag && b.device != bits.device) {
          other_side |= b.device;
        }
      }
      if (!(modifiers_ & other_side)) {
        modifiers_ &= ~bits.flag;
      }
    }
    NSEvent* event = [NSEvent keyEventWithType:NSEventTypeFlagsChanged
                                      location:NSZeroPoint
                                 modifierFlags:modifier_flags()
                                     timestamp:EventTime()
                                  windowNumber:view.window.windowNumber
                                       context:nil
                                    characters:@""
                   charactersIgnoringModifiers:@""
                                     isARepeat:NO
                                       keyCode:key.code];
    ScopedOurButtons scope(buttons_);
    [view flagsChanged:event];
    return;
  }
  NSString* chars = base::SysUTF16ToNSString(key.chars);
  NSString* ignoring = base::SysUTF16ToNSString(key.chars_ign);
  // With Command or Control held, AppKit's characters are the unmodified key.
  NSEvent* event = [NSEvent keyEventWithType:down ? NSEventTypeKeyDown
                                                  : NSEventTypeKeyUp
                                    location:NSZeroPoint
                               modifierFlags:modifier_flags()
                                   timestamp:EventTime()
                                windowNumber:view.window.windowNumber
                                     context:nil
                                  characters:chars
                 charactersIgnoringModifiers:ignoring
                                   isARepeat:NO
                                     keyCode:key.code];
  ScopedOurButtons scope(buttons_);
  down ? [view keyDown:event] : [view keyUp:event];
}

void NativeInput::InsertText(const std::u16string& text) {
  if (Tab* tab = Tab::FromWebContents(contents_)) {
    tab->NoteTextInserted();  // an edit, for Memory Saver
  }
  NSView* view = PageView(contents_);
  if (![view conformsToProtocol:@protocol(NSTextInputClient)]) {
    return;
  }
  // What the emoji & symbols picker does.
  [(id<NSTextInputClient>)view
         insertText:base::SysUTF16ToNSString(text)
      replacementRange:NSMakeRange(NSNotFound, 0)];
}

person::Point NativeInput::ScreenPoint(person::Point p) const {
  NSView* view = PageView(contents_);
  if (!view.window) {
    return p;
  }
  const NSPoint on_screen =
      [view.window convertPointToScreen:WindowPoint(view, p)];
  const CGFloat primary_height = NSScreen.screens.firstObject.frame.size.height;
  return {on_screen.x, primary_height - on_screen.y};
}

void NativeInput::Scroll(person::Point at, const person::ScrollSample& s) {
  ShowHand(at);
  NSView* view = PageView(contents_);
  NSWindow* window = view.window;
  if (!window) {
    return;
  }
  // A trackpad scroll event: continuous, pixel deltas, scroll and momentum
  // phases. NSEvent deltas are opposite to the page's (natural scrolling).
  CGEventRef cg = CGEventCreateScrollWheelEvent2(
      nullptr, kCGScrollEventUnitPixel, 2, -s.dy, -s.dx, 0);
  if (!cg) {
    return;
  }
  CGEventSetIntegerValueField(cg, kCGScrollWheelEventIsContinuous, 1);
  CGEventSetIntegerValueField(cg, kCGScrollWheelEventScrollPhase, s.phase);
  CGEventSetIntegerValueField(cg, kCGScrollWheelEventMomentumPhase, s.momentum);
  // Global display coordinates (origin top-left of the primary screen).
  const NSPoint in_window = WindowPoint(view, at);
  const NSPoint on_screen = [window convertPointToScreen:in_window];
  const CGFloat primary_height = NSScreen.screens.firstObject.frame.size.height;
  CGEventSetLocation(cg, CGPointMake(on_screen.x, primary_height - on_screen.y));
  CGEventSetIntegerValueField(cg, kCGMouseEventWindowUnderMousePointer,
                              window.windowNumber);
  CGEventSetIntegerValueField(
      cg, kCGMouseEventWindowUnderMousePointerThatCanHandleThisEvent,
      window.windowNumber);
  CGEventSetFlags(cg, static_cast<CGEventFlags>(modifier_flags()));
  CGEventSetTimestamp(cg, static_cast<CGEventTimestamp>(EventTime() * 1e9));
  NSEvent* event = [NSEvent eventWithCGEvent:cg];
  CFRelease(cg);
  if (event.window != window) {
    DLOG(WARNING) << "airframe: scroll event not attached to the tab window";
  }
  ScopedOurButtons scope(buttons_);
  [view scrollWheel:event];
}

void NativeInput::Pinch(person::Point at, const person::PinchSample& s) {
  ShowHand(at);
  NSView* view = PageView(contents_);
  NSWindow* window = view.window;
  if (!window) {
    return;
  }
  // A gesture event of the zoom kind, as the trackpad driver sends: AppKit
  // makes it an NSEventTypeMagnify.
  CGEventRef cg = CGEventCreate(nullptr);
  if (!cg) {
    return;
  }
  constexpr CGEventField kTypeField = static_cast<CGEventField>(55);
  constexpr CGEventField kGestureHIDType = static_cast<CGEventField>(110);
  constexpr CGEventField kGestureZoomValue = static_cast<CGEventField>(113);
  constexpr CGEventField kGesturePhase = static_cast<CGEventField>(132);
  constexpr int64_t kGestureEvent = 29;  // NSEventTypeGesture
  constexpr int64_t kHIDZoom = 8;        // kIOHIDEventTypeZoom
  CGEventSetIntegerValueField(cg, kTypeField, kGestureEvent);
  CGEventSetIntegerValueField(cg, kGestureHIDType, kHIDZoom);
  CGEventSetDoubleValueField(cg, kGestureZoomValue, s.magnification);
  CGEventSetIntegerValueField(cg, kGesturePhase, s.phase);
  const NSPoint in_window = WindowPoint(view, at);
  const NSPoint on_screen = [window convertPointToScreen:in_window];
  const CGFloat primary_height = NSScreen.screens.firstObject.frame.size.height;
  CGEventSetLocation(cg, CGPointMake(on_screen.x, primary_height - on_screen.y));
  CGEventSetIntegerValueField(cg, kCGMouseEventWindowUnderMousePointer,
                              window.windowNumber);
  CGEventSetIntegerValueField(
      cg, kCGMouseEventWindowUnderMousePointerThatCanHandleThisEvent,
      window.windowNumber);
  CGEventSetFlags(cg, static_cast<CGEventFlags>(modifier_flags()));
  CGEventSetTimestamp(cg, static_cast<CGEventTimestamp>(EventTime() * 1e9));
  NSEvent* event = [NSEvent eventWithCGEvent:cg];
  CFRelease(cg);
  if (event.type != NSEventTypeMagnify) {
    LOG(WARNING) << "airframe: pinch event came out as type " << event.type;
    return;
  }
  ScopedOurButtons scope(buttons_);
  [view magnifyWithEvent:event];
}

}  // namespace airframe

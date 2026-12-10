#include "airside/browser/input/native_input.h"

#include "base/containers/fixed_flat_map.h"
#include "base/time/time.h"
#include "content/public/browser/render_widget_host_view.h"
#include "content/public/browser/web_contents.h"
#include "airside/browser/tab.h"
#include "ui/aura/window.h"
#include "ui/aura/window_tree_host.h"
#include "ui/base/ime/input_method.h"
#include "ui/base/ime/text_input_client.h"
#include "ui/events/event.h"
#include "ui/events/event_sink.h"
#include "ui/events/gesture_event_details.h"
#include "ui/events/keycodes/dom/dom_code.h"
#include "ui/events/keycodes/dom/dom_key.h"
#include "ui/events/keycodes/keyboard_code_conversion.h"

namespace airframe {

namespace {

// The person model names keys by their macOS virtual key code (keys.cc);
// here, the key in the same place on a PC keyboard.
ui::DomCode DomCodeFor(uint16_t mac_code) {
  static constexpr auto kCodes = base::MakeFixedFlatMap<uint16_t, ui::DomCode>({
      {0, ui::DomCode::US_A},           {1, ui::DomCode::US_S},
      {2, ui::DomCode::US_D},           {3, ui::DomCode::US_F},
      {4, ui::DomCode::US_H},           {5, ui::DomCode::US_G},
      {6, ui::DomCode::US_Z},           {7, ui::DomCode::US_X},
      {8, ui::DomCode::US_C},           {9, ui::DomCode::US_V},
      {10, ui::DomCode::INTL_BACKSLASH}, {11, ui::DomCode::US_B},
      {12, ui::DomCode::US_Q},          {13, ui::DomCode::US_W},
      {14, ui::DomCode::US_E},          {15, ui::DomCode::US_R},
      {16, ui::DomCode::US_Y},          {17, ui::DomCode::US_T},
      {18, ui::DomCode::DIGIT1},        {19, ui::DomCode::DIGIT2},
      {20, ui::DomCode::DIGIT3},        {21, ui::DomCode::DIGIT4},
      {22, ui::DomCode::DIGIT6},        {23, ui::DomCode::DIGIT5},
      {24, ui::DomCode::EQUAL},         {25, ui::DomCode::DIGIT9},
      {26, ui::DomCode::DIGIT7},        {27, ui::DomCode::MINUS},
      {28, ui::DomCode::DIGIT8},        {29, ui::DomCode::DIGIT0},
      {30, ui::DomCode::BRACKET_RIGHT}, {31, ui::DomCode::US_O},
      {32, ui::DomCode::US_U},          {33, ui::DomCode::BRACKET_LEFT},
      {34, ui::DomCode::US_I},          {35, ui::DomCode::US_P},
      {36, ui::DomCode::ENTER},         {37, ui::DomCode::US_L},
      {38, ui::DomCode::US_J},          {39, ui::DomCode::QUOTE},
      {40, ui::DomCode::US_K},          {41, ui::DomCode::SEMICOLON},
      {42, ui::DomCode::BACKSLASH},     {43, ui::DomCode::COMMA},
      {44, ui::DomCode::SLASH},         {45, ui::DomCode::US_N},
      {46, ui::DomCode::US_M},          {47, ui::DomCode::PERIOD},
      {48, ui::DomCode::TAB},           {49, ui::DomCode::SPACE},
      {50, ui::DomCode::BACKQUOTE},     {51, ui::DomCode::BACKSPACE},
      {53, ui::DomCode::ESCAPE},        {54, ui::DomCode::META_RIGHT},
      {55, ui::DomCode::META_LEFT},     {56, ui::DomCode::SHIFT_LEFT},
      {57, ui::DomCode::CAPS_LOCK},     {58, ui::DomCode::ALT_LEFT},
      {59, ui::DomCode::CONTROL_LEFT},  {60, ui::DomCode::SHIFT_RIGHT},
      {61, ui::DomCode::ALT_RIGHT},     {62, ui::DomCode::CONTROL_RIGHT},
      {115, ui::DomCode::HOME},         {116, ui::DomCode::PAGE_UP},
      {117, ui::DomCode::DEL},          {119, ui::DomCode::END},
      {121, ui::DomCode::PAGE_DOWN},    {123, ui::DomCode::ARROW_LEFT},
      {124, ui::DomCode::ARROW_RIGHT},  {125, ui::DomCode::ARROW_DOWN},
      {126, ui::DomCode::ARROW_UP},
  });
  auto it = kCodes.find(mac_code);
  return it == kCodes.end() ? ui::DomCode::NONE : it->second;
}

// The event flag a modifier key holds down.
int ModifierFlag(ui::DomCode code) {
  switch (code) {
    case ui::DomCode::SHIFT_LEFT:
    case ui::DomCode::SHIFT_RIGHT:
      return ui::EF_SHIFT_DOWN;
    case ui::DomCode::CONTROL_LEFT:
    case ui::DomCode::CONTROL_RIGHT:
      return ui::EF_CONTROL_DOWN;
    case ui::DomCode::ALT_LEFT:
      return ui::EF_ALT_DOWN;
    case ui::DomCode::ALT_RIGHT:
      return ui::EF_ALTGR_DOWN;  // AltGr, as US International has it
    case ui::DomCode::META_LEFT:
    case ui::DomCode::META_RIGHT:
      return ui::EF_COMMAND_DOWN;
    default:
      return 0;
  }
}

// The combining accent of a Mac dead key (Option + this key: keys.cc).
uint32_t DeadKeyAccent(char16_t key) {
  switch (key) {
    case u'e':
      return 0x0301;  // acute
    case u'`':
      return 0x0300;  // grave
    case u'i':
      return 0x0302;  // circumflex
    case u'u':
      return 0x0308;  // diaeresis
    case u'n':
      return 0x0303;  // tilde
    default:
      return 0x0301;
  }
}

// A character a key types into a text field (not a control character or a
// Mac function key's private-use code).
bool IsTyped(char16_t c) {
  return c >= 0x20 && c != 0x7f && (c < 0xe000 || c > 0xf8ff);
}

aura::Window* PageWindow(content::WebContents* contents) {
  content::RenderWidgetHostView* view = contents->GetRenderWidgetHostView();
  return view ? view->GetNativeView() : nullptr;
}

base::TimeTicks Ticks(double uptime_seconds) {
  return base::TimeTicks() + base::Seconds(uptime_seconds);
}

// macOS gesture phases (the person model's) to ui's.
ui::ScrollEventPhase ScrollPhase(int phase) {
  switch (phase) {
    case 1:  // began
      return ui::ScrollEventPhase::kBegan;
    case 8:   // ended
    case 16:  // cancelled
      return ui::ScrollEventPhase::kEnd;
    case 0:
      return ui::ScrollEventPhase::kNone;
    default:
      return ui::ScrollEventPhase::kUpdate;
  }
}

}  // namespace

NativeInput::NativeInput(content::WebContents* contents) : contents_(contents) {}

NativeInput::~NativeInput() = default;

// static
double NativeInput::Uptime() {
  return (base::TimeTicks::Now() - base::TimeTicks()).InSecondsF();
}

double NativeInput::EventTime() {
  const double t = next_time_ > 0 ? std::min(next_time_, Uptime()) : Uptime();
  next_time_ = -1;
  return t;
}

bool NativeInput::Ready() const {
  aura::Window* page = PageWindow(contents_);
  return page && page->GetHost();
}

void NativeInput::FocusPage() {
  contents_->Focus();
}

uint64_t NativeInput::modifier_flags() const {
  return modifiers_;
}

// The point in the tab window's root (pixels at 1×).
static gfx::PointF RootPoint(content::WebContents* contents, person::Point p) {
  aura::Window* page = PageWindow(contents);
  gfx::PointF point(p.x, p.y);
  if (page && page->GetRootWindow()) {
    aura::Window::ConvertPointToTarget(page, page->GetRootWindow(), &point);
  }
  return point;
}

static void SendToSink(content::WebContents* contents, ui::Event* event) {
  aura::Window* page = PageWindow(contents);
  if (!page || !page->GetHost()) {
    return;
  }
  std::ignore = page->GetHost()->GetEventSink()->OnEventFromSource(event);
}

void NativeInput::MouseMove(person::Point p, int buttons) {
  ShowHand(p);
  const gfx::PointF at = RootPoint(contents_, p);
  int flags = static_cast<int>(modifier_flags());
  if (buttons & 1) {
    flags |= ui::EF_LEFT_MOUSE_BUTTON;
  }
  if (buttons & 2) {
    flags |= ui::EF_RIGHT_MOUSE_BUTTON;
  }
  ui::MouseEvent event(buttons ? ui::EventType::kMouseDragged
                               : ui::EventType::kMouseMoved,
                       at, at, Ticks(EventTime()), flags, 0);
  SendToSink(contents_, &event);
}

void NativeInput::MouseDown(person::Point p, Button button, int click_count) {
  const bool left = button == Button::kLeft;
  buttons_ |= left ? 1 : 2;
  ShowHand(p);
  const gfx::PointF at = RootPoint(contents_, p);
  const int changed = left ? ui::EF_LEFT_MOUSE_BUTTON : ui::EF_RIGHT_MOUSE_BUTTON;
  int flags = static_cast<int>(modifier_flags()) | changed;
  if (click_count >= 2) {
    flags |= ui::EF_IS_DOUBLE_CLICK;
  }
  ui::MouseEvent event(ui::EventType::kMousePressed, at, at, Ticks(EventTime()),
                       flags, changed);
  event.SetClickCount(click_count);
  SendToSink(contents_, &event);
}

void NativeInput::MouseUp(person::Point p, Button button, int click_count) {
  const bool left = button == Button::kLeft;
  buttons_ &= ~(left ? 1 : 2);
  ShowHand(p);
  const gfx::PointF at = RootPoint(contents_, p);
  const int changed = left ? ui::EF_LEFT_MOUSE_BUTTON : ui::EF_RIGHT_MOUSE_BUTTON;
  int flags = static_cast<int>(modifier_flags()) | changed;
  if (click_count >= 2) {
    flags |= ui::EF_IS_DOUBLE_CLICK;
  }
  ui::MouseEvent event(ui::EventType::kMouseReleased, at, at, Ticks(EventTime()),
                       flags, changed);
  event.SetClickCount(click_count);
  SendToSink(contents_, &event);
}

void NativeInput::Key(const person::Key& key, bool down) {
  aura::Window* page = PageWindow(contents_);
  if (!page || !page->GetHost()) {
    return;
  }
  const ui::DomCode code = DomCodeFor(key.code);
  if (code == ui::DomCode::NONE) {
    // Not on a PC keyboard: its characters, as a person's input method
    // would give them.
    if (down && !key.chars.empty()) {
      InsertText(key.chars);
    }
    return;
  }
  if (const int flag = ModifierFlag(code)) {
    if (down) {
      modifiers_ |= flag;
    } else {
      modifiers_ &= ~static_cast<uint64_t>(flag);
    }
  }
  int flags = static_cast<int>(modifier_flags());
  ui::DomKey dom_key;
  ui::KeyboardCode key_code;
  if (!ui::DomCodeToUsLayoutDomKey(code, flags, &dom_key, &key_code)) {
    key_code = ui::DomCodeToUsLayoutKeyboardCode(code);
    dom_key = key.chars.empty() ? ui::DomKey::UNIDENTIFIED
                                : ui::DomKey::FromCharacter(key.chars[0]);
  }
  if (code == ui::DomCode::ALT_RIGHT) {
    dom_key = ui::DomKey::ALT_GRAPH;
    key_code = ui::VKEY_ALTGR;
  }
  if (!key.modifier && !(flags & (ui::EF_CONTROL_DOWN | ui::EF_COMMAND_DOWN))) {
    // What a Mac types with Option (é with a dead key, ç, —, ...): here
    // the layout's third level, with AltGr held (the person presses it for
    // these: person.cc). The key gives the person's character; a dead key
    // its accent, which types nothing yet.
    if (key.dead && !key.chars_ign.empty()) {
      dom_key = ui::DomKey::DeadKeyFromCombiningCharacter(
          DeadKeyAccent(key.chars_ign[0]));
    } else if (const char16_t c = key.chars.empty() ? 0 : key.chars[0];
               IsTyped(c) && dom_key != ui::DomKey::FromCharacter(c)) {
      dom_key = ui::DomKey::FromCharacter(c);
    }
  }
  ui::KeyEvent event(down ? ui::EventType::kKeyPressed : ui::EventType::kKeyReleased,
                     key_code, code, flags, dom_key, Ticks(EventTime()));
  // Through the input method, as a desktop's keys come: it makes the
  // character the page types.
  if (ui::InputMethod* ime = page->GetHost()->GetInputMethod()) {
    std::ignore = ime->DispatchKeyEvent(&event);
  } else {
    SendToSink(contents_, &event);
  }
}

void NativeInput::InsertText(const std::u16string& text) {
  if (Tab* tab = Tab::FromWebContents(contents_)) {
    tab->NoteTextInserted();  // an edit, for Memory Saver
  }
  aura::Window* page = PageWindow(contents_);
  ui::InputMethod* ime = page && page->GetHost() ? page->GetHost()->GetInputMethod()
                                                 : nullptr;
  ui::TextInputClient* client = ime ? ime->GetTextInputClient() : nullptr;
  if (client) {
    client->InsertText(
        text, ui::TextInputClient::InsertTextCursorBehavior::kMoveCursorAfterText);
  }
}

person::Point NativeInput::ScreenPoint(person::Point p) const {
  aura::Window* page = PageWindow(contents_);
  if (!page || !page->GetHost()) {
    return p;
  }
  const gfx::PointF in_root = RootPoint(contents_, p);
  const gfx::Point host = page->GetHost()->GetBoundsInPixels().origin();
  return {in_root.x() + host.x(), in_root.y() + host.y()};
}

void NativeInput::Scroll(person::Point at, const person::ScrollSample& s) {
  ShowHand(at);
  const gfx::PointF point = RootPoint(contents_, at);
  // A touchpad's two-finger scroll, as libinput reports it through X/Wayland
  // (precise, with phases). Offsets move the content: opposite to the
  // page's scroll.
  const ui::ScrollEventPhase phase =
      s.momentum ? ui::ScrollEventPhase::kUpdate : ScrollPhase(s.phase);
  ui::ScrollEvent event(ui::EventType::kScroll, point, point, Ticks(EventTime()),
                        static_cast<int>(modifier_flags()), -s.dx, -s.dy, -s.dx,
                        -s.dy, 2, ui::EventMomentumPhase::NONE, phase);
  SendToSink(contents_, &event);
}

void NativeInput::Pinch(person::Point at, const person::PinchSample& s) {
  ShowHand(at);
  const gfx::PointF point = RootPoint(contents_, at);
  ui::EventType type = ui::EventType::kGesturePinchUpdate;
  if (s.phase == 1) {
    type = ui::EventType::kGesturePinchBegin;
  } else if (s.phase == 8 || s.phase == 16) {
    type = ui::EventType::kGesturePinchEnd;
  }
  ui::GestureEventDetails details(type);
  details.set_device_type(ui::GestureDeviceType::DEVICE_TOUCHPAD);
  if (type == ui::EventType::kGesturePinchUpdate) {
    details.set_scale(1.0f + static_cast<float>(s.magnification));
  }
  ui::GestureEvent event(point.x(), point.y(), static_cast<int>(modifier_flags()),
                         Ticks(EventTime()), details);
  SendToSink(contents_, &event);
}

void NativeInput::ShowHand(person::Point p) {
  if (!shows_hand_) {
    return;
  }
  if (Tab* tab = Tab::FromWebContents(contents_)) {
    tab->HandMoved(p.x, p.y, buttons_ != 0);
  }
}

}  // namespace airframe

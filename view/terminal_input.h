#ifndef AIRSIDE_VIEW_TERMINAL_INPUT_H_
#define AIRSIDE_VIEW_TERMINAL_INPUT_H_

#include <string>
#include <vector>

namespace airside::view {

// Modifier bits, as the kitty keyboard protocol numbers them (less one).
inline constexpr int kShift = 1;
inline constexpr int kAlt = 2;
inline constexpr int kCtrl = 4;
inline constexpr int kSuper = 8;

// What the terminal reported.
struct TerminalEvent {
  enum class Type {
    kKey,
    kMouse,
    kPaste,
    kResize,         // in-band resize (mode 2048): rows, cols, pixels
    kPixelSize,      // CSI 14 t reply: the text area in pixels
    kKittyKeyboard,  // CSI ? u reply: the kitty keyboard protocol works
    kPixelMouse,     // DECRQM 1016 reply: SGR-pixel mouse works (value)
    kFocus,          // value: 1 in, 0 out
  };
  Type type = Type::kKey;

  // kKey: `key` is the key as the server names it: one US-layout character
  // (shifted when Shift is held: "A", "!") or a name ("Enter", "Shift",
  // "ArrowLeft", "F5"). `text` is what it types (another layout, an IME).
  std::string key;
  std::string text;
  int mods = 0;
  bool release = false;
  bool repeat = false;
  bool modifier = false;  // a modifier key itself (Shift, Control...)

  // kMouse: x, y in pixels (cells without SGR-pixel mode), 0-based.
  int button = 0;  // 0 left, 1 middle, 2 right, 3 none (a move)
  bool motion = false;
  int wheel = 0;  // 0 none, 1 up, 2 down, 3 left, 4 right
  int x = 0;
  int y = 0;

  // kResize / kPixelSize.
  int rows = 0;
  int cols = 0;
  int height_px = 0;
  int width_px = 0;

  int value = 0;
};

// Turns the bytes a terminal sends into events. Understands the kitty
// keyboard protocol (flags 31: every key with press/release, base layout
// key and text), SGR mouse (with pixels), bracketed paste, in-band resize,
// and plain bytes for terminals without them.
class TerminalInput {
 public:
  // Parses `bytes` (with any incomplete sequence left from before).
  std::vector<TerminalEvent> Feed(const std::string& bytes);
  // A lone Esc that waited long enough is the Esc key (legacy terminals).
  std::vector<TerminalEvent> Flush();
  bool pending() const { return !buffer_.empty(); }
  void set_kitty_keyboard(bool on) { kitty_keyboard_ = on; }

 private:
  // Parses one sequence at the start of buffer_; returns bytes used, 0 if
  // incomplete.
  size_t ParseOne(std::vector<TerminalEvent>& out);
  size_t ParseCsi(std::vector<TerminalEvent>& out);
  void AddLegacyKey(std::vector<TerminalEvent>& out,
                    const std::string& key,
                    const std::string& text,
                    int mods);

  std::string buffer_;
  bool in_paste_ = false;
  std::string paste_;
  bool kitty_keyboard_ = false;
};

}  // namespace airside::view

#endif  // AIRSIDE_VIEW_TERMINAL_INPUT_H_

#include "airside/view/terminal_input.h"

#include <cstdlib>
#include <string_view>

#include "base/strings/string_number_conversions.h"
#include "base/strings/string_split.h"
#include "base/strings/string_util.h"

namespace airside::view {

namespace {

std::string Utf8(uint32_t cp) {
  std::string out;
  if (cp < 0x80) {
    out.push_back(static_cast<char>(cp));
  } else if (cp < 0x800) {
    out.push_back(static_cast<char>(0xc0 | (cp >> 6)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3f)));
  } else if (cp < 0x10000) {
    out.push_back(static_cast<char>(0xe0 | (cp >> 12)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3f)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3f)));
  } else {
    out.push_back(static_cast<char>(0xf0 | (cp >> 18)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3f)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3f)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3f)));
  }
  return out;
}

// What Shift makes of a key on the US layout.
char UsShifted(char c) {
  static constexpr std::string_view kPlain = "1234567890-=[]\\;',./`";
  static constexpr std::string_view kShifted = "!@#$%^&*()_+{}|:\"<>?~";
  if (c >= 'a' && c <= 'z') {
    return static_cast<char>(c - 'a' + 'A');
  }
  if (size_t i = kPlain.find(c); i != std::string_view::npos) {
    return kShifted[i];
  }
  return c;
}

// The kitty keyboard protocol's functional keys (CSI <number> u) and the
// legacy finals, by the names the server knows (keys.h).
struct Functional {
  int code;
  const char* name;
  bool modifier;
};
constexpr Functional kFunctional[] = {
    {27, "Escape", false},       {13, "Enter", false},
    {9, "Tab", false},           {127, "Backspace", false},
    {8, "Backspace", false},     {57399, "0", false},
    {57400, "1", false},         {57401, "2", false},
    {57402, "3", false},         {57403, "4", false},
    {57404, "5", false},         {57405, "6", false},
    {57406, "7", false},         {57407, "8", false},
    {57408, "9", false},         {57409, ".", false},
    {57410, "/", false},         {57411, "*", false},
    {57412, "-", false},         {57413, "+", false},
    {57414, "Enter", false},     {57415, "=", false},
    {57441, "Shift", true},      {57442, "Control", true},
    {57443, "Alt", true},        {57444, "Meta", true},
    {57447, "ShiftRight", true}, {57448, "ControlRight", true},
    {57449, "AltRight", true},   {57450, "MetaRight", true},
};

// CSI <number> ~
const char* TildeKey(int n) {
  switch (n) {
    case 2: return "Insert";
    case 3: return "Delete";
    case 5: return "PageUp";
    case 6: return "PageDown";
    case 7: return "Home";
    case 8: return "End";
    case 11: return "F1";
    case 12: return "F2";
    case 13: return "F3";
    case 14: return "F4";
    case 15: return "F5";
    case 17: return "F6";
    case 18: return "F7";
    case 19: return "F8";
    case 20: return "F9";
    case 21: return "F10";
    case 23: return "F11";
    case 24: return "F12";
    default: return nullptr;
  }
}

// CSI 1;<mods> <final>
const char* FinalKey(char final) {
  switch (final) {
    case 'A': return "ArrowUp";
    case 'B': return "ArrowDown";
    case 'C': return "ArrowRight";
    case 'D': return "ArrowLeft";
    case 'H': return "Home";
    case 'F': return "End";
    case 'P': return "F1";
    case 'Q': return "F2";
    case 'R': return "F3";
    case 'S': return "F4";
    default: return nullptr;
  }
}

// "a:b:c" -> numbers (missing ones 0).
std::vector<int> Sub(std::string_view field) {
  std::vector<int> out;
  for (std::string_view part :
       base::SplitStringPiece(field, ":", base::KEEP_WHITESPACE, base::SPLIT_WANT_ALL)) {
    int v = 0;
    base::StringToInt(part, &v);
    out.push_back(v);
  }
  return out;
}

}  // namespace

std::vector<TerminalEvent> TerminalInput::Feed(const std::string& bytes) {
  buffer_ += bytes;
  std::vector<TerminalEvent> out;
  while (!buffer_.empty()) {
    if (in_paste_) {
      const size_t end = buffer_.find("\x1b[201~");
      if (end == std::string::npos) {
        // Keep a possible partial end marker for the next read.
        const size_t keep = std::min<size_t>(buffer_.size(), 5);
        paste_ += buffer_.substr(0, buffer_.size() - keep);
        buffer_.erase(0, buffer_.size() - keep);
        break;
      }
      paste_ += buffer_.substr(0, end);
      buffer_.erase(0, end + 6);
      in_paste_ = false;
      TerminalEvent e;
      e.type = TerminalEvent::Type::kPaste;
      e.text = std::move(paste_);
      paste_.clear();
      out.push_back(std::move(e));
      continue;
    }
    const size_t used = ParseOne(out);
    if (used == 0) {
      break;  // incomplete: wait for more
    }
    buffer_.erase(0, used);
  }
  return out;
}

std::vector<TerminalEvent> TerminalInput::Flush() {
  std::vector<TerminalEvent> out;
  if (buffer_ == "\x1b") {
    AddLegacyKey(out, "Escape", std::string(), 0);
    buffer_.clear();
  }
  return out;
}

void TerminalInput::AddLegacyKey(std::vector<TerminalEvent>& out,
                                 const std::string& key,
                                 const std::string& text,
                                 int mods) {
  // A terminal without the kitty protocol says only "typed": press and
  // release, with Control around it when it was held.
  auto modifier = [&](bool release) {
    TerminalEvent m;
    m.key = "Control";
    m.modifier = true;
    m.release = release;
    out.push_back(m);
  };
  if (mods & kCtrl) {
    modifier(false);
  }
  TerminalEvent e;
  e.key = key;
  e.text = text;
  e.mods = mods;
  out.push_back(e);
  e.release = true;
  e.text.clear();
  out.push_back(e);
  if (mods & kCtrl) {
    modifier(true);
  }
}

size_t TerminalInput::ParseOne(std::vector<TerminalEvent>& out) {
  const unsigned char c = static_cast<unsigned char>(buffer_[0]);
  if (c == 0x1b) {
    if (buffer_.size() < 2) {
      return 0;  // Esc alone, or the start of a sequence
    }
    if (buffer_[1] == '[') {
      return ParseCsi(out);
    }
    if (buffer_[1] == '_' || buffer_[1] == 'P' || buffer_[1] == ']') {
      // APC (kitty graphics replies), DCS, OSC: skip to the terminator.
      const size_t end = buffer_.find("\x1b\\", 2);
      const size_t bel = buffer_.find('\a', 2);
      if (end == std::string::npos && bel == std::string::npos) {
        return 0;
      }
      return std::min(end == std::string::npos ? std::string::npos : end + 2,
                      bel == std::string::npos ? std::string::npos : bel + 1);
    }
    // Alt + key in legacy terminals.
    AddLegacyKey(out, std::string(1, buffer_[1]), std::string(), kAlt);
    return 2;
  }
  if (kitty_keyboard_) {
    // With the protocol on, only text from an IME arrives as plain bytes.
    size_t n = 1;
    while (n < buffer_.size() && buffer_[n] != 0x1b) {
      ++n;
    }
    TerminalEvent e;
    e.key = std::string();
    e.text = buffer_.substr(0, n);
    out.push_back(e);
    return n;
  }
  switch (c) {
    case '\r':
    case '\n':
      AddLegacyKey(out, "Enter", std::string(), 0);
      return 1;
    case '\t':
      AddLegacyKey(out, "Tab", std::string(), 0);
      return 1;
    case 0x7f:
    case 0x08:
      AddLegacyKey(out, "Backspace", std::string(), 0);
      return 1;
    default:
      break;
  }
  if (c < 0x20) {
    AddLegacyKey(out, std::string(1, static_cast<char>('a' + c - 1)), std::string(), kCtrl);
    return 1;
  }
  // One UTF-8 character.
  size_t n = c < 0x80 ? 1 : c < 0xe0 ? 2 : c < 0xf0 ? 3 : 4;
  if (buffer_.size() < n) {
    return 0;
  }
  const std::string ch = buffer_.substr(0, n);
  if (n == 1) {
    const char k = static_cast<char>(c);
    AddLegacyKey(out, k == ' ' ? "Space" : std::string(1, k), ch, 0);
  } else {
    AddLegacyKey(out, std::string(), ch, 0);
  }
  return n;
}

size_t TerminalInput::ParseCsi(std::vector<TerminalEvent>& out) {
  // ESC [ <params> <final 0x40-0x7e>
  size_t i = 2;
  while (i < buffer_.size() &&
         !(buffer_[i] >= 0x40 && buffer_[i] <= 0x7e && buffer_[i] != '[')) {
    ++i;
  }
  if (i >= buffer_.size()) {
    return 0;
  }
  const char final = buffer_[i];
  std::string params = buffer_.substr(2, i - 2);
  const size_t used = i + 1;

  // Mouse: CSI < b ; x ; y M|m
  if (!params.empty() && params[0] == '<' && (final == 'M' || final == 'm')) {
    std::vector<std::string> p =
        base::SplitString(params.substr(1), ";", base::KEEP_WHITESPACE, base::SPLIT_WANT_ALL);
    if (p.size() != 3) {
      return used;
    }
    int b = 0;
    int x = 0;
    int y = 0;
    base::StringToInt(p[0], &b);
    base::StringToInt(p[1], &x);
    base::StringToInt(p[2], &y);
    TerminalEvent e;
    e.type = TerminalEvent::Type::kMouse;
    e.x = std::max(0, x - 1);
    e.y = std::max(0, y - 1);
    e.mods = ((b & 4) ? kShift : 0) | ((b & 8) ? kAlt : 0) | ((b & 16) ? kCtrl : 0);
    e.motion = b & 32;
    if (b & 64) {
      e.wheel = 1 + (b & 3);
    } else {
      e.button = b & 3;
    }
    e.release = final == 'm';
    out.push_back(e);
    return used;
  }
  // Bracketed paste start.
  if (params == "200" && final == '~') {
    in_paste_ = true;
    paste_.clear();
    return used;
  }
  // Focus.
  if (params.empty() && (final == 'I' || final == 'O')) {
    TerminalEvent e;
    e.type = TerminalEvent::Type::kFocus;
    e.value = final == 'I';
    out.push_back(e);
    return used;
  }
  // Kitty keyboard query reply: CSI ? <flags> u
  if (!params.empty() && params[0] == '?' && final == 'u') {
    TerminalEvent e;
    e.type = TerminalEvent::Type::kKittyKeyboard;
    base::StringToInt(params.substr(1), &e.value);
    out.push_back(e);
    return used;
  }
  // DECRQM reply: CSI ? 1016 ; <0-4> $ y
  if (!params.empty() && params[0] == '?' && final == 'y') {
    std::vector<std::string> p = base::SplitString(
        params.substr(1), ";", base::TRIM_WHITESPACE, base::SPLIT_WANT_ALL);
    if (p.size() == 2 && p[0] == "1016") {
      TerminalEvent e;
      e.type = TerminalEvent::Type::kPixelMouse;
      base::StringToInt(base::TrimString(p[1], "$", base::TRIM_ALL), &e.value);
      out.push_back(e);
    }
    return used;
  }
  // Window reports: CSI 4 ; h ; w t (pixels), CSI 48 ; rows ; cols ; h ; w t
  if (final == 't') {
    std::vector<std::string> p =
        base::SplitString(params, ";", base::TRIM_WHITESPACE, base::SPLIT_WANT_ALL);
    std::vector<int> v;
    for (const std::string& s : p) {
      int n = 0;
      base::StringToInt(s, &n);
      v.push_back(n);
    }
    if (v.size() == 3 && v[0] == 4) {
      TerminalEvent e;
      e.type = TerminalEvent::Type::kPixelSize;
      e.height_px = v[1];
      e.width_px = v[2];
      out.push_back(e);
    } else if (v.size() == 5 && v[0] == 48) {
      TerminalEvent e;
      e.type = TerminalEvent::Type::kResize;
      e.rows = v[1];
      e.cols = v[2];
      e.height_px = v[3];
      e.width_px = v[4];
      out.push_back(e);
    }
    return used;
  }
  if (!params.empty() && (params[0] == '?' || params[0] == '>' || params[0] == '=')) {
    return used;  // other replies
  }

  // Keys: CSI key[:shifted[:base]] ; mods[:event] ; text u, or the legacy
  // finals (arrows, F1-F4, ~ keys) with ; mods[:event].
  std::vector<std::string> fields =
      base::SplitString(params, ";", base::KEEP_WHITESPACE, base::SPLIT_WANT_ALL);
  std::vector<int> key_field = fields.empty() ? std::vector<int>{} : Sub(fields[0]);
  std::vector<int> mod_field = fields.size() > 1 ? Sub(fields[1]) : std::vector<int>{};
  const int mods = mod_field.empty() || mod_field[0] == 0 ? 0 : mod_field[0] - 1;
  const int event_type = mod_field.size() > 1 ? mod_field[1] : 1;

  TerminalEvent e;
  e.mods = mods & (kShift | kAlt | kCtrl | kSuper);
  e.release = event_type == 3;
  e.repeat = event_type == 2;
  if (fields.size() > 2) {
    for (int cp : Sub(fields[2])) {
      if (cp > 0) {
        e.text += Utf8(static_cast<uint32_t>(cp));
      }
    }
  }
  if (final == 'u') {
    const int code = key_field.empty() ? 0 : key_field[0];
    const int shifted = key_field.size() > 1 ? key_field[1] : 0;
    const int base_key = key_field.size() > 2 ? key_field[2] : 0;
    for (const Functional& f : kFunctional) {
      if (f.code == code) {
        e.key = f.name;
        e.modifier = f.modifier;
        break;
      }
    }
    if (e.key.empty()) {
      if (code >= 57344 && code <= 63743) {
        return used;  // other functional keys (media, lock keys)
      }
      // The key where the US layout has it (the base layout key), shifted
      // as the US layout shifts it.
      const int us = base_key > 0 ? base_key : code;
      if (us == ' ') {
        e.key = "Space";
      } else if (us > 0 && us < 0x80) {
        const char ch = static_cast<char>(us);
        e.key = std::string(1, (mods & kShift) ? UsShifted(ch) : ch);
      } else if (shifted > 0 && (mods & kShift)) {
        e.text = e.text.empty() ? Utf8(static_cast<uint32_t>(shifted)) : e.text;
      } else if (e.text.empty() && us > 0) {
        e.text = Utf8(static_cast<uint32_t>(us));
      }
    }
  } else if (final == '~') {
    const char* name = TildeKey(key_field.empty() ? 0 : key_field[0]);
    if (!name) {
      return used;
    }
    e.key = name;
  } else if (const char* name = FinalKey(final)) {
    e.key = name;
  } else {
    return used;
  }
  if (!kitty_keyboard_) {
    // Legacy finals report presses only.
    AddLegacyKey(out, e.key, e.text, e.mods);
    return used;
  }
  out.push_back(std::move(e));
  return used;
}

}  // namespace airside::view

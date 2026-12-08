#include "airside/browser/input/keys.h"

#include <array>
#include <span>
#include <string_view>

namespace airframe::person {

namespace {

// A key that types characters, by row and column of the US ANSI layout.
struct RowDef {
  std::u16string_view base;
  std::u16string_view shifted;
  std::span<const uint16_t> codes;
  double offset;               // left edge of the first key, in key pitches
  std::span<const int> fingers;  // per column
};

constexpr std::array<uint16_t, 13> kRow0Codes = {50, 18, 19, 20, 21, 23, 22,
                                                 26, 28, 25, 29, 27, 24};
constexpr std::array<uint16_t, 13> kRow1Codes = {12, 13, 14, 15, 17, 16, 32,
                                                 34, 31, 35, 33, 30, 42};
constexpr std::array<uint16_t, 11> kRow2Codes = {0, 1, 2, 3, 5, 4, 38, 40, 37, 41, 39};
constexpr std::array<uint16_t, 10> kRow3Codes = {6, 7, 8, 9, 11, 45, 46, 43, 47, 44};

// Touch typing: which finger owns each column.
constexpr std::array<int, 13> kRow0Fingers = {
    kLeftPinky,  kLeftPinky,  kLeftRing,   kLeftMiddle, kLeftIndex,
    kLeftIndex,  kRightIndex, kRightIndex, kRightMiddle, kRightRing,
    kRightPinky, kRightPinky, kRightPinky};
constexpr std::array<int, 13> kLetterFingers = {
    kLeftPinky,  kLeftRing,   kLeftMiddle, kLeftIndex,  kLeftIndex,
    kRightIndex, kRightIndex, kRightMiddle, kRightRing, kRightPinky,
    kRightPinky, kRightPinky, kRightPinky};

constexpr std::array<RowDef, 4> kRows = {{
    {u"`1234567890-=", u"~!@#$%^&*()_+", kRow0Codes, 0.0, kRow0Fingers},
    {u"qwertyuiop[]\\", u"QWERTYUIOP{}|", kRow1Codes, 1.5, kLetterFingers},
    {u"asdfghjkl;'", u"ASDFGHJKL:\"", kRow2Codes, 1.75, kLetterFingers},
    {u"zxcvbnm,./", u"ZXCVBNM<>?", kRow3Codes, 2.25, kLetterFingers},
}};

Key At(int row, size_t col, bool shifted) {
  const RowDef& r = kRows[row];
  Key k;
  k.code = r.codes[col];
  const char16_t c = shifted ? r.shifted[col] : r.base[col];
  k.chars = std::u16string(1, c);
  k.chars_ign = k.chars;  // charactersIgnoringModifiers keeps Shift on macOS
  k.shift = shifted;
  k.finger = r.fingers[col];
  k.hand = HandOf(k.finger);
  k.x_mm = (r.offset + col + 0.5) * kKeyPitchMm;
  k.y_mm = (row + 0.5) * kKeyPitchMm;
  return k;
}

bool Find(char16_t c, int* row, size_t* col, bool* shifted) {
  for (int r = 0; r < 4; ++r) {
    const size_t n = kRows[r].base.size();
    for (size_t i = 0; i < n; ++i) {
      if (kRows[r].base[i] == c || kRows[r].shifted[i] == c) {
        *row = r;
        *col = i;
        *shifted = kRows[r].shifted[i] == c && kRows[r].base[i] != c;
        return true;
      }
    }
  }
  return false;
}

Key Special(uint16_t code, std::u16string chars, int finger, double x_pitch,
            double y_pitch, bool modifier = false) {
  Key k;
  k.code = code;
  k.chars = chars;
  k.chars_ign = chars;
  k.finger = finger;
  k.hand = HandOf(finger);
  k.x_mm = x_pitch * kKeyPitchMm;
  k.y_mm = y_pitch * kKeyPitchMm;
  k.modifier = modifier;
  return k;
}

// NSEvent function-key characters.
constexpr char16_t kUp = 0xF700, kDown = 0xF701, kLeft = 0xF702,
                   kRight = 0xF703, kFwdDelete = 0xF728, kHome = 0xF729,
                   kEnd = 0xF72B, kPageUp = 0xF72C, kPageDown = 0xF72D;

struct Named {
  const char* name;
  uint16_t code;
  char16_t ch;  // 0 = none
  int finger;
  double x, y;  // in key pitches
  bool modifier;
};

// MacBook positions; Home/End/PageUp/PageDown/Delete are Fn + arrows /
// Backspace there, so they sit where those keys are.
constexpr Named kNamed[] = {
    {"Enter", 36, u'\r', kRightPinky, 13.6, 2.5, false},
    {"Return", 36, u'\r', kRightPinky, 13.6, 2.5, false},
    {"Tab", 48, u'\t', kLeftPinky, 0.75, 1.5, false},
    {"Space", 49, u' ', kRightThumb, 7.0, 4.5, false},
    {"Backspace", 51, 0x7f, kRightPinky, 13.75, 0.5, false},
    {"Delete", 117, kFwdDelete, kRightPinky, 13.75, 0.5, false},
    {"Escape", 53, 0x1b, kLeftPinky, 0.5, -0.5, false},
    {"ArrowLeft", 123, kLeft, kRightIndex, 12.9, 4.7, false},
    {"ArrowDown", 125, kDown, kRightMiddle, 13.9, 4.7, false},
    {"ArrowUp", 126, kUp, kRightMiddle, 13.9, 4.2, false},
    {"ArrowRight", 124, kRight, kRightRing, 14.9, 4.7, false},
    {"Home", 115, kHome, kRightIndex, 12.9, 4.7, false},
    {"End", 119, kEnd, kRightRing, 14.9, 4.7, false},
    {"PageUp", 116, kPageUp, kRightMiddle, 13.9, 4.2, false},
    {"PageDown", 121, kPageDown, kRightMiddle, 13.9, 4.7, false},
    {"Shift", 56, 0, kLeftPinky, 1.1, 3.5, true},
    {"ShiftRight", 60, 0, kRightPinky, 13.6, 3.5, true},
    {"Meta", 55, 0, kLeftThumb, 3.9, 4.5, true},
    {"MetaRight", 54, 0, kRightThumb, 10.6, 4.5, true},
    {"Alt", 58, 0, kLeftThumb, 2.6, 4.5, true},
    {"AltRight", 61, 0, kRightThumb, 11.9, 4.5, true},
    {"Control", 59, 0, kLeftPinky, 1.4, 4.5, true},
    {"ControlRight", 62, 0, kRightPinky, 12.9, 4.5, true},
    // The top row (NSF1FunctionKey...), and Insert as macOS has it: Help.
    {"F1", 122, 0xF704, kLeftPinky, 2.5, -0.5, false},
    {"F2", 120, 0xF705, kLeftRing, 3.5, -0.5, false},
    {"F3", 99, 0xF706, kLeftMiddle, 4.5, -0.5, false},
    {"F4", 118, 0xF707, kLeftIndex, 5.5, -0.5, false},
    {"F5", 96, 0xF708, kLeftIndex, 6.5, -0.5, false},
    {"F6", 97, 0xF709, kRightIndex, 7.5, -0.5, false},
    {"F7", 98, 0xF70A, kRightIndex, 8.5, -0.5, false},
    {"F8", 100, 0xF70B, kRightMiddle, 9.5, -0.5, false},
    {"F9", 101, 0xF70C, kRightRing, 10.5, -0.5, false},
    {"F10", 109, 0xF70D, kRightPinky, 11.5, -0.5, false},
    {"F11", 103, 0xF70E, kRightPinky, 12.5, -0.5, false},
    {"F12", 111, 0xF70F, kRightPinky, 13.5, -0.5, false},
    {"Insert", 114, 0xF746, kRightIndex, 12.9, 4.2, false},
};

// Option + key on the US layout: characters typed directly.
struct OptionChar {
  char16_t out;
  char16_t key;  // the key's base character
  bool shift;
};
constexpr OptionChar kOptionChars[] = {
    {u'ç', u'c', false}, {u'Ç', u'c', true},  {u'ß', u's', false},
    {u'—', u'-', true},  {u'–', u'-', false}, {u'…', u';', false},
    {u'€', u'2', true},  {u'£', u'3', false}, {u'¢', u'4', false},
    {u'©', u'g', false}, {u'®', u'r', false}, {u'™', u'2', false},
    {u'°', u'8', true},  {u'•', u'8', false}, {u'¿', u'/', true},
    {u'¡', u'1', false}, {u'«', u'\\', false}, {u'»', u'\\', true},
    {u'“', u'[', false}, {u'”', u'[', true},  {u'‘', u']', false},
    {u'’', u']', true},  {u'å', u'a', false}, {u'Å', u'a', true},
    {u'ø', u'o', false}, {u'Ø', u'o', true},  {u'æ', u'\'', false},
    {u'Æ', u'\'', true}, {u'œ', u'q', false}, {u'Œ', u'q', true},
    {u'π', u'p', false}, {u'µ', u'm', false}, {u'≠', u'=', false},
    {u'±', u'=', true},  {u'÷', u'/', false}, {u'≈', u'x', false},
    {u'∞', u'5', false}, {u'¬', u'l', false},
};

// Dead keys (Option + key, then the letter).
struct DeadKey {
  char16_t key;              // Option + this key
  std::u16string_view from;  // letters it combines with
  std::u16string_view to;    // results
};
constexpr DeadKey kDeadKeys[] = {
    {u'e', u"aeiouAEIOU", u"áéíóúÁÉÍÓÚ"},
    {u'`', u"aeiouAEIOU", u"àèìòùÀÈÌÒÙ"},
    {u'i', u"aeiouAEIOU", u"âêîôûÂÊÎÔÛ"},
    {u'u', u"aeiouyAEIOUY", u"äëïöüÿÄËÏÖÜŸ"},
    {u'n', u"anoANO", u"ãñõÃÑÕ"},
};

Key Plain(char16_t c) {
  int row;
  size_t col;
  bool shifted;
  Find(c, &row, &col, &shifted);
  return At(row, col, shifted);
}

}  // namespace

std::vector<Key> KeysForChar(char16_t c) {
  if (c == u'\n' || c == u'\r') {
    Key k;
    KeyForName("Enter", &k);
    return {k};
  }
  if (c == u'\t' || c == u' ') {
    Key k;
    KeyForName(c == u' ' ? "Space" : "Tab", &k);
    return {k};
  }
  int row;
  size_t col;
  bool shifted;
  if (Find(c, &row, &col, &shifted)) {
    return {At(row, col, shifted)};
  }
  for (const OptionChar& o : kOptionChars) {
    if (o.out == c) {
      Key k = Plain(o.key);
      k.shift = o.shift;
      k.option = true;
      k.chars = std::u16string(1, c);
      k.chars_ign = std::u16string(1, o.key);
      return {k};
    }
  }
  for (const DeadKey& d : kDeadKeys) {
    for (size_t i = 0; i < d.from.size(); ++i) {
      if (d.to[i] != c) {
        continue;
      }
      Key accent = Plain(d.key);
      accent.option = true;
      accent.dead = true;
      accent.chars = u"";  // a dead key types nothing yet
      accent.chars_ign = std::u16string(1, d.key);
      Key letter = Plain(d.from[i]);
      letter.chars = std::u16string(1, c);
      return {accent, letter};
    }
  }
  return {};
}

bool KeyForName(const std::string& name, Key* key) {
  for (const Named& n : kNamed) {
    if (name == n.name) {
      *key = Special(n.code, n.ch ? std::u16string(1, n.ch) : std::u16string(),
                     n.finger, n.x, n.y, n.modifier);
      return true;
    }
  }
  if (name.size() == 1) {
    std::vector<Key> keys = KeysForChar(static_cast<char16_t>(name[0]));
    if (keys.size() == 1) {
      *key = keys[0];
      return true;
    }
  }
  return false;
}

void FingerHome(int finger, double* x_mm, double* y_mm) {
  // a s d f, thumbs on the space bar, j k l ;
  static constexpr std::array<std::array<double, 2>, kFingers> kHomeRow = {{
      {2.25, 2.5}, {3.25, 2.5}, {4.25, 2.5}, {5.25, 2.5}, {5.6, 4.5},
      {7.8, 4.5},  {8.25, 2.5}, {9.25, 2.5}, {10.25, 2.5}, {11.25, 2.5}}};
  *x_mm = kHomeRow.at(finger)[0] * kKeyPitchMm;
  *y_mm = kHomeRow.at(finger)[1] * kKeyPitchMm;
}

}  // namespace airframe::person

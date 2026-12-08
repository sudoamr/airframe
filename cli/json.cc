#include "airside/cli/json.h"

#include <charconv>
#include <cstdint>
#include <memory>
#include <utility>

namespace airside::cli {

namespace {

constexpr int kMaxDepth = 200;

class Parser {
 public:
  explicit Parser(std::string_view text) : text_(text) {}

  std::optional<Json> ParseAll() {
    std::optional<Json> value = ParseValue(0);
    SkipSpace();
    if (!value || pos_ != text_.size()) {
      return std::nullopt;
    }
    return value;
  }

 private:
  bool AtEnd() const { return pos_ >= text_.size(); }
  char Peek() const { return AtEnd() ? '\0' : text_[pos_]; }

  void SkipSpace() {
    while (!AtEnd() && (Peek() == ' ' || Peek() == '\t' || Peek() == '\n' ||
                        Peek() == '\r')) {
      ++pos_;
    }
  }

  bool Consume(std::string_view word) {
    if (text_.substr(pos_, word.size()) != word) {
      return false;
    }
    pos_ += word.size();
    return true;
  }

  std::optional<Json> ParseValue(int depth) {
    if (depth > kMaxDepth) {
      return std::nullopt;
    }
    SkipSpace();
    switch (Peek()) {
      case '{':
        return ParseObject(depth);
      case '[':
        return ParseArray(depth);
      case '"': {
        std::optional<std::string> s = ParseString();
        if (!s) {
          return std::nullopt;
        }
        return Json::String(std::move(*s));
      }
      case 't':
        return Consume("true") ? std::optional(Json::Bool(true)) : std::nullopt;
      case 'f':
        return Consume("false") ? std::optional(Json::Bool(false))
                                : std::nullopt;
      case 'n':
        return Consume("null") ? std::optional(Json()) : std::nullopt;
      default:
        return ParseNumber();
    }
  }

  std::optional<Json> ParseObject(int depth) {
    ++pos_;  // {
    Json object = Json::Object();
    SkipSpace();
    if (Peek() == '}') {
      ++pos_;
      return object;
    }
    while (true) {
      SkipSpace();
      if (Peek() != '"') {
        return std::nullopt;
      }
      std::optional<std::string> key = ParseString();
      SkipSpace();
      if (!key || Peek() != ':') {
        return std::nullopt;
      }
      ++pos_;
      std::optional<Json> value = ParseValue(depth + 1);
      if (!value) {
        return std::nullopt;
      }
      object.Set(std::move(*key), std::move(*value));
      SkipSpace();
      if (Peek() == ',') {
        ++pos_;
      } else if (Peek() == '}') {
        ++pos_;
        return object;
      } else {
        return std::nullopt;
      }
    }
  }

  std::optional<Json> ParseArray(int depth) {
    ++pos_;  // [
    Json array = Json::Array();
    SkipSpace();
    if (Peek() == ']') {
      ++pos_;
      return array;
    }
    while (true) {
      std::optional<Json> value = ParseValue(depth + 1);
      if (!value) {
        return std::nullopt;
      }
      array.Append(std::move(*value));
      SkipSpace();
      if (Peek() == ',') {
        ++pos_;
      } else if (Peek() == ']') {
        ++pos_;
        return array;
      } else {
        return std::nullopt;
      }
    }
  }

  std::optional<Json> ParseNumber() {
    const size_t start = pos_;
    auto digits = [&] {
      const size_t from = pos_;
      while (!AtEnd() && Peek() >= '0' && Peek() <= '9') {
        ++pos_;
      }
      return pos_ > from;
    };
    if (Peek() == '-') {
      ++pos_;
    }
    if (Peek() == '0') {
      ++pos_;
    } else if (!digits()) {
      return std::nullopt;
    }
    if (Peek() == '.') {
      ++pos_;
      if (!digits()) {
        return std::nullopt;
      }
    }
    if (Peek() == 'e' || Peek() == 'E') {
      ++pos_;
      if (Peek() == '+' || Peek() == '-') {
        ++pos_;
      }
      if (!digits()) {
        return std::nullopt;
      }
    }
    return Json::Number(std::string(text_.substr(start, pos_ - start)));
  }

  std::optional<uint32_t> ParseHex4() {
    if (pos_ + 4 > text_.size()) {
      return std::nullopt;
    }
    uint32_t value = 0;
    for (int i = 0; i < 4; ++i) {
      const char c = text_[pos_++];
      value <<= 4;
      if (c >= '0' && c <= '9') {
        value |= static_cast<uint32_t>(c - '0');
      } else if (c >= 'a' && c <= 'f') {
        value |= static_cast<uint32_t>(c - 'a' + 10);
      } else if (c >= 'A' && c <= 'F') {
        value |= static_cast<uint32_t>(c - 'A' + 10);
      } else {
        return std::nullopt;
      }
    }
    return value;
  }

  static void AppendUtf8(std::string& out, uint32_t cp) {
    if (cp < 0x80) {
      out += static_cast<char>(cp);
    } else if (cp < 0x800) {
      out += static_cast<char>(0xC0 | (cp >> 6));
      out += static_cast<char>(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
      out += static_cast<char>(0xE0 | (cp >> 12));
      out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
      out += static_cast<char>(0x80 | (cp & 0x3F));
    } else {
      out += static_cast<char>(0xF0 | (cp >> 18));
      out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
      out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
      out += static_cast<char>(0x80 | (cp & 0x3F));
    }
  }

  std::optional<std::string> ParseString() {
    ++pos_;  // "
    std::string out;
    while (true) {
      if (AtEnd()) {
        return std::nullopt;
      }
      const char c = text_[pos_++];
      if (c == '"') {
        return out;
      }
      if (static_cast<unsigned char>(c) < 0x20) {
        return std::nullopt;
      }
      if (c != '\\') {
        out += c;
        continue;
      }
      if (AtEnd()) {
        return std::nullopt;
      }
      const char e = text_[pos_++];
      switch (e) {
        case '"':
        case '\\':
        case '/':
          out += e;
          break;
        case 'b':
          out += '\b';
          break;
        case 'f':
          out += '\f';
          break;
        case 'n':
          out += '\n';
          break;
        case 'r':
          out += '\r';
          break;
        case 't':
          out += '\t';
          break;
        case 'u': {
          std::optional<uint32_t> cp = ParseHex4();
          if (!cp) {
            return std::nullopt;
          }
          if (*cp >= 0xD800 && *cp <= 0xDBFF && Consume("\\u")) {
            std::optional<uint32_t> low = ParseHex4();
            if (!low || *low < 0xDC00 || *low > 0xDFFF) {
              return std::nullopt;
            }
            *cp = 0x10000 + ((*cp - 0xD800) << 10) + (*low - 0xDC00);
          } else if (*cp >= 0xD800 && *cp <= 0xDFFF) {
            *cp = 0xFFFD;  // a lone surrogate
          }
          AppendUtf8(out, *cp);
          break;
        }
        default:
          return std::nullopt;
      }
    }
  }

  std::string_view text_;
  size_t pos_ = 0;
};

void Indent(std::string& out, int depth) {
  out += '\n';
  out.append(static_cast<size_t>(depth) * 2, ' ');
}

}  // namespace

Json::Json() = default;
Json::Json(const Json&) = default;
Json::Json(Json&&) = default;
Json& Json::operator=(const Json&) = default;
Json& Json::operator=(Json&&) = default;
Json::~Json() = default;

Json Json::Bool(bool value) {
  Json json;
  json.type_ = Type::kBool;
  json.bool_ = value;
  return json;
}

Json Json::Number(std::string text) {
  Json json;
  json.type_ = Type::kNumber;
  json.text_ = std::move(text);
  return json;
}

Json Json::Number(long long value) {
  return Number(std::to_string(value));
}

Json Json::String(std::string value) {
  Json json;
  json.type_ = Type::kString;
  json.text_ = std::move(value);
  return json;
}

Json Json::Array() {
  Json json;
  json.type_ = Type::kArray;
  return json;
}

Json Json::Object() {
  Json json;
  json.type_ = Type::kObject;
  return json;
}

std::optional<Json> Json::Parse(std::string_view text) {
  return Parser(text).ParseAll();
}

double Json::number() const {
  if (type_ != Type::kNumber) {
    return 0;
  }
  double value = 0;
  std::from_chars(std::to_address(text_.cbegin()),
                  std::to_address(text_.cend()), value);
  return value;
}

void Json::Append(Json value) {
  items_.push_back(std::move(value));
}

const Json* Json::Find(std::string_view key) const {
  for (size_t i = 0; i < keys_.size(); ++i) {
    if (keys_[i] == key) {
      return &items_[i];
    }
  }
  return nullptr;
}

Json* Json::Find(std::string_view key) {
  return const_cast<Json*>(std::as_const(*this).Find(key));
}

std::string Json::FindString(std::string_view key) const {
  const Json* value = Find(key);
  return value && value->is_string() ? value->text() : std::string();
}

Json& Json::Set(std::string key, Json value) {
  if (Json* old = Find(key)) {
    *old = std::move(value);
    return *old;
  }
  keys_.push_back(std::move(key));
  items_.push_back(std::move(value));
  return items_.back();
}

std::string Json::Write(bool pretty) const {
  std::string out;
  WriteTo(out, pretty, 0);
  return out;
}

void Json::WriteTo(std::string& out, bool pretty, int depth) const {
  switch (type_) {
    case Type::kNull:
      out += "null";
      return;
    case Type::kBool:
      out += bool_ ? "true" : "false";
      return;
    case Type::kNumber:
      out += text_;
      return;
    case Type::kString:
      out += Quote(text_);
      return;
    case Type::kArray:
    case Type::kObject: {
      const bool object = type_ == Type::kObject;
      out += object ? '{' : '[';
      if (items_.empty()) {
        out += object ? '}' : ']';
        return;
      }
      for (size_t i = 0; i < items_.size(); ++i) {
        if (i > 0) {
          out += ',';
        }
        if (pretty) {
          Indent(out, depth + 1);
        }
        if (object) {
          out += Quote(keys_[i]);
          out += pretty ? ": " : ":";
        }
        items_[i].WriteTo(out, pretty, depth + 1);
      }
      if (pretty) {
        Indent(out, depth);
      }
      out += object ? '}' : ']';
      return;
    }
  }
}

std::string Quote(std::string_view value) {
  constexpr std::string_view kHex = "0123456789abcdef";
  std::string out = "\"";
  for (const char c : value) {
    switch (c) {
      case '"':
        out += "\\\"";
        break;
      case '\\':
        out += "\\\\";
        break;
      case '\n':
        out += "\\n";
        break;
      case '\r':
        out += "\\r";
        break;
      case '\t':
        out += "\\t";
        break;
      default:
        if (static_cast<unsigned char>(c) < 0x20) {
          const auto u = static_cast<unsigned char>(c);
          out += "\\u00";
          out += kHex[u >> 4];
          out += kHex[u & 0xF];
        } else {
          out += c;
        }
    }
  }
  out += '"';
  return out;
}

}  // namespace airside::cli

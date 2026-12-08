#ifndef AIRSIDE_CLI_JSON_H_
#define AIRSIDE_CLI_JSON_H_

// A small JSON value for the airside command (cli/main.cc), which must not
// link //base (base::Value lives in the framework). Objects keep their keys'
// order; numbers keep their text, so they go back out as they came in.

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace airside::cli {

class Json {
 public:
  enum class Type { kNull, kBool, kNumber, kString, kArray, kObject };

  Json();
  Json(const Json&);
  Json(Json&&);
  Json& operator=(const Json&);
  Json& operator=(Json&&);
  ~Json();

  static Json Bool(bool value);
  // `text` must be a JSON number.
  static Json Number(std::string text);
  static Json Number(long long value);
  static Json String(std::string value);
  static Json Array();
  static Json Object();

  // Strict JSON (RFC 8259); nullopt if it isn't.
  static std::optional<Json> Parse(std::string_view text);

  Type type() const { return type_; }
  bool is_null() const { return type_ == Type::kNull; }
  bool is_string() const { return type_ == Type::kString; }
  bool is_object() const { return type_ == Type::kObject; }
  bool is_array() const { return type_ == Type::kArray; }

  bool boolean() const { return bool_; }
  // A string's value, or a number's text.
  const std::string& text() const { return text_; }
  double number() const;

  const std::vector<Json>& items() const { return items_; }
  void Append(Json value);

  const std::vector<std::string>& keys() const { return keys_; }
  // nullptr if absent (or not an object).
  const Json* Find(std::string_view key) const;
  Json* Find(std::string_view key);
  // The string at `key`, or "" if absent or not a string.
  std::string FindString(std::string_view key) const;
  // Sets `key`, replacing its value if it was there.
  Json& Set(std::string key, Json value);

  // Compact, or indented by two spaces as jq prints.
  std::string Write(bool pretty = false) const;

 private:
  void WriteTo(std::string& out, bool pretty, int depth) const;

  Type type_ = Type::kNull;
  bool bool_ = false;
  std::string text_;
  std::vector<Json> items_;      // an array's items, or an object's values
  std::vector<std::string> keys_;  // an object's keys, beside items_
};

// `value` as a JSON string, quotes included.
std::string Quote(std::string_view value);

}  // namespace airside::cli

#endif  // AIRSIDE_CLI_JSON_H_

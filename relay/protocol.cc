#include "airside/relay/protocol.h"

#include "airside/relay/crypto.h"

namespace airside::relay {

Token NewToken() {
  Token token;
  token.id = Hex(RandomBytes(6));
  token.secret = RandomBytes(32);
  return token;
}

std::string FormatToken(const Token& token) {
  return "ar1." + token.id + "." + Base64Url(token.secret);
}

std::optional<Token> ParseToken(std::string_view text) {
  while (!text.empty() && (text.back() == '\n' || text.back() == ' ' ||
                           text.back() == '\r')) {
    text.remove_suffix(1);
  }
  while (!text.empty() && text.front() == ' ') {
    text.remove_prefix(1);
  }
  if (!text.starts_with("ar1.")) {
    return std::nullopt;
  }
  text.remove_prefix(4);
  const size_t dot = text.find('.');
  if (dot != 12) {
    return std::nullopt;
  }
  Token token;
  token.id = std::string(text.substr(0, dot));
  if (!FromHex(token.id)) {
    return std::nullopt;
  }
  std::optional<std::string> secret = FromBase64Url(text.substr(dot + 1));
  if (!secret || secret->size() != 32) {
    return std::nullopt;
  }
  token.secret = std::move(*secret);
  return token;
}

std::string RelayProof(const std::string& secret,
                       std::string_view mac_nonce,
                       std::string_view relay_nonce) {
  return std::string(AsText(
      Hmac(secret, {"airside-relay 1 relay", mac_nonce, relay_nonce})));
}

std::string MacProof(const std::string& secret,
                     std::string_view mac_nonce,
                     std::string_view relay_nonce,
                     std::string_view hostnames) {
  return std::string(AsText(Hmac(
      secret, {"airside-relay 1 mac", mac_nonce, relay_nonce, hostnames})));
}

Keys SessionKeys(const std::string& secret,
                 std::string_view mac_nonce,
                 std::string_view relay_nonce) {
  Keys keys;
  keys.mac_to_relay = std::string(AsText(
      Hmac(secret, {"airside-relay 1 mac to relay", mac_nonce, relay_nonce})));
  keys.relay_to_mac = std::string(AsText(
      Hmac(secret, {"airside-relay 1 relay to mac", mac_nonce, relay_nonce})));
  return keys;
}

std::vector<std::string> Words(std::string_view line) {
  std::vector<std::string> words;
  size_t at = 0;
  while (at < line.size()) {
    const size_t space = line.find(' ', at);
    const size_t end = space == std::string_view::npos ? line.size() : space;
    if (end > at) {
      words.emplace_back(line.substr(at, end - at));
    }
    at = end + 1;
  }
  return words;
}

std::string NormalizeHost(std::string_view host) {
  if (!host.empty() && host.back() == '.') {
    host.remove_suffix(1);
  }
  if (host.empty() || host.size() > 253) {
    return std::string();
  }
  std::string out;
  for (const char c : host) {
    if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' ||
        c == '.') {
      out.push_back(c);
    } else if (c >= 'A' && c <= 'Z') {
      out.push_back(static_cast<char>(c - 'A' + 'a'));
    } else {
      return std::string();
    }
  }
  return out;
}

void AppendU32(std::string& out, uint32_t value) {
  for (int shift = 24; shift >= 0; shift -= 8) {
    out.push_back(static_cast<char>((value >> shift) & 0xff));
  }
}

uint32_t ReadU32(std::string_view bytes, size_t at) {
  uint32_t value = 0;
  for (size_t i = 0; i < 4; ++i) {
    value = value << 8 | static_cast<uint8_t>(bytes[at + i]);
  }
  return value;
}

FrameCoder::FrameCoder(std::string key) : key_(std::move(key)) {}

std::string FrameCoder::Tag(std::string_view header,
                            std::string_view payload) {
  std::string counter;
  AppendU32(counter, static_cast<uint32_t>(counter_ >> 32));
  AppendU32(counter, static_cast<uint32_t>(counter_));
  ++counter_;
  return std::string(
      AsText(Hmac(key_, {counter, header, payload})).substr(0, kMacSize));
}

void FrameCoder::Encode(uint8_t type,
                        uint32_t stream,
                        std::string_view payload,
                        std::string& out) {
  std::string header;
  header.push_back(static_cast<char>(type));
  header.append(3, '\0');
  AppendU32(header, stream);
  AppendU32(header, static_cast<uint32_t>(payload.size()));
  out += header;
  out += payload;
  out += Tag(header, payload);
}

FrameCoder::Result FrameCoder::Decode(std::string& in, Frame& frame) {
  if (in.size() < kHeaderSize) {
    return Result::kNeedMore;
  }
  const uint32_t length = ReadU32(in, 8);
  if (length > kMaxPayload + 64) {
    return Result::kBad;
  }
  const size_t total = kHeaderSize + length + kMacSize;
  if (in.size() < total) {
    return Result::kNeedMore;
  }
  const std::string_view all(in);
  const std::string_view header = all.substr(0, kHeaderSize);
  const std::string_view payload = all.substr(kHeaderSize, length);
  if (!SameBytes(Tag(header, payload),
                 all.substr(kHeaderSize + length, kMacSize))) {
    return Result::kBad;
  }
  frame.type = static_cast<uint8_t>(in[0]);
  frame.stream = ReadU32(in, 4);
  frame.payload = std::string(payload);
  in.erase(0, total);
  return Result::kFrame;
}

}  // namespace airside::relay

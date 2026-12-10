#include "airside/relay/websocket.h"

#include <array>

#include "airside/relay/crypto.h"

namespace airside::relay {

namespace {

constexpr char kGuid[] = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
constexpr std::string_view kBase64 =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

constexpr uint8_t kContinuation = 0x0;
constexpr uint8_t kText = 0x1;
constexpr uint8_t kBinary = 0x2;
constexpr uint8_t kClose = 0x8;
constexpr uint8_t kPing = 0x9;
constexpr uint8_t kPong = 0xA;

char Lower(char c) {
  return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
}

bool SameName(std::string_view a, std::string_view b) {
  if (a.size() != b.size()) {
    return false;
  }
  for (size_t i = 0; i < a.size(); ++i) {
    if (Lower(a[i]) != Lower(b[i])) {
      return false;
    }
  }
  return true;
}

constexpr uint32_t Rotl(uint32_t x, int n) {
  return (x << n) | (x >> (32 - n));
}

// SHA-1, for Sec-WebSocket-Accept alone (the RFC fixes it).
std::string Sha1(std::string_view data) {
  std::array<uint32_t, 5> h = {0x67452301, 0xEFCDAB89, 0x98BADCFE,
                               0x10325476, 0xC3D2E1F0};
  std::string message(data);
  const uint64_t bits = static_cast<uint64_t>(data.size()) * 8;
  message.push_back(static_cast<char>(0x80));
  while (message.size() % 64 != 56) {
    message.push_back('\0');
  }
  for (int i = 7; i >= 0; --i) {
    message.push_back(static_cast<char>((bits >> (i * 8)) & 0xff));
  }
  for (size_t block = 0; block < message.size(); block += 64) {
    std::array<uint32_t, 80> w = {};
    for (size_t i = 0; i < 16; ++i) {
      const size_t at = block + i * 4;
      w[i] = static_cast<uint32_t>(static_cast<uint8_t>(message[at])) << 24 |
             static_cast<uint32_t>(static_cast<uint8_t>(message[at + 1])) << 16 |
             static_cast<uint32_t>(static_cast<uint8_t>(message[at + 2])) << 8 |
             static_cast<uint32_t>(static_cast<uint8_t>(message[at + 3]));
    }
    for (size_t i = 16; i < 80; ++i) {
      w[i] = Rotl(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    }
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
    for (size_t i = 0; i < 80; ++i) {
      uint32_t f = 0;
      uint32_t k = 0;
      if (i < 20) {
        f = (b & c) | (~b & d);
        k = 0x5A827999;
      } else if (i < 40) {
        f = b ^ c ^ d;
        k = 0x6ED9EBA1;
      } else if (i < 60) {
        f = (b & c) | (b & d) | (c & d);
        k = 0x8F1BBCDC;
      } else {
        f = b ^ c ^ d;
        k = 0xCA62C1D6;
      }
      const uint32_t t = Rotl(a, 5) + f + e + k + w[i];
      e = d;
      d = c;
      c = Rotl(b, 30);
      b = a;
      a = t;
    }
    h[0] += a;
    h[1] += b;
    h[2] += c;
    h[3] += d;
    h[4] += e;
  }
  std::string out;
  for (const uint32_t word : h) {
    for (int i = 3; i >= 0; --i) {
      out.push_back(static_cast<char>((word >> (i * 8)) & 0xff));
    }
  }
  return out;
}

// RFC 4648 base64, with padding.
std::string Base64(std::string_view bytes) {
  std::string out;
  size_t i = 0;
  for (; i + 2 < bytes.size(); i += 3) {
    const uint32_t v = static_cast<uint32_t>(static_cast<uint8_t>(bytes[i])) << 16 |
                       static_cast<uint32_t>(static_cast<uint8_t>(bytes[i + 1])) << 8 |
                       static_cast<uint8_t>(bytes[i + 2]);
    out.push_back(kBase64[v >> 18 & 63]);
    out.push_back(kBase64[v >> 12 & 63]);
    out.push_back(kBase64[v >> 6 & 63]);
    out.push_back(kBase64[v & 63]);
  }
  if (i < bytes.size()) {
    uint32_t v = static_cast<uint32_t>(static_cast<uint8_t>(bytes[i])) << 16;
    if (i + 1 < bytes.size()) {
      v |= static_cast<uint32_t>(static_cast<uint8_t>(bytes[i + 1])) << 8;
    }
    out.push_back(kBase64[v >> 18 & 63]);
    out.push_back(kBase64[v >> 12 & 63]);
    out.push_back(i + 1 < bytes.size() ? kBase64[v >> 6 & 63] : '=');
    out.push_back('=');
  }
  return out;
}

}  // namespace

std::optional<std::string> HttpHeader(std::string_view head,
                                      std::string_view name) {
  size_t at = head.find("\r\n");
  while (at != std::string_view::npos) {
    const size_t next = head.find("\r\n", at + 2);
    const std::string_view line = head.substr(
        at + 2,
        next == std::string_view::npos ? std::string_view::npos : next - at - 2);
    const size_t colon = line.find(':');
    if (colon != std::string_view::npos &&
        SameName(line.substr(0, colon), name)) {
      std::string_view value = line.substr(colon + 1);
      while (!value.empty() && (value.front() == ' ' || value.front() == '\t')) {
        value.remove_prefix(1);
      }
      while (!value.empty() && (value.back() == ' ' || value.back() == '\t')) {
        value.remove_suffix(1);
      }
      return std::string(value);
    }
    at = next;
  }
  return std::nullopt;
}

std::string NewWebSocketKey() {
  return Base64(RandomBytes(16));
}

std::string WebSocketAccept(std::string_view key) {
  return Base64(Sha1(std::string(key) + kGuid));
}

std::string WebSocketRequest(std::string_view host,
                             std::string_view path,
                             std::string_view key) {
  return "GET " + std::string(path) + " HTTP/1.1\r\nHost: " +
         std::string(host) +
         "\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
         "Sec-WebSocket-Version: 13\r\nSec-WebSocket-Key: " +
         std::string(key) + "\r\nUser-Agent: airside-relay-tunnel/1\r\n\r\n";
}

WebSocketCodec::WebSocketCodec(bool client) : client_(client) {
  const std::string seed = RandomBytes(8);
  for (const char c : seed) {
    mask_state_ = mask_state_ << 8 | static_cast<uint8_t>(c);
  }
  mask_state_ |= 1;
}

uint32_t WebSocketCodec::NextMask() {
  // xorshift64*: masks are only there so a proxy's cache can't be fooled
  // by what a page sends; they need no more than this.
  mask_state_ ^= mask_state_ >> 12;
  mask_state_ ^= mask_state_ << 25;
  mask_state_ ^= mask_state_ >> 27;
  return static_cast<uint32_t>((mask_state_ * 0x2545F4914F6CDD1Dull) >> 32);
}

void WebSocketCodec::Encode(std::string_view payload, std::string& out) {
  Frame(kBinary, payload, out);
}

void WebSocketCodec::Frame(uint8_t opcode,
                           std::string_view payload,
                           std::string& out) {
  out.push_back(static_cast<char>(0x80 | opcode));
  const uint8_t masked = client_ ? 0x80 : 0;
  const uint64_t size = payload.size();
  if (size < 126) {
    out.push_back(static_cast<char>(masked | size));
  } else if (size <= 0xffff) {
    out.push_back(static_cast<char>(masked | 126));
    out.push_back(static_cast<char>(size >> 8));
    out.push_back(static_cast<char>(size & 0xff));
  } else {
    out.push_back(static_cast<char>(masked | 127));
    for (int i = 7; i >= 0; --i) {
      out.push_back(static_cast<char>((size >> (i * 8)) & 0xff));
    }
  }
  if (!client_) {
    out.append(payload);
    return;
  }
  const uint32_t mask_word = NextMask();
  const std::array<char, 4> mask = {static_cast<char>(mask_word >> 24),
                                    static_cast<char>(mask_word >> 16),
                                    static_cast<char>(mask_word >> 8),
                                    static_cast<char>(mask_word)};
  out.append(mask.begin(), mask.end());
  const size_t start = out.size();
  out.append(payload);
  for (size_t i = 0; i < payload.size(); ++i) {
    out[start + i] = static_cast<char>(out[start + i] ^ mask[i % 4]);
  }
}

WebSocketCodec::Result WebSocketCodec::Decode(std::string_view input,
                                              std::string& data,
                                              std::string& reply) {
  buffer_.append(input);
  size_t at = 0;
  Result result = Result::kOk;
  while (result == Result::kOk) {
    const std::string_view b = std::string_view(buffer_).substr(at);
    if (b.size() < 2) {
      break;
    }
    const uint8_t first = static_cast<uint8_t>(b[0]);
    const uint8_t second = static_cast<uint8_t>(b[1]);
    const uint8_t opcode = first & 0x0f;
    const bool masked = second & 0x80;
    uint64_t size = second & 0x7f;
    size_t header = 2;
    if (size == 126) {
      if (b.size() < 4) {
        break;
      }
      size = static_cast<uint64_t>(static_cast<uint8_t>(b[2])) << 8 |
             static_cast<uint8_t>(b[3]);
      header = 4;
    } else if (size == 127) {
      if (b.size() < 10) {
        break;
      }
      size = 0;
      for (size_t i = 2; i < 10; ++i) {
        size = size << 8 | static_cast<uint8_t>(b[i]);
      }
      header = 10;
    }
    if ((first & 0x70) != 0 || size > kMaxMessage ||
        // A server takes only masked frames; a client only unmasked ones.
        masked == client_) {
      result = Result::kBad;
      break;
    }
    std::array<uint8_t, 4> mask = {};
    if (masked) {
      if (b.size() < header + 4) {
        break;
      }
      for (size_t i = 0; i < 4; ++i) {
        mask[i] = static_cast<uint8_t>(b[header + i]);
      }
      header += 4;
    }
    if (b.size() < header + size) {
      break;
    }
    std::string payload(b.substr(header, static_cast<size_t>(size)));
    if (masked) {
      for (size_t i = 0; i < payload.size(); ++i) {
        payload[i] = static_cast<char>(payload[i] ^ mask[i % 4]);
      }
    }
    at += header + static_cast<size_t>(size);
    switch (opcode) {
      case kContinuation:
      case kText:
      case kBinary:
        data += payload;
        break;
      case kPing:
        Frame(kPong, payload, reply);
        break;
      case kPong:
        break;
      case kClose:
        Frame(kClose, std::string_view(payload).substr(0, 2), reply);
        result = Result::kClosed;
        break;
      default:
        result = Result::kBad;
        break;
    }
  }
  buffer_.erase(0, at);
  return result;
}

}  // namespace airside::relay

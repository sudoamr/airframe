// airside-view: a tab in the terminal (docs/terminal.md).
//
//   airside-view --socket <server.sock> <tab id>
//
// Streams the tab over the server's WebSocket (/stream, server/tab_stream.h) and
// draws it with the kitty graphics protocol: the whole frame once, then
// only the rectangles that changed. The terminal's mouse and keyboard reach
// the page as the person's (the kitty keyboard protocol and SGR-pixel mouse
// where the terminal has them). One text row on top is the browser's bar:
// back, forward, reload, the address (click or Ctrl+L to edit), who has the
// page, and the page's dialogs and permission prompts to answer.

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <termios.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "base/base64.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/rand_util.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_util.h"
#include "base/strings/stringprintf.h"
#include "base/strings/utf_string_conversions.h"
#include "base/values.h"
#include "airside/cli/flags.h"
#include "airside/view/bar.h"
#include "third_party/skia/include/core/SkBitmap.h"
#include "ui/gfx/codec/jpeg_codec.h"
#include "airside/view/terminal_input.h"
#include "url/gurl.h"
#include "third_party/zlib/zlib.h"

namespace airside::view {

namespace {

// The self-pipe for signals (written from the handler).
int g_signal_fd = -1;

void OnSignal(int sig) {
  const char c = static_cast<char>(sig);
  [[maybe_unused]] ssize_t n = write(g_signal_fd, &c, 1);
}

constexpr int kPageImage = 1;
constexpr int kHandImage = 2;
constexpr int kBarImage = 3;
// One wheel step from the terminal, in page pixels (a mouse wheel's notch
// scrolls about this much in Chrome).
constexpr int kWheelStep = 50;
constexpr int kChunk = 4096;  // kitty: base64 payload per escape

bool WriteAll(int fd, std::string_view data) {
  while (!data.empty()) {
    const ssize_t n = write(fd, data.data(), data.size());
    if (n < 0) {
      if (errno == EINTR || errno == EAGAIN) {
        continue;
      }
      return false;
    }
    data.remove_prefix(static_cast<size_t>(n));
  }
  return true;
}

uint32_t U32(std::string_view s, size_t at) {
  uint32_t v = 0;
  for (size_t i = 0; i < 4; ++i) {
    v |= static_cast<uint32_t>(static_cast<unsigned char>(s[at + i])) << (8 * i);
  }
  return v;
}

std::string Json(const base::DictValue& dict) {
  return base::WriteJson(base::Value(dict.Clone())).value_or("{}");
}

class Viewer {
 public:
  Viewer(std::string socket_path, std::string tab, double scale, int jpeg, int window)
      : socket_path_(std::move(socket_path)),
        tab_(std::move(tab)),
        forced_scale_(scale),
        jpeg_(jpeg),
        window_(window) {}

  int Run() {
    if (!Connect()) {
      return 1;
    }
    if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO)) {
      fprintf(stderr, "airside-view: needs a terminal\n");
      return 1;
    }
    SetUpTerminal();
    Loop();
    RestoreTerminal();
    if (!error_.empty()) {
      fprintf(stderr, "airside-view: %s\n", error_.c_str());
      return 1;
    }
    return 0;
  }

 private:
  // ---- The server's WebSocket -------------------------------------------

  bool Connect() {
    sock_ = socket(AF_UNIX, SOCK_STREAM, 0);
    sockaddr_un addr = {};
    addr.sun_family = AF_UNIX;
    if (socket_path_.size() >= sizeof(addr.sun_path)) {
      fprintf(stderr, "airside-view: socket path too long\n");
      return false;
    }
    socket_path_.copy(addr.sun_path, socket_path_.size());
    if (connect(sock_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
      fprintf(stderr, "airside-view: can't reach the server at %s\n", socket_path_.c_str());
      return false;
    }
    const std::string key = base::Base64Encode(base::RandBytesAsVector(16));
    const std::string request = base::StringPrintf(
        "GET /stream?tab=%s HTTP/1.1\r\nHost: localhost\r\nUpgrade: websocket\r\n"
        "Connection: Upgrade\r\nSec-WebSocket-Key: %s\r\nSec-WebSocket-Version: 13\r\n\r\n",
        tab_.c_str(), key.c_str());
    if (!WriteAll(sock_, request)) {
      return false;
    }
    std::string response;
    char buf[4096];
    while (response.find("\r\n\r\n") == std::string::npos) {
      const ssize_t n = read(sock_, buf, sizeof(buf));
      if (n <= 0) {
        fprintf(stderr, "airside-view: no tab %s\n", tab_.c_str());
        return false;
      }
      response.append(buf, static_cast<size_t>(n));
    }
    if (response.find(" 101 ") == std::string::npos) {
      fprintf(stderr, "airside-view: no tab %s\n", tab_.c_str());
      return false;
    }
    in_ = response.substr(response.find("\r\n\r\n") + 4);
    // How frames should come: JPEG and a few in flight over a network.
    // Who it is: a client of its own, which owns the tab once the person
    // uses it here (docs/api.md, "Who has the page").
    std::array<char, 256> host = {};
    if (gethostname(host.data(), host.size() - 1) != 0) {
      host[0] = 0;
    }
    Send(base::DictValue()
             .Set("t", "hello")
             .Set("jpeg", jpeg_)
             .Set("window", window_)
             .Set("kind", "view")
             .Set("name", "airside view")
             .Set("host", std::string(host.data())));
    return true;
  }

  void Send(const base::DictValue& message) { SendFrame(0x1, Json(message)); }

  void SendFrame(uint8_t opcode, std::string_view payload) {
    std::string frame;
    frame.push_back(static_cast<char>(0x80 | opcode));
    if (payload.size() < 126) {
      frame.push_back(static_cast<char>(0x80 | payload.size()));
    } else if (payload.size() < 65536) {
      frame.push_back(static_cast<char>(0x80 | 126));
      frame.push_back(static_cast<char>(payload.size() >> 8));
      frame.push_back(static_cast<char>(payload.size() & 0xff));
    } else {
      frame.push_back(static_cast<char>(0x80 | 127));
      for (int i = 7; i >= 0; --i) {
        frame.push_back(static_cast<char>((static_cast<uint64_t>(payload.size()) >> (8 * i)) & 0xff));
      }
    }
    const std::vector<uint8_t> mask = base::RandBytesAsVector(4);
    for (uint8_t m : mask) {
      frame.push_back(static_cast<char>(m));
    }
    for (size_t i = 0; i < payload.size(); ++i) {
      frame.push_back(static_cast<char>(payload[i] ^ mask[i % 4]));
    }
    WriteAll(sock_, frame);
  }

  // Parses what arrived; false when the server closed.
  bool ReadSocket() {
    char buf[65536];
    const ssize_t n = read(sock_, buf, sizeof(buf));
    if (n <= 0) {
      return false;
    }
    in_.append(buf, static_cast<size_t>(n));
    while (true) {
      const std::string_view rest = std::string_view(in_).substr(in_pos_);
      if (rest.size() < 2) {
        break;
      }
      const uint8_t b0 = static_cast<uint8_t>(rest[0]);
      const uint8_t b1 = static_cast<uint8_t>(rest[1]);
      uint64_t len = b1 & 0x7f;
      size_t pos = 2;
      if (len == 126) {
        if (rest.size() < 4) {
          break;
        }
        len = (static_cast<uint64_t>(static_cast<uint8_t>(rest[2])) << 8) |
              static_cast<uint8_t>(rest[3]);
        pos = 4;
      } else if (len == 127) {
        if (rest.size() < 10) {
          break;
        }
        len = 0;
        for (size_t i = 0; i < 8; ++i) {
          len = (len << 8) | static_cast<uint8_t>(rest[2 + i]);
        }
        pos = 10;
      }
      if (b1 & 0x80) {
        pos += 4;  // servers don't mask, but skip it if one does
      }
      if (rest.size() < pos + len) {
        break;
      }
      const std::string_view payload = rest.substr(pos, len);
      const uint8_t opcode = b0 & 0x0f;
      if (opcode == 0x8) {
        return false;
      }
      if (opcode == 0x9) {
        SendFrame(0xA, payload);
      } else if (opcode <= 0x2) {
        message_.append(payload);
        if (b0 & 0x80) {
          OnMessage(message_);
          message_.clear();
        }
      }
      in_pos_ += pos + len;
    }
    if (in_pos_ > 0 && (in_pos_ == in_.size() || in_pos_ > (1 << 20))) {
      in_.erase(0, in_pos_);
      in_pos_ = 0;
    }
    return true;
  }

  void OnMessage(std::string_view message) {
    if (message.empty()) {
      return;
    }
    const char type = message[0];
    const std::string_view body = message.substr(1);
    if (type == 'F' || type == 'J') {
      OnFrame(body, type == 'J');
      return;
    }
    std::optional<base::DictValue> json = base::JSONReader::ReadDict(body, base::JSON_PARSE_RFC);
    if (!json) {
      return;
    }
    if (type == 'S') {
      state_ = std::move(*json);
      OnState();
    } else if (type == 'H') {
      hand_x_ = json->FindDouble("x").value_or(0);
      hand_y_ = json->FindDouble("y").value_or(0);
      have_hand_ = true;
      DrawHand();
      Flush();
    } else if (type == 'C') {
      const std::string* cursor = json->FindString("cursor");
      page_cursor_ = cursor ? *cursor : "default";
      UpdatePointer();
      Flush();
    } else if (type == 'R') {
      if (const base::DictValue* err = json->FindDict("error")) {
        const std::string* m = err->FindString("message");
        notice_ = m ? *m : "error";
        UpdateBar();
        Flush();
      }
    }
  }

  // The terminal's pointer: the page's cursor over the page, the arrow over
  // the bar (OSC 22, the pointer shape protocol of kitty, Ghostty, WezTerm).
  void UpdatePointer() {
    const std::string shape = over_page_ ? page_cursor_ : std::string("default");
    if (shape != pointer_shape_) {
      pointer_shape_ = shape;
      out_ += "\x1b]22;" + shape + "\x1b\\";
    }
  }

  // ---- The page ---------------------------------------------------------

  void OnFrame(std::string_view body, bool jpeg) {
    if (body.size() < 24) {
      return;
    }
    const uint32_t fw = U32(body, 0);
    const uint32_t fh = U32(body, 4);
    const uint32_t x = U32(body, 8);
    const uint32_t y = U32(body, 12);
    const uint32_t w = U32(body, 16);
    const uint32_t h = U32(body, 20);
    // The frame arrived: the server may send the next one now (the
    // drawing below is local).
    Send(base::DictValue().Set("t", "ack"));
    std::string_view pixels = body.substr(24);
    std::string decoded;
    if (jpeg) {
      SkBitmap bitmap = gfx::JPEGCodec::Decode(base::as_byte_span(pixels));
      if (bitmap.width() != static_cast<int>(w) || bitmap.height() != static_cast<int>(h)) {
        return;
      }
      decoded.resize(static_cast<size_t>(w) * h * 4);
      bitmap.readPixels(SkImageInfo::Make(w, h, kBGRA_8888_SkColorType, kOpaque_SkAlphaType),
                        decoded.data(), static_cast<size_t>(w) * 4, 0, 0);
      pixels = decoded;
    }
    if (pixels.size() < static_cast<size_t>(w) * h * 4) {
      return;
    }
    // BGRA -> RGB: pages are opaque, so a quarter less to send.
    const size_t count = static_cast<size_t>(w) * h;
    rgba_.resize(count * 3);
    for (size_t i = 0; i < count; ++i) {
      rgba_[i * 3] = pixels[i * 4 + 2];
      rgba_[i * 3 + 1] = pixels[i * 4 + 1];
      rgba_[i * 3 + 2] = pixels[i * 4];
    }
    const bool whole = x == 0 && y == 0 && w == fw && h == fh;
    if (fw != image_w_ || fh != image_h_ || !image_shown_) {
      if (!whole) {
        return;  // wait for the whole frame of the new size
      }
      image_w_ = fw;
      image_h_ = fh;
      image_shown_ = true;
      FitImage();
      out_ += base::StringPrintf("\x1b[%d;1H", PageRow() + 1);
      Transmit(base::StringPrintf("a=T,f=24,s=%u,v=%u,i=%d,p=1,c=%d,r=%d,Y=%d,C=1,q=2", fw,
                                  fh, kPageImage, disp_cols_, disp_rows_, PageOffset()),
               rgba_);
    } else {
      Transmit(base::StringPrintf("a=f,f=24,i=%d,r=1,X=1,x=%u,y=%u,s=%u,v=%u,q=2", kPageImage,
                                  x, y, w, h),
               rgba_);
    }
    Flush();
  }

  // One kitty graphics command with `data` zlib'd and base64'd, chunked.
  void Transmit(const std::string& keys, const std::string& data) {
    uLongf size = compressBound(data.size());
    std::string packed(size, '\0');
    compress2(reinterpret_cast<Bytef*>(packed.data()), &size,
              reinterpret_cast<const Bytef*>(data.data()), data.size(), 1);
    packed.resize(size);
    const std::string b64 = base::Base64Encode(base::as_byte_span(packed));
    for (size_t at = 0; at < b64.size() || at == 0; at += kChunk) {
      const bool more = at + kChunk < b64.size();
      out_ += "\x1b_G";
      if (at == 0) {
        out_ += keys + ",o=z,t=d,";
      }
      out_ += more ? "m=1;" : "m=0;";
      out_ += std::string_view(b64).substr(at, kChunk);
      out_ += "\x1b\\";
      if (b64.empty()) {
        break;
      }
    }
  }

  // ---- State, bar and hand ----------------------------------------------

  std::string StateString(const char* key) const {
    const std::string* s = state_.FindString(key);
    return s ? *s : std::string();
  }

  bool AgentHasPage() const { return StateString("control") == "agent"; }

  void OnState() {
    if (const base::DictValue* v = state_.FindDict("viewport")) {
      viewport_w_ = v->FindInt("w").value_or(0);
      viewport_h_ = v->FindInt("h").value_or(0);
    }
    if (!AgentHasPage()) {
      HideHand();
    }
    // The terminal's padding around the grid can't be drawn into, but a
    // terminal paints it in its background color (Ghostty's
    // window-padding-color): make that the page's (OSC 11).
    const std::string background = StateString("background");
    if (background.size() == 7 && background[0] == '#' && background != background_) {
      background_ = background;
      out_ += base::StringPrintf("\x1b]11;rgb:%s/%s/%s\x1b\\", background.substr(1, 2).c_str(),
                                 background.substr(3, 2).c_str(), background.substr(5, 2).c_str());
    }
    const base::DictValue* dialog = state_.FindDict("dialog");
    if (dialog && !had_dialog_) {
      const std::string* def = dialog->FindString("default");
      prompt_text_ = def ? *def : std::string();
    }
    had_dialog_ = dialog != nullptr;
    UpdateBar();
    Flush();
  }

  void DrawHand() {
    if (!AgentHasPage() || !have_hand_ || viewport_w_ <= 0 || viewport_h_ <= 0) {
      HideHand();
      return;
    }
    if (!hand_sent_) {
      SendHandImage();
    }
    const double px = hand_x_ * DispWidth() / viewport_w_;
    const double py = BarPx() + hand_y_ * DispHeight() / viewport_h_;
    const int col = static_cast<int>(px / cell_w_);
    const int row = static_cast<int>(py / cell_h_);
    out_ += base::StringPrintf("\x1b""7\x1b[%d;%dH\x1b_Ga=p,i=%d,p=1,X=%d,Y=%d,z=1,C=1,q=2\x1b\\\x1b""8",
                               row + 1, col + 1, kHandImage,
                               static_cast<int>(px) - col * cell_w_,
                               static_cast<int>(py) - row * cell_h_);
    hand_placed_ = true;
  }

  void HideHand() {
    if (hand_placed_) {
      out_ += base::StringPrintf("\x1b_Ga=d,d=i,i=%d,p=1,q=2\x1b\\", kHandImage);
      hand_placed_ = false;
    }
  }

  // The agent's pointer: an arrow, white with a dark edge.
  void SendHandImage() {
    const int k = cell_h_ >= 28 ? 2 : 1;
    static constexpr std::array<const char*, 17> kArrow = {
        "X", "XX", "X.X", "X..X", "X...X", "X....X", "X.....X", "X......X",
        "X.......X", "X........X", "X.....XXXXX", "X..X..X", "X.X X..X", "XX  X..X",
        "X    X..X", "     X..X", "      XX",
    };
    const int w = 11 * k;
    const int h = 17 * k;
    std::string img(static_cast<size_t>(w * h * 4), '\0');
    for (int y = 0; y < h; ++y) {
      const std::string_view row = kArrow[y / k];
      for (int x = 0; x < w; ++x) {
        const size_t i = static_cast<size_t>((y * w + x) * 4);
        const char c = static_cast<size_t>(x / k) < row.size() ? row[x / k] : ' ';
        if (c == 'X' || c == '.') {
          const char v = c == 'X' ? 0x10 : static_cast<char>(0xff);
          img[i] = img[i + 1] = img[i + 2] = v;
          img[i + 3] = static_cast<char>(0xff);
        }
      }
    }
    Transmit(base::StringPrintf("a=t,f=32,s=%d,v=%d,i=%d,q=2", w, h, kHandImage), img);
    hand_sent_ = true;
  }

  static SkColor ParseColor(const std::string& hex, SkColor fallback) {
    uint32_t v = 0;
    if (hex.size() != 7 || hex[0] != '#' || !base::HexStringToUInt(hex.substr(1), &v)) {
      return fallback;
    }
    return SkColorSetRGB((v >> 16) & 0xff, (v >> 8) & 0xff, v & 0xff);
  }

  BarModel Model() const {
    BarModel m;
    const SkColor background = ParseColor(StateString("background"), SK_ColorWHITE);
    m.background = ParseColor(StateString("theme_color"), background);
    if (const base::DictValue* dialog = state_.FindDict("dialog")) {
      m.dialog = true;
      const std::string* title = dialog->FindString("title");
      const std::string* message = dialog->FindString("message");
      m.dialog_text = (title && !title->empty() ? *title + ": " : std::string()) +
                      (message ? *message : std::string());
      const std::string* kind = dialog->FindString("kind");
      m.prompt = kind && *kind == "prompt";
      m.prompt_text = prompt_text_;
      const std::string* accept = dialog->FindString("accept");
      const std::string* cancel = dialog->FindString("cancel");
      m.accept = accept ? *accept : "OK";
      m.cancel = cancel ? *cancel : std::string();
      return m;
    }
    if (const base::DictValue* ask = state_.FindDict("permission_prompt")) {
      m.permission = true;
      const std::string* title = ask->FindString("title");
      m.permission_text = title ? *title : std::string();
      if (const base::ListValue* requests = ask->FindList("requests")) {
        for (const base::Value& r : *requests) {
          if (r.is_string()) {
            m.permission_text += (m.permission_text.empty() ? "" : " · ") + r.GetString();
          }
        }
      }
      const std::string* allow = ask->FindString("allow");
      const std::string* once = ask->FindString("allow_once");
      const std::string* block = ask->FindString("block");
      m.allow = allow ? *allow : "Allow";
      m.allow_once = once ? *once : std::string();
      m.block = block ? *block : "Block";
      return m;
    }
    m.editing = editing_;
    m.edit_text = edit_;
    m.can_go_back = state_.FindBool("can_go_back").value_or(false);
    m.can_go_forward = state_.FindBool("can_go_forward").value_or(false);
    m.loading = state_.FindBool("loading").value_or(false);
    const GURL url(StateString("url"));
    if (url.SchemeIsHTTPOrHTTPS()) {
      std::string host = url.GetHost();
      m.domain = base::StartsWith(host, "www.") ? host.substr(4) : host;
    } else {
      m.domain = StateString("url");
    }
    m.title = StateString("title");
    m.paused = state_.FindBool("paused").value_or(false);
    m.agent = AgentHasPage() && !StateString("activity").empty();
    if (!notice_.empty()) {
      m.status = notice_;
    } else if (m.agent) {
      m.status = StateString("activity");
    } else if (m.paused) {
      // The person took the page (Esc); this hands it back.
      m.status = "Let agent continue";
    }
    return m;
  }

  // The bar, as an image above the page (only when it changed).
  void UpdateBar() {
    const BarModel m = Model();
    const int w = BoxWidth();
    const int h = BarPx();
    const std::string key = base::StringPrintf(
        "%d %d %x %d%d%d%d%d%d%d %s|%s|%s|%s|%s|%s|%s|%s|%s|%s|%s", w, h, m.background,
        m.can_go_back, m.can_go_forward, m.loading, m.agent, m.paused, m.editing, m.dialog,
        m.domain.c_str(), m.title.c_str(), m.status.c_str(), m.edit_text.c_str(),
        m.dialog_text.c_str(), m.prompt_text.c_str(), m.accept.c_str(), m.cancel.c_str(),
        m.permission_text.c_str(), m.allow.c_str(), m.allow_once.c_str());
    if (key == bar_key_) {
      return;
    }
    bar_key_ = key;
    BarImage bar = ::airside::view::DrawBar(m, w, h, Scale());
    bar_hits_ = std::move(bar.hits);
    out_ += "\x1b[?25l\x1b[1;1H";
    Transmit(base::StringPrintf("a=T,f=32,s=%d,v=%d,i=%d,p=1,C=1,q=2", bar.width, bar.height,
                                kBarImage),
             bar.rgba);
  }

  // ---- The terminal -----------------------------------------------------

  void SetUpTerminal() {
    tcgetattr(STDIN_FILENO, &saved_termios_);
    termios raw = saved_termios_;
    cfmakeraw(&raw);
    tcsetattr(STDIN_FILENO, TCSAFLUSH, &raw);
    int fds[2];
    if (pipe(fds) == 0) {
      signal_read_ = fds[0];
      g_signal_fd = fds[1];
      fcntl(fds[0], F_SETFL, O_NONBLOCK);
      fcntl(fds[1], F_SETFL, O_NONBLOCK);
      struct sigaction action = {};
      action.sa_handler = OnSignal;
      sigemptyset(&action.sa_mask);
      for (int sig : {SIGWINCH, SIGTERM, SIGHUP, SIGINT}) {
        sigaction(sig, &action, nullptr);
      }
    }
    // Alternate screen, no cursor; every mouse move (SGR, in pixels when the
    // terminal can); focus; bracketed paste; in-band resize; the kitty
    // keyboard protocol with every key, press and release, base layout key
    // and text (flags 1+2+4+8+16), and asking whether it took.
    out_ +=
        "\x1b[?1049h\x1b[?25l\x1b[2J\x1b[?1003h\x1b[?1006h\x1b[?1016h\x1b[?1004h"
        "\x1b[?2004h\x1b[?2048h\x1b[>31u\x1b[?u\x1b[?1016$p";
    ReadSize();
    if (width_px_ <= 0) {
      out_ += "\x1b[14t";
    }
    Flush();
    SendSize();
    UpdateBar();
    Flush();
  }

  void RestoreTerminal() {
    for (int id : {kPageImage, kHandImage, kBarImage}) {
      out_ += base::StringPrintf("\x1b_Ga=d,d=I,i=%d,q=2\x1b\\", id);
    }
    out_ +=
        "\x1b[<u\x1b[?2048l\x1b[?2004l\x1b[?1004l\x1b[?1016l\x1b[?1006l\x1b[?1003l"
        "\x1b[0m\x1b[?25h\x1b[?1049l";
    if (!background_.empty()) {
      out_ += "\x1b]111\x1b\\";  // the terminal's own background again
    }
    if (!pointer_shape_.empty()) {
      out_ += "\x1b]22;\x1b\\";  // and its own pointer
    }
    Flush();
    tcsetattr(STDIN_FILENO, TCSAFLUSH, &saved_termios_);
  }

  void ReadSize() {
    winsize ws = {};
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0) {
      rows_ = std::max<int>(ws.ws_row, 2);
      cols_ = std::max<int>(ws.ws_col, 10);
      if (ws.ws_xpixel > 0 && ws.ws_ypixel > 0) {
        width_px_ = ws.ws_xpixel;
        height_px_ = ws.ws_ypixel;
      }
    }
    UpdateCells();
  }

  void UpdateCells() {
    if (width_px_ > 0 && height_px_ > 0) {
      cell_w_ = std::max(1, width_px_ / cols_);
      cell_h_ = std::max(1, height_px_ / rows_);
    }
  }

  // The bar's height in the terminal's pixels; the page starts there: on
  // row PageRow(), PageOffset() pixels down.
  int BarPx() const { return static_cast<int>(std::lround(kBarHeight * Scale())); }
  int PageRow() const { return BarPx() / cell_h_; }
  int PageOffset() const { return BarPx() % cell_h_; }
  // The page's area: whole rows under the bar (the terminal scales images to
  // cells); what's left of the last row shows the page's background.
  int PageRows() const { return std::max(1, rows_ - PageRow() - (PageOffset() > 0 ? 1 : 0)); }
  int BoxWidth() const { return cols_ * cell_w_; }
  int BoxHeight() const { return PageRows() * cell_h_; }
  // Where the frame shows: the whole area when the window follows the pane;
  // the agent's own window fitted into it otherwise.
  int DispWidth() const { return disp_cols_ * cell_w_; }
  int DispHeight() const { return disp_rows_ * cell_h_; }
  void FitImage() {
    disp_cols_ = cols_;
    disp_rows_ = PageRows();
    if (image_w_ == 0 || image_h_ == 0) {
      return;
    }
    const double aspect = static_cast<double>(image_h_) / image_w_;
    const int rows = static_cast<int>(std::lround(BoxWidth() * aspect / cell_h_));
    if (rows <= PageRows()) {
      disp_rows_ = std::max(1, rows);
    } else {
      disp_cols_ = std::max(1, static_cast<int>(std::lround(BoxHeight() / aspect / cell_w_)));
    }
  }

  // Device pixels per CSS pixel the pane shows: the terminal's pixels are
  // a Retina display's when its cells are this tall.
  double Scale() const {
    if (forced_scale_ > 0) {
      return forced_scale_;
    }
    return cell_h_ >= 28 ? 2.0 : 1.0;
  }

  // The window follows the pane.
  void SendSize() {
    const int w = static_cast<int>(BoxWidth() / Scale());
    const int h = static_cast<int>(BoxHeight() / Scale());
    if (w == sent_w_ && h == sent_h_) {
      return;
    }
    sent_w_ = w;
    sent_h_ = h;
    Send(base::DictValue().Set("t", "size").Set("w", w).Set("h", h));
  }

  void OnResize() {
    image_shown_ = false;  // the next whole frame is placed anew
    out_ += "\x1b[2J";
    hand_placed_ = false;
    SendSize();
    if (image_w_ > 0) {
      FitImage();
      out_ += base::StringPrintf("\x1b[%d;1H\x1b_Ga=p,i=%d,p=1,c=%d,r=%d,Y=%d,C=1,q=2\x1b\\",
                                 PageRow() + 1, kPageImage, disp_cols_, disp_rows_,
                                 PageOffset());
      image_shown_ = true;
    }
    bar_key_.clear();
    UpdateBar();
    Flush();
  }

  void Flush() {
    WriteAll(STDOUT_FILENO, out_);
    out_.clear();
  }

  // ---- Input ------------------------------------------------------------

  void OnTerminalEvents(const std::vector<TerminalEvent>& events) {
    for (const TerminalEvent& e : events) {
      switch (e.type) {
        case TerminalEvent::Type::kKey:
          OnKey(e);
          break;
        case TerminalEvent::Type::kMouse:
          OnMouse(e);
          break;
        case TerminalEvent::Type::kPaste:
          if (editing_) {
            edit_ += e.text;
            UpdateBar();
          } else {
            Send(base::DictValue().Set("t", "paste").Set("text", e.text));
          }
          break;
        case TerminalEvent::Type::kResize:
          rows_ = std::max(e.rows, 2);
          cols_ = std::max(e.cols, 10);
          width_px_ = e.width_px;
          height_px_ = e.height_px;
          UpdateCells();
          OnResize();
          break;
        case TerminalEvent::Type::kPixelSize:
          width_px_ = e.width_px;
          height_px_ = e.height_px;
          UpdateCells();
          OnResize();
          break;
        case TerminalEvent::Type::kKittyKeyboard:
          input_.set_kitty_keyboard(true);
          break;
        case TerminalEvent::Type::kPixelMouse:
          pixel_mouse_ = e.value == 1 || e.value == 3;
          break;
        case TerminalEvent::Type::kFocus:
          if (e.value) {
            focused_at_ = std::chrono::steady_clock::now();
          }
          break;
      }
    }
    Flush();
  }

  void Rpc(const std::string& method, base::DictValue params) {
    params.Set("tab", tab_);
    Send(base::DictValue()
             .Set("t", "rpc")
             .Set("id", ++rpc_id_)
             .Set("method", method)
             .Set("params", std::move(params)));
  }

  void SendKey(const TerminalEvent& e) {
    base::DictValue m;
    m.Set("t", "key");
    m.Set("e", e.release ? "up" : "down");
    m.Set("key", e.key);
    if (!e.text.empty() && !e.release) {
      m.Set("text", e.text);
    }
    Send(m);
  }

  void OnKey(const TerminalEvent& e) {
    // Modifiers always reach the page, so its idea of what's held is right.
    if (e.modifier) {
      SendKey(e);
      return;
    }
    if (e.release && swallowed_.contains(e.key)) {
      swallowed_.erase(e.key);
      return;
    }
    if (e.release) {
      if (!editing_ && !state_.FindDict("dialog") && !state_.FindDict("permission_prompt")) {
        SendKey(e);
      }
      return;
    }
    const bool ctrl = e.mods & kCtrl;
    const bool super = e.mods & kSuper;
    const std::string key = base::ToLowerASCII(e.key);
    auto swallow = [&] { swallowed_.insert(e.key); };
    notice_.clear();

    if (ctrl && key == "q") {
      quit_ = true;
      return;
    }
    if (const base::DictValue* dialog = state_.FindDict("dialog")) {
      swallow();
      const std::string* kind = dialog->FindString("kind");
      const bool prompt = kind && *kind == "prompt";
      if (e.key == "Enter") {
        base::DictValue p;
        p.Set("accept", true);
        if (prompt) {
          p.Set("text", prompt_text_);
        }
        Rpc("tab.dialog", std::move(p));
      } else if (e.key == "Escape") {
        Rpc("tab.dialog", base::DictValue().Set("accept", false));
      } else if (prompt) {
        EditLine(prompt_text_, e);
      }
      UpdateBar();
      return;
    }
    if (state_.FindDict("permission_prompt")) {
      swallow();
      if (key == "a") {
        Rpc("tab.permission", base::DictValue().Set("decision", "allow"));
      } else if (key == "o") {
        Rpc("tab.permission", base::DictValue().Set("decision", "allow_once"));
      } else if (key == "b") {
        Rpc("tab.permission", base::DictValue().Set("decision", "block"));
      } else if (e.key == "Escape") {
        Rpc("tab.permission", base::DictValue().Set("decision", "dismiss"));
      }
      return;
    }
    if (editing_) {
      swallow();
      if (e.key == "Enter") {
        editing_ = false;
        if (!edit_.empty()) {
          Send(base::DictValue().Set("t", "nav").Set("url", edit_));
        }
      } else if (e.key == "Escape") {
        editing_ = false;
      } else {
        EditLine(edit_, e);
      }
      UpdateBar();
      return;
    }
    if ((ctrl || super) && key == "l") {
      swallow();
      StartEditing();
      return;
    }
    if (e.key == "Escape" && AgentHasPage() && !state_.FindBool("paused").value_or(false)) {
      // As in the tab window: Esc takes the page; the page doesn't get it.
      swallow();
      Rpc("tab.control", base::DictValue().Set("paused", true));
      return;
    }
    SendKey(e);
  }

  void StartEditing() {
    editing_ = true;
    edit_ = StateString("url");
    UpdateBar();
  }

  static void EditLine(std::string& line, const TerminalEvent& e) {
    if (e.key == "Backspace") {
      while (!line.empty()) {
        const bool lead = (static_cast<unsigned char>(line.back()) & 0xc0) != 0x80;
        line.pop_back();
        if (lead) {
          break;
        }
      }
    } else if ((e.mods & kCtrl) && base::ToLowerASCII(e.key) == "u") {
      line.clear();
    } else if (!e.text.empty()) {
      line += e.text;
    } else if (e.key == "Space") {
      line += " ";
    } else if (e.key.size() == 1 && !(e.mods & (kCtrl | kSuper))) {
      line += e.key;
    }
  }

  void OnMouse(const TerminalEvent& e) {
    // Pixels, from cells when the terminal can't report pixels.
    double px = pixel_mouse_ ? e.x : (e.x + 0.5) * cell_w_;
    double py = pixel_mouse_ ? e.y : (e.y + 0.5) * cell_h_;
    const bool over_page = py >= BarPx() || dragging_;
    if (over_page != over_page_) {
      over_page_ = over_page;
      UpdatePointer();
    }
    if (py < BarPx() && !dragging_) {
      if (!e.motion && !e.release && e.wheel == 0 && e.button == 0) {
        OnBarClick(static_cast<int>(px));
      }
      return;
    }
    if (viewport_w_ <= 0 || viewport_h_ <= 0) {
      return;
    }
    if (!dragging_ && (px >= DispWidth() || py >= BarPx() + DispHeight())) {
      return;  // beside the agent's window, fitted into the pane
    }
    const double x = std::clamp(px * viewport_w_ / DispWidth(), 0.0, viewport_w_ - 1.0);
    const double y =
        std::clamp((py - BarPx()) * viewport_h_ / DispHeight(), 0.0, viewport_h_ - 1.0);
    if (e.wheel) {
      int dx = 0;
      int dy = 0;
      switch (e.wheel) {
        case 1: dy = -kWheelStep; break;
        case 2: dy = kWheelStep; break;
        case 3: dx = -kWheelStep; break;
        case 4: dx = kWheelStep; break;
      }
      if (e.mods & kShift) {
        std::swap(dx, dy);
      }
      Send(base::DictValue().Set("t", "wheel").Set("x", x).Set("y", y).Set("dx", dx).Set("dy", dy));
      return;
    }
    const int b = e.button == 2 ? 2 : 0;
    const int bit = b == 2 ? 2 : 1;
    if (e.motion || e.button == 3) {
      Send(base::DictValue().Set("t", "mouse").Set("e", "move").Set("x", x).Set("y", y).Set(
          "buttons", buttons_));
      return;
    }
    if (e.button == 1) {
      return;  // middle button: nothing on a Mac
    }
    if (!e.release) {
      const auto now = std::chrono::steady_clock::now();
      // The click that focused the pane was for the terminal, not the page.
      if (now - focused_at_ < std::chrono::milliseconds(400)) {
        focus_click_ = true;
        return;
      }
      if (b == last_button_ && now - last_down_ < std::chrono::milliseconds(500) &&
          std::abs(x - last_x_) < 5 && std::abs(y - last_y_) < 5) {
        clicks_ = std::min(clicks_ + 1, 3);
      } else {
        clicks_ = 1;
      }
      last_down_ = now;
      last_button_ = b;
      last_x_ = x;
      last_y_ = y;
      buttons_ |= bit;
      dragging_ = true;
      Send(base::DictValue().Set("t", "mouse").Set("e", "down").Set("x", x).Set("y", y).Set(
          "b", b).Set("n", clicks_));
    } else {
      if (focus_click_) {
        focus_click_ = false;
        return;
      }
      buttons_ &= ~bit;
      dragging_ = buttons_ != 0;
      Send(base::DictValue().Set("t", "mouse").Set("e", "up").Set("x", x).Set("y", y).Set(
          "b", b).Set("n", clicks_));
    }
  }

  void OnBarClick(int x) {
    notice_.clear();
    std::string action;
    for (const BarHit& hit : bar_hits_) {
      if (x >= hit.x0 && x < hit.x1) {
        action = hit.action;
      }
    }
    if (action == "accept") {
      base::DictValue p;
      p.Set("accept", true);
      if (const base::DictValue* d = state_.FindDict("dialog");
          d && d->FindString("kind") && *d->FindString("kind") == "prompt") {
        p.Set("text", prompt_text_);
      }
      Rpc("tab.dialog", std::move(p));
    } else if (action == "cancel") {
      Rpc("tab.dialog", base::DictValue().Set("accept", false));
    } else if (action == "allow" || action == "allow_once" || action == "block") {
      Rpc("tab.permission", base::DictValue().Set("decision", action));
    } else if (action == "back" || action == "forward") {
      Send(base::DictValue().Set("t", "nav").Set("e", action));
    } else if (action == "reload") {
      Send(base::DictValue().Set("t", "nav").Set(
          "e", state_.FindBool("loading").value_or(false) ? "stop" : "reload"));
    } else if (action == "status") {
      Rpc("tab.control",
          base::DictValue().Set("paused", !state_.FindBool("paused").value_or(false)));
    } else if (action == "url" && !editing_) {
      StartEditing();
    }
    UpdateBar();
  }

  // ---- The loop ---------------------------------------------------------

  void Loop() {
    while (!quit_) {
      pollfd fds[3] = {{STDIN_FILENO, POLLIN, 0}, {sock_, POLLIN, 0}, {signal_read_, POLLIN, 0}};
      const int ready = poll(fds, 3, input_.pending() ? 40 : -1);
      if (ready < 0) {
        if (errno == EINTR) {
          continue;
        }
        break;
      }
      if (ready == 0) {
        OnTerminalEvents(input_.Flush());
        continue;
      }
      if (fds[2].revents & POLLIN) {
        std::array<char, 16> sigs;
        const ssize_t n = read(signal_read_, sigs.data(), sigs.size());
        for (size_t i = 0; i < static_cast<size_t>(std::max<ssize_t>(n, 0)); ++i) {
          if (sigs.at(i) == SIGWINCH) {
            const int old_cols = cols_;
            const int old_rows = rows_;
            const int old_w = width_px_;
            ReadSize();
            if (cols_ != old_cols || rows_ != old_rows || width_px_ != old_w) {
              OnResize();
            }
          } else {
            quit_ = true;
          }
        }
      }
      if (fds[0].revents & POLLIN) {
        char buf[4096];
        const ssize_t n = read(STDIN_FILENO, buf, sizeof(buf));
        if (n <= 0) {
          break;
        }
        OnTerminalEvents(input_.Feed(std::string(buf, static_cast<size_t>(n))));
      }
      if (fds[1].revents & (POLLIN | POLLHUP)) {
        if (!ReadSocket()) {
          error_ = "the tab closed";
          break;
        }
      }
    }
  }

  const std::string socket_path_;
  const std::string tab_;
  const double forced_scale_;
  const int jpeg_;
  const int window_;
  int sock_ = -1;
  int signal_read_ = -1;
  std::string in_;
  size_t in_pos_ = 0;
  std::string message_;
  std::string out_;
  std::string rgba_;
  std::string error_;
  bool quit_ = false;
  termios saved_termios_ = {};
  TerminalInput input_;

  int rows_ = 24;
  int cols_ = 80;
  int width_px_ = 0;
  int height_px_ = 0;
  int cell_w_ = 8;
  int cell_h_ = 16;
  bool pixel_mouse_ = false;
  int sent_w_ = 0;
  int sent_h_ = 0;

  base::DictValue state_;
  int viewport_w_ = 0;
  int viewport_h_ = 0;
  uint32_t image_w_ = 0;
  uint32_t image_h_ = 0;
  bool image_shown_ = false;
  bool hand_sent_ = false;
  bool hand_placed_ = false;
  bool have_hand_ = false;
  double hand_x_ = 0;
  double hand_y_ = 0;

  bool editing_ = false;
  std::string edit_;
  std::string prompt_text_;
  bool had_dialog_ = false;
  std::string notice_;
  std::string background_;
  std::string bar_key_;
  std::string page_cursor_ = "default";
  std::string pointer_shape_;
  bool over_page_ = false;
  std::vector<BarHit> bar_hits_;
  int rpc_id_ = 0;
  std::set<std::string> swallowed_;

  int buttons_ = 0;
  bool dragging_ = false;
  int clicks_ = 0;
  int last_button_ = -1;
  double last_x_ = 0;
  double last_y_ = 0;
  std::chrono::steady_clock::time_point last_down_;
  std::chrono::steady_clock::time_point focused_at_;
  bool focus_click_ = false;
  int disp_cols_ = 1;
  int disp_rows_ = 1;
};

}  // namespace

}  // namespace airside::view

int main(int argc, char** argv) {
  std::string socket_path;
  std::string tab;
  double scale = 0;
  int jpeg = 0;
  int window = 1;
  std::vector<std::string> given;
  for (int i = 1; i < argc; ++i) {
    given.emplace_back(argv[i]);
  }
  // --name=value or --name value (cli/flags.h).
  for (const std::string& word : airside::cli::JoinFlagValues(
           given, {"--socket", "--scale", "--jpeg", "--window"})) {
    const std::string_view arg(word);
    if (arg.starts_with("--socket=")) {
      socket_path = std::string(arg.substr(9));
    } else if (arg.starts_with("--scale=")) {
      base::StringToDouble(arg.substr(8), &scale);
    } else if (arg.starts_with("--jpeg=")) {
      base::StringToInt(arg.substr(7), &jpeg);
    } else if (arg.starts_with("--window=")) {
      base::StringToInt(arg.substr(9), &window);
    } else if (!arg.starts_with("--")) {
      tab = std::string(arg);
    }
  }
  if (socket_path.empty() || tab.empty()) {
    fprintf(stderr,
            "usage: airside-view --socket <server.sock> [--scale=N] [--jpeg=Q] [--window=N] "
            "<tab id>\n");
    return 2;
  }
  airside::view::Viewer viewer(socket_path, tab, scale, jpeg, window);
  return viewer.Run();
}

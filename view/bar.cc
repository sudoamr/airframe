#include "airside/view/bar.h"

#include <algorithm>
#include <array>
#include <cmath>

#include "base/memory/raw_ref.h"
#include "skia/ext/font_utils.h"
#include "third_party/skia/include/core/SkBitmap.h"
#include "third_party/skia/include/core/SkCanvas.h"
#include "third_party/skia/include/core/SkFont.h"
#include "third_party/skia/include/core/SkFontMetrics.h"
#include "third_party/skia/include/core/SkFontStyle.h"
#include "third_party/skia/include/core/SkPaint.h"
#include "third_party/skia/include/core/SkPath.h"
#include "third_party/skia/include/core/SkPathBuilder.h"
#include "third_party/skia/include/core/SkRRect.h"
#include "third_party/skia/include/core/SkTypeface.h"

namespace airside::view {

namespace {

// The system's UI font: SF on macOS; on Linux the desktop's usual ones.
sk_sp<SkTypeface> UiTypeface(SkFontStyle style) {
  static constexpr std::array<const char*, 7> kNames = {
      ".AppleSystemUIFont", "SF Pro Text", "Helvetica Neue", "Inter",
      "Cantarell",          "Noto Sans",   "DejaVu Sans"};
  for (const char* name : kNames) {
    sk_sp<SkTypeface> face = skia::MakeTypefaceFromName(name, style);
    if (face) {
      SkString family;
      face->getFamilyName(&family);
      if (name[0] == '.' || family.equals(name)) {
        return face;
      }
    }
  }
  return skia::DefaultTypeface();
}

SkColor WithAlpha(SkColor c, float alpha) {
  return SkColorSetA(c, static_cast<U8CPU>(std::clamp(alpha, 0.f, 1.f) * 255));
}

bool IsDark(SkColor c) {
  return 0.299 * SkColorGetR(c) + 0.587 * SkColorGetG(c) + 0.114 * SkColorGetB(c) < 128;
}

// `text` cut to `width` with an ellipsis.
std::string Fit(const std::string& text, const SkFont& font, float width) {
  if (font.measureText(text.data(), text.size(), SkTextEncoding::kUTF8) <= width) {
    return text;
  }
  std::string cut = text;
  while (!cut.empty()) {
    // Drop one UTF-8 character.
    do {
      cut.pop_back();
    } while (!cut.empty() && (static_cast<unsigned char>(cut.back()) & 0xc0) == 0x80);
    const std::string candidate = cut + "…";
    if (font.measureText(candidate.data(), candidate.size(), SkTextEncoding::kUTF8) <= width) {
      return candidate;
    }
  }
  return std::string();
}

class Painter {
 public:
  Painter(SkCanvas& canvas, double scale, int width, int height, SkColor background)
      : canvas_(canvas), scale_(static_cast<float>(scale)), width_(width), height_(height) {
    const bool dark = IsDark(background);
    const SkColor ink = dark ? SK_ColorWHITE : SK_ColorBLACK;
    primary_ = WithAlpha(ink, dark ? 0.92f : 0.85f);
    secondary_ = WithAlpha(ink, 0.45f);
    faint_ = WithAlpha(ink, 0.08f);
    hairline_ = WithAlpha(ink, 0.12f);
    disabled_ = WithAlpha(ink, 0.25f);
    accent_ = dark ? SkColorSetRGB(0x5a, 0xb0, 0xff) : SkColorSetRGB(0x0a, 0x6c, 0xe0);
    regular_ = SkFont(UiTypeface(SkFontStyle::Normal()), Pt(13.5f));
    medium_ = SkFont(UiTypeface(SkFontStyle(SkFontStyle::kMedium_Weight, SkFontStyle::kNormal_Width,
                                            SkFontStyle::kUpright_Slant)),
                     Pt(13.5f));
    for (SkFont* font : {&regular_, &medium_}) {
      font->setEdging(SkFont::Edging::kAntiAlias);
      font->setSubpixel(true);
    }
  }

  float Pt(float points) const { return points * scale_; }
  float mid() const { return height_ / 2.f; }
  int width() const { return width_; }

  SkColor primary() const { return primary_; }
  SkColor secondary() const { return secondary_; }
  SkColor faint() const { return faint_; }
  SkColor disabled() const { return disabled_; }
  SkColor accent() const { return accent_; }
  const SkFont& regular() const { return regular_; }
  const SkFont& medium() const { return medium_; }

  SkPaint Stroke(SkColor color) const {
    SkPaint p;
    p.setAntiAlias(true);
    p.setStyle(SkPaint::kStroke_Style);
    p.setStrokeWidth(Pt(1.6f));
    p.setStrokeCap(SkPaint::kRound_Cap);
    p.setStrokeJoin(SkPaint::kRound_Join);
    p.setColor(color);
    return p;
  }

  SkPaint Fill(SkColor color) const {
    SkPaint p;
    p.setAntiAlias(true);
    p.setColor(color);
    return p;
  }

  float Measure(const SkFont& font, const std::string& text) const {
    return font.measureText(text.data(), text.size(), SkTextEncoding::kUTF8);
  }

  // Draws `text` with its middle on the bar's; returns its width.
  float Text(const std::string& text, float x, const SkFont& font, SkColor color) const {
    SkFontMetrics m;
    font.getMetrics(&m);
    const float baseline = mid() + m.fCapHeight / 2;
    canvas_->drawSimpleText(text.data(), text.size(), SkTextEncoding::kUTF8, x, baseline, font,
                           Fill(color));
    return Measure(font, text);
  }

  void Chevron(float cx, bool left, SkColor color) const {
    const float dx = Pt(left ? 3.f : -3.f);
    SkPathBuilder path;
    path.moveTo(cx + dx, mid() - Pt(6));
    path.lineTo(cx - dx, mid());
    path.lineTo(cx + dx, mid() + Pt(6));
    canvas_->drawPath(path.detach(), Stroke(color));
  }

  // Chrome's reload: a clockwise arc open at the upper right, its
  // arrowhead at the top pointing on (clockwise, to the right).
  void Reload(float cx, SkColor color) const {
    const float r = Pt(6.5f);
    const SkRect oval = SkRect::MakeLTRB(cx - r, mid() - r, cx + r, mid() + r);
    SkPathBuilder arc;
    // Skia's angles run clockwise from 3 o'clock: from -30 deg (upper
    // right) clockwise round to -90 deg (the top).
    arc.arcTo(oval, -30, 300, true);
    canvas_->drawPath(arc.detach(), Stroke(color));
    const float tip_x = cx + Pt(3.2f);
    const float y = mid() - r;
    SkPathBuilder head;
    head.moveTo(tip_x, y);
    head.lineTo(tip_x - Pt(4.2f), y - Pt(3.4f));
    head.lineTo(tip_x - Pt(4.2f), y + Pt(3.4f));
    head.close();
    canvas_->drawPath(head.detach(), Fill(color));
  }

  void Stop(float cx, SkColor color) const {
    const float d = Pt(5);
    SkPathBuilder path;
    path.moveTo(cx - d, mid() - d);
    path.lineTo(cx + d, mid() + d);
    path.moveTo(cx + d, mid() - d);
    path.lineTo(cx - d, mid() + d);
    canvas_->drawPath(path.detach(), Stroke(color));
  }

  // A rounded field the height of a control, from x0 to x1.
  void Field(float x0, float x1, SkColor color) const {
    const float h = Pt(28);
    canvas_->drawRRect(SkRRect::MakeRectXY(SkRect::MakeLTRB(x0, mid() - h / 2, x1, mid() + h / 2),
                                          Pt(8), Pt(8)),
                      Fill(color));
  }

  // A caret after `x`.
  void Caret(float x) const {
    canvas_->drawRect(SkRect::MakeXYWH(x + Pt(1), mid() - Pt(8), Pt(1.5f), Pt(16)),
                     Fill(accent_));
  }

  // A button (pill) ending at `right`; returns its left edge.
  float Button(const std::string& label, float right, bool primary_button) const {
    const float w = Measure(medium_, label) + Pt(24);
    const float h = Pt(26);
    const SkRect r = SkRect::MakeLTRB(right - w, mid() - h / 2, right, mid() + h / 2);
    if (primary_button) {
      canvas_->drawRRect(SkRRect::MakeRectXY(r, h / 2, h / 2), Fill(accent_));
      Text(label, r.left() + Pt(12), medium_, SK_ColorWHITE);
    } else {
      canvas_->drawRRect(SkRRect::MakeRectXY(r, h / 2, h / 2), Fill(faint_));
      Text(label, r.left() + Pt(12), medium_, primary_);
    }
    return r.left();
  }

  void Dot(float cx, SkColor color) const {
    canvas_->drawCircle(cx, mid(), Pt(3), Fill(color));
  }

  void Hairline() const {
    canvas_->drawRect(SkRect::MakeXYWH(0, height_ - std::max(1.f, Pt(0.5f)), width_,
                                      std::max(1.f, Pt(0.5f))),
                     Fill(hairline_));
  }

 private:
  const raw_ref<SkCanvas> canvas_;
  const float scale_;
  const int width_;
  const int height_;
  SkColor primary_;
  SkColor secondary_;
  SkColor faint_;
  SkColor hairline_;
  SkColor disabled_;
  SkColor accent_;
  SkFont regular_;
  SkFont medium_;
};

}  // namespace

BarImage DrawBar(const BarModel& model, int width, int height, double scale) {
  BarImage image;
  image.width = std::max(width, 1);
  image.height = std::max(height, 1);
  const SkImageInfo info = SkImageInfo::Make(image.width, image.height, kRGBA_8888_SkColorType,
                                             kPremul_SkAlphaType);
  SkBitmap bitmap;
  bitmap.allocPixels(info);
  SkCanvas canvas(bitmap);
  canvas.clear(model.background);
  const Painter p(canvas, scale, image.width, image.height, model.background);
  auto hit = [&](float x0, float x1, const char* action) {
    image.hits.push_back({static_cast<int>(x0), static_cast<int>(std::ceil(x1)), action});
  };
  const float right_edge = image.width - p.Pt(14);
  auto finish = [&]() {
    p.Hairline();
    image.rgba.resize(info.computeMinByteSize());
    bitmap.readPixels(info, image.rgba.data(), info.minRowBytes(), 0, 0);
    return image;
  };

  if (model.dialog || model.permission) {
    float left = right_edge;
    if (model.dialog) {
      const float ok = p.Button(model.accept.empty() ? "OK" : model.accept, left, true);
      hit(ok, left, "accept");
      left = ok - p.Pt(8);
      if (!model.cancel.empty()) {
        const float cancel = p.Button(model.cancel, left, false);
        hit(cancel, left, "cancel");
        left = cancel - p.Pt(8);
      }
    } else {
      const float allow = p.Button(model.allow, left, true);
      hit(allow, left, "allow");
      left = allow - p.Pt(8);
      if (!model.allow_once.empty()) {
        const float once = p.Button(model.allow_once, left, false);
        hit(once, left, "allow_once");
        left = once - p.Pt(8);
      }
      const float block = p.Button(model.block, left, false);
      hit(block, left, "block");
      left = block - p.Pt(8);
    }
    const float x = p.Pt(16);
    const std::string& text = model.dialog ? model.dialog_text : model.permission_text;
    if (model.prompt) {
      // The message, then the field to answer in.
      const float field_w = std::min(p.Pt(260), (left - x) / 2);
      const float field_x = left - p.Pt(8) - field_w;
      p.Text(Fit(text, p.regular(), field_x - x - p.Pt(10)), x, p.regular(), p.primary());
      p.Field(field_x, field_x + field_w, p.faint());
      const std::string answer = Fit(model.prompt_text, p.regular(), field_w - p.Pt(20));
      const float w = p.Text(answer, field_x + p.Pt(10), p.regular(), p.primary());
      p.Caret(field_x + p.Pt(10) + w);
    } else {
      p.Text(Fit(text, p.regular(), left - x - p.Pt(8)), x, p.regular(), p.primary());
    }
    return finish();
  }

  // Back, forward, reload (as Chrome's toolbar, the page's color).
  const float back = p.Pt(22);
  const float fwd = p.Pt(54);
  const float reload = p.Pt(86);
  p.Chevron(back, true, model.can_go_back ? p.primary() : p.disabled());
  p.Chevron(fwd, false, model.can_go_forward ? p.primary() : p.disabled());
  if (model.loading) {
    p.Stop(reload, p.primary());
  } else {
    p.Reload(reload, p.primary());
  }
  hit(p.Pt(6), p.Pt(38), "back");
  hit(p.Pt(38), p.Pt(70), "forward");
  hit(p.Pt(70), p.Pt(102), "reload");
  const float text_x = p.Pt(114);

  if (model.editing) {
    p.Field(text_x - p.Pt(8), right_edge, p.faint());
    const std::string shown = Fit(model.edit_text, p.regular(), right_edge - text_x - p.Pt(12));
    const float w = p.Text(shown, text_x, p.regular(), p.primary());
    p.Caret(text_x + w);
    hit(text_x - p.Pt(8), right_edge, "url");
    return finish();
  }

  // Who has the page, on the right.
  float status_x = right_edge;
  if (!model.status.empty()) {
    const std::string status = Fit(model.status, p.regular(), image.width * 0.4f);
    const float w = p.Measure(p.regular(), status);
    status_x = right_edge - w;
    p.Text(status, status_x, p.regular(), model.agent ? p.accent() : p.secondary());
    if (model.agent || model.paused) {
      p.Dot(status_x - p.Pt(9), model.agent ? p.accent() : p.secondary());
      status_x -= p.Pt(14);
    }
    hit(status_x, right_edge, "status");
  }

  // The site, then " / " and the title, dimmer.
  const float room = status_x - p.Pt(16) - text_x;
  const std::string domain = Fit(model.domain, p.medium(), room);
  const float dw = p.Text(domain, text_x, p.medium(), p.primary());
  if (!model.title.empty() && room - dw > p.Pt(40)) {
    const std::string rest = Fit(" / " + model.title, p.regular(), room - dw);
    p.Text(rest, text_x + dw, p.regular(), p.secondary());
  }
  hit(text_x - p.Pt(8), status_x - p.Pt(8), "url");
  return finish();
}

}  // namespace airside::view

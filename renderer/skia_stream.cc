#include "airside/renderer/skia_stream.h"

// clang-format off
#include <hb.h>
#include <hb-subset.h>
#include <hb-cplusplus.hh>
// clang-format on

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <map>
#include <set>
#include <tuple>
#include <utility>
#include <vector>

#include "base/compiler_specific.h"
#include "base/containers/span.h"
#include "base/containers/span_reader.h"
#include "base/functional/bind.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/raw_ref.h"
#include "base/memory/ref_counted.h"
#include "base/memory/ref_counted_delete_on_sequence.h"
#include "base/no_destructor.h"
#include "base/numerics/byte_conversions.h"
#include "base/numerics/safe_conversions.h"
#include "base/strings/string_view_util.h"
#include "base/synchronization/lock.h"
#include "base/task/sequenced_task_runner.h"
#include "base/task/single_thread_task_runner.h"
#include "base/task/thread_pool.h"
#include "base/thread_annotations.h"
#include "base/time/time.h"
#include "cc/base/math_util.h"
#include "cc/base/region.h"
#include "cc/layers/layer_impl.h"
#include "cc/layers/painted_scrollbar_layer.h"
#include "cc/layers/painted_scrollbar_layer_impl.h"
#include "cc/layers/picture_layer_impl.h"
#include "cc/layers/solid_color_scrollbar_layer_impl.h"
#include "cc/paint/decoded_draw_image.h"
#include "cc/paint/display_item_list.h"
#include "cc/paint/draw_image.h"
#include "cc/paint/image_provider.h"
#include "cc/paint/paint_image.h"
#include "cc/paint/paint_record.h"
#include "cc/paint/raster_inducing_values.h"
#include "cc/raster/raster_source.h"
#include "cc/trees/clip_node.h"
#include "cc/trees/effect_node.h"
#include "cc/trees/image_animation_controller.h"
#include "cc/trees/layer_tree_host.h"
#include "cc/trees/layer_tree_host_impl.h"
#include "cc/trees/layer_tree_impl.h"
#include "cc/trees/property_tree.h"
#include "cc/trees/scroll_node.h"
#include "cc/trees/transform_node.h"
#include "cc/trees/task_runner_provider.h"
#include "mojo/public/cpp/base/big_buffer.h"
#include "mojo/public/cpp/bindings/receiver.h"
#include "mojo/public/cpp/bindings/remote.h"
#include "skia/ext/codec_utils.h"
#include "skia/ext/skia_utils_base.h"
#include "airside/common/skia_stream_format.h"
#include "third_party/skia/include/core/SkCanvas.h"
#include "third_party/skia/include/core/SkData.h"
#include "third_party/skia/include/core/SkFont.h"
#include "third_party/skia/include/core/SkFontArguments.h"
#include "third_party/skia/include/core/SkFontMetrics.h"
#include "third_party/skia/include/core/SkImage.h"
#include "third_party/skia/include/core/SkPaint.h"
#include "third_party/skia/include/core/SkPath.h"
#include "third_party/skia/include/core/SkPicture.h"
#include "third_party/skia/include/core/SkPictureRecorder.h"
#include "third_party/skia/include/core/SkSerialProcs.h"
#include "third_party/skia/include/core/SkString.h"
#include "third_party/skia/include/core/SkSurface.h"
#include "third_party/skia/include/core/SkTextBlob.h"
#include "third_party/skia/include/core/SkTypeface.h"
#include "third_party/skia/include/utils/SkNWayCanvas.h"
#include "third_party/skia/src/core/SkTextBlobPriv.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/gfx/geometry/rect_f.h"
#include "ui/gfx/geometry/skia_conversions.h"
#include "ui/gfx/geometry/transform.h"

namespace airframe::skia_stream {

namespace {

// A layer's content is sent again whole (replacing its fragments) when an
// update would cover more than half of it, or leave the viewer more than
// this many fragments to draw.
constexpr int kMaxFragments = 32;
// An invalidation of more rects than this goes as their bounds.
constexpr size_t kMaxRects = 8;
// Image ids we make ourselves (glyph images, images cc didn't name) have
// the top bit set; the page's images are (stable id << 32 | content id).
constexpr uint64_t kOwnImageIds = uint64_t{1} << 63;

// ---- What the compositor thread copies ------------------------------------

// Where a layer goes and how it looks, as last drawn.
struct Placement {
  gfx::Transform transform;  // layer px -> viewport device px
  gfx::RectF clip;           // viewport device px
  float opacity = 1;
  SkColor4f color = SkColors::kTransparent;  // LayerKind::kColor

  bool operator==(const Placement&) const = default;
};

// A placement as the stream writes it (f32s, the transform row-major).
struct PropertyFields {
  std::array<float, 16> transform;
  std::array<float, 4> clip;
  float opacity;
  std::array<float, 4> color;
};

PropertyFields Fields(const Placement& p) {
  PropertyFields out;
  for (int row = 0; row < 4; ++row) {
    for (int col = 0; col < 4; ++col) {
      out.transform[static_cast<size_t>(row * 4 + col)] =
          static_cast<float>(p.transform.rc(row, col));
    }
  }
  out.clip = {p.clip.x(), p.clip.y(), p.clip.width(), p.clip.height()};
  out.opacity = p.opacity;
  out.color = {p.color.fR, p.color.fG, p.color.fB, p.color.fA};
  return out;
}

// A scroller (a cc scroll node) that moves layers, as last drawn: what a
// viewer needs to scroll it before the page does.
struct Scroller {
  int id = 0;
  int parent = 0;  // the scroller around it (0: none)
  gfx::PointF offset;  // scroll units (layer px)
  gfx::PointF max;     // 0 on an axis the person can't scroll
  gfx::RectF container;  // viewport device px
  float scale = 1;       // device px per scroll unit

  bool operator==(const Scroller&) const = default;
};

// A scrollbar as last drawn: where its thumb is, and its parts as Blink's
// theme painted them (patch 0015), or a solid color thumb.
struct ScrollbarLook {
  bool vertical = true;
  int scroller = 0;  // the scroller it shows
  gfx::RectF thumb;  // layer px; empty: none
  float thumb_opacity = 1;
  float travel = 0;  // layer px the thumb moves per scroll unit
  std::optional<cc::PaintRecord> thumb_record;
  gfx::Size thumb_size;  // what the thumb was painted at
  std::optional<SkColor4f> thumb_color;  // a solid color thumb instead
  std::optional<cc::PaintRecord> track_record;  // at the layer's bounds

  bool SamePlace(const ScrollbarLook& other) const {
    return vertical == other.vertical && scroller == other.scroller &&
           thumb == other.thumb && thumb_opacity == other.thumb_opacity &&
           travel == other.travel;
  }
};

// An effect that blends into what's under it other than by source-over
// (a CSS mask or clip-path: Blink's mask layers draw with DstIn), or the
// render surface such an effect blends into. Its layers are drawn
// together, then blended.
struct Group {
  int id = 0;      // cc's effect node
  int parent = 0;  // the group around it (0: none)
  SkBlendMode blend = SkBlendMode::kSrcOver;

  bool operator==(const Group&) const = default;
};

struct LayerState {
  int id = 0;
  LayerKind kind = LayerKind::kOther;
  gfx::Size bounds;
  Placement placement;
  int scroller = 0;  // the innermost scroller that moves it (0: none)
  // LayerKind::kPicture: the display list (immutable, thread-safe) and what
  // its raster needs.
  scoped_refptr<const cc::DisplayItemList> list;
  gfx::Rect recorded;  // where the list has ops
  cc::RasterInducingValues raster_values;  // non-composited scrollers
  // Opaque layers are cleared to their background before raster.
  SkColor4f clear_color = SkColors::kTransparent;
  float recording_scale = 1;
  // What changed since the last frame posted (layer px).
  cc::Region invalidation;
  // LayerKind::kScrollbar.
  std::optional<ScrollbarLook> scrollbar;
  int group = 0;  // the innermost group it's in (0: none)
};

// One drawn frame (or the state at a stream's start).
struct Frame : base::RefCountedThreadSafe<Frame> {
  base::TimeTicks time;
  gfx::Size viewport;
  float scale = 1;
  SkColor4f background = SkColors::kWhite;
  std::vector<LayerState> layers;  // paint order
  std::vector<Scroller> scrollers;  // the layers' scrollers, and around them
  std::vector<Group> groups;  // the layers' groups, and around them
  // Animated images' current frames.
  scoped_refptr<const cc::AnimatedImageFrameIndexMap> frame_indexes;

 private:
  friend class base::RefCountedThreadSafe<Frame>;
  ~Frame() = default;
};

LayerKind KindOf(cc::mojom::LayerType type) {
  switch (type) {
    case cc::mojom::LayerType::kPicture:
      return LayerKind::kPicture;
    case cc::mojom::LayerType::kSolidColor:
      return LayerKind::kColor;
    case cc::mojom::LayerType::kTexture:
      return LayerKind::kTexture;
    case cc::mojom::LayerType::kVideo:
      return LayerKind::kVideo;
    case cc::mojom::LayerType::kSurface:
      return LayerKind::kSurface;
    case cc::mojom::LayerType::kSolidColorScrollbar:
    case cc::mojom::LayerType::kPaintedScrollbar:
      return LayerKind::kScrollbar;  // unless ScrollbarLookOf() can't say
    default:
      return LayerKind::kOther;
  }
}

float Opacity(const cc::EffectTree& tree, int id) {
  if (id > cc::kInvalidPropertyNodeId && !tree.Node(id).is_drawn) {
    return 0;  // hidden (or faded out for good) with its subtree
  }
  float opacity = 1;
  for (; id > cc::kInvalidPropertyNodeId; id = tree.Node(id).parent_id) {
    opacity *= tree.Node(id).opacity;
  }
  return opacity;
}

// The layer's clip in viewport device px: its clip nodes, mapped to the
// screen and intersected (as renderer/skp_capture_agent.cc does).
gfx::RectF Clip(const cc::PropertyTrees& trees, int id, gfx::RectF clip) {
  const cc::ClipTree& clips = trees.clip_tree();
  for (; id > cc::kInvalidPropertyNodeId; id = clips.Node(id).parent_id) {
    const cc::ClipNode& node = clips.Node(id);
    if (node.transform_id == cc::kInvalidPropertyNodeId ||
        node.pixel_moving_filter_id != cc::kInvalidPropertyNodeId) {
      continue;  // not a clip (a filter's expansion)
    }
    clip.Intersect(cc::MathUtil::MapClippedRect(
        trees.transform_tree().ToScreen(node.transform_id), node.clip));
  }
  return clip;
}

// How a scrollbar layer looks, or nothing if it isn't one the stream can
// draw (an Aura overlay scrollbar's nine-patch thumb: pixels, then).
std::optional<ScrollbarLook> ScrollbarLookOf(const cc::PropertyTrees& trees,
                                             cc::LayerImpl& layer) {
  auto& scrollbar = static_cast<cc::ScrollbarLayerImplBase&>(layer);
  ScrollbarLook out;
  out.vertical =
      scrollbar.orientation() == cc::ScrollbarOrientation::kVertical;
  if (const cc::ScrollNode* node =
          trees.scroll_tree().FindNodeFromElementId(
              scrollbar.scroll_element_id())) {
    out.scroller = node->id;
  }
  const float max = std::max(
      scrollbar.scroll_layer_length() - scrollbar.clip_layer_length(), 0.f);
  bool has_thumb = false;
  if (layer.GetLayerType() == cc::mojom::LayerType::kPaintedScrollbar) {
    auto& painted = static_cast<cc::PaintedScrollbarLayerImpl&>(scrollbar);
    if (painted.uses_nine_patch_track_and_buttons()) {
      return std::nullopt;
    }
    const auto& records = painted.part_records();
    if (painted.thumb_color()) {
      out.thumb_color = painted.thumb_color();
      has_thumb = true;
    } else if (painted.thumb_ui_resource_id()) {
      if (!records.thumb) {
        return std::nullopt;  // painted before we asked (can't be)
      }
      out.thumb_record = records.thumb;
      out.thumb_size = records.thumb_size;
      has_thumb = true;
    }
    if (painted.track_and_buttons_ui_resource_id()) {
      if (!records.track_and_buttons) {
        return std::nullopt;
      }
      out.track_record = records.track_and_buttons;
    }
    out.thumb_opacity = painted.painted_opacity();
  } else {
    out.thumb_color =
        static_cast<cc::SolidColorScrollbarLayerImpl&>(scrollbar).color();
    has_thumb = true;
  }
  if (has_thumb) {
    out.thumb = gfx::RectF(scrollbar.ComputeThumbQuadRect());
    // The thumb travels what the track has on either side of it.
    const gfx::Rect back = scrollbar.BackTrackRect();
    const gfx::Rect forward = scrollbar.ForwardTrackRect();
    const int room = out.vertical ? back.height() + forward.height()
                                  : back.width() + forward.width();
    out.travel = max > 0 ? room / max : 0;
  }
  return out;
}

// The groups `frame`'s layers are in (each layer's innermost, in
// LayerState::group): the effects that blend other than by source-over,
// and the render surfaces they blend into.
void AddGroups(const cc::EffectTree& effects,
               const std::vector<int>& layer_effects,
               Frame& frame) {
  std::set<int> wanted;
  for (int id = cc::kSecondaryRootPropertyNodeId + 1;
       id < static_cast<int>(effects.size()); ++id) {
    const cc::EffectNode& node = effects.Node(id);
    if (node.blend_mode == SkBlendMode::kSrcOver) {
      continue;
    }
    wanted.insert(id);
    // What it blends into: the render surface around it.
    for (int target = node.parent_id, depth = 0;
         target > cc::kSecondaryRootPropertyNodeId && depth < 1000;
         target = effects.Node(target).parent_id, ++depth) {
      if (effects.Node(target).HasRenderSurface()) {
        wanted.insert(target);
        break;
      }
    }
  }
  if (wanted.empty()) {
    return;
  }
  auto group_of = [&](int id) {
    for (int depth = 0; id > cc::kSecondaryRootPropertyNodeId && depth < 1000;
         ++depth) {
      if (wanted.contains(id)) {
        return id;
      }
      id = effects.Node(id).parent_id;
    }
    return 0;
  };
  std::set<int> used;
  for (size_t i = 0; i < frame.layers.size(); ++i) {
    frame.layers[i].group = group_of(layer_effects[i]);
    for (int id = frame.layers[i].group; id && used.insert(id).second;
         id = group_of(effects.Node(id).parent_id)) {
    }
  }
  for (int id : used) {
    const cc::EffectNode& node = effects.Node(id);
    frame.groups.push_back({id, group_of(node.parent_id), node.blend_mode});
  }
}

// The scrollers that move `frame`'s layers (each layer's innermost, in
// LayerState::scroller) and the ones around them. A layer moves with a
// scroller when the scroller's transform node is its transform node or an
// ancestor of it.
void AddScrollers(const cc::PropertyTrees& trees,
                  const std::vector<int>& layer_transforms,
                  Frame& frame) {
  const cc::ScrollTree& scroll_tree = trees.scroll_tree();
  const cc::TransformTree& transforms = trees.transform_tree();
  std::map<int, int> scroller_of_transform;
  // 0 and 1 are cc's roots, which don't scroll.
  for (int id = cc::kSecondaryRootPropertyNodeId + 1;
       id < static_cast<int>(scroll_tree.size()); ++id) {
    const cc::ScrollNode& node = scroll_tree.Node(id);
    if (node.transform_id > cc::kRootPropertyNodeId) {
      scroller_of_transform[node.transform_id] = id;
    }
  }
  if (scroller_of_transform.empty()) {
    return;
  }
  auto scroller_of = [&](int transform_id) {
    for (int depth = 0;
         transform_id > cc::kRootPropertyNodeId && depth < 1000; ++depth) {
      auto it = scroller_of_transform.find(transform_id);
      if (it != scroller_of_transform.end()) {
        return it->second;
      }
      transform_id = transforms.Node(transform_id).parent_id;
    }
    return 0;
  };
  std::set<int> wanted;
  for (size_t i = 0; i < frame.layers.size(); ++i) {
    frame.layers[i].scroller = scroller_of(layer_transforms[i]);
    if (frame.layers[i].scroller) {
      wanted.insert(frame.layers[i].scroller);
    }
    // And the one a scrollbar shows, so a viewer can move its thumb.
    if (const auto& scrollbar = frame.layers[i].scrollbar;
        scrollbar && scrollbar->scroller > cc::kSecondaryRootPropertyNodeId) {
      wanted.insert(scrollbar->scroller);
    }
  }
  std::set<int> done;
  while (!wanted.empty()) {
    const int id = *wanted.begin();
    wanted.erase(wanted.begin());
    if (!done.insert(id).second) {
      continue;
    }
    const cc::ScrollNode& node = scroll_tree.Node(id);
    const int outer_transform = transforms.Node(node.transform_id).parent_id;
    Scroller out;
    out.id = id;
    out.parent = scroller_of(outer_transform);
    if (out.parent) {
      wanted.insert(out.parent);
    }
    out.offset = scroll_tree.current_scroll_offset(node.element_id);
    const gfx::PointF max = scroll_tree.MaxScrollOffset(id);
    out.max = gfx::PointF(node.user_scrollable_horizontal ? max.x() : 0,
                          node.user_scrollable_vertical ? max.y() : 0);
    out.container = cc::MathUtil::MapClippedRect(
        transforms.ToScreen(outer_transform),
        gfx::RectF(gfx::PointF(node.container_origin),
                   gfx::SizeF(scroll_tree.container_bounds(id))));
    const gfx::Transform screen = transforms.ToScreen(node.transform_id);
    out.scale = static_cast<float>(std::hypot(screen.rc(0, 0), screen.rc(1, 0)));
    frame.scrollers.push_back(out);
  }
}

// ---- Fonts --------------------------------------------------------------

constexpr SkFontTableTag Tag(char a, char b, char c, char d) {
  return SkSetFourByteTag(a, b, c, d);
}

bool HasOutlines(const SkTypeface& typeface) {
  return typeface.getTableSize(Tag('g', 'l', 'y', 'f')) > 0 ||
         typeface.getTableSize(Tag('C', 'F', 'F', ' ')) > 0 ||
         typeface.getTableSize(Tag('C', 'F', 'F', '2')) > 0;
}

// Color emoji as bitmaps (Apple's sbix, Noto's CBDT): far too big to send
// as fonts, so their glyphs go as images. So do fonts that are only
// bitmaps (Apple's bdat, EBDT: "GB18030 Bitmap").
bool HasBitmapGlyphs(const SkTypeface& typeface) {
  return typeface.getTableSize(Tag('s', 'b', 'i', 'x')) > 0 ||
         typeface.getTableSize(Tag('C', 'B', 'D', 'T')) > 0 ||
         (!HasOutlines(typeface) &&
          (typeface.getTableSize(Tag('b', 'd', 'a', 't')) > 0 ||
           typeface.getTableSize(Tag('E', 'B', 'D', 'T')) > 0));
}

// Whether sfnt data (a subset) has glyph outlines: HarfBuzz can leave
// them out (pinning PingFang's CFF2 drops its CFF2).
bool HasOutlines(const SkData& sfnt) {
  base::SpanReader<const uint8_t> reader(skia::as_byte_span(sfnt));
  std::optional<base::span<const uint8_t, 4>> version = reader.Read<4u>();
  uint16_t tables = 0;
  if (!version || !reader.ReadU16BigEndian(tables) || !reader.Skip(6u)) {
    return false;
  }
  for (uint16_t i = 0; i < tables; ++i) {
    std::optional<base::span<const uint8_t, 16>> entry = reader.Read<16u>();
    if (!entry) {
      return false;
    }
    const std::string_view tag = base::as_string_view(entry->first<4u>());
    if (tag == "glyf" || tag == "CFF " || tag == "CFF2") {
      return true;
    }
  }
  return false;
}

// The glyphs as paths (TypefaceKind::kGlyphPaths), for a font HarfBuzz
// can't subset into one a viewer loads: always drawable.
sk_sp<SkData> GlyphPaths(SkTypeface& typeface,
                         const std::set<SkGlyphID>& glyphs) {
  // Outlines at units per em (as exact as the font), scaled to 1 em.
  const int upem = std::max(16, typeface.getUnitsPerEm());
  SkFont font(sk_ref_sp(&typeface), upem);
  font.setSubpixel(true);
  font.setHinting(SkFontHinting::kNone);
  font.setLinearMetrics(true);
  const float em = 1.0f / upem;
  SkFontMetrics metrics;
  font.getMetrics(&metrics);
  Writer out;
  out.F32(metrics.fAscent * em);
  out.F32(metrics.fDescent * em);
  out.F32(metrics.fLeading * em);
  out.F32(metrics.fTop * em);
  out.F32(metrics.fBottom * em);
  out.U32(base::checked_cast<uint32_t>(glyphs.size()));
  const SkMatrix to_em = SkMatrix::Scale(em, em);
  for (SkGlyphID glyph : glyphs) {
    SkScalar advance = 0;
    font.getWidths(base::span_from_ref(glyph), base::span_from_ref(advance));
    const SkPath path =
        font.getPath(glyph).value_or(SkPath()).makeTransform(to_em);
    sk_sp<SkData> bytes = path.serialize();
    out.U16(glyph);
    out.U16(0);
    out.F32(advance * em);
    out.U32(base::checked_cast<uint32_t>(bytes->size()));
    out.Bytes(skia::as_byte_span(*bytes));
  }
  return SkData::MakeWithCopy(out.bytes().data(), out.bytes().size());
}

hb_blob_t* ReferenceTable(hb_face_t*, hb_tag_t tag, void* typeface) {
  sk_sp<SkData> data = static_cast<SkTypeface*>(typeface)->copyTableData(tag);
  if (!data || !base::IsValueInRangeForNumericType<unsigned>(data->size())) {
    return nullptr;
  }
  const char* bytes = static_cast<const char*>(data->data());
  const unsigned size = static_cast<unsigned>(data->size());
  return hb_blob_create(bytes, size, HB_MEMORY_MODE_READONLY, data.release(),
                        [](void* table) { static_cast<SkData*>(table)->unref(); });
}

unsigned TableTags(const hb_face_t*,
                   unsigned start,
                   unsigned* count,
                   hb_tag_t* tags,
                   void* typeface) {
  const SkTypeface& face = *static_cast<SkTypeface*>(typeface);
  std::vector<SkFontTableTag> all(base::checked_cast<size_t>(
      std::max(0, face.countTables())));
  face.readTableTags(all);
  if (count) {
    const size_t from = std::min<size_t>(start, all.size());
    const size_t n = std::min<size_t>(*count, all.size() - from);
    // SAFETY: HarfBuzz gives room for `*count` tags.
    UNSAFE_BUFFERS(base::span<hb_tag_t> out(tags, *count));
    base::span(out).first(n).copy_from(base::span(all).subspan(from, n));
    *count = static_cast<unsigned>(n);
  }
  return static_cast<unsigned>(all.size());
}

// The typeface's glyphs for printable Latin-1 (what people type most).
void AddLatin1(const SkTypeface& typeface, std::set<SkGlyphID>& glyphs) {
  std::vector<SkUnichar> chars;
  for (SkUnichar c = 0x20; c <= 0xff; ++c) {
    if (c < 0x7f || c >= 0xa0) {
      chars.push_back(c);
    }
  }
  std::vector<SkGlyphID> ids(chars.size());
  typeface.unicharsToGlyphs(chars, ids);
  for (SkGlyphID id : ids) {
    if (id) {
      glyphs.insert(id);
    }
  }
}

using Axes = std::vector<SkFontArguments::VariationPosition::Coordinate>;

// Where a variable font's instance sits on its axes (empty if it isn't one).
Axes VariationOf(const SkTypeface& typeface) {
  Axes axes(base::checked_cast<size_t>(
      std::max(0, typeface.getVariationDesignPosition({}))));
  if (typeface.getVariationDesignPosition(axes) !=
      static_cast<int>(axes.size())) {
    axes.clear();
  }
  return axes;
}

// The typeface's font file cut down to `glyphs`, with their ids kept, as
// Chrome's Paint Preview does (components/paint_preview/common/
// subset_font.cc). Unlike there, a variable font is pinned to the
// instance drawn (so its variation tables go: San Francisco's alone are
// 6 MB), and the layout tables go too: the text is shaped already.
// Tables are read one by one, so a large font isn't copied whole.
// `pinned` says whether the axes were pinned. Null if HarfBuzz can't.
sk_sp<SkData> SubsetFont(SkTypeface& typeface,
                         const std::set<SkGlyphID>& glyphs,
                         const Axes& axes,
                         bool pin,
                         bool& pinned) {
  pinned = false;
  hb::unique_ptr<hb_face_t> face(hb_face_create_for_tables(
      &ReferenceTable, SkRef(&typeface),
      [](void* face) { static_cast<SkTypeface*>(face)->unref(); }));
  hb_face_set_get_table_tags_func(
      face.get(), &TableTags, SkRef(&typeface),
      [](void* face) { static_cast<SkTypeface*>(face)->unref(); });
  hb_face_set_upem(face.get(),
                   base::checked_cast<unsigned>(typeface.getUnitsPerEm()));
  hb_face_set_glyph_count(face.get(),
                          base::checked_cast<unsigned>(typeface.countGlyphs()));
  hb::unique_ptr<hb_subset_input_t> input(hb_subset_input_create_or_fail());
  if (!input) {
    return nullptr;
  }
  hb_set_t* keep = hb_subset_input_glyph_set(input.get());
  for (SkGlyphID glyph : glyphs) {
    hb_set_add(keep, glyph);
  }
  hb_subset_input_set_flags(input.get(), HB_SUBSET_FLAGS_RETAIN_GIDS);
  hb_set_t* drop =
      hb_subset_input_set(input.get(), HB_SUBSET_SETS_DROP_TABLE_TAG);
  for (hb_tag_t tag :
       {HB_TAG('G', 'S', 'U', 'B'), HB_TAG('G', 'P', 'O', 'S'),
        HB_TAG('G', 'D', 'E', 'F'), HB_TAG('B', 'A', 'S', 'E'),
        HB_TAG('J', 'S', 'T', 'F'), HB_TAG('M', 'A', 'T', 'H'),
        HB_TAG('m', 'o', 'r', 'x'), HB_TAG('m', 'o', 'r', 't'),
        HB_TAG('k', 'e', 'r', 'x'), HB_TAG('k', 'e', 'r', 'n'),
        HB_TAG('t', 'r', 'a', 'k'), HB_TAG('f', 'e', 'a', 't')}) {
    hb_set_add(drop, tag);
  }
  if (pin && !axes.empty()) {
    pinned = true;
    for (const auto& axis : axes) {
      pinned &= hb_subset_input_pin_axis_location(input.get(), face.get(),
                                                  axis.axis, axis.value);
    }
    if (!pinned) {
      return nullptr;
    }
  }
  hb::unique_ptr<hb_face_t> subset(hb_subset_or_fail(face.get(), input.get()));
  if (!subset) {
    pinned = false;
    return nullptr;
  }
  hb::unique_ptr<hb_blob_t> blob(hb_face_reference_blob(subset.get()));
  unsigned length = 0;
  const char* data = hb_blob_get_data(blob.get(), &length);
  if (!data || !length) {
    pinned = false;
    return nullptr;
  }
  return SkData::MakeWithCopy(data, length);
}

// ---- The stream ---------------------------------------------------------

// A typeface the stream has seen.
struct TypefaceState {
  sk_sp<SkTypeface> typeface;  // keeps its id from being reused
  bool bitmap = false;         // glyphs go as images
  std::set<SkGlyphID> used;    // by everything recorded so far
  std::set<SkGlyphID> sent;    // in the font data the viewer has
  bool sent_any = false;
};

// A glyph drawn as an image (color emoji).
struct GlyphImage {
  uint64_t id = 0;
  sk_sp<SkImage> image;
  SkRect bounds;  // px at the size drawn, from the glyph's origin
};

class Stream;

// Builds one message: records the fragments, and collects the fonts and
// images they use. Lives for one Stream::Encode().
class Builder {
 public:
  Builder(Stream& stream, const Frame& frame) : stream_(stream), frame_(frame) {}
  Builder(const Builder&) = delete;
  Builder& operator=(const Builder&) = delete;

  // `rect` of the layer's display list, in layer px.
  sk_sp<SkPicture> Record(const LayerState& layer, const gfx::Rect& rect);
  void WriteFragment(Writer& body,
                     int layer_id,
                     const gfx::Rect& rect,
                     bool replace,
                     const SkPicture& picture);
  // A scrollbar's part as a picture, serialized as fragments are.
  sk_sp<SkData> Part(const cc::PaintRecord& record, const gfx::Size& size);
  // A solid color thumb, as a 1x1 picture (stretched to the thumb).
  sk_sp<SkData> Part(const SkColor4f& color);
  // The fonts the fragments need (images are written as they're met).
  void WriteTypefaces();

  Writer& resources() { return resources_; }

  // For the canvas and the image provider.
  TypefaceState& Typeface(SkTypeface* typeface);
  const GlyphImage* Glyph(const SkFont& font, SkGlyphID glyph, float size);
  void AddImage(const sk_sp<SkImage>& image, uint64_t id, bool encoded_ok);
  const cc::AnimatedImageFrameIndexMap* frame_indexes() const {
    return frame_->frame_indexes.get();
  }

 private:
  struct ImageRef {
    uint64_t id = 0;
    sk_sp<SkImage> image;
    bool encoded_ok = true;  // false: an animated image's frame
  };

  sk_sp<SkData> Serialize(const SkPicture& picture);
  static SkSerialReturnType SerializeImage(SkImage* image, void* builder);
  static SkSerialReturnType SerializeTypeface(SkTypeface* typeface,
                                              void* builder);
  void WriteImage(const ImageRef& ref);

  const raw_ref<Stream> stream_;
  const raw_ref<const Frame> frame_;
  Writer resources_;
  // Images met while recording, by SkImage id.
  std::map<uint32_t, ImageRef> images_;
  // Typefaces the pictures refer to.
  std::set<SkTypefaceID> typefaces_;
};

// Hands cc's raster the page's images as they are (lazy, not decoded), and
// remembers which PaintImage each SkImage is, for its id.
class ImageProvider : public cc::ImageProvider {
 public:
  explicit ImageProvider(Builder& builder) : builder_(builder) {}

  ScopedResult GetRasterContent(const cc::DrawImage& draw_image) override {
    const cc::PaintImage& image = draw_image.paint_image();
    if (image.IsPaintWorklet() || image.IsDeferredPaintRecord()) {
      return ScopedResult();  // drawn at raster by script: not ours
    }
    size_t frame = cc::PaintImage::kDefaultFrameIndex;
    if (const cc::AnimatedImageFrameIndexMap* frames =
            builder_->frame_indexes()) {
      auto it = frames->find(image.stable_id());
      if (it != frames->end()) {
        frame = it->second;
      }
    }
    sk_sp<SkImage> sk_image =
        image.IsTextureBacked()
            ? image.GetSwSkImage()
            : image.GetSkImageForFrame(
                  frame, cc::PaintImage::kDefaultGeneratorClientId);
    if (!sk_image) {
      return ScopedResult();
    }
    // Decoded images have no content id: their pixels are their SkImage.
    const uint32_t content =
        image.IsLazyGenerated()
            ? static_cast<uint32_t>(image.GetContentIdForFrame(frame))
            : sk_image->uniqueID();
    const uint64_t id =
        (uint64_t{static_cast<uint32_t>(image.stable_id())} << 32) | content;
    builder_->AddImage(sk_image, id, /*encoded_ok=*/image.FrameCount() <= 1);
    return ScopedResult(cc::DecodedDrawImage(
        std::move(sk_image), nullptr, SkSize::Make(0, 0), SkSize::Make(1, 1),
        draw_image.filter_quality(), /*is_budgeted=*/true));
  }

 private:
  const raw_ref<Builder> builder_;
};

// Forwards a layer's raster into the recorder, noting the glyphs each font
// draws, and turning color emoji into images.
class RecordingCanvas : public SkNWayCanvas {
 public:
  RecordingCanvas(const gfx::Rect& rect, SkCanvas* target, Builder& builder)
      : SkNWayCanvas(rect.right(), rect.bottom()), builder_(builder) {
    addCanvas(target);
  }

 protected:
  void onDrawTextBlob(const SkTextBlob* blob,
                      SkScalar x,
                      SkScalar y,
                      const SkPaint& paint) override {
    bool bitmap = false;
    for (SkTextBlobRunIterator it(blob); !it.done(); it.next()) {
      SkTypeface* typeface = it.font().getTypeface();
      if (!typeface) {
        continue;
      }
      TypefaceState& state = builder_->Typeface(typeface);
      if (state.bitmap) {
        bitmap = true;
        continue;
      }
      for (SkGlyphID glyph : Glyphs(it)) {
        state.used.insert(glyph);
      }
    }
    if (!bitmap) {
      SkNWayCanvas::onDrawTextBlob(blob, x, y, paint);
      return;
    }
    // Run by run: emoji as images, the rest as text.
    for (SkTextBlobRunIterator it(blob); !it.done(); it.next()) {
      SkTypeface* typeface = it.font().getTypeface();
      if (typeface && builder_->Typeface(typeface).bitmap &&
          DrawGlyphImages(it, x, y, paint)) {
        continue;
      }
      if (sk_sp<SkTextBlob> run = OneRun(it)) {
        SkNWayCanvas::onDrawTextBlob(run.get(), x, y, paint);
      }
    }
  }

 private:
  using Positioning = SkTextBlobRunIterator::GlyphPositioning;

  static base::span<const SkGlyphID> Glyphs(const SkTextBlobRunIterator& it) {
    // SAFETY: a run holds glyphCount() glyphs.
    return UNSAFE_BUFFERS(base::span(it.glyphs(), it.glyphCount()));
  }
  static base::span<const SkScalar> Scalars(const SkTextBlobRunIterator& it) {
    // SAFETY: and scalarsPerGlyph() positions for each.
    return UNSAFE_BUFFERS(
        base::span(it.pos(), it.glyphCount() * it.scalarsPerGlyph()));
  }

  // The run as a blob of its own.
  static sk_sp<SkTextBlob> OneRun(const SkTextBlobRunIterator& it) {
    SkTextBlobBuilder builder;
    const SkFont& font = it.font();
    const int count = base::checked_cast<int>(it.glyphCount());
    const SkPoint offset = it.offset();
    const base::span<const SkScalar> pos = Scalars(it);
    const SkTextBlobBuilder::RunBuffer* run = nullptr;
    size_t scalars = 0;
    switch (it.positioning()) {
      case Positioning::kDefault_Positioning:
        run = &builder.allocRun(font, count, offset.x(), offset.y());
        break;
      case Positioning::kHorizontal_Positioning:
        run = &builder.allocRunPosH(font, count, offset.y());
        scalars = 1;
        break;
      case Positioning::kFull_Positioning:
        run = &builder.allocRunPos(font, count);
        scalars = 2;
        break;
      case Positioning::kRSXform_Positioning:
        run = &builder.allocRunRSXform(font, count);
        scalars = 4;
        break;
    }
    // SAFETY: the builder made room for `count` glyphs and their positions.
    UNSAFE_BUFFERS(base::span<SkGlyphID> glyphs(run->glyphs, it.glyphCount());
                   base::span<SkScalar> out(run->pos, pos.size()));
    glyphs.copy_from(Glyphs(it));
    out.copy_from(pos);
    if (it.positioning() == Positioning::kFull_Positioning) {
      for (size_t i = 0; i < out.size(); i += scalars) {
        out[i] += offset.x();
        out[i + 1] += offset.y();
      }
    } else if (it.positioning() == Positioning::kRSXform_Positioning) {
      for (size_t i = 0; i < out.size(); i += scalars) {
        out[i + 2] += offset.x();
        out[i + 3] += offset.y();
      }
    }
    return builder.make();
  }

  // Each glyph as an image drawn where the glyph would be. False if the
  // run can't be (rotated glyphs): it then goes as text.
  bool DrawGlyphImages(const SkTextBlobRunIterator& it,
                       SkScalar x,
                       SkScalar y,
                       const SkPaint& paint) {
    const base::span<const SkGlyphID> glyphs = Glyphs(it);
    const base::span<const SkScalar> pos = Scalars(it);
    const SkPoint offset = it.offset();
    std::vector<SkPoint> points(glyphs.size());
    switch (it.positioning()) {
      case Positioning::kDefault_Positioning: {
        std::vector<SkScalar> widths(glyphs.size());
        it.font().getWidths(glyphs, widths);
        SkScalar advance = 0;
        for (size_t i = 0; i < glyphs.size(); ++i) {
          points[i] = {advance, 0};
          advance += widths[i];
        }
        break;
      }
      case Positioning::kHorizontal_Positioning:
        for (size_t i = 0; i < glyphs.size(); ++i) {
          points[i] = {pos[i], 0};
        }
        break;
      case Positioning::kFull_Positioning:
        for (size_t i = 0; i < glyphs.size(); ++i) {
          points[i] = {pos[2 * i], pos[2 * i + 1]};
        }
        break;
      case Positioning::kRSXform_Positioning:
        return false;
    }
    float scale = getLocalToDeviceAs3x3().getMaxScale();
    if (!(scale > 0)) {
      scale = 1;
    }
    // Quarter px steps, so a zoom doesn't make a new image every frame.
    const float size = std::round(it.font().getSize() * scale * 4) / 4;
    if (size <= 0) {
      return true;
    }
    const float to_local = it.font().getSize() / size;
    SkPaint image_paint;
    image_paint.setAlphaf(paint.getAlphaf());
    image_paint.setBlendMode(paint.asBlendMode().value_or(SkBlendMode::kSrcOver));
    for (size_t i = 0; i < glyphs.size(); ++i) {
      const GlyphImage* glyph = builder_->Glyph(it.font(), glyphs[i], size);
      if (!glyph) {
        continue;
      }
      const SkPoint origin = points[i] + offset + SkPoint{x, y};
      const SkRect dst = SkRect::MakeXYWH(
          origin.x() + glyph->bounds.left() * to_local,
          origin.y() + glyph->bounds.top() * to_local,
          glyph->bounds.width() * to_local, glyph->bounds.height() * to_local);
      drawImageRect(glyph->image, dst,
                    SkSamplingOptions(SkFilterMode::kLinear), &image_paint);
    }
    return true;
  }

  const raw_ref<Builder> builder_;
};

// One live stream. Made on the main thread; everything else runs on its
// own sequence (a worker), where it's destroyed too.
class Stream : public base::RefCountedDeleteOnSequence<Stream>,
               public mojom::SkiaStreamControl {
 public:
  Stream(int host_id, uint32_t in_flight)
      : base::RefCountedDeleteOnSequence<Stream>(
            base::ThreadPool::CreateSequencedTaskRunner(
                {base::TaskPriority::USER_VISIBLE,
                 base::TaskShutdownBehavior::SKIP_ON_SHUTDOWN})),
        host_id_(host_id),
        in_flight_(std::clamp<int>(static_cast<int>(in_flight), 1, 8)),
        credits_(in_flight_) {}
  Stream(const Stream&) = delete;
  Stream& operator=(const Stream&) = delete;

  int host_id() const { return host_id_; }

  // Any thread.
  void Init(mojo::PendingRemote<mojom::SkiaStreamClient> client,
            mojo::PendingReceiver<mojom::SkiaStreamControl> control) {
    owning_task_runner()->PostTask(
        FROM_HERE, base::BindOnce(&Stream::DoInit, this, std::move(client),
                                  std::move(control)));
  }
  void OnFrame(scoped_refptr<const Frame> frame) {
    owning_task_runner()->PostTask(
        FROM_HERE, base::BindOnce(&Stream::DoFrame, this, std::move(frame)));
  }
  void Close() {
    owning_task_runner()->PostTask(FROM_HERE,
                                   base::BindOnce(&Stream::DoClose, this));
  }

 private:
  friend class base::RefCountedDeleteOnSequence<Stream>;
  friend class base::DeleteHelper<Stream>;
  friend class Builder;

  struct SentLayer {
    Placement placement;
    bool placed = false;
    bool content = false;
    int fragments = 0;  // since the last whole one
    // Scrollbars: what was sent, and the pictures' bytes.
    std::optional<ScrollbarLook> scrollbar;
    sk_sp<SkData> thumb;
    sk_sp<SkData> track;
  };
  using LayerKey = std::tuple<int, LayerKind, int, int>;  // id, kind, w, h

  ~Stream() override = default;

  void DoInit(mojo::PendingRemote<mojom::SkiaStreamClient> client,
              mojo::PendingReceiver<mojom::SkiaStreamControl> control) {
    client_.Bind(std::move(client));
    control_.Bind(std::move(control));
    client_.set_disconnect_handler(
        base::BindOnce(&Stream::DoClose, base::Unretained(this)));
    control_.set_disconnect_handler(
        base::BindOnce(&Stream::DoClose, base::Unretained(this)));
  }

  void DoFrame(scoped_refptr<const Frame> frame);
  void DoClose();

  // mojom::SkiaStreamControl:
  void Ack() override {
    credits_ = std::min(credits_ + 1, in_flight_);
    MaybeSend();
  }

  void MaybeSend() {
    if (closed_ || !latest_ || credits_ <= 0 || !client_.is_bound()) {
      return;
    }
    std::vector<uint8_t> message = Encode(*latest_);
    latest_.reset();
    pending_.clear();
    if (message.empty()) {
      return;  // nothing changed for the viewer
    }
    --credits_;
    client_->OnMessage(mojo_base::BigBuffer(message));
  }

  std::vector<uint8_t> Encode(const Frame& frame);

  const int host_id_;
  const int in_flight_;
  int credits_;
  bool closed_ = false;
  mojo::Remote<mojom::SkiaStreamClient> client_;
  mojo::Receiver<mojom::SkiaStreamControl> control_{this};

  // The newest frame not sent yet, and what changed since the last message.
  scoped_refptr<const Frame> latest_;
  std::map<int, cc::Region> pending_;

  // What the viewer has.
  uint64_t number_ = 0;
  std::vector<LayerKey> layers_;
  std::map<int, SentLayer> sent_;
  std::vector<Scroller> scrollers_;
  std::vector<std::pair<int, int>> layer_scrollers_;  // layer, scroller
  std::vector<Group> groups_;
  std::vector<std::pair<int, int>> layer_groups_;  // layer, group
  std::set<uint64_t> images_;
  std::map<SkTypefaceID, TypefaceState> typefaces_;
  std::map<std::tuple<SkTypefaceID, SkGlyphID, int>, GlyphImage> glyphs_;
  uint64_t next_image_id_ = kOwnImageIds;
};

// ---- Builder ------------------------------------------------------------

TypefaceState& Builder::Typeface(SkTypeface* typeface) {
  auto [it, added] = stream_->typefaces_.try_emplace(typeface->uniqueID());
  if (added) {
    it->second.typeface = sk_ref_sp(typeface);
    it->second.bitmap = HasBitmapGlyphs(*typeface);
  }
  return it->second;
}

const GlyphImage* Builder::Glyph(const SkFont& font,
                                 SkGlyphID glyph,
                                 float size) {
  const auto key = std::make_tuple(font.getTypeface()->uniqueID(), glyph,
                                   static_cast<int>(size * 4));
  auto [it, added] = stream_->glyphs_.try_emplace(key);
  GlyphImage& out = it->second;
  if (added) {
    SkFont sized = font;
    sized.setSize(size);
    sized.setSubpixel(false);
    sized.setEdging(SkFont::Edging::kAntiAlias);
    SkRect bounds;
    sized.getBounds(base::span_from_ref(glyph), base::span_from_ref(bounds),
                    nullptr);
    const SkIRect pixels = bounds.roundOut();
    if (!pixels.isEmpty() && pixels.width() <= 1024 &&
        pixels.height() <= 1024) {
      if (sk_sp<SkSurface> surface = SkSurfaces::Raster(
              SkImageInfo::MakeN32Premul(pixels.width(), pixels.height()))) {
        surface->getCanvas()->drawSimpleText(
            &glyph, sizeof(glyph), SkTextEncoding::kGlyphID, -pixels.left(),
            -pixels.top(), sized, SkPaint());
        out.image = surface->makeImageSnapshot();
        out.bounds = SkRect::Make(pixels);
        out.id = stream_->next_image_id_++;
      }
    }
  }
  if (!out.image) {
    return nullptr;
  }
  AddImage(out.image, out.id, /*encoded_ok=*/false);
  return &out;
}

void Builder::AddImage(const sk_sp<SkImage>& image,
                       uint64_t id,
                       bool encoded_ok) {
  images_.insert_or_assign(image->uniqueID(), ImageRef{id, image, encoded_ok});
}

sk_sp<SkPicture> Builder::Record(const LayerState& layer,
                                 const gfx::Rect& rect) {
  SkPictureRecorder recorder;
  SkCanvas* target = recorder.beginRecording(gfx::RectToSkRect(rect));
  RecordingCanvas canvas(rect, target, *this);
  // A fragment replaces what the viewer had in its rect, as a re-rastered
  // tile does.
  canvas.clipRect(gfx::RectToSkRect(rect));
  canvas.drawColor(layer.clear_color, SkBlendMode::kSrc);
  if (layer.recording_scale != 1) {
    canvas.scale(1 / layer.recording_scale, 1 / layer.recording_scale);
  }
  ImageProvider provider(*this);
  layer.list->Raster(&canvas, &provider,
                     layer.raster_values.scroll_offsets.empty()
                         ? nullptr
                         : &layer.raster_values);
  return recorder.finishRecordingAsPicture();
}

// static
SkSerialReturnType Builder::SerializeImage(SkImage* image, void* context) {
  Builder& builder = *static_cast<Builder*>(context);
  auto it = builder.images_.find(image->uniqueID());
  if (it == builder.images_.end()) {
    // Not one cc named (an image inside a filter, say): ours, for this
    // message only.
    it = builder.images_
             .try_emplace(image->uniqueID(),
                          ImageRef{builder.stream_->next_image_id_++,
                                   sk_ref_sp(image), true})
             .first;
  }
  if (builder.stream_->images_.insert(it->second.id).second) {
    builder.WriteImage(it->second);
  }
  const std::array<uint8_t, 8> id = base::U64ToLittleEndian(it->second.id);
  return SkData::MakeWithCopy(id.data(), id.size());
}

// static
SkSerialReturnType Builder::SerializeTypeface(SkTypeface* typeface,
                                              void* context) {
  Builder& builder = *static_cast<Builder*>(context);
  builder.Typeface(typeface);
  builder.typefaces_.insert(typeface->uniqueID());
  const std::array<uint8_t, 4> id =
      base::U32ToLittleEndian(typeface->uniqueID());
  return SkData::MakeWithCopy(id.data(), id.size());
}

void Builder::WriteImage(const ImageRef& ref) {
  sk_sp<const SkData> bytes;
  ImageEncoding encoding = ImageEncoding::kOriginal;
  if (ref.encoded_ok) {
    bytes = ref.image->refEncodedData();
  }
  if (!bytes) {
    bytes = skia::EncodePngAsSkData(nullptr, ref.image.get());
    encoding = ImageEncoding::kPng;
  }
  resources_.BeginRecord(Record::kImage);
  resources_.U64(ref.id);
  resources_.U32(base::checked_cast<uint32_t>(ref.image->width()));
  resources_.U32(base::checked_cast<uint32_t>(ref.image->height()));
  resources_.U8(static_cast<uint8_t>(encoding));
  resources_.U8(0);
  resources_.U8(0);
  resources_.U8(0);
  if (bytes) {
    resources_.Bytes(skia::as_byte_span(*bytes));
  }
  resources_.EndRecord();
}

sk_sp<SkData> Builder::Serialize(const SkPicture& picture) {
  SkSerialProcs procs;
  procs.fImageProc = &Builder::SerializeImage;
  procs.fImageCtx = this;
  procs.fTypefaceProc = &Builder::SerializeTypeface;
  procs.fTypefaceCtx = this;
  return picture.serialize(&procs);
}

sk_sp<SkData> Builder::Part(const cc::PaintRecord& record,
                            const gfx::Size& size) {
  SkPictureRecorder recorder;
  const SkRect bounds = gfx::RectToSkRect(gfx::Rect(size));
  RecordingCanvas canvas(gfx::Rect(size), recorder.beginRecording(bounds),
                         *this);
  ImageProvider provider(*this);
  record.Playback(&canvas, cc::PlaybackParams(&provider));
  return Serialize(*recorder.finishRecordingAsPicture());
}

sk_sp<SkData> Builder::Part(const SkColor4f& color) {
  SkPictureRecorder recorder;
  SkPaint paint(color);
  recorder.beginRecording(SkRect::MakeWH(1, 1))
      ->drawRect(SkRect::MakeWH(1, 1), paint);
  return Serialize(*recorder.finishRecordingAsPicture());
}

void Builder::WriteFragment(Writer& body,
                            int layer_id,
                            const gfx::Rect& rect,
                            bool replace,
                            const SkPicture& picture) {
  sk_sp<const SkData> data = Serialize(picture);
  body.BeginRecord(Record::kFragment);
  body.U32(base::checked_cast<uint32_t>(layer_id));
  body.U8(replace ? kReplace : 0);
  body.U8(0);
  body.U8(0);
  body.U8(0);
  body.I32(rect.x());
  body.I32(rect.y());
  body.I32(rect.width());
  body.I32(rect.height());
  if (data) {
    body.Bytes(skia::as_byte_span(*data));
  }
  body.EndRecord();
}

void Builder::WriteTypefaces() {
  for (SkTypefaceID id : typefaces_) {
    TypefaceState& state = stream_->typefaces_[id];
    if (state.sent_any && std::ranges::includes(state.sent, state.used)) {
      continue;  // the viewer's copy has every glyph
    }
    SkTypeface& typeface = *state.typeface;
    if (state.sent_any && !state.bitmap) {
      // Its glyphs grew (text changed, say typing): this time send every
      // Latin-1 letter too, so the next keystrokes don't resend it.
      AddLatin1(typeface, state.used);
    }
    Axes axes = VariationOf(typeface);
    sk_sp<SkData> data;
    if (!state.bitmap) {
      bool pinned = false;
      // A pinned instance if HarfBuzz can make one, else the variable
      // font with its axes.
      data = SubsetFont(typeface, state.used, axes, /*pin=*/true, pinned);
      if ((!data || !HasOutlines(*data)) && !axes.empty()) {
        data = SubsetFont(typeface, state.used, axes, /*pin=*/false, pinned);
      }
      if (data && !HasOutlines(*data)) {
        data.reset();
      }
      if (pinned) {
        axes.clear();
      }
    }
    // Else the glyphs as paths (the instance drawn: no axes).
    const TypefaceKind kind =
        data ? TypefaceKind::kFontData : TypefaceKind::kGlyphPaths;
    if (!data) {
      data = GlyphPaths(typeface, state.used);
      axes.clear();
    }
    SkString family;
    typeface.getFamilyName(&family);

    resources_.BeginRecord(Record::kTypeface);
    resources_.U32(id);
    resources_.U8(static_cast<uint8_t>(kind));
    resources_.U8(0);
    resources_.U8(0);
    resources_.U8(0);
    resources_.U32(0);  // collection index (a subset is one font)
    resources_.U32(base::checked_cast<uint32_t>(axes.size()));
    for (const auto& axis : axes) {
      resources_.U32(axis.axis);
      resources_.F32(axis.value);
    }
    resources_.String(std::string_view(family.c_str(), family.size()));
    if (data) {
      resources_.Bytes(skia::as_byte_span(*data));
    }
    resources_.EndRecord();
    state.sent = state.used;
    state.sent_any = true;
  }
}

// ---- Stream -------------------------------------------------------------

void Stream::DoFrame(scoped_refptr<const Frame> frame) {
  if (closed_) {
    return;
  }
  for (const LayerState& layer : frame->layers) {
    if (!layer.invalidation.IsEmpty()) {
      pending_[layer.id].Union(layer.invalidation);
    }
  }
  latest_ = std::move(frame);
  MaybeSend();
}

std::vector<uint8_t> Stream::Encode(const Frame& frame) {
  const bool snapshot = number_ == 0;
  Builder builder(*this, frame);
  Writer body;

  // The layers, when they change.
  std::vector<LayerKey> layers;
  for (const LayerState& layer : frame.layers) {
    layers.emplace_back(layer.id, layer.kind, layer.bounds.width(),
                        layer.bounds.height());
  }
  if (snapshot || layers != layers_) {
    body.BeginRecord(Record::kLayers);
    body.U32(base::checked_cast<uint32_t>(layers.size()));
    for (const LayerState& layer : frame.layers) {
      body.U32(base::checked_cast<uint32_t>(layer.id));
      body.U8(static_cast<uint8_t>(layer.kind));
      body.U8(0);
      body.U8(0);
      body.U8(0);
      body.U32(base::checked_cast<uint32_t>(layer.bounds.width()));
      body.U32(base::checked_cast<uint32_t>(layer.bounds.height()));
    }
    body.EndRecord();
    layers_ = std::move(layers);
    std::erase_if(sent_, [&](const auto& entry) {
      return !std::ranges::any_of(frame.layers, [&](const LayerState& layer) {
        return layer.id == entry.first;
      });
    });
  }

  // Content: fragments where it changed, all of it for a new layer.
  for (const LayerState& layer : frame.layers) {
    if (layer.kind != LayerKind::kPicture || !layer.list) {
      continue;
    }
    SentLayer& sent = sent_[layer.id];
    const gfx::Rect whole(layer.bounds);
    bool replace = !sent.content;
    std::vector<gfx::Rect> rects;
    if (!replace) {
      auto it = pending_.find(layer.id);
      if (it == pending_.end()) {
        continue;
      }
      cc::Region region = it->second;
      region.Intersect(whole);
      if (region.IsEmpty()) {
        continue;
      }
      for (gfx::Rect rect : region) {
        rects.push_back(rect);
      }
      if (rects.size() > kMaxRects) {
        rects = {region.bounds()};
      }
      gfx::Rect recorded = layer.recorded;
      recorded.Intersect(whole);
      uint64_t area = 0;
      for (const gfx::Rect& rect : rects) {
        area += rect.size().Area64();
      }
      replace = sent.fragments + static_cast<int>(rects.size()) >
                    kMaxFragments ||
                area * 2 > recorded.size().Area64();
    }
    if (replace) {
      rects = {whole};
    }
    for (const gfx::Rect& rect : rects) {
      sk_sp<SkPicture> picture = builder.Record(layer, rect);
      builder.WriteFragment(body, layer.id, rect, replace, *picture);
    }
    sent.content = true;
    sent.fragments =
        replace ? 0 : sent.fragments + static_cast<int>(rects.size());
  }

  // Scrollbars, where they changed: the thumb's place, and the pictures
  // when Blink painted them differently.
  Writer scrollbars;
  uint32_t scrollbar_count = 0;
  for (const LayerState& layer : frame.layers) {
    if (!layer.scrollbar) {
      continue;
    }
    const ScrollbarLook& look = *layer.scrollbar;
    SentLayer& sent = sent_[layer.id];
    const ScrollbarLook* before = sent.scrollbar ? &*sent.scrollbar : nullptr;
    auto ops = [](const std::optional<cc::PaintRecord>& record) {
      return record ? &record->buffer() : nullptr;
    };
    uint8_t parts = 0;
    if (!before || ops(before->thumb_record) != ops(look.thumb_record) ||
        before->thumb_size != look.thumb_size ||
        before->thumb_color != look.thumb_color) {
      sk_sp<SkData> thumb =
          look.thumb_record ? builder.Part(*look.thumb_record, look.thumb_size)
          : look.thumb_color ? builder.Part(*look.thumb_color)
                             : nullptr;
      if (thumb && (!sent.thumb || !thumb->equals(sent.thumb.get()))) {
        parts |= kThumbPicture;
        sent.thumb = std::move(thumb);
      }
    }
    if (!before || ops(before->track_record) != ops(look.track_record)) {
      sk_sp<SkData> track =
          look.track_record ? builder.Part(*look.track_record, layer.bounds)
                            : nullptr;
      // No track (none painted): an empty picture.
      if (!track) {
        track = builder.Part(cc::PaintRecord(), layer.bounds);
      }
      if (!sent.track || !track->equals(sent.track.get())) {
        parts |= kTrackPicture;
        sent.track = std::move(track);
      }
    }
    if (before && !parts && before->SamePlace(look)) {
      sent.scrollbar = look;  // keeps the records it came from
      continue;
    }
    sent.scrollbar = look;
    ++scrollbar_count;
    scrollbars.U32(base::checked_cast<uint32_t>(layer.id));
    scrollbars.U8(look.vertical ? 1 : 0);
    scrollbars.U8(parts);
    scrollbars.U8(0);
    scrollbars.U8(0);
    scrollbars.U32(base::checked_cast<uint32_t>(std::max(0, look.scroller)));
    scrollbars.F32(look.thumb.x());
    scrollbars.F32(look.thumb.y());
    scrollbars.F32(look.thumb.width());
    scrollbars.F32(look.thumb.height());
    scrollbars.F32(look.thumb_opacity);
    scrollbars.F32(look.travel);
    if (parts & kThumbPicture) {
      const gfx::Size size =
          look.thumb_record ? look.thumb_size : gfx::Size(1, 1);
      scrollbars.F32(size.width());
      scrollbars.F32(size.height());
      scrollbars.U32(base::checked_cast<uint32_t>(sent.thumb->size()));
      scrollbars.Bytes(skia::as_byte_span(*sent.thumb));
    }
    if (parts & kTrackPicture) {
      scrollbars.U32(base::checked_cast<uint32_t>(sent.track->size()));
      scrollbars.Bytes(skia::as_byte_span(*sent.track));
    }
  }
  if (scrollbar_count) {
    body.BeginRecord(Record::kScrollbars);
    body.U32(scrollbar_count);
    body.Bytes(scrollbars.bytes());
    body.EndRecord();
  }

  // Placement: whole for a layer the viewer hasn't placed, else only
  // what changed (a scroll or a compositor animation moves a translation,
  // an opacity).
  std::vector<const LayerState*> placed;
  Writer changes;
  uint32_t changed = 0;
  for (const LayerState& layer : frame.layers) {
    SentLayer& sent = sent_[layer.id];
    if (snapshot || !sent.placed) {
      placed.push_back(&layer);
    } else if (sent.placement != layer.placement) {
      const PropertyFields before = Fields(sent.placement);
      const PropertyFields now = Fields(layer.placement);
      uint8_t fields = 0;
      if (before.transform != now.transform) {
        bool translation = true;
        for (size_t i = 0; i < now.transform.size(); ++i) {
          translation &= i == 3 || i == 7 ||
                         before.transform[i] == now.transform[i];
        }
        fields |= translation ? kChangedTranslation : kChangedTransform;
      }
      if (before.clip != now.clip) {
        fields |= kChangedClip;
      }
      if (before.opacity != now.opacity) {
        fields |= kChangedOpacity;
      }
      if (before.color != now.color) {
        fields |= kChangedColor;
      }
      if (fields) {
        ++changed;
        changes.U32(base::checked_cast<uint32_t>(layer.id));
        changes.U8(fields);
        changes.U8(0);
        changes.U8(0);
        changes.U8(0);
        if (fields & kChangedTranslation) {
          changes.F32(now.transform[3]);
          changes.F32(now.transform[7]);
        }
        if (fields & kChangedTransform) {
          for (float value : now.transform) {
            changes.F32(value);
          }
        }
        if (fields & kChangedClip) {
          for (float value : now.clip) {
            changes.F32(value);
          }
        }
        if (fields & kChangedOpacity) {
          changes.F32(now.opacity);
        }
        if (fields & kChangedColor) {
          for (float value : now.color) {
            changes.F32(value);
          }
        }
      }
    }
    sent.placement = layer.placement;
    sent.placed = true;
  }
  if (!placed.empty()) {
    body.BeginRecord(Record::kProperties);
    body.U32(base::checked_cast<uint32_t>(placed.size()));
    for (const LayerState* layer : placed) {
      const PropertyFields p = Fields(layer->placement);
      body.U32(base::checked_cast<uint32_t>(layer->id));
      for (float value : p.transform) {
        body.F32(value);
      }
      for (float value : p.clip) {
        body.F32(value);
      }
      body.F32(p.opacity);
      for (float value : p.color) {
        body.F32(value);
      }
    }
    body.EndRecord();
  }
  if (changed) {
    body.BeginRecord(Record::kPropertyChanges);
    body.U32(changed);
    body.Bytes(changes.bytes());
    body.EndRecord();
  }

  // Scrolling: the scrollers and which layers each moves, when that
  // changed (offsets do with every scrolled frame).
  std::vector<std::pair<int, int>> layer_scrollers;
  for (const LayerState& layer : frame.layers) {
    if (layer.scroller) {
      layer_scrollers.emplace_back(layer.id, layer.scroller);
    }
  }
  if ((snapshot && !frame.scrollers.empty()) ||
      frame.scrollers != scrollers_ || layer_scrollers != layer_scrollers_) {
    body.BeginRecord(Record::kScrolling);
    body.U32(base::checked_cast<uint32_t>(frame.scrollers.size()));
    for (const Scroller& s : frame.scrollers) {
      body.U32(base::checked_cast<uint32_t>(s.id));
      body.U32(base::checked_cast<uint32_t>(s.parent));
      body.F32(s.offset.x());
      body.F32(s.offset.y());
      body.F32(s.max.x());
      body.F32(s.max.y());
      body.F32(s.container.x());
      body.F32(s.container.y());
      body.F32(s.container.width());
      body.F32(s.container.height());
      body.F32(s.scale);
    }
    body.U32(base::checked_cast<uint32_t>(layer_scrollers.size()));
    for (const auto& [layer, scroller] : layer_scrollers) {
      body.U32(base::checked_cast<uint32_t>(layer));
      body.U32(base::checked_cast<uint32_t>(scroller));
    }
    body.EndRecord();
    scrollers_ = frame.scrollers;
    layer_scrollers_ = std::move(layer_scrollers);
  }

  // Groups, when they change.
  std::vector<std::pair<int, int>> layer_groups;
  for (const LayerState& layer : frame.layers) {
    if (layer.group) {
      layer_groups.emplace_back(layer.id, layer.group);
    }
  }
  if (frame.groups != groups_ || layer_groups != layer_groups_) {
    body.BeginRecord(Record::kGroups);
    body.U32(base::checked_cast<uint32_t>(frame.groups.size()));
    for (const Group& group : frame.groups) {
      body.U32(base::checked_cast<uint32_t>(group.id));
      body.U32(base::checked_cast<uint32_t>(group.parent));
      body.U8(static_cast<uint8_t>(group.blend));
      body.U8(0);
      body.U8(0);
      body.U8(0);
    }
    body.U32(base::checked_cast<uint32_t>(layer_groups.size()));
    for (const auto& [layer, group] : layer_groups) {
      body.U32(base::checked_cast<uint32_t>(layer));
      body.U32(base::checked_cast<uint32_t>(group));
    }
    body.EndRecord();
    groups_ = frame.groups;
    layer_groups_ = std::move(layer_groups);
  }

  builder.WriteTypefaces();
  Writer& resources = builder.resources();
  if (!snapshot && body.records() == 0 && resources.records() == 0) {
    return {};
  }

  Header header;
  header.version = kVersion;
  header.flags = snapshot ? kSnapshot : 0;
  header.number = ++number_;
  header.time_us =
      static_cast<uint64_t>((frame.time - base::TimeTicks()).InMicroseconds());
  header.width = base::checked_cast<uint32_t>(frame.viewport.width());
  header.height = base::checked_cast<uint32_t>(frame.viewport.height());
  header.scale = frame.scale;
  header.background = {frame.background.fR, frame.background.fG,
                       frame.background.fB, frame.background.fA};
  header.records =
      base::checked_cast<uint32_t>(resources.records() + body.records());
  Writer message;
  WriteHeader(message, header);
  message.Bytes(resources.bytes());
  message.Bytes(body.bytes());
  return std::move(message.bytes());
}

// ---- The hub: cc's observer ---------------------------------------------

class Hub : public cc::LayerTreeHostImpl::EmbedderObserver {
 public:
  static Hub& Get() {
    static base::NoDestructor<Hub> hub;
    return *hub;
  }

  void Add(int host_id,
           scoped_refptr<Stream> stream,
           scoped_refptr<base::SingleThreadTaskRunner> compositor) {
    {
      base::AutoLock lock(lock_);
      hosts_[host_id].streams.push_back(std::move(stream));
      any_.store(true, std::memory_order_relaxed);
    }
    // The newcomer's snapshot: what was drawn last, read on the compositor
    // thread between frames.
    compositor->PostTask(FROM_HERE,
                         base::BindOnce(&Hub::SnapshotNow,
                                        base::Unretained(this), host_id));
  }

  void Remove(Stream* stream) {
    base::AutoLock lock(lock_);
    auto it = hosts_.find(stream->host_id());
    if (it == hosts_.end()) {
      return;
    }
    std::erase_if(it->second.streams,
                  [&](const auto& running) { return running.get() == stream; });
    if (it->second.streams.empty()) {
      hosts_.erase(it);
    }
    any_.store(!hosts_.empty(), std::memory_order_relaxed);
  }

  void StopAll(int host_id) {
    base::AutoLock lock(lock_);
    auto it = hosts_.find(host_id);
    if (it == hosts_.end()) {
      return;
    }
    for (const scoped_refptr<Stream>& stream : it->second.streams) {
      stream->Close();
    }
    hosts_.erase(it);
    any_.store(!hosts_.empty(), std::memory_order_relaxed);
  }

 private:
  friend class base::NoDestructor<Hub>;

  struct Host {
    std::vector<scoped_refptr<Stream>> streams;
    // Invalidations since the last frame posted, by layer.
    std::map<int, cc::Region> invalidation;
    scoped_refptr<const cc::AnimatedImageFrameIndexMap> frame_indexes;
  };

  Hub() = default;
  ~Hub() override = default;

  // cc::LayerTreeHostImpl::EmbedderObserver (compositor thread):
  void DidActivateSyncTree(cc::LayerTreeHostImpl* host_impl) override {
    impls_.insert_or_assign(host_impl->id(), host_impl);
    if (!any_.load(std::memory_order_relaxed)) {
      return;
    }
    base::AutoLock lock(lock_);
    auto it = hosts_.find(host_impl->id());
    if (it == hosts_.end()) {
      return;
    }
    Host& host = it->second;
    for (cc::LayerImpl* layer : *host_impl->active_tree()) {
      if (layer->GetLayerType() != cc::mojom::LayerType::kPicture) {
        continue;
      }
      // This activation's invalidation (what cc re-rasters).
      cc::Region region = layer->GetInvalidationRegionForDebugging();
      if (!region.IsEmpty()) {
        host.invalidation[layer->id()].Union(region);
      }
    }
    if (cc::ImageAnimationController* images =
            host_impl->image_animation_controller()) {
      host.frame_indexes = images->GatherFrameIndexes();
    }
  }

  void WillDrawFrame(cc::LayerTreeHostImpl* host_impl) override {
    impls_.insert_or_assign(host_impl->id(), host_impl);
    if (!any_.load(std::memory_order_relaxed)) {
      return;
    }
    base::AutoLock lock(lock_);
    auto it = hosts_.find(host_impl->id());
    if (it != hosts_.end()) {
      PostFrame(*host_impl, it->second);
    }
  }

  void WillDestroy(cc::LayerTreeHostImpl* host_impl) override {
    impls_.erase(host_impl->id());
  }

  void SnapshotNow(int host_id) {
    auto impl = impls_.find(host_id);
    if (impl == impls_.end()) {
      return;  // nothing drawn yet: the first frame will come
    }
    base::AutoLock lock(lock_);
    auto it = hosts_.find(host_id);
    if (it != hosts_.end()) {
      PostFrame(*impl->second, it->second);
    }
  }

  // The active tree as drawn, to each of the host's streams.
  void PostFrame(cc::LayerTreeHostImpl& host_impl, Host& host)
      EXCLUSIVE_LOCKS_REQUIRED(lock_) {
    cc::LayerTreeImpl& tree = *host_impl.active_tree();
    auto frame = base::MakeRefCounted<Frame>();
    frame->time = base::TimeTicks::Now();
    const gfx::Rect device_viewport = tree.GetDeviceViewport();
    frame->viewport = device_viewport.size();
    // One of the two is 1, depending on whether Blink paints at device
    // scale (it does on Mac).
    frame->scale =
        tree.device_scale_factor() * tree.painted_device_scale_factor();
    frame->background = tree.background_color();
    frame->frame_indexes = host.frame_indexes;
    const gfx::RectF viewport(device_viewport);
    const cc::PropertyTrees& trees = *tree.property_trees();
    std::vector<int> layer_transforms;
    std::vector<int> layer_effects;
    for (cc::LayerImpl* layer : tree) {
      if (!layer->draws_content() || layer->bounds().IsEmpty() ||
          layer->transform_tree_index() == cc::kInvalidPropertyNodeId ||
          layer->clip_tree_index() == cc::kInvalidPropertyNodeId ||
          layer->effect_tree_index() == cc::kInvalidPropertyNodeId) {
        continue;
      }
      LayerState out;
      out.id = layer->id();
      out.kind = KindOf(layer->GetLayerType());
      out.bounds = layer->bounds();
      if (out.kind == LayerKind::kPicture) {
        auto* picture = static_cast<cc::PictureLayerImpl*>(layer);
        if (picture->is_backdrop_filter_mask()) {
          continue;  // drawn as a mask, not as itself
        }
        const cc::RasterSource* source = picture->GetRasterSource();
        if (!source || !source->GetDisplayItemList()) {
          continue;
        }
        out.list = source->GetDisplayItemList();
        out.recorded = source->recorded_bounds();
        out.recording_scale = source->recording_scale_factor();
        if (!source->requires_clear()) {
          out.clear_color = source->background_color();
        }
        if (!out.list->raster_inducing_scrolls().empty()) {
          out.raster_values = picture->GetRasterInducingValues();
        }
        auto invalidation = host.invalidation.find(out.id);
        if (invalidation != host.invalidation.end()) {
          out.invalidation = std::move(invalidation->second);
        }
      } else if (out.kind == LayerKind::kColor) {
        out.placement.color = layer->background_color();
      } else if (out.kind == LayerKind::kScrollbar) {
        out.scrollbar = ScrollbarLookOf(trees, *layer);
        if (!out.scrollbar) {
          out.kind = LayerKind::kOther;  // pixels
        }
      }
      gfx::Transform transform =
          trees.transform_tree().ToScreen(layer->transform_tree_index());
      transform.Translate(layer->offset_to_transform_parent());
      out.placement.transform = transform;
      out.placement.clip = Clip(trees, layer->clip_tree_index(), viewport);
      out.placement.opacity =
          Opacity(trees.effect_tree(), layer->effect_tree_index());
      frame->layers.push_back(std::move(out));
      layer_transforms.push_back(layer->transform_tree_index());
      layer_effects.push_back(layer->effect_tree_index());
    }
    AddScrollers(trees, layer_transforms, *frame);
    AddGroups(trees.effect_tree(), layer_effects, *frame);
    host.invalidation.clear();
    for (const scoped_refptr<Stream>& stream : host.streams) {
      stream->OnFrame(frame);
    }
  }

  base::Lock lock_;
  std::map<int, Host> hosts_ GUARDED_BY(lock_);
  std::atomic<bool> any_{false};
  // Every compositor in the process, by id (compositor thread only).
  std::map<int, raw_ptr<cc::LayerTreeHostImpl>> impls_;
};

void Stream::DoClose() {
  if (closed_) {
    return;
  }
  closed_ = true;
  client_.reset();
  control_.reset();
  latest_.reset();
  Hub::Get().Remove(this);
}

}  // namespace

void Install() {
  cc::LayerTreeHostImpl::SetEmbedderObserver(&Hub::Get());
  // Scrollbars' parts as paint ops too, so they go as pictures.
  cc::PaintedScrollbarLayer::SetRecordPartsForEmbedder(true);
}

void Start(cc::LayerTreeHost* host,
           mojo::PendingRemote<mojom::SkiaStreamClient> client,
           mojo::PendingReceiver<mojom::SkiaStreamControl> control,
           uint32_t in_flight) {
  scoped_refptr<base::SingleThreadTaskRunner> compositor(
      host->GetTaskRunnerProvider()->ImplThreadTaskRunner());
  if (!compositor) {
    return;  // no compositor thread (tests): the pipes just close
  }
  auto stream = base::MakeRefCounted<Stream>(host->GetId(), in_flight);
  stream->Init(std::move(client), std::move(control));
  Hub::Get().Add(host->GetId(), std::move(stream), std::move(compositor));
}

void StopAll(int host_id) {
  Hub::Get().StopAll(host_id);
}

}  // namespace airframe::skia_stream

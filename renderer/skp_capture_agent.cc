#include "airside/renderer/skp_capture_agent.h"

#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "base/command_line.h"
#include "base/feature_list.h"
#include "base/functional/bind.h"
#include "base/json/json_writer.h"
#include "base/task/thread_pool.h"
#include "base/time/time.h"
#include "base/values.h"
#include "cc/base/math_util.h"
#include "cc/debug/layer_tree_debug_state.h"
#include "cc/layers/layer.h"
#include "cc/trees/clip_node.h"
#include "cc/trees/effect_node.h"
#include "cc/trees/layer_tree_host.h"
#include "cc/trees/property_tree.h"
#include "content/public/renderer/render_frame.h"
#include "mojo/public/cpp/base/big_buffer.h"
#include "mojo/public/cpp/bindings/callback_helpers.h"
#include "partition_alloc/memory_reclaimer.h"
#include "skia/ext/codec_utils.h"
#include "skia/ext/skia_utils_base.h"
#include "airside/common/switches.h"
#include "airside/renderer/skia_stream.h"
#include "third_party/blink/public/common/associated_interfaces/associated_interface_registry.h"
#include "third_party/blink/public/platform/scheduler/web_agent_group_scheduler.h"
#include "third_party/blink/public/web/web_frame_widget.h"
#include "third_party/blink/public/web/web_local_frame.h"
#include "third_party/skia/include/core/SkCanvas.h"
#include "third_party/skia/include/core/SkColor.h"
#include "third_party/skia/include/core/SkData.h"
#include "third_party/skia/include/core/SkImage.h"
#include "third_party/skia/include/core/SkPaint.h"
#include "third_party/skia/include/core/SkPicture.h"
#include "third_party/skia/include/core/SkPictureRecorder.h"
#include "third_party/skia/include/core/SkSerialProcs.h"
#include "third_party/skia/include/core/SkString.h"
#include "third_party/skia/include/core/SkTypeface.h"
#include "ui/gfx/geometry/rect_f.h"
#include "ui/gfx/geometry/skia_conversions.h"
#include "ui/gfx/geometry/transform.h"
#include "v8/include/v8-airside.h"
#include "v8/include/v8-isolate.h"
#include "v8/include/v8-statistics.h"

namespace airframe {

namespace {

BASE_FEATURE(kAirsideIdleHeap, base::FEATURE_ENABLED_BY_DEFAULT);

// One composited layer, as the main thread has it.
struct Layer {
  int id = 0;
  gfx::Size bounds;
  gfx::Transform transform;  // layer px -> viewport device px
  gfx::RectF clip;           // viewport device px
  float opacity = 1;
  // Null: something Skia doesn't draw here (video, canvas, WebGL, an
  // iframe from another process, a scrollbar).
  sk_sp<const SkPicture> picture;
};

struct Snapshot {
  gfx::Size viewport;
  float scale = 1;
  SkColor4f background = SkColors::kWhite;
  std::vector<Layer> layers;
  base::TimeDelta main_thread;
};

float Opacity(const cc::EffectTree& tree, int id) {
  float opacity = 1;
  for (; id > cc::kInvalidPropertyNodeId; id = tree.Node(id).parent_id) {
    opacity *= tree.Node(id).opacity;
  }
  return opacity;
}

// The layer's clip in viewport device px: its clip nodes, mapped to the
// screen and intersected.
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

base::ListValue Transform(const gfx::Transform& transform) {
  base::ListValue list;
  for (unsigned row = 0; row < 4; ++row) {
    for (unsigned col = 0; col < 4; ++col) {
      list.Append(transform.rc(row, col));
    }
  }
  return list;
}

base::ListValue Rect(const gfx::RectF& rect) {
  return base::ListValue()
      .Append(rect.x())
      .Append(rect.y())
      .Append(rect.width())
      .Append(rect.height());
}

// What the pictures need besides their ops: images (PNG, once each) and
// typefaces.
struct Resources {
  std::map<uint32_t, sk_sp<SkData>> images;
  struct Typeface {
    std::string family;
    size_t bytes = 0;  // as serialized: a name, or a web font's data
  };
  std::map<SkTypefaceID, Typeface> typefaces;
};

SkSerialReturnType SerializeImage(SkImage* image, void* ctx) {
  Resources* resources = static_cast<Resources*>(ctx);
  auto [it, added] = resources->images.try_emplace(image->uniqueID());
  if (added) {
    it->second = skia::EncodePngAsSkData(nullptr, image);
  }
  return it->second;
}

SkSerialReturnType SerializeTypeface(SkTypeface* typeface, void* ctx) {
  Resources* resources = static_cast<Resources*>(ctx);
  sk_sp<SkData> data = typeface->serialize();
  auto [it, added] = resources->typefaces.try_emplace(typeface->uniqueID());
  if (added) {
    SkString family;
    typeface->getFamilyName(&family);
    it->second.family = family.c_str();
    it->second.bytes = data ? data->size() : 0;
  }
  return data;
}

mojo_base::BigBuffer Serialize(const SkPicture& picture, Resources& resources) {
  SkSerialProcs procs;
  procs.fImageProc = &SerializeImage;
  procs.fImageCtx = &resources;
  procs.fTypefaceProc = &SerializeTypeface;
  procs.fTypefaceCtx = &resources;
  sk_sp<const SkData> data = picture.serialize(&procs);
  return data ? mojo_base::BigBuffer(skia::as_byte_span(*data))
              : mojo_base::BigBuffer();
}

// On a worker: the pictures as .skp, the flattened page, and capture.json.
mojom::SkpCapturePtr SerializeSnapshot(std::unique_ptr<Snapshot> snapshot) {
  const base::TimeTicks start = base::TimeTicks::Now();
  auto capture = mojom::SkpCapture::New();
  Resources resources;

  // The page: the layers in paint order, each placed, clipped and faded as
  // the compositor would.
  SkPictureRecorder recorder;
  SkCanvas* canvas = recorder.beginRecording(SkRect::MakeWH(
      snapshot->viewport.width(), snapshot->viewport.height()));
  canvas->drawColor(snapshot->background);

  base::ListValue layers;
  for (const Layer& layer : snapshot->layers) {
    int index = -1;
    if (layer.picture) {
      index = static_cast<int>(capture->layers.size());
      capture->layers.push_back(Serialize(*layer.picture, resources));
      SkAutoCanvasRestore restore(canvas, /*doSave=*/true);
      canvas->clipRect(gfx::RectFToSkRect(layer.clip));
      canvas->concat(gfx::TransformToSkM44(layer.transform));
      canvas->clipRect(
          SkRect::MakeWH(layer.bounds.width(), layer.bounds.height()));
      // Each layer is its own surface, as the compositor's tiles are: its
      // picture starts by clearing it. A paint makes drawPicture draw into
      // a layer of its own (a plain saveLayer gets optimized away).
      SkPaint paint;
      paint.setAlphaf(layer.opacity);
      canvas->drawPicture(layer.picture.get(), nullptr, &paint);
    }
    layers.Append(
        base::DictValue()
            .Set("id", layer.id)
            .Set("kind", layer.picture ? "skia" : "other")
            .Set("bounds", base::ListValue()
                               .Append(layer.bounds.width())
                               .Append(layer.bounds.height()))
            .Set("transform", Transform(layer.transform))
            .Set("clip", Rect(layer.clip))
            .Set("opacity", layer.opacity)
            .Set("skp", index));
  }
  sk_sp<SkPicture> page = recorder.finishRecordingAsPicture();
  const base::TimeTicks page_start = base::TimeTicks::Now();
  capture->page = Serialize(*page, resources);
  const base::TimeDelta page_time = base::TimeTicks::Now() - page_start;

  base::ListValue typefaces;
  for (const auto& [id, typeface] : resources.typefaces) {
    typefaces.Append(base::DictValue()
                         .Set("family", typeface.family)
                         .Set("bytes", static_cast<int>(typeface.bytes)));
  }
  base::ListValue images;
  for (const auto& [id, png] : resources.images) {
    images.Append(base::DictValue().Set(
        "png_bytes", png ? static_cast<int>(png->size()) : 0));
  }
  const SkColor4f& bg = snapshot->background;
  base::DictValue meta;
  meta.Set("viewport", base::ListValue()
                           .Append(snapshot->viewport.width())
                           .Append(snapshot->viewport.height()));
  meta.Set("scale", snapshot->scale);
  meta.Set("background",
           base::ListValue().Append(bg.fR).Append(bg.fG).Append(bg.fB).Append(
               bg.fA));
  meta.Set("layers", std::move(layers));
  meta.Set("typefaces", std::move(typefaces));
  meta.Set("images", std::move(images));
  meta.Set("timing",
           base::DictValue()
               .Set("main_thread_ms", snapshot->main_thread.InMillisecondsF())
               .Set("serialize_ms",
                    (base::TimeTicks::Now() - start).InMillisecondsF())
               .Set("page_serialize_ms", page_time.InMillisecondsF()));
  capture->meta_json = base::WriteJson(meta).value_or("{}");
  return capture;
}

}  // namespace

// static
void SkpCaptureAgent::MaybeCreate(content::RenderFrame* frame) {
  if (!frame->IsMainFrame()) {
    return;
  }
  new SkpCaptureAgent(frame);  // deletes itself in OnDestruct()
}

SkpCaptureAgent::SkpCaptureAgent(content::RenderFrame* frame)
    : content::RenderFrameObserver(frame) {
  frame->GetAssociatedInterfaceRegistry()->AddInterface<mojom::SkpCapturer>(
      base::BindRepeating(&SkpCaptureAgent::Bind, base::Unretained(this)));
}

SkpCaptureAgent::~SkpCaptureAgent() = default;

void SkpCaptureAgent::Bind(
    mojo::PendingAssociatedReceiver<mojom::SkpCapturer> receiver) {
  receivers_.Add(this, std::move(receiver));
}

void SkpCaptureAgent::OnDestruct() {
  for (int host_id : stream_hosts_) {
    skia_stream::StopAll(host_id);
  }
  delete this;
}

cc::LayerTreeHost* SkpCaptureAgent::Compositor() {
  auto* widget = render_frame()->GetWebFrame()->FrameWidget();
  return widget ? widget->LayerTreeHost() : nullptr;
}

void SkpCaptureAgent::StartStream(
    mojo::PendingRemote<mojom::SkiaStreamClient> client,
    mojo::PendingReceiver<mojom::SkiaStreamControl> control,
    uint32_t in_flight) {
  cc::LayerTreeHost* host = Compositor();
  if (!host) {
    return;  // the pipes close: the browser tries again on the next frame
  }
  stream_hosts_.insert(host->GetId());
  skia_stream::Start(host, std::move(client), std::move(control), in_flight);
}

void SkpCaptureAgent::SetRasterPolicy(bool viewport_only, bool defer_raster) {
  cc::LayerTreeHost* host = Compositor();
  if (!host) {
    return;
  }
  // A zero resource count explicitly opts into cc's raster-free path. A
  // zero byte budget alone would simulate OOM and produce checkerboards.
  auto state = host->GetDebugState();
  state.rasterize_only_visible_content = viewport_only && !defer_raster;
  host->SetDebugState(state);
  if (defer_raster) {
    host->SetMemoryPolicy(cc::ManagedMemoryPolicy(
        0, gpu::MemoryAllocation::CUTOFF_ALLOW_NOTHING, 0));
    host->SetNeedsCommitWithForcedRedraw();
  } else if (!host->memory_policy().num_resources_limit) {
    host->SetMemoryPolicy(host->GetSettings().memory_policy);
    host->SetNeedsCommitWithForcedRedraw();
  }
}

void SkpCaptureAgent::Present(PresentCallback callback) {
  cc::LayerTreeHost* host = Compositor();
  if (!host || !host->memory_policy().num_resources_limit) {
    std::move(callback).Run(false);
    return;
  }
  host->RequestSuccessfulPresentationTimeForNextFrame(base::BindOnce(
      [](PresentCallback ready, const viz::FrameTimingDetails&) {
        std::move(ready).Run(true);
      },
      mojo::WrapCallbackWithDefaultInvokeIfNotRun(std::move(callback), false)));
  host->SetNeedsCommitWithForcedRedraw();
}

void SkpCaptureAgent::SampleHeap() {
  v8::HeapStatistics stats;
  render_frame()->GetAgentGroupScheduler().Isolate()->GetHeapStatistics(&stats);
  sampled_at_ = base::TimeTicks::Now();
  allocated_bytes_ = stats.total_allocated_bytes();
}

void SkpCaptureAgent::ReclaimIdleMemory() {
  const auto now = base::TimeTicks::Now();
  const auto elapsed = now - std::exchange(sampled_at_, base::TimeTicks());
  auto* host = Compositor();
  if (!host || host->memory_policy().num_resources_limit ||
      elapsed < base::Milliseconds(500) || elapsed > base::Seconds(2)) {
    return;
  }
  v8::Isolate* isolate = render_frame()->GetAgentGroupScheduler().Isolate();
  v8::HeapStatistics stats;
  isolate->GetHeapStatistics(&stats);
  constexpr size_t kMiB = 1024 * 1024;
  if (stats.total_allocated_bytes() - allocated_bytes_ > kMiB) {
    return;  // Independent page work continued during the quiet interval.
  }

  // Chromium's periodic allocator purge waits a minute after startup. Give
  // back thread caches, empty spans and unused system pages earlier.
  partition_alloc::MemoryReclaimer::Instance()->ReclaimAll();

  // Main-thread only. Rate-limit across the *renderer*, not individual
  // frames, and require another burst of allocations before reconsidering
  // a large, stable live set. Don't force a GC or signal memory pressure.
  static base::TimeTicks last_reduction;
  static uint64_t last_allocated = 0;
  if (base::FeatureList::IsEnabled(kAirsideIdleHeap) &&
      stats.total_physical_size() >= 32 * kMiB &&
      stats.total_allocated_bytes() - last_allocated >= 32 * kMiB &&
      now - last_reduction >= base::Seconds(12)) {
    last_allocated = stats.total_allocated_bytes();
    last_reduction = now;
    v8::AirsideReduceIdleHeap(isolate);
  }
}

void SkpCaptureAgent::RedrawAfterCopy() {
  cc::LayerTreeHost* host = Compositor();
  if (host && !host->device_viewport_rect().IsEmpty()) {
    // Resubmit the existing tiles without invalidating the document,
    // forcing layout, changing scroll position, or running a main frame.
    host->SetNeedsRedrawRect(gfx::Rect(1, 1));
  }
}

void SkpCaptureAgent::Capture(CaptureCallback callback) {
  if (!base::CommandLine::ForCurrentProcess()->HasSwitch(
          switches::kSkpCapture)) {
    std::move(callback).Run(nullptr);  // tab.capture_skp is debug only
    return;
  }
  const base::TimeTicks start = base::TimeTicks::Now();
  cc::LayerTreeHost* host = Compositor();
  if (!host || !host->root_layer()) {
    std::move(callback).Run(nullptr);
    return;
  }
  auto snapshot = std::make_unique<Snapshot>();
  snapshot->viewport = host->device_viewport_rect().size();
  snapshot->scale = host->device_scale_factor();
  snapshot->background = host->background_color();
  const gfx::RectF viewport(host->device_viewport_rect());
  const cc::PropertyTrees& trees = *host->property_trees();
  for (cc::Layer* layer : *host) {
    if (!layer->draws_content() || layer->bounds().IsEmpty() ||
        !layer->transform_tree_index_is_valid(trees) ||
        !layer->clip_tree_index_is_valid(trees) ||
        !layer->effect_tree_index_is_valid(trees)) {
      continue;
    }
    Layer out;
    out.opacity = Opacity(trees.effect_tree(), layer->effect_tree_index());
    if (out.opacity <= 0) {
      continue;
    }
    out.id = layer->id();
    out.bounds = layer->bounds();
    out.transform = layer->ScreenSpaceTransform();
    out.clip = Clip(trees, layer->clip_tree_index(), viewport);
    // Records the layer's display list (cc::PaintOpBuffer) into an
    // SkPicture, as gpuBenchmarking.printToSkPicture does.
    out.picture = layer->GetPicture();
    snapshot->layers.push_back(std::move(out));
  }
  snapshot->main_thread = base::TimeTicks::Now() - start;
  base::ThreadPool::PostTaskAndReplyWithResult(
      FROM_HERE, {base::TaskPriority::USER_VISIBLE},
      base::BindOnce(&SerializeSnapshot, std::move(snapshot)),
      std::move(callback));
}

}  // namespace airframe

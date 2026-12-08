// airframe_stream_record: records a tab's live Skia stream (AIRFRAME_FRAME_SKIA)
// to a file while the page loads, sits idle, scrolls (and points at the
// scroll bar), gets typed into and runs a CSS animation. A BGRA capture of the same run gives a screenshot
// at each of those points (converted to sRGB, as the stream's pictures
// draw) and what JPEG frames at quality 80 would have cost. Then
// `airside-skp-replay stream <dir>/stream.rec <dir>` replays the stream to
// PNGs at the same points, diffs them, and reports bytes per second for
// each phase (docs/streaming.md, "Testing the stream").
//
//   autoninja -C out/Release airframe_stream_record
//   "out/Release/Airframe Stream Record.app/Contents/MacOS/Airframe Stream Record" \
//       file://.../airside/tools/stream_test_page.html <dir>
//
// The file (stream.rec, little-endian): "TWSKREC1", then entries of
// u8 kind, 3 zero bytes, u32 payload length, u64 time (us since start),
// payload. Kinds: 1 a stream message; 2 a marker ("phase <name>", or
// "shot <name>" when <name>-screenshot.png was saved); 3 a JPEG frame
// (u32 bytes, u32 width, u32 height of its changed rect).

// C has no spans.
#ifdef UNSAFE_BUFFERS_BUILD
#pragma allow_unsafe_buffers
#endif

#include <ApplicationServices/ApplicationServices.h>
#include <ImageIO/ImageIO.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#include "airside/public/airframe.h"

enum { kMessage = 1, kMarker = 2, kJpeg = 3 };

static char g_home[1024];
static char g_dir[1024];
static const char* g_url = NULL;
static airframe_app_t* g_app = NULL;
static airframe_profile_t* g_profile = NULL;
static airframe_tab_t* g_tab = NULL;
static airframe_capture_t* g_skia = NULL;
static airframe_capture_t* g_frames = NULL;
static bool g_loaded = false;
static uint64_t g_start_ns = 0;
static uint64_t g_messages = 0;
static uint64_t g_message_bytes = 0;

// The file, written from the loop and the JPEG thread.
static FILE* g_file = NULL;
static pthread_mutex_t g_file_lock = PTHREAD_MUTEX_INITIALIZER;

// The page as the BGRA capture last saw it.
static uint8_t* g_pixels = NULL;
static uint32_t g_width = 0;
static uint32_t g_height = 0;

static uint64_t now_us(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  const uint64_t ns = (uint64_t)ts.tv_sec * 1000000000u + (uint64_t)ts.tv_nsec;
  return (ns - g_start_ns) / 1000;
}

static void write_entry(uint8_t kind,
                        uint64_t time_us,
                        const void* payload,
                        uint32_t length) {
  pthread_mutex_lock(&g_file_lock);
  if (g_file) {
    const uint8_t head[4] = {kind, 0, 0, 0};
    fwrite(head, 1, 4, g_file);
    fwrite(&length, 4, 1, g_file);
    fwrite(&time_us, 8, 1, g_file);
    fwrite(payload, 1, length, g_file);
  }
  pthread_mutex_unlock(&g_file_lock);
}

static void marker(const char* text) {
  printf("%8.3f s  %s\n", now_us() / 1e6, text);
  write_entry(kMarker, now_us(), text, (uint32_t)strlen(text));
}

// ---- Images through ImageIO ---------------------------------------------

// BGRA (premultiplied, sRGB) rows as an image of their own.
static CGImageRef make_image(const uint8_t* pixels,
                             uint32_t width,
                             uint32_t height,
                             size_t stride) {
  CGColorSpaceRef srgb = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
  CGDataProviderRef provider =
      CGDataProviderCreateWithData(NULL, pixels, stride * height, NULL);
  CGImageRef image = CGImageCreate(
      width, height, 8, 32, stride, srgb,
      kCGBitmapByteOrder32Little | kCGImageAlphaPremultipliedFirst, provider,
      NULL, false, kCGRenderingIntentDefault);
  CGDataProviderRelease(provider);
  CGColorSpaceRelease(srgb);
  return image;
}

// The image encoded as `type` ("public.jpeg", "public.png"); its length,
// and the bytes into `out` if not NULL.
static size_t encode(CGImageRef image, CFStringRef type, CFMutableDataRef out) {
  CFMutableDataRef data = out ? out : CFDataCreateMutable(NULL, 0);
  CGImageDestinationRef dest =
      CGImageDestinationCreateWithData(data, type, 1, NULL);
  size_t length = 0;
  if (dest) {
    const float quality = 0.8f;
    CFNumberRef number = CFNumberCreate(NULL, kCFNumberFloatType, &quality);
    const void* keys[] = {kCGImageDestinationLossyCompressionQuality};
    const void* values[] = {number};
    CFDictionaryRef options =
        CFDictionaryCreate(NULL, keys, values, 1, &kCFTypeDictionaryKeyCallBacks,
                           &kCFTypeDictionaryValueCallBacks);
    CGImageDestinationAddImage(dest, image, options);
    if (CGImageDestinationFinalize(dest)) {
      length = (size_t)CFDataGetLength(data);
    }
    CFRelease(options);
    CFRelease(number);
    CFRelease(dest);
  }
  if (!out) {
    CFRelease(data);
  }
  return length;
}

// ---- JPEG frames, encoded on a thread of their own -----------------------

typedef struct Job {
  struct Job* next;
  uint64_t time_us;
  uint32_t width;
  uint32_t height;
  uint8_t* pixels;  // width * 4 per row
} Job;

static pthread_mutex_t g_jobs_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_jobs_cond = PTHREAD_COND_INITIALIZER;
static Job* g_jobs_head = NULL;
static Job* g_jobs_tail = NULL;
static bool g_jobs_done = false;
static pthread_t g_jpeg_thread;

static void* jpeg_thread(void* unused) {
  (void)unused;
  for (;;) {
    pthread_mutex_lock(&g_jobs_lock);
    while (!g_jobs_head && !g_jobs_done) {
      pthread_cond_wait(&g_jobs_cond, &g_jobs_lock);
    }
    Job* job = g_jobs_head;
    if (job) {
      g_jobs_head = job->next;
      if (!g_jobs_head) {
        g_jobs_tail = NULL;
      }
    }
    pthread_mutex_unlock(&g_jobs_lock);
    if (!job) {
      return NULL;
    }
    CGImageRef image =
        make_image(job->pixels, job->width, job->height, job->width * 4);
    const uint32_t entry[3] = {
        (uint32_t)encode(image, CFSTR("public.jpeg"), NULL), job->width,
        job->height};
    CGImageRelease(image);
    write_entry(kJpeg, job->time_us, entry, sizeof(entry));
    free(job->pixels);
    free(job);
  }
}

static void queue_jpeg(uint32_t x, uint32_t y, uint32_t width, uint32_t height) {
  Job* job = calloc(1, sizeof(Job));
  job->time_us = now_us();
  job->width = width;
  job->height = height;
  job->pixels = malloc((size_t)width * height * 4);
  for (uint32_t row = 0; row < height; ++row) {
    memcpy(job->pixels + (size_t)row * width * 4,
           g_pixels + ((size_t)(y + row) * g_width + x) * 4, (size_t)width * 4);
  }
  pthread_mutex_lock(&g_jobs_lock);
  if (g_jobs_tail) {
    g_jobs_tail->next = job;
  } else {
    g_jobs_head = job;
  }
  g_jobs_tail = job;
  pthread_cond_signal(&g_jobs_cond);
  pthread_mutex_unlock(&g_jobs_lock);
}

// ---- Captures -----------------------------------------------------------

static void on_skia(void* userdata, const airframe_frame_t* frame) {
  (void)userdata;
  if (!frame) {
    printf("skia capture: ended with its tab after %llu messages, %llu "
           "bytes\n",
           (unsigned long long)g_messages, (unsigned long long)g_message_bytes);
    g_skia = NULL;
    return;
  }
  ++g_messages;
  g_message_bytes += frame->size;
  if (g_messages <= 2) {
    printf("skia message %llu: %ux%u px, scale %.1f, %zu bytes\n",
           (unsigned long long)frame->number, frame->width, frame->height,
           frame->scale, frame->size);
  }
  write_entry(kMessage, now_us(), frame->data, (uint32_t)frame->size);
  airframe_capture_ack(g_skia);
}

static void on_frame(void* userdata, const airframe_frame_t* frame) {
  (void)userdata;
  if (!frame) {
    g_frames = NULL;
    return;
  }
  if (frame->width != g_width || frame->height != g_height) {
    free(g_pixels);
    g_width = frame->width;
    g_height = frame->height;
    g_pixels = calloc((size_t)g_width * g_height, 4);
  }
  const airframe_rect_t d = frame->dirty;
  if (d.width <= 0 || d.height <= 0) {
    airframe_capture_ack(g_frames);
    return;
  }
  for (int row = d.y; row < d.y + d.height; ++row) {
    memcpy(g_pixels + ((size_t)row * g_width + (size_t)d.x) * 4,
           frame->pixels + (size_t)row * frame->stride + (size_t)d.x * 4,
           (size_t)d.width * 4);
  }
  queue_jpeg((uint32_t)d.x, (uint32_t)d.y, (uint32_t)d.width,
             (uint32_t)d.height);
  airframe_capture_ack(g_frames);
}

// The page now, from the BGRA capture, as <dir>/<name>-screenshot.png.
// The capture's pixels are in the display's color space (Display P3 on
// recent Macs); the stream's pictures draw in sRGB, as CSS colors are, so
// the screenshot is converted.
static void shot(const char* name) {
  char text[256];
  snprintf(text, sizeof(text), "shot %s", name);
  marker(text);
  if (!g_pixels) {
    printf("shot %s: no frame yet\n", name);
    return;
  }
  CGColorSpaceRef display = CGDisplayCopyColorSpace(CGMainDisplayID());
  CGDataProviderRef provider = CGDataProviderCreateWithData(
      NULL, g_pixels, (size_t)g_width * 4 * g_height, NULL);
  CGImageRef image = CGImageCreate(
      g_width, g_height, 8, 32, (size_t)g_width * 4, display,
      kCGBitmapByteOrder32Little | kCGImageAlphaPremultipliedFirst, provider,
      NULL, false, kCGRenderingIntentDefault);
  CGColorSpaceRef srgb = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
  CGContextRef context = CGBitmapContextCreate(
      NULL, g_width, g_height, 8, (size_t)g_width * 4, srgb,
      kCGBitmapByteOrder32Little | kCGImageAlphaPremultipliedFirst);
  CGContextSetBlendMode(context, kCGBlendModeCopy);
  CGContextDrawImage(context, CGRectMake(0, 0, g_width, g_height), image);
  CGImageRef converted = CGBitmapContextCreateImage(context);
  CFMutableDataRef png = CFDataCreateMutable(NULL, 0);
  encode(converted, CFSTR("public.png"), png);
  char path[1200];
  snprintf(path, sizeof(path), "%s/%s-screenshot.png", g_dir, name);
  FILE* file = fopen(path, "wb");
  if (file) {
    fwrite(CFDataGetBytePtr(png), 1, (size_t)CFDataGetLength(png), file);
    fclose(file);
  }
  CFRelease(png);
  CGImageRelease(converted);
  CGContextRelease(context);
  CGColorSpaceRelease(srgb);
  CGImageRelease(image);
  CGDataProviderRelease(provider);
  CGColorSpaceRelease(display);
}

// ---- The run: load, idle, scroll, typing, animation ----------------------

static void call(const char* tool, const char* args, airframe_reply_cb reply) {
  airframe_call(g_tab, tool, args, reply, NULL);
}

static void finish(void* userdata) {
  (void)userdata;
  marker("phase end");
  if (g_skia) {
    airframe_capture_stop(g_skia);
    g_skia = NULL;
  }
  if (g_frames) {
    airframe_capture_stop(g_frames);
    g_frames = NULL;
  }
  printf("skia: %llu messages, %llu bytes\n", (unsigned long long)g_messages,
         (unsigned long long)g_message_bytes);
  airframe_profile_close(g_profile);  // closes the tab
}

static void animation_done(void* userdata) {
  (void)userdata;
  shot("animation");
  airframe_app_post(g_app, 200, finish, NULL);
}

static void on_animating(void* userdata, bool ok, const char* json) {
  (void)userdata;
  if (!ok) {
    printf("animation: %s\n", json);
  }
  airframe_app_post(g_app, 3000, animation_done, NULL);
}

static void typing_done(void* userdata) {
  (void)userdata;
  shot("typing");
  marker("phase animation");
  call("tab.eval", "{\"js\": \"document.body.classList.add('spin')\"}",
       on_animating);
}

static void on_typed(void* userdata, bool ok, const char* json) {
  (void)userdata;
  if (!ok) {
    printf("type: %s\n", json);
  }
  airframe_app_post(g_app, 600, typing_done, NULL);
}

static void on_field_clicked(void* userdata, bool ok, const char* json) {
  (void)userdata;
  if (!ok) {
    printf("click: %s\n", json);
  }
  call("input.type", "{\"text\": \"Hello from Airframe, typed into a field.\"}",
       on_typed);
}

static void scroll_done(void* userdata) {
  (void)userdata;
  shot("scroll");
  marker("phase typing");
  call("input.click", "{\"target\": \"css=#field\"}", on_field_clicked);
}

static void hover_done(void* userdata) {
  (void)userdata;
  shot("scrollbar");  // the overlay scroll bar, expanded under the pointer
  airframe_app_post(g_app, 1500, scroll_done, NULL);
}

static void on_hovered(void* userdata, bool ok, const char* json) {
  (void)userdata;
  if (!ok) {
    printf("hover: %s\n", json);
  }
  airframe_app_post(g_app, 600, hover_done, NULL);
}

// The scroll bar shows for a moment after a scroll; pointed at, it
// expands.
static void scrolled_shot(void* userdata) {
  (void)userdata;
  shot("scrolling");
  call("input.hover", "{\"target\": \"1193,400\"}", on_hovered);
}

static void on_scrolled_again(void* userdata, bool ok, const char* json) {
  (void)userdata;
  if (!ok) {
    printf("scroll: %s\n", json);
  }
  airframe_app_post(g_app, 250, scrolled_shot, NULL);
}

static void on_scrolled(void* userdata, bool ok, const char* json) {
  (void)userdata;
  if (!ok) {
    printf("scroll: %s\n", json);
  }
  call("input.scroll", "{\"dy\": 1200, \"at\": \"500,500\"}",
       on_scrolled_again);
}

static void idle_done(void* userdata) {
  (void)userdata;
  shot("idle");
  marker("phase scroll");
  call("input.scroll", "{\"dy\": 1200, \"at\": \"500,500\"}", on_scrolled);
}

static void load_done(void* userdata) {
  (void)userdata;
  shot("load");
  marker("phase idle");
  airframe_app_post(g_app, 3000, idle_done, NULL);
}

static void on_event(void* userdata,
                     airframe_app_t* app,
                     airframe_profile_t* profile,
                     airframe_tab_t* tab,
                     const char* json) {
  (void)userdata;
  if (tab && tab == g_tab) {
    if (!g_loaded && strstr(json, "\"type\":\"tab.updated\"") &&
        strstr(json, "\"loading\":false") &&
        !strstr(json, "\"url\":\"about:blank\"")) {
      g_loaded = true;
      marker("loaded");
      airframe_app_post(app, 2000, load_done, NULL);
    }
    return;
  }
  if (profile == g_profile && strstr(json, "\"profile.closed\"")) {
    airframe_app_quit(app);
  }
}

static void on_ready(void* userdata, airframe_app_t* app) {
  (void)userdata;
  g_app = app;
  airframe_profile_config_t config = {0};  // temporary
  airframe_string_t error = {0};
  g_profile = airframe_profile_open(app, &config, &error);
  if (!g_profile) {
    printf("profile: %s\n", error.ptr);
    airframe_string_free(error);
    airframe_app_quit(app);
    return;
  }
  airframe_tab_config_t tab_config = {0};
  tab_config.url = g_url;
  g_tab = airframe_tab_new(g_profile, &tab_config);
  // Both from the start: the stream begins when the page's renderer does.
  airframe_capture_config_t capture = {0};
  capture.format = AIRFRAME_FRAME_SKIA;
  capture.in_flight = 4;
  capture.frame = on_skia;
  g_skia = airframe_tab_capture_start(g_tab, &capture);
  capture.format = AIRFRAME_FRAME_BGRA;
  capture.in_flight = 2;
  capture.frame = on_frame;
  g_frames = airframe_tab_capture_start(g_tab, &capture);
  printf("captures: skia %s, bgra %s\n", g_skia ? "started" : "REFUSED",
         g_frames ? "started" : "REFUSED");
  marker("phase load");
  if (!g_skia) {
    airframe_profile_close(g_profile);
  }
}

int main(int argc, const char** argv) {
  setvbuf(stdout, NULL, _IONBF, 0);
  if (argc < 3) {
    fprintf(stderr, "usage: %s <url> <dir>\n", argv[0]);
    return 2;
  }
  g_url = argv[1];
  snprintf(g_dir, sizeof(g_dir), "%s", argv[2]);
  mkdir(g_dir, 0755);
  char path[1200];
  snprintf(path, sizeof(path), "%s/stream.rec", g_dir);
  g_file = fopen(path, "wb");
  if (!g_file) {
    fprintf(stderr, "can't write %s\n", path);
    return 1;
  }
  fwrite("TWSKREC1", 1, 8, g_file);
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  g_start_ns = (uint64_t)ts.tv_sec * 1000000000u + (uint64_t)ts.tv_nsec;
  pthread_create(&g_jpeg_thread, NULL, jpeg_thread, NULL);

  // The Skia capture is debug only (AIRSIDE_SKP_CAPTURE).
  setenv("AIRSIDE_SKP_CAPTURE", "1", 1);
  const char* tmp = getenv("TMPDIR");
  snprintf(g_home, sizeof(g_home), "%s/airframe-stream-record",
           tmp ? tmp : "/tmp");
  mkdir(g_home, 0700);
  char log_file[1100];
  snprintf(log_file, sizeof(log_file), "%s/engine.log", g_home);
  airframe_config_t config = {0};
  config.home = g_home;
  config.log_file = log_file;
  config.safe_storage_password = "stream-record";
  airframe_runtime_t runtime = {0};
  runtime.ready = on_ready;
  runtime.event = on_event;
  const int code = airframe_main(argc, argv, &config, &runtime);

  pthread_mutex_lock(&g_jobs_lock);
  g_jobs_done = true;
  pthread_cond_signal(&g_jobs_cond);
  pthread_mutex_unlock(&g_jobs_lock);
  pthread_join(g_jpeg_thread, NULL);
  pthread_mutex_lock(&g_file_lock);
  fclose(g_file);
  g_file = NULL;
  pthread_mutex_unlock(&g_file_lock);
  printf("wrote %s; exit %d\n", path, code);
  return code;
}

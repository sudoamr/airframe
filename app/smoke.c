// tewaza_smoke: the smallest host of the lib, in C. Starts the engine in a
// home of its own ($TMPDIR/tewaza-smoke), prints the version and memory
// once it's ready, posts from another thread, prints this machine's parity
// data, fetches its IP through a temporary profile, checks a folder can't
// be opened twice, closes the profiles and quits.
//
//   autoninja -C out/Release tewaza_smoke
//   "out/Release/Tewaza Smoke.app/Contents/MacOS/Tewaza Smoke"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "tewaza/public/tewaza.h"

static char g_home[1024];
static int g_open_profiles = 0;

static void print_owned(const char* label, tewaza_string_t text) {
  printf("%s %s\n", label, text.ptr);
  tewaza_string_free(text);
}

static void print_rect(const char* label, tewaza_rect_t rect) {
  printf("%s {\"x\": %d, \"y\": %d, \"width\": %d, \"height\": %d}\n", label,
         rect.x, rect.y, rect.width, rect.height);
}

static void on_posted(void* userdata) {
  (void)userdata;
  printf("posted: ran on the loop\n");
}

// tewaza_app_post is the one call that works from any thread.
static void* post_from_thread(void* userdata) {
  tewaza_app_post((tewaza_app_t*)userdata, 0, on_posted, userdata);
  return NULL;
}

static void on_fetched(void* userdata, bool ok, const char* json) {
  tewaza_profile_t* profile = (tewaza_profile_t*)userdata;
  printf("fetch %s %s\n", ok ? "ok" : "error", json);
  tewaza_profile_close(profile);
}

// A folder profile: open, refused a second time, deleted.
static void open_folder_profile(tewaza_app_t* app) {
  char path[1100];
  snprintf(path, sizeof(path), "%s/Profiles/Smoke", g_home);
  tewaza_profile_config_t config = {0};
  config.path = path;
  config.install = "{\"timezone\": \"Asia/Tokyo\", \"locale\": \"ja\"}";
  tewaza_string_t error = {0};
  tewaza_profile_t* profile = tewaza_profile_open(app, &config, &error);
  if (!profile) {
    print_owned("folder profile: error", error);
    return;
  }
  ++g_open_profiles;
  print_owned("folder profile install", tewaza_profile_install(profile));
  if (tewaza_profile_open(app, &config, &error)) {
    printf("folder profile: opened twice!\n");
  } else {
    print_owned("folder profile again: error", error);
  }
  tewaza_profile_delete(profile);
}

static void on_ready(void* userdata, tewaza_app_t* app) {
  (void)userdata;
  print_owned("version", tewaza_version());
  print_owned("memory", tewaza_app_memory(app));
  pthread_t thread;
  if (pthread_create(&thread, NULL, post_from_thread, app) == 0) {
    pthread_detach(thread);
  }

  print_owned("machine configurations", tewaza_machine_configurations(app));
  print_rect("work area", tewaza_work_area(app));
  print_rect("chrome default window", tewaza_chrome_default_window(app));
  print_owned("accept-languages ja", tewaza_accept_languages(app, "ja"));
  print_owned("chrome locale BR", tewaza_chrome_locale_for_country(app, "BR"));
  print_owned("region en-US JP", tewaza_region_for(app, "en-US", "JP"));

  tewaza_string_t error = {0};
  tewaza_profile_config_t bad = {0};
  bad.install = "{\"cores\": \"ten\"}";
  if (!tewaza_profile_open(app, &bad, &error)) {
    print_owned("bad install: error", error);
  }

  tewaza_profile_config_t config = {0};  // a temporary profile
  tewaza_profile_t* profile = tewaza_profile_open(app, &config, &error);
  if (!profile) {
    print_owned("temporary profile: error", error);
    tewaza_app_quit(app);
    return;
  }
  ++g_open_profiles;
  print_owned("temporary profile install", tewaza_profile_install(profile));
  tewaza_profile_fetch(profile,
                       "{\"url\": \"https://api.ipify.org?format=json\", "
                       "\"timeout_ms\": 20000}",
                       on_fetched, profile);

  open_folder_profile(app);
}

static void on_event(void* userdata,
                     tewaza_app_t* app,
                     tewaza_profile_t* profile,
                     tewaza_tab_t* tab,
                     const char* json) {
  (void)userdata;
  (void)tab;
  printf("event %s (profile %s)\n", json, profile ? "set" : "NULL");
  if (strstr(json, "\"profile.closed\"") && --g_open_profiles == 0) {
    tewaza_app_quit(app);
  }
}

static void on_will_quit(void* userdata, tewaza_app_t* app) {
  (void)userdata;
  (void)app;
  printf("will_quit\n");
}

int main(int argc, const char** argv) {
  setvbuf(stdout, NULL, _IONBF, 0);
  const char* tmp = getenv("TMPDIR");
  snprintf(g_home, sizeof(g_home), "%s/tewaza-smoke", tmp ? tmp : "/tmp");
  char log_file[1100];
  snprintf(log_file, sizeof(log_file), "%s/smoke.log", g_home);

  tewaza_config_t config = {0};
  config.home = g_home;
  config.log_file = log_file;
  config.safe_storage_password = "smoke";
  tewaza_runtime_t runtime = {0};
  runtime.ready = on_ready;
  runtime.will_quit = on_will_quit;
  runtime.event = on_event;

  const int code = tewaza_main(argc, argv, &config, &runtime);
  printf("exit %d\n", code);
  return code;
}

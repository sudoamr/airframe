// tewaza_smoke: the smallest host of the lib, in C. Starts the engine in a
// home of its own ($TMPDIR/tewaza-smoke), prints the version and memory
// once it's ready, posts from another thread, and quits.
//
//   autoninja -C out/Release tewaza_smoke
//   "out/Release/Tewaza Smoke.app/Contents/MacOS/Tewaza Smoke"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>

#include "tewaza/public/tewaza.h"

static void print_owned(const char* label, tewaza_string_t text) {
  printf("%s %s\n", label, text.ptr);
  tewaza_string_free(text);
}

static void on_posted(void* userdata) {
  tewaza_app_t* app = (tewaza_app_t*)userdata;
  printf("posted: ran on the loop\n");
  tewaza_app_quit(app);
}

// tewaza_app_post is the one call that works from any thread.
static void* post_from_thread(void* userdata) {
  tewaza_app_post((tewaza_app_t*)userdata, 100, on_posted, userdata);
  return NULL;
}

static void on_ready(void* userdata, tewaza_app_t* app) {
  (void)userdata;
  print_owned("version", tewaza_version());
  print_owned("memory", tewaza_app_memory(app));
  pthread_t thread;
  if (pthread_create(&thread, NULL, post_from_thread, app) != 0) {
    tewaza_app_quit(app);
    return;
  }
  pthread_detach(thread);
}

static void on_will_quit(void* userdata, tewaza_app_t* app) {
  (void)userdata;
  (void)app;
  printf("will_quit\n");
}

int main(int argc, const char** argv) {
  setvbuf(stdout, NULL, _IONBF, 0);
  const char* tmp = getenv("TMPDIR");
  char home[1024];
  snprintf(home, sizeof(home), "%s/tewaza-smoke", tmp ? tmp : "/tmp");
  char log_file[1100];
  snprintf(log_file, sizeof(log_file), "%s/smoke.log", home);

  tewaza_config_t config = {0};
  config.home = home;
  config.log_file = log_file;
  config.safe_storage_password = "smoke";
  tewaza_runtime_t runtime = {0};
  runtime.ready = on_ready;
  runtime.will_quit = on_will_quit;

  const int code = tewaza_main(argc, argv, &config, &runtime);
  printf("exit %d\n", code);
  return code;
}

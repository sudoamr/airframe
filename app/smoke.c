// airframe_smoke: the smallest host of the lib, in C. Starts the engine in a
// home of its own ($TMPDIR/airframe-smoke), prints the version and memory
// once it's ready, posts from another thread, prints this machine's parity
// data, fetches its IP through a temporary profile, checks a folder can't
// be opened twice. In another temporary profile it opens a tab on
// example.com, waits for it to load (from events), prints its state and
// window, saves a screenshot (shot.png in the home), has the page open a
// tab, navigates, goes back, and closes the tab. Meanwhile, in a third
// temporary profile, an agent fills in a form (form.html in the home) with
// airframe_call: clicks the field, types, clicks the button, reads the result
// back with tab.eval. In a fourth, a page asks confirm(), prompt(), opens a
// pop-up (blocked), asks for notifications and opens a file chooser; each
// is answered from its prompt.opened event (after a wrong answer, which
// must be refused), and what the page saw is read back. Closing that tab as
// a person asks "Leave site?". In a fifth, it captures a ticking page's
// frames, and a person (airframe_tab_person_input) clicks a button: the
// first click pauses the agent, the second reaches the page as a trusted
// click, and the agent's input waits until it is resumed; a second capture
// is left running and ends (frame NULL) before its tab.closed. Then it
// closes the profiles (with another tab still open in one), checks the
// temporary ones were erased, and quits.
//
//   autoninja -C out/Release airframe_smoke
//   "out/Release/Airframe Smoke.app/Contents/MacOS/Airframe Smoke"

// C has no spans: walking the JSON and the steps takes plain pointers.
#ifdef UNSAFE_BUFFERS_BUILD
#pragma allow_unsafe_buffers
#endif

#include <dirent.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "airside/public/airframe.h"

static char g_home[1024];
static int g_open_profiles = 0;

// The tab walk, driven by events.
enum {
  kLoading,      // example.com is loading
  kPopup,        // the page was asked to open a tab
  kNavigating,   // to iana.org
  kGoingBack,    // back to example.com
  kClosing,      // the tab is closing
  kDone,
};
static int g_step = kLoading;
static airframe_profile_t* g_tab_profile = NULL;
static airframe_tab_t* g_tab = NULL;
static int g_tab_userdata = 42;

static void print_owned(const char* label, airframe_string_t text) {
  printf("%s %s\n", label, text.ptr);
  airframe_string_free(text);
}

static void print_rect(const char* label, airframe_rect_t rect) {
  printf("%s {\"x\": %d, \"y\": %d, \"width\": %d, \"height\": %d}\n", label,
         rect.x, rect.y, rect.width, rect.height);
}

static void on_posted(void* userdata) {
  (void)userdata;
  printf("posted: ran on the loop\n");
}

// airframe_app_post is the one call that works from any thread.
static void* post_from_thread(void* userdata) {
  airframe_app_post((airframe_app_t*)userdata, 0, on_posted, userdata);
  return NULL;
}

static void print_window(const char* label, airframe_tab_t* tab) {
  airframe_window_t window = airframe_tab_window(tab);
  printf("%s {\"x\": %d, \"y\": %d, \"width\": %d, \"height\": %d, "
         "\"top_inset\": %d}\n",
         label, window.bounds.x, window.bounds.y, window.bounds.width,
         window.bounds.height, window.top_inset);
}

// What's left in <home>/Temporary (temporary profiles' folders).
static void list_temporary(const char* label) {
  char path[1100];
  snprintf(path, sizeof(path), "%s/Temporary", g_home);
  printf("%s: <home>/Temporary has [", label);
  DIR* dir = opendir(path);
  if (dir) {
    struct dirent* entry;
    while ((entry = readdir(dir))) {
      if (entry->d_name[0] != '.') {
        printf(" %s", entry->d_name);
      }
    }
    closedir(dir);
  }
  printf(" ]\n");
}

static void navigate_tab(airframe_tab_t* tab, const char* url) {
  printf("navigate %s: %s\n", url,
         airframe_tab_navigate(tab, url) ? "ok" : "refused");
}

static void navigate(const char* url) {
  navigate_tab(g_tab, url);
}

static void popup_timed_out(void* userdata) {
  (void)userdata;
  if (g_step == kPopup) {
    printf("popup: no tab.opened, or it didn't close\n");
    g_step = kNavigating;
    navigate("https://www.iana.org/help/example-domains");
  }
}

static void on_screenshot(void* userdata, const uint8_t* data, size_t len) {
  airframe_app_t* app = (airframe_app_t*)userdata;
  char path[1100];
  snprintf(path, sizeof(path), "%s/shot.png", g_home);
  FILE* file = data ? fopen(path, "wb") : NULL;
  if (file) {
    fwrite(data, 1, len, file);
    fclose(file);
    printf("screenshot: %zu bytes, %s\n", len, path);
  } else {
    printf("screenshot: none\n");
  }
  // A bookmarklet: the page opens a tab (tab.opened).
  g_step = kPopup;
  navigate("javascript:window.open('https://example.org/');void 0");
  airframe_app_post(app, 8000, popup_timed_out, NULL);
}

static void go_back(void* userdata) {
  (void)userdata;
  airframe_bytes_t favicon = airframe_tab_favicon(g_tab);
  printf("favicon: %zu bytes\n", favicon.len);
  airframe_bytes_free(favicon);
  airframe_tab_go(g_tab, AIRFRAME_NAV_BACK);
}

static void close_tab(void* userdata) {
  (void)userdata;
  print_owned("back: state", airframe_tab_state(g_tab));
  airframe_tab_close(g_tab, true);  // as a person, ⌘W
}

static void after_erase_check(void* userdata) {
  list_temporary("5 s later");
  if (--g_open_profiles == 0) {
    airframe_app_quit((airframe_app_t*)userdata);
  }
}

// A tab's walk, one step per event.
static void tab_event(airframe_app_t* app, airframe_tab_t* tab, const char* json) {
  const bool updated = strstr(json, "\"type\":\"tab.updated\"") != NULL;
  const bool loaded = updated && strstr(json, "\"loading\":false") != NULL;
  if (strstr(json, "\"type\":\"tab.opened\"")) {
    printf("opened tab: opener is ours %s, profile is ours %s\n",
           airframe_tab_opener(tab) == g_tab ? "yes" : "NO",
           airframe_tab_profile(tab) == g_tab_profile ? "yes" : "NO");
    return;
  }
  if (tab != g_tab) {
    // The opened tab closes itself once loaded (tab.closed, "page").
    if (loaded && strstr(json, "example.org")) {
      navigate_tab(tab, "javascript:window.close()");
    }
    if (strstr(json, "\"type\":\"tab.closed\"") && g_step == kPopup) {
      g_step = kNavigating;
      navigate("https://www.iana.org/help/example-domains");
    }
    return;
  }
  switch (g_step) {
    case kLoading:
      if (loaded && strstr(json, "\"url\":\"https://example.com/\"")) {
        printf("userdata %s\n",
               airframe_tab_userdata(tab) == &g_tab_userdata ? "kept" : "LOST");
        print_owned("state", airframe_tab_state(tab));
        print_window("window", tab);
        // A person makes the window smaller and moves it.
        airframe_window_t window = airframe_tab_window(tab);
        airframe_rect_t smaller = window.bounds;
        smaller.x += 40;
        smaller.y += 30;
        smaller.width -= 200;
        smaller.height -= 100;
        airframe_tab_set_window_bounds(tab, smaller);
        print_window("window moved", tab);
        airframe_tab_set_window_bounds(tab, window.bounds);
        print_window("window back", tab);
        airframe_image_options_t options = {0};
        options.format = AIRFRAME_IMAGE_PNG;
        airframe_tab_screenshot(tab, &options, on_screenshot, app);
        g_step = kPopup;  // until the screenshot is in
      }
      break;
    case kNavigating:
      if (loaded && strstr(json, "iana.org")) {
        g_step = kGoingBack;
        // Its favicon comes in after the page.
        airframe_app_post(app, 3000, go_back, NULL);
      }
      break;
    case kGoingBack:
      if (loaded && strstr(json, "\"url\":\"https://example.com/\"") &&
          strstr(json, "\"can_go_forward\":true")) {
        g_step = kClosing;
        // Its favicon (none) comes in after the page.
        airframe_app_post(app, 2000, close_tab, NULL);
      }
      break;
    case kClosing:
      if (strstr(json, "\"type\":\"tab.closed\"")) {
        g_step = kDone;
        airframe_profile_close(g_tab_profile);
        airframe_tab_config_t config = {0};
        printf("new tab in a closing profile: %s\n",
               airframe_tab_new(g_tab_profile, &config) ? "MADE" : "refused");
      }
      break;
  }
}

static void open_tab(airframe_app_t* app) {
  airframe_profile_config_t config = {0};
  airframe_string_t error = {0};
  g_tab_profile = airframe_profile_open(app, &config, &error);
  if (!g_tab_profile) {
    print_owned("tab profile: error", error);
    return;
  }
  ++g_open_profiles;
  airframe_tab_config_t tab_config = {0};
  tab_config.url = "http://[bad";
  printf("bad url: %s\n",
         airframe_tab_new(g_tab_profile, &tab_config) ? "MADE" : "refused");
  tab_config.url = "https://example.com";
  tab_config.userdata = &g_tab_userdata;
  g_tab = airframe_tab_new(g_tab_profile, &tab_config);
  printf("tab %s\n", g_tab ? "made" : "NOT made");
  // One left open: it closes with its profile (tab.closed, "profile").
  airframe_tab_config_t other = {0};
  other.url = "https://www.iana.org/domains/reserved";
  printf("other tab %s\n",
         airframe_tab_new(g_tab_profile, &other) ? "made" : "NOT made");
}

// ---- Agent tools: a form filled in through airframe_call ----------------------

static airframe_profile_t* g_tools_profile = NULL;
static airframe_tab_t* g_tools_tab = NULL;
static bool g_tools_started = false;
static bool g_in_call = false;
static size_t g_tool_step = 0;

// What the agent does, one call after the other's reply.
static const struct {
  const char* tool;
  const char* args;
} kToolSteps[] = {
    {"input.fly", NULL},    // not_found
    {"input.click", "{}"},  // bad_request: no target
    {"input.click", "{\"target\": \"css=#field\"}"},
    {"input.type", "{\"text\": \"hello from smoke\"}"},
    {"input.click", "{\"target\": \"css=#go\"}"},
    {"tab.eval",
     "{\"js\": \"[document.getElementById('field').value, document.title]\"}"},
    {"tab.screenshot", NULL},
};

// The page: a text field, and a button that puts it in the title.
static void write_form(char* url, size_t size) {
  char path[1100];
  snprintf(path, sizeof(path), "%s/form.html", g_home);
  FILE* file = fopen(path, "w");
  if (file) {
    fputs("<!doctype html><title>Form</title>\n"
          "<input id=field style='font-size:20px;margin:40px'>\n"
          "<button id=go style='font-size:20px' onclick=\"document.title = "
          "'Clicked: ' + document.getElementById('field').value\">Go</button>\n",
          file);
    fclose(file);
  }
  snprintf(url, size, "file://%s", path);
}

// The tools' names, from airframe_tools' JSON: each tool's own "name" (one
// level in), not its args' names.
static void print_tool_names(airframe_app_t* app) {
  airframe_string_t tools = airframe_tools(app);
  printf("tools:");
  int depth = 0;
  bool in_string = false;
  for (const char* p = tools.ptr; *p; ++p) {
    if (in_string) {
      if (*p == '\\' && p[1]) {
        ++p;
      } else if (*p == '"') {
        in_string = false;
      }
      continue;
    }
    if (*p == '{' || *p == '[') {
      ++depth;
    } else if (*p == '}' || *p == ']') {
      --depth;
    } else if (*p == '"') {
      if (depth == 2 && strncmp(p, "\"name\":\"", 8) == 0) {
        const char* name = p + 8;
        const char* end = strchr(name, '"');
        printf(" %.*s", (int)(end - name), name);
        p = end;
      } else {
        in_string = true;
      }
    }
  }
  printf("\n");
  airframe_string_free(tools);
}

static void next_tool(void);

static void on_tool_reply(void* userdata, bool ok, const char* json) {
  const char* tool = (const char*)userdata;
  if (g_in_call) {
    printf("tool %s: replied from inside airframe_call!\n", tool);
  }
  if (ok && strcmp(tool, "tab.screenshot") == 0) {
    printf("tool %s: ok, %zu bytes of JSON\n", tool, strlen(json));
  } else {
    printf("tool %s: %s %s\n", tool, ok ? "ok" : "error", json);
  }
  next_tool();
}

static void next_tool(void) {
  if (g_tool_step == sizeof(kToolSteps) / sizeof(kToolSteps[0])) {
    airframe_profile_close(g_tools_profile);
    return;
  }
  const char* tool = kToolSteps[g_tool_step].tool;
  const char* args = kToolSteps[g_tool_step].args;
  ++g_tool_step;
  g_in_call = true;
  airframe_call(g_tools_tab, tool, args, on_tool_reply, (void*)tool);
  g_in_call = false;
}

static void tools_event(const char* json) {
  if (!g_tools_started && strstr(json, "\"type\":\"tab.updated\"") &&
      strstr(json, "\"loading\":false") &&
      strstr(json, "\"title\":\"Form\"")) {
    g_tools_started = true;
    next_tool();
  }
}

static void open_tools_tab(airframe_app_t* app) {
  print_tool_names(app);
  airframe_profile_config_t config = {0};
  airframe_string_t error = {0};
  g_tools_profile = airframe_profile_open(app, &config, &error);
  if (!g_tools_profile) {
    print_owned("tools profile: error", error);
    return;
  }
  ++g_open_profiles;
  char url[1200];
  write_form(url, sizeof(url));
  airframe_tab_config_t tab_config = {0};
  tab_config.url = url;
  g_tools_tab = airframe_tab_new(g_tools_profile, &tab_config);
  printf("tools tab %s\n", g_tools_tab ? "made" : "NOT made");
}

// ---- Prompts: what a page puts in front of a person, answered from events --

static airframe_profile_t* g_prompts_profile = NULL;
static airframe_tab_t* g_prompts_tab = NULL;
static bool g_prompts_started = false;
static size_t g_prompt_step = 0;
static uint64_t g_prompt_id = 0;       // the prompt being answered
static uint64_t g_last_prompt_id = 0;  // the one answered before it
static bool g_prompts_closing = false;
static char g_file_answer[1300];

// Each step: how it starts (a tool), the prompt it should bring, a wrong
// answer to try first (NULL: the last step's prompt id, which is gone),
// the person's answer, and what to read back from the page.
static const struct {
  const char* kind;
  const char* tool;
  const char* args;
  const char* wrong;
  const char* answer;  // NULL: the file in the home (g_file_answer)
  const char* read;
} kPromptSteps[] = {
    {"confirm", "tab.eval",
     "{\"js\": \"setTimeout(() => { document.body.dataset.confirm = "
     "confirm('Delete everything?'); }); 'asked'\"}",
     NULL, "{\"accept\": true}", "document.body.dataset.confirm"},
    {"prompt", "tab.eval",
     "{\"js\": \"setTimeout(() => { document.body.dataset.prompt = "
     "prompt('Your name?', 'nobody'); }); 'asked'\"}",
     "{\"text\": 42}", "{\"text\": \"Smoke\"}",
     "document.body.dataset.prompt"},
    {"popup", "tab.eval",
     "{\"js\": \"setTimeout(() => { document.body.dataset.popup = "
     "window.open('https://example.org/') === null ? 'blocked' : 'opened'; "
     "}); 'asked'\"}",
     NULL, "{\"accept\": true}", "document.body.dataset.popup"},
    {"permission", "tab.eval",
     "{\"js\": \"Notification.requestPermission().then(r => { "
     "document.body.dataset.permission = r; }); 'asked'\"}",
     "{\"decision\": \"maybe\"}", "{\"decision\": \"allow\"}",
     "document.body.dataset.permission"},
    {"file", "input.click", "{\"target\": \"css=#file\"}",
     "{\"files\": [\"/no/such/file\"]}", NULL, "document.body.dataset.file"},
};
static const size_t kPromptStepCount =
    sizeof(kPromptSteps) / sizeof(kPromptSteps[0]);

// The number after `"key":` in `json` (the first one), or 0.
static uint64_t json_number(const char* json, const char* key) {
  char pattern[64];
  snprintf(pattern, sizeof(pattern), "\"%s\":", key);
  const char* at = strstr(json, pattern);
  return at ? strtoull(at + strlen(pattern), NULL, 10) : 0;
}

// The string after `"key":"` in `json` (the first one), into `out`.
static void json_string(const char* json,
                        const char* key,
                        char* out,
                        size_t size) {
  char pattern[64];
  snprintf(pattern, sizeof(pattern), "\"%s\":\"", key);
  const char* at = strstr(json, pattern);
  out[0] = '\0';
  if (at) {
    at += strlen(pattern);
    const char* end = strchr(at, '"');
    snprintf(out, size, "%.*s", end ? (int)(end - at) : 0, at);
  }
}

static void next_prompt_step(void);

static void on_prompt_read(void* userdata, bool ok, const char* json) {
  (void)userdata;
  printf("prompt %s: the page saw %s%s\n", kPromptSteps[g_prompt_step].kind,
         ok ? "" : "(error) ", json);
  ++g_prompt_step;
  next_prompt_step();
}

static void read_page(void* userdata) {
  (void)userdata;
  char args[512];
  snprintf(args, sizeof(args), "{\"js\": \"%s\", \"person\": \"reader\"}",
           kPromptSteps[g_prompt_step].read);
  airframe_call(g_prompts_tab, "tab.eval", args, on_prompt_read, NULL);
}

static void on_answered(void* userdata, bool ok, const char* json) {
  airframe_app_t* app = (airframe_app_t*)userdata;
  printf("answer %llu: %s %s\n", (unsigned long long)g_prompt_id,
         ok ? "ok" : "error", json);
  if (g_prompts_closing) {
    return;
  }
  g_last_prompt_id = g_prompt_id;
  // The page's handlers run after the answer.
  airframe_app_post(app, 700, read_page, NULL);
}

static void on_wrong_answer(void* userdata, bool ok, const char* json) {
  printf("wrong answer: %s %s\n", ok ? "ACCEPTED" : "refused", json);
  const char* answer = kPromptSteps[g_prompt_step].answer;
  airframe_tab_answer(g_prompts_tab, g_prompt_id,
                    answer ? answer : g_file_answer, on_answered, userdata);
}

static void on_prompt_step_started(void* userdata, bool ok, const char* json) {
  printf("prompt step %s: %s %s\n", (const char*)userdata, ok ? "ok" : "error",
         json);
}

static void next_prompt_step(void) {
  if (g_prompt_step == kPromptStepCount) {
    // A person closes the tab (⌘W): its beforeunload asks "Leave site?".
    g_prompts_closing = true;
    airframe_tab_close(g_prompts_tab, true);
    return;
  }
  const char* kind = kPromptSteps[g_prompt_step].kind;
  airframe_call(g_prompts_tab, kPromptSteps[g_prompt_step].tool,
              kPromptSteps[g_prompt_step].args, on_prompt_step_started,
              (void*)kind);
}

static void answer_wrong_first(airframe_app_t* app) {
  const char* wrong = kPromptSteps[g_prompt_step].wrong;
  if (wrong) {
    airframe_tab_answer(g_prompts_tab, g_prompt_id, wrong, on_wrong_answer, app);
  } else {
    // An id that isn't this prompt's (the last one, gone; or none yet).
    airframe_tab_answer(g_prompts_tab,
                      g_last_prompt_id ? g_last_prompt_id : 999999,
                      "{\"accept\": true}", on_wrong_answer, app);
  }
}

static void on_click_under_dialog(void* userdata, bool ok, const char* json) {
  printf("click under the dialog: %s %s\n", ok ? "DONE" : "refused", json);
  answer_wrong_first((airframe_app_t*)userdata);
}

static void prompts_event(airframe_app_t* app,
                          airframe_tab_t* tab,
                          const char* json) {
  if (tab != g_prompts_tab) {
    // The blocked pop-up, let through: close it.
    if (strstr(json, "\"type\":\"tab.opened\"")) {
      printf("pop-up opened: opener is ours %s\n",
             airframe_tab_opener(tab) == g_prompts_tab ? "yes" : "NO");
      airframe_tab_close(tab, false);
    }
    return;
  }
  if (!g_prompts_started && strstr(json, "\"type\":\"tab.updated\"") &&
      strstr(json, "\"loading\":false") &&
      strstr(json, "\"title\":\"Prompts\"")) {
    g_prompts_started = true;
    next_prompt_step();
    return;
  }
  if (strstr(json, "\"type\":\"tab.closed\"")) {
    airframe_profile_close(g_prompts_profile);
    return;
  }
  if (!strstr(json, "\"type\":\"prompt.opened\"")) {
    return;
  }
  char kind[64];
  json_string(json, "kind", kind, sizeof(kind));
  g_prompt_id = json_number(json, "id");
  printf("prompt %llu opened: %s\n", (unsigned long long)g_prompt_id, kind);
  print_owned("state", airframe_tab_state(tab));
  if (g_prompts_closing) {
    if (strcmp(kind, "beforeunload") == 0) {
      airframe_tab_answer(tab, g_prompt_id, "{\"accept\": true}", on_answered,
                        app);
    }
    return;
  }
  if (g_prompt_step >= kPromptStepCount ||
      strcmp(kind, kPromptSteps[g_prompt_step].kind) != 0) {
    printf("prompt: expected %s\n", g_prompt_step < kPromptStepCount
                                         ? kPromptSteps[g_prompt_step].kind
                                         : "none");
    return;
  }
  if (g_prompt_step == 0) {
    // The agent's hand can't touch the page while a dialog is up.
    airframe_call(tab, "input.click", "{\"target\": \"10,10\"}",
                on_click_under_dialog, app);
    return;
  }
  answer_wrong_first(app);
}

// The page, and a file in the home a person picks.
static void write_prompts_page(char* url, size_t size) {
  char path[1100];
  snprintf(path, sizeof(path), "%s/upload.txt", g_home);
  FILE* file = fopen(path, "w");
  if (file) {
    fputs("hello from smoke\n", file);
    fclose(file);
  }
  snprintf(g_file_answer, sizeof(g_file_answer), "{\"files\": [\"%s\"]}",
           path);
  snprintf(path, sizeof(path), "%s/prompts.html", g_home);
  file = fopen(path, "w");
  if (file) {
    fputs("<!doctype html><title>Prompts</title>\n"
          "<input id=file type=file style='margin:40px' onchange=\""
          "document.body.dataset.file = this.files[0].name + ', ' + "
          "this.files[0].size + ' bytes'\">\n"
          "<script>onbeforeunload = e => { e.preventDefault(); "
          "e.returnValue = ''; };</script>\n",
          file);
    fclose(file);
  }
  snprintf(url, size, "file://%s", path);
}

static void open_prompts_tab(airframe_app_t* app) {
  airframe_profile_config_t config = {0};
  airframe_string_t error = {0};
  g_prompts_profile = airframe_profile_open(app, &config, &error);
  if (!g_prompts_profile) {
    print_owned("prompts profile: error", error);
    return;
  }
  ++g_open_profiles;
  char url[1200];
  write_prompts_page(url, sizeof(url));
  airframe_tab_config_t tab_config = {0};
  tab_config.url = url;
  g_prompts_tab = airframe_tab_new(g_prompts_profile, &tab_config);
  printf("prompts tab %s\n", g_prompts_tab ? "made" : "NOT made");
}

// ---- The person: frames captured, a person's click from a viewer ----------

static airframe_app_t* g_app = NULL;
static airframe_profile_t* g_person_profile = NULL;
static airframe_tab_t* g_person_tab = NULL;
static airframe_capture_t* g_capture = NULL;    // stopped by the smoke
static airframe_capture_t* g_capture_2 = NULL;  // ends with its tab
static bool g_person_started = false;
static bool g_capture_stopped = false;
static bool g_capture_2_ended = false;
static int g_frames = 0;
static int g_frames_after_stop = 0;
static int g_frames_2 = 0;
static int g_hand_events = 0;
static int g_cursor_events = 0;
static bool g_agent_replied = false;
static bool g_resumed = false;

// The button's middle, in CSS px (person.html).
#define kButtonX 200
#define kButtonY 140

static void person_input(const char* label, const char* json) {
  printf("person %s: %s\n", label,
         airframe_tab_person_input(g_person_tab, json) ? "taken" : "REFUSED");
}

static void person_mouse(const char* e, int x, int y) {
  char json[200];
  snprintf(json, sizeof(json),
           "{\"type\": \"mouse\", \"e\": \"%s\", \"x\": %d, \"y\": %d, "
           "\"button\": 0, \"count\": 1, \"buttons\": %d}",
           e, x, y, strcmp(e, "down") == 0 ? 1 : 0);
  person_input(e, json);
}

static bool tab_paused(airframe_tab_t* tab) {
  airframe_string_t state = airframe_tab_state(tab);
  const bool paused = strstr(state.ptr, "\"paused\":true") != NULL;
  airframe_string_free(state);
  return paused;
}

static void stop_capture_checked(void* userdata) {
  (void)userdata;
  printf("capture 1: %d frames after it stopped\n", g_frames_after_stop);
  // Capture 2 still runs: it ends with the tab.
  airframe_profile_close(g_person_profile);
}

static void on_agent_hover(void* userdata, bool ok, const char* json) {
  (void)userdata;
  g_agent_replied = true;
  printf("agent hover while paused: %s %s, %s\n", ok ? "ok" : "error", json,
         g_resumed ? "after the resume" : "BEFORE the resume");
  printf("capture 1: %d frames, tab.hand %d, tab.cursor %d\n", g_frames,
         g_hand_events, g_cursor_events);
  airframe_capture_stop(g_capture);
  g_capture_stopped = true;
  airframe_app_post(g_app, 500, stop_capture_checked, NULL);
}

static void resume_agent(void* userdata) {
  (void)userdata;
  printf("agent replied while paused: %s\n", g_agent_replied ? "YES" : "no");
  g_resumed = true;
  airframe_tab_set_paused(g_person_tab, false);
  printf("resumed: paused %s\n", tab_paused(g_person_tab) ? "YES" : "no");
}

static void on_clicks_read(void* userdata, bool ok, const char* json) {
  (void)userdata;
  printf("page saw clicks (isTrusted): %s%s\n", ok ? "" : "(error) ", json);
  airframe_app_post(g_app, 300, resume_agent, NULL);
}

static void read_clicks(void* userdata) {
  (void)userdata;
  airframe_call(g_person_tab, "tab.eval",
              "{\"js\": \"document.body.dataset.clicks\", \"person\": \"reader\"}",
              on_clicks_read, NULL);
}

static void person_up(void* userdata) {
  (void)userdata;
  person_mouse("up", kButtonX, kButtonY);
  airframe_app_post(g_app, 500, read_clicks, NULL);
}

static void person_down(void* userdata) {
  (void)userdata;
  person_mouse("down", kButtonX, kButtonY);
  airframe_app_post(g_app, 80, person_up, NULL);
}

// The person has the page: their click reaches it.
static void person_clicks(void* userdata) {
  (void)userdata;
  printf("paused after the first click: %s\n",
         tab_paused(g_person_tab) ? "yes" : "NO");
  // The agent's hand waits while the person has the page.
  airframe_call(g_person_tab, "input.hover", "{\"target\": \"10,10\"}",
              on_agent_hover, NULL);
  person_mouse("move", kButtonX - 30, kButtonY - 10);
  person_mouse("move", kButtonX, kButtonY);
  airframe_app_post(g_app, 300, person_down, NULL);
}

static void first_click_up(void* userdata) {
  (void)userdata;
  person_mouse("up", kButtonX, kButtonY);
  airframe_app_post(g_app, 300, person_clicks, NULL);
}

// While the agent has the page: moves change nothing, the first click
// pauses the agent and goes no further.
static void person_starts(void* userdata) {
  (void)userdata;
  person_input("bad", "{\"type\": \"fly\"}");
  person_input("bad mouse", "{\"type\": \"mouse\", \"e\": \"down\"}");
  person_mouse("move", kButtonX, kButtonY);
  printf("paused after a move: %s\n", tab_paused(g_person_tab) ? "YES" : "no");
  person_mouse("down", kButtonX, kButtonY);
  airframe_app_post(g_app, 80, first_click_up, NULL);
}

static void on_frame(void* userdata, const airframe_frame_t* frame) {
  (void)userdata;
  if (!frame) {
    printf("capture 1: ended with its tab!\n");
    return;
  }
  if (g_capture_stopped) {
    ++g_frames_after_stop;
    return;
  }
  ++g_frames;
  if (g_frames <= 3) {
    printf("frame %llu: %ux%u px, scale %.1f, stride %u, dirty {%d, %d, %d, "
           "%d}, first pixel BGRA %u,%u,%u,%u\n",
           (unsigned long long)frame->number, frame->width, frame->height,
           frame->scale, frame->stride, frame->dirty.x, frame->dirty.y,
           frame->dirty.width, frame->dirty.height, frame->pixels[0],
           frame->pixels[1], frame->pixels[2], frame->pixels[3]);
  }
  airframe_capture_ack(g_capture);
  if (g_frames == 5) {
    airframe_app_post(g_app, 0, person_starts, NULL);
  }
}

static void on_frame_2(void* userdata, const airframe_frame_t* frame) {
  (void)userdata;
  if (!frame) {
    g_capture_2_ended = true;
    printf("capture 2: ended with its tab after %d frames\n", g_frames_2);
    return;
  }
  ++g_frames_2;
  airframe_capture_ack(g_capture_2);
}

static void person_event(airframe_tab_t* tab, const char* json) {
  if (strstr(json, "\"type\":\"tab.hand\"")) {
    ++g_hand_events;
    return;
  }
  if (strstr(json, "\"type\":\"tab.cursor\"")) {
    ++g_cursor_events;
    return;
  }
  if (strstr(json, "\"type\":\"tab.closed\"")) {
    printf("person tab closed: capture 2 ended first %s\n",
           g_capture_2_ended ? "yes" : "NO");
    return;
  }
  if (!g_person_started && strstr(json, "\"type\":\"tab.updated\"") &&
      strstr(json, "\"loading\":false") &&
      strstr(json, "\"title\":\"Person\"")) {
    g_person_started = true;
    airframe_capture_config_t bad = {0};
    printf("capture with no callback: %s\n",
           airframe_tab_capture_start(tab, &bad) ? "STARTED" : "refused");
    airframe_capture_config_t config = {0};
    config.format = AIRFRAME_FRAME_BGRA;
    config.in_flight = 2;
    config.frame = on_frame;
    g_capture = airframe_tab_capture_start(tab, &config);
    config.in_flight = 1;
    config.frame = on_frame_2;
    g_capture_2 = airframe_tab_capture_start(tab, &config);
    printf("captures %s\n", g_capture && g_capture_2 ? "started" : "NOT started");
  }
}

// A button that lists its clicks' isTrusted (in the DOM: tab.eval runs in
// a world of its own), and a ticker
// so frames keep coming.
static void write_person_page(char* url, size_t size) {
  char path[1100];
  snprintf(path, sizeof(path), "%s/person.html", g_home);
  FILE* file = fopen(path, "w");
  if (file) {
    fputs("<!doctype html><title>Person</title>\n"
          "<style>body { margin: 0 } #go { position: absolute; left: 100px; "
          "top: 100px; width: 200px; height: 80px; font-size: 20px; cursor: "
          "pointer } #tick { position: absolute; left: 100px; top: 250px; "
          "font-size: 20px }</style>\n"
          "<button id=go>Press</button><div id=tick>0</div>\n"
          "<script>go.onclick = e => { document.body.dataset.clicks = "
          "(document.body.dataset.clicks || '') + e.isTrusted + ' '; }; "
          "let n = 0; "
          "setInterval(() => { tick.textContent = ++n; }, 50);</script>\n",
          file);
    fclose(file);
  }
  snprintf(url, size, "file://%s", path);
}

static void open_person_tab(airframe_app_t* app) {
  airframe_profile_config_t config = {0};
  airframe_string_t error = {0};
  g_person_profile = airframe_profile_open(app, &config, &error);
  if (!g_person_profile) {
    print_owned("person profile: error", error);
    return;
  }
  ++g_open_profiles;
  char url[1200];
  write_person_page(url, sizeof(url));
  airframe_tab_config_t tab_config = {0};
  tab_config.url = url;
  g_person_tab = airframe_tab_new(g_person_profile, &tab_config);
  printf("person tab %s\n", g_person_tab ? "made" : "NOT made");
}

static void on_fetched(void* userdata, bool ok, const char* json) {
  airframe_profile_t* profile = (airframe_profile_t*)userdata;
  printf("fetch %s %s\n", ok ? "ok" : "error", json);
  airframe_profile_close(profile);
}

// A folder profile: open, refused a second time, deleted.
static void open_folder_profile(airframe_app_t* app) {
  char path[1100];
  snprintf(path, sizeof(path), "%s/Profiles/Smoke", g_home);
  airframe_profile_config_t config = {0};
  config.path = path;
  config.install = "{\"timezone\": \"Asia/Tokyo\", \"locale\": \"ja\"}";
  airframe_string_t error = {0};
  airframe_profile_t* profile = airframe_profile_open(app, &config, &error);
  if (!profile) {
    print_owned("folder profile: error", error);
    return;
  }
  ++g_open_profiles;
  print_owned("folder profile install", airframe_profile_install(profile));
  if (airframe_profile_open(app, &config, &error)) {
    printf("folder profile: opened twice!\n");
  } else {
    print_owned("folder profile again: error", error);
  }
  airframe_profile_delete(profile);
}

static void on_ready(void* userdata, airframe_app_t* app) {
  (void)userdata;
  g_app = app;
  print_owned("version", airframe_version());
  print_owned("memory", airframe_app_memory(app));
  pthread_t thread;
  if (pthread_create(&thread, NULL, post_from_thread, app) == 0) {
    pthread_detach(thread);
  }

  print_owned("machine configurations", airframe_machine_configurations(app));
  print_rect("work area", airframe_work_area(app));
  print_rect("chrome default window", airframe_chrome_default_window(app));
  print_owned("accept-languages ja", airframe_accept_languages(app, "ja"));
  print_owned("chrome locale BR", airframe_chrome_locale_for_country(app, "BR"));
  print_owned("region en-US JP", airframe_region_for(app, "en-US", "JP"));

  airframe_string_t error = {0};
  airframe_profile_config_t bad = {0};
  bad.install = "{\"cores\": \"ten\"}";
  if (!airframe_profile_open(app, &bad, &error)) {
    print_owned("bad install: error", error);
  }

  airframe_profile_config_t config = {0};  // a temporary profile
  airframe_profile_t* profile = airframe_profile_open(app, &config, &error);
  if (!profile) {
    print_owned("temporary profile: error", error);
    airframe_app_quit(app);
    return;
  }
  ++g_open_profiles;
  print_owned("temporary profile install", airframe_profile_install(profile));
  airframe_profile_fetch(profile,
                       "{\"url\": \"https://api.ipify.org?format=json\", "
                       "\"timeout_ms\": 20000}",
                       on_fetched, profile);

  open_folder_profile(app);
  open_tab(app);
  open_tools_tab(app);
  open_prompts_tab(app);
  open_person_tab(app);
}

static void on_event(void* userdata,
                     airframe_app_t* app,
                     airframe_profile_t* profile,
                     airframe_tab_t* tab,
                     const char* json) {
  (void)userdata;
  if (tab && tab == g_person_tab) {
    // Not each tab.hand: there are many.
    if (!strstr(json, "\"type\":\"tab.hand\"")) {
      printf("event %s (person tab)\n", json);
    }
    person_event(tab, json);
    return;
  }
  printf("event %s (profile %s, tab %s)\n", json, profile ? "set" : "NULL",
         tab ? "set" : "NULL");
  if (tab && tab == g_tools_tab) {
    tools_event(json);
    return;
  }
  if (tab && g_prompts_tab &&
      (tab == g_prompts_tab || airframe_tab_opener(tab) == g_prompts_tab)) {
    prompts_event(app, tab, json);
    return;
  }
  if (tab) {
    tab_event(app, tab, json);
    return;
  }
  if (!strstr(json, "\"profile.closed\"")) {
    return;
  }
  if (profile == g_tab_profile) {
    // Renderers and the storage service may write after their profile
    // went: is its folder still gone a little later?
    list_temporary("tab profile closed");
    airframe_app_post(app, 5000, after_erase_check, app);
    return;
  }
  if (--g_open_profiles == 0) {
    airframe_app_quit(app);
  }
}

static void on_will_quit(void* userdata, airframe_app_t* app) {
  (void)userdata;
  (void)app;
  printf("will_quit\n");
}

int main(int argc, const char** argv) {
  setvbuf(stdout, NULL, _IONBF, 0);
  const char* tmp = getenv("TMPDIR");
  snprintf(g_home, sizeof(g_home), "%s/airframe-smoke", tmp ? tmp : "/tmp");
  mkdir(g_home, 0700);
  char log_file[1100];
  snprintf(log_file, sizeof(log_file), "%s/smoke.log", g_home);

  airframe_config_t config = {0};
  config.home = g_home;
  config.log_file = log_file;
  config.safe_storage_password = "smoke";
  airframe_runtime_t runtime = {0};
  runtime.ready = on_ready;
  runtime.will_quit = on_will_quit;
  runtime.event = on_event;

  const int code = airframe_main(argc, argv, &config, &runtime);
  printf("exit %d\n", code);
  return code;
}

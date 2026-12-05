#ifndef TEWAZA_APP_CONTENT_MAIN_H_
#define TEWAZA_APP_CONTENT_MAIN_H_

// The framework's entry point. Every process (server, renderer, GPU, ...)
// starts here; the thin executable in app/main_mac.cc finds it with dlsym().
extern "C" {
__attribute__((visibility("default"))) int TewazaContentMain(int argc,
                                                             const char** argv);
}

#endif  // TEWAZA_APP_CONTENT_MAIN_H_

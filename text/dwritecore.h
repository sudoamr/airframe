// airside_win_text: loads libdwritecore (DWriteCore on Linux) at run time.
// No //base, no Skia: Skia's DirectWrite port links against this (through
// win32.cc's GetProcAddress) and //skia can't depend on anything that
// depends on it.

#ifndef AIRSIDE_TEXT_DWRITECORE_H_
#define AIRSIDE_TEXT_DWRITECORE_H_

#include <stdint.h>

namespace airside::win_text {

// Loads libdwritecore.so and DWriteCore's implementation inside it, once.
// Must first run before the sandbox (the zygote): it opens files and maps
// memory as executable. Its path: $AIRSIDE_DWRITECORE, else
// libdwritecore.so beside the executable. Returns false (and logs why to
// stderr) when it can't.
bool LoadDWriteCore();

// DWriteCoreCreateFactory from the loaded library, or null. Its HRESULT is
// 32 bits (libdwritecore's compat.h); the IID is passed by address.
using CreateFactoryFn = int32_t (*)(int factory_type,
                                    const void* iid,
                                    void** factory);
CreateFactoryFn DWriteCoreCreateFactoryFn();

}  // namespace airside::win_text

#endif  // AIRSIDE_TEXT_DWRITECORE_H_

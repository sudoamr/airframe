// airside_win_text: the Win32 functions Skia's DirectWrite port calls, on
// Linux. GetProcAddress hands out DWriteCore's factory (dwritecore.h) and a
// fixed en-US user locale, as on an English Windows 11.

#ifdef UNSAFE_BUFFERS_BUILD
// C-style string code, like the Win32 it stands in for.
#pragma allow_unsafe_buffers
#endif

#include "airside/text/win/airside_win.h"

#include <cstring>

#include "airside/text/dwritecore.h"
#include "dwrite_core.h"

const IID IID_IUnknown = {0x00000000,
                          0x0000,
                          0x0000,
                          {0xC0, 0, 0, 0, 0, 0, 0, 0x46}};

namespace {

int g_module;

HRESULT CreateFactory(DWRITE_FACTORY_TYPE type, REFIID iid, IUnknown** out) {
  airside::win_text::CreateFactoryFn create =
      airside::win_text::DWriteCoreCreateFactoryFn();
  if (!create) {
    *out = nullptr;
    return E_FAIL;
  }
  return static_cast<HRESULT>(create(static_cast<int>(type), &iid,
                                     reinterpret_cast<void**>(out)));
}

}  // namespace

HMODULE LoadLibraryExW(const char16_t*, void*, DWORD) {
  return &g_module;
}

int GetUserDefaultLocaleName(WCHAR* name, int len) {
  static const char16_t kEnUs[] = u"en-US";
  if (len < 6) {
    return 0;
  }
  memcpy(name, kEnUs, sizeof(kEnUs));
  return 6;
}

FARPROC GetProcAddress(HMODULE, const char* name) {
  if (!strcmp(name, "DWriteCoreCreateFactory") ||
      !strcmp(name, "DWriteCreateFactory")) {
    return reinterpret_cast<FARPROC>(&CreateFactory);
  }
  if (!strcmp(name, "GetUserDefaultLocaleName")) {
    return reinterpret_cast<FARPROC>(&GetUserDefaultLocaleName);
  }
  return nullptr;
}

DWORD GetLastError() {
  return 0;
}

// UTF-8 to UTF-16; n = -1: NUL-terminated (and the NUL is counted).
int MultiByteToWideChar(UINT, DWORD, const char* s, int n, WCHAR* out,
                        int out_len) {
  const unsigned char* p = reinterpret_cast<const unsigned char*>(s);
  size_t len = n < 0 ? strlen(s) + 1 : static_cast<size_t>(n);
  int w = 0;
  for (size_t i = 0; i < len;) {
    uint32_t c = p[i];
    int extra = c < 0x80 ? 0 : c < 0xE0 ? 1 : c < 0xF0 ? 2 : 3;
    c &= extra == 0 ? 0x7F : extra == 1 ? 0x1F : extra == 2 ? 0x0F : 0x07;
    for (int k = 1; k <= extra && i + k < len; k++) {
      c = (c << 6) | (p[i + k] & 0x3F);
    }
    i += 1 + extra;
    int units = c >= 0x10000 ? 2 : 1;
    if (out) {
      if (w + units > out_len) {
        return 0;
      }
      if (units == 2) {
        c -= 0x10000;
        out[w] = static_cast<WCHAR>(0xD800 + (c >> 10));
        out[w + 1] = static_cast<WCHAR>(0xDC00 + (c & 0x3FF));
      } else {
        out[w] = static_cast<WCHAR>(c);
      }
    }
    w += units;
  }
  return w;
}

// UTF-16 to UTF-8, the same way round.
int WideCharToMultiByte(UINT, DWORD, const WCHAR* s, int n, char* out,
                        int out_len, const char*, BOOL*) {
  size_t len = 0;
  if (n < 0) {
    while (s[len]) {
      len++;
    }
    len++;
  } else {
    len = static_cast<size_t>(n);
  }
  int b = 0;
  for (size_t i = 0; i < len; i++) {
    uint32_t c = s[i];
    if (c >= 0xD800 && c < 0xDC00 && i + 1 < len) {
      c = 0x10000 + ((c - 0xD800) << 10) + (s[i + 1] - 0xDC00);
      i++;
    }
    char tmp[4];
    int k = 0;
    if (c < 0x80) {
      tmp[k++] = static_cast<char>(c);
    } else if (c < 0x800) {
      tmp[k++] = static_cast<char>(0xC0 | (c >> 6));
      tmp[k++] = static_cast<char>(0x80 | (c & 0x3F));
    } else if (c < 0x10000) {
      tmp[k++] = static_cast<char>(0xE0 | (c >> 12));
      tmp[k++] = static_cast<char>(0x80 | ((c >> 6) & 0x3F));
      tmp[k++] = static_cast<char>(0x80 | (c & 0x3F));
    } else {
      tmp[k++] = static_cast<char>(0xF0 | (c >> 18));
      tmp[k++] = static_cast<char>(0x80 | ((c >> 12) & 0x3F));
      tmp[k++] = static_cast<char>(0x80 | ((c >> 6) & 0x3F));
      tmp[k++] = static_cast<char>(0x80 | (c & 0x3F));
    }
    if (out) {
      if (b + k > out_len) {
        return 0;
      }
      memcpy(out + b, tmp, k);
    }
    b += k;
  }
  return b;
}

DWORD FormatMessageA(DWORD, const void*, DWORD, DWORD, LPSTR, DWORD, void*) {
  return 0;
}

void* LocalFree(void*) {
  return nullptr;
}

int wcscmp(const WCHAR* a, const WCHAR* b) {
  while (*a && *a == *b) {
    a++;
    b++;
  }
  return static_cast<int>(*a) - static_cast<int>(*b);
}

size_t wcslen(const WCHAR* s) {
  size_t n = 0;
  while (s[n]) {
    n++;
  }
  return n;
}

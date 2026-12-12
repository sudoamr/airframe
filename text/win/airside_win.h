// airside_win_text: force-included before Skia's DirectWrite port on Linux
// (skia/BUILD.gn's airside_win_text_dwrite). The Windows types come from
// libdwritecore's mirror of the Windows SDK headers; the few Win32 functions
// the port calls beyond DirectWrite are in airside/text/win32.cc.
#pragma once

#include "compat.h"
#include "unknwn.h"

#ifdef __cplusplus
#include <cstddef>
#include <cstdint>
#include <cstdlib>  // atexit, which windows.h brings on Windows

#define STDMETHODIMP HRESULT STDMETHODCALLTYPE
#define STDMETHODIMP_(type) type STDMETHODCALLTYPE
#ifndef E_NOT_SUFFICIENT_BUFFER
#define E_NOT_SUFFICIENT_BUFFER ((HRESULT)0x8007007AL)
#endif
#ifndef ERROR_PROC_NOT_FOUND
#define ERROR_PROC_NOT_FOUND 127L
#endif
#ifndef IS_ERROR
#define IS_ERROR(Status) (((uint32_t)(Status)) >> 31 == 1)
#endif
#ifndef DWRITE_E_NOCOLOR
#define DWRITE_E_NOCOLOR ((HRESULT)0x8898500CL)
#endif
#define CP_UTF8 65001
#define LOAD_LIBRARY_SEARCH_DEFAULT_DIRS 0x00001000
#define LOAD_LIBRARY_SEARCH_SYSTEM32 0x00000800
#define FORMAT_MESSAGE_ALLOCATE_BUFFER 0x100
#define FORMAT_MESSAGE_FROM_SYSTEM 0x1000
#define FORMAT_MESSAGE_IGNORE_INSERTS 0x200
#define LANG_NEUTRAL 0
#define SUBLANG_DEFAULT 1
#define MAKELANGID(p, s) ((((uint16_t)(s)) << 10) | (uint16_t)(p))
#define LOCALE_NAME_MAX_LENGTH 85

// What SkFontMgr_New_DirectWrite reads when it has no fallback: a renderer
// on Windows can't make win32k calls either, so it gets nothing here too.
#define LF_FACESIZE 32
#define SPI_GETNONCLIENTMETRICS 0x0029
struct AirsideLogFontW {
  WCHAR lfFaceName[LF_FACESIZE];
};
struct NONCLIENTMETRICSW {
  UINT cbSize;
  AirsideLogFontW lfMessageFont;
};
inline BOOL SystemParametersInfoW(UINT, UINT, void*, UINT) {
  return FALSE;
}

extern const IID IID_IUnknown;
typedef void* HMODULE;
typedef void (*FARPROC)();
typedef char* LPSTR;
HMODULE LoadLibraryExW(const char16_t* name, void*, DWORD);
FARPROC GetProcAddress(HMODULE, const char* name);
DWORD GetLastError();
int MultiByteToWideChar(UINT cp, DWORD, const char* s, int n, WCHAR* out,
                        int out_len);
int WideCharToMultiByte(UINT cp, DWORD, const WCHAR* s, int n, char* out,
                        int out_len, const char*, BOOL*);
DWORD FormatMessageA(DWORD, const void*, DWORD, DWORD, LPSTR, DWORD, void*);
void* LocalFree(void*);
int wcscmp(const WCHAR* a, const WCHAR* b);
size_t wcslen(const WCHAR* s);
int GetUserDefaultLocaleName(WCHAR* name, int len);

inline HRESULT __HRESULT_FROM_WIN32(DWORD x) {
  return (HRESULT)x <= 0 ? (HRESULT)x
                         : (HRESULT)((x & 0xFFFF) | (7 << 16) | 0x80000000);
}
template <typename T>
inline T InterlockedIncrement(volatile T* v) {
  return __atomic_add_fetch(v, 1, __ATOMIC_SEQ_CST);
}
template <typename T>
inline T InterlockedDecrement(volatile T* v) {
  return __atomic_sub_fetch(v, 1, __ATOMIC_SEQ_CST);
}
DWRITE_DEFINE_IID(IUnknown, 0x00000000, 0x0000, 0x0000, 0xC0, 0x00, 0x00, 0x00,
                  0x00, 0x00, 0x00, 0x46)
#endif  // __cplusplus

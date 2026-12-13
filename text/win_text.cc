#ifdef UNSAFE_BUFFERS_BUILD
// C-style string code, like the Win32 it stands in for.
#pragma allow_unsafe_buffers
#endif

#include "airside/text/win_text.h"

#include <dirent.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <map>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "airside/text/dwritecore.h"
#include "base/memory/raw_ptr_exclusion.h"
#include "dwrite_core.h"
// DirectWrite's system fallback table, as libdwritecore read it out of
// Windows 11's DWrite.dll (its cleartype/src/).
#include "dwrite_fallback_table.h"
#include "skia/ext/font_utils.h"
#include "third_party/skia/include/core/SkData.h"
#include "airside/persona/ablate.h"
#include "third_party/skia/include/core/SkFontMgr.h"
#include "third_party/skia/include/core/SkStream.h"
#include "third_party/skia/include/ports/SkFontMgr_empty.h"
#include "third_party/skia/include/core/SkFontStyle.h"
#include "third_party/skia/include/core/SkStream.h"
#include "third_party/skia/include/core/SkTypeface.h"
#include "third_party/skia/include/ports/SkTypeface_win.h"

namespace airside::win_text {

namespace {

// A font file, mapped before the sandbox; never unmapped.
struct FontFile {
  std::string name;
  // A mapping that lives as long as the process.
  RAW_PTR_EXCLUSION const void* data = nullptr;
  size_t size = 0;
};

std::vector<FontFile>& Files() {
  static std::vector<FontFile>* files = new std::vector<FontFile>();
  return *files;
}

std::string FontsDir() {
  if (const char* dir = getenv("AIRSIDE_WIN_FONTS"); dir && *dir) {
    return dir;
  }
  char exe[PATH_MAX];
  ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
  if (n <= 0) {
    return "winfonts";
  }
  exe[n] = '\0';
  std::string dir(exe);
  dir.resize(dir.rfind('/') + 1);
  return dir + "winfonts";
}

bool IsFontFile(std::string name) {
  std::transform(name.begin(), name.end(), name.begin(),
                 [](unsigned char c) { return static_cast<char>(tolower(c)); });
  for (const char* ext : {".ttf", ".ttc", ".otf", ".otc"}) {
    if (name.size() > 4 && name.compare(name.size() - 4, 4, ext) == 0) {
      return true;
    }
  }
  return false;
}

void MapFonts() {
  const std::string dir = FontsDir();
  DIR* d = opendir(dir.c_str());
  if (!d) {
    fprintf(stderr, "airside_win_text: no fonts in %s\n", dir.c_str());
    return;
  }
  std::vector<std::string> names;
  while (dirent* e = readdir(d)) {
    if (IsFontFile(e->d_name)) {
      names.push_back(e->d_name);
    }
  }
  closedir(d);
  // A fixed order, so every run builds the same collection.
  std::sort(names.begin(), names.end());
  for (const std::string& name : names) {
    const std::string path = dir + "/" + name;
    int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
      continue;
    }
    struct stat st;
    if (fstat(fd, &st) == 0 && st.st_size > 0) {
      void* data = mmap(nullptr, static_cast<size_t>(st.st_size), PROT_READ,
                        MAP_PRIVATE, fd, 0);
      if (data != MAP_FAILED) {
        Files().push_back({name, data, static_cast<size_t>(st.st_size)});
      }
    }
    close(fd);
  }
}

// The owner DirectWrite holds for in-memory font data, so it reads the
// mapping in place instead of copying it.
class MappedOwner : public IUnknown {
 public:
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void** out) override {
    *out = nullptr;
    return E_NOINTERFACE;
  }
  ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
  ULONG STDMETHODCALLTYPE Release() override { return 1; }
};

template <typename T>
void SafeRelease(T*& p) {
  if (p) {
    p->Release();
    p = nullptr;
  }
}

std::string Utf8(const WCHAR* s, size_t n) {
  std::string out;
  for (size_t i = 0; i < n; i++) {
    uint32_t c = s[i];
    if (c >= 0xD800 && c < 0xDC00 && i + 1 < n) {
      c = 0x10000 + ((c - 0xD800) << 10) + (s[i + 1] - 0xDC00);
      i++;
    }
    if (c < 0x80) {
      out += static_cast<char>(c);
    } else if (c < 0x800) {
      out += static_cast<char>(0xC0 | (c >> 6));
      out += static_cast<char>(0x80 | (c & 0x3F));
    } else if (c < 0x10000) {
      out += static_cast<char>(0xE0 | (c >> 12));
      out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
      out += static_cast<char>(0x80 | (c & 0x3F));
    } else {
      out += static_cast<char>(0xF0 | (c >> 18));
      out += static_cast<char>(0x80 | ((c >> 12) & 0x3F));
      out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
      out += static_cast<char>(0x80 | (c & 0x3F));
    }
  }
  return out;
}

std::string Lower(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
    return static_cast<char>(c < 0x80 ? tolower(c) : c);
  });
  return s;
}

std::u16string Utf16(const char* s) {
  std::u16string out;
  for (; *s; s++) {
    out += static_cast<char16_t>(static_cast<unsigned char>(*s));
  }
  return out;
}

// Windows' system font fallback (DWrite.dll's own table) over our
// collection; DWriteCore's is empty off Windows.
IDWriteFontFallback* MakeFallback(IDWriteFactory5* factory,
                                  IDWriteFontCollection* collection) {
  namespace dw = dwc::dwrite_fallback;
  IDWriteFontFallbackBuilder* builder = nullptr;
  if (FAILED(factory->CreateFontFallbackBuilder(&builder))) {
    return nullptr;
  }
  for (const dw::Condition& c : dw::kConditions) {
    const dw::Range& r = dw::kRanges[c.range];
    DWRITE_UNICODE_RANGE range = {r.first, r.last};
    std::vector<std::u16string> names;
    for (unsigned i = c.families; dw::kFamilyIndices[i] >= 0; i++) {
      names.push_back(Utf16(dw::kStrings[dw::kFamilyIndices[i]]));
    }
    if (names.empty()) {
      continue;
    }
    std::vector<const WCHAR*> name_ptrs;
    for (const std::u16string& name : names) {
      name_ptrs.push_back(name.c_str());
    }
    std::u16string locale;
    if (c.locale >= 0) {
      locale = Utf16(dw::kStrings[c.locale]);
    }
    builder->AddMapping(&range, 1, name_ptrs.data(),
                        static_cast<UINT32>(name_ptrs.size()), collection,
                        c.locale >= 0 ? locale.c_str() : nullptr, nullptr,
                        1.0f);
  }
  IDWriteFontFallback* fallback = nullptr;
  if (FAILED(builder->CreateFontFallback(&fallback))) {
    fallback = nullptr;
  }
  SafeRelease(builder);
  return fallback;
}

// Everything made from the mapped fonts, once, after the sandbox.
struct State {
  sk_sp<SkFontMgr> font_mgr;
  // Lower-cased full and PostScript names -> (file, face index).
  std::map<std::string, std::pair<size_t, uint32_t>> unique_names;
};

void AddNames(IDWriteFontSet* set,
              DWRITE_FONT_PROPERTY_ID id,
              size_t file,
              State& state) {
  for (UINT32 i = 0; i < set->GetFontCount(); i++) {
    IDWriteFontFaceReference* ref = nullptr;
    if (FAILED(set->GetFontFaceReference(i, &ref))) {
      continue;
    }
    const UINT32 face = ref->GetFontFaceIndex();
    SafeRelease(ref);
    BOOL exists = FALSE;
    IDWriteLocalizedStrings* strings = nullptr;
    if (FAILED(set->GetPropertyValues(i, id, &exists, &strings)) || !strings) {
      continue;
    }
    for (UINT32 k = 0; k < strings->GetCount(); k++) {
      UINT32 len = 0;
      if (FAILED(strings->GetStringLength(k, &len))) {
        continue;
      }
      std::vector<WCHAR> buf(len + 1);
      if (SUCCEEDED(strings->GetString(k, buf.data(), len + 1))) {
        state.unique_names.emplace(Lower(Utf8(buf.data(), len)),
                                   std::make_pair(file, face));
      }
    }
    SafeRelease(strings);
  }
}

State* MakeState() {
  State* state = new State();
  CreateFactoryFn create = DWriteCoreCreateFactoryFn();
  IDWriteFactory5* factory = nullptr;
  if (!create ||
      create(DWRITE_FACTORY_TYPE_SHARED, &DWRITE_UUIDOF(IDWriteFactory5),
             reinterpret_cast<void**>(&factory)) < 0 ||
      !factory) {
    fprintf(stderr, "airside_win_text: no DWriteCore factory\n");
    state->font_mgr = SkFontMgr::RefEmpty();
    return state;
  }
  static MappedOwner owner;
  IDWriteInMemoryFontFileLoader* loader = nullptr;
  IDWriteFontSetBuilder1* builder = nullptr;
  IDWriteFontSet* set = nullptr;
  IDWriteFontCollection1* collection = nullptr;
  if (SUCCEEDED(factory->CreateInMemoryFontFileLoader(&loader)) &&
      SUCCEEDED(factory->RegisterFontFileLoader(loader)) &&
      SUCCEEDED(factory->CreateFontSetBuilder(&builder))) {
    for (size_t i = 0; i < Files().size(); i++) {
      const FontFile& f = Files()[i];
      IDWriteFontFile* file = nullptr;
      if (FAILED(loader->CreateInMemoryFontFileReference(
              factory, f.data, static_cast<UINT32>(f.size), &owner, &file))) {
        continue;
      }
      // One set per file first, for local()'s names.
      IDWriteFontSetBuilder1* one = nullptr;
      IDWriteFontSet* one_set = nullptr;
      if (SUCCEEDED(factory->CreateFontSetBuilder(&one)) &&
          SUCCEEDED(one->AddFontFile(file)) &&
          SUCCEEDED(one->CreateFontSet(&one_set))) {
        AddNames(one_set, DWRITE_FONT_PROPERTY_ID_FULL_NAME, i, *state);
        AddNames(one_set, DWRITE_FONT_PROPERTY_ID_POSTSCRIPT_NAME, i, *state);
        builder->AddFontSet(one_set);
      }
      SafeRelease(one_set);
      SafeRelease(one);
      SafeRelease(file);
    }
    if (SUCCEEDED(builder->CreateFontSet(&set))) {
      factory->CreateFontCollectionFromFontSet(set, &collection);
    }
  }
  if (collection) {
    IDWriteFontFallback* fallback = MakeFallback(factory, collection);
    state->font_mgr = SkFontMgr_New_DirectWrite(
        reinterpret_cast<IDWriteFactory*>(factory),
        reinterpret_cast<IDWriteFontCollection*>(collection), fallback);
    SafeRelease(fallback);
  }
  if (!state->font_mgr) {
    fprintf(stderr, "airside_win_text: no font collection\n");
    state->font_mgr = SkFontMgr::RefEmpty();
  }
  SafeRelease(collection);
  SafeRelease(set);
  SafeRelease(builder);
  // The loader stays registered: the collection reads through it.
  return state;
}

State& GetState() {
  static State* state = MakeState();
  return *state;
}

// AIRSIDE_PERSONA_OFF=raster (task 72's ablation switch): DirectWrite still
// finds the fonts (matching, fallback), but each typeface is made again over
// the same font data by Skia's FreeType port, so glyphs, metrics and hinting
// are Linux's while Blink's choices stay Windows'.
sk_sp<SkTypeface> Raster(sk_sp<SkTypeface> typeface) {
  static const bool freetype = airside::persona::Off("raster");
  if (!freetype || !typeface) {
    return typeface;
  }
  static const SkFontMgr* const freetype_mgr =
      SkFontMgr_New_Custom_Empty().release();
  int index = 0;
  std::unique_ptr<SkStreamAsset> stream = typeface->openStream(&index);
  if (!stream) {
    return typeface;
  }
  sk_sp<SkTypeface> made = freetype_mgr->makeFromStream(std::move(stream), index);
  return made ? made : typeface;
}

// Stands in as the default font manager from the zygote on; makes the real
// one on first use, after the sandbox is up.
class LazyFontMgr : public SkFontMgr {
 protected:
  static const SkFontMgr& Real() { return *GetState().font_mgr; }

  int onCountFamilies() const override { return Real().countFamilies(); }
  void onGetFamilyName(int index, SkString* name) const override {
    Real().getFamilyName(index, name);
  }
  sk_sp<SkFontStyleSet> onCreateStyleSet(int index) const override {
    return Real().createStyleSet(index);
  }
  sk_sp<SkFontStyleSet> onMatchFamily(const char family[]) const override {
    return Real().matchFamily(family);
  }
  sk_sp<SkTypeface> onMatchFamilyStyle(const char family[],
                                       const SkFontStyle& style) const override {
    return Raster(Real().matchFamilyStyle(family, style));
  }
  sk_sp<SkTypeface> onMatchFamilyStyleCharacter(const char family[],
                                                const SkFontStyle& style,
                                                const char* bcp47[],
                                                int bcp47_count,
                                                SkUnichar c) const override {
    return Raster(Real().matchFamilyStyleCharacter(family, style, bcp47,
                                                   bcp47_count, c));
  }
  sk_sp<SkTypeface> onMatch(const Request& request) const override {
    return Raster(Real().match(request));
  }
  sk_sp<SkTypeface> onFallback(const Request& request) const override {
    return Raster(Real().fallback(request));
  }
  sk_sp<SkTypeface> onMakeFromData(sk_sp<SkData> data,
                                   int ttc_index) const override {
    return Raster(Real().makeFromData(std::move(data), ttc_index));
  }
  sk_sp<SkTypeface> onMakeFromStreamIndex(std::unique_ptr<SkStreamAsset> stream,
                                          int ttc_index) const override {
    return Raster(Real().makeFromStream(std::move(stream), ttc_index));
  }
  sk_sp<SkTypeface> onMakeFromStreamArgs(
      std::unique_ptr<SkStreamAsset> stream,
      const SkFontArguments& args) const override {
    return Raster(Real().makeFromStream(std::move(stream), args));
  }
  sk_sp<SkTypeface> onMakeFromFile(const char path[],
                                   int ttc_index) const override {
    return Raster(Real().makeFromFile(path, ttc_index));
  }
  sk_sp<SkTypeface> onLegacyMakeTypeface(const char family[],
                                         SkFontStyle style) const override {
    return Raster(Real().legacyMakeTypeface(family, style));
  }
};

}  // namespace

void InitBeforeSandbox() {
  static std::once_flag once;
  std::call_once(once, [] {
    if (!LoadDWriteCore()) {
      return;
    }
    MapFonts();
    skia::OverrideDefaultSkFontMgr(sk_make_sp<LazyFontMgr>());
  });
}

sk_sp<SkFontMgr> FontMgr() {
  return GetState().font_mgr;
}

sk_sp<SkTypeface> MatchUniqueName(const std::string& name) {
  State& state = GetState();
  auto it = state.unique_names.find(Lower(name));
  if (it == state.unique_names.end()) {
    return nullptr;
  }
  const FontFile& f = Files()[it->second.first];
  // As Windows: a new typeface from the file's bytes (here mapped, not
  // copied).
  return Raster(state.font_mgr->makeFromData(
      SkData::MakeWithoutCopy(f.data, f.size),
      static_cast<int>(it->second.second)));
}

}  // namespace airside::win_text

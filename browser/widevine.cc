#include "tewaza/browser/widevine.h"

#include "build/build_config.h"

#include <optional>
#include <vector>

#include "base/files/file_enumerator.h"
#include "base/files/file_util.h"
#include "base/logging.h"
#include "base/native_library.h"
#include "base/path_service.h"
#include "base/version.h"
#include "components/cdm/common/cdm_manifest.h"
#include "content/public/browser/cdm_registry.h"
#include "content/public/common/cdm_info.h"
#include "media/base/cdm_capability.h"
#include "media/cdm/cdm_paths.h"
#include "tewaza/app/paths.h"
#include "third_party/widevine/cdm/widevine_cdm_common.h"

namespace tewaza {

namespace {

struct Found {
  base::Version version;
  base::FilePath library;
  media::CdmCapability capability;
};

// <dir> = WidevineCdm/<version>/ with manifest.json and the platform library.
std::optional<Found> Check(const base::FilePath& dir) {
  const base::FilePath library =
      media::GetPlatformSpecificDirectory(dir).Append(
          base::GetNativeLibraryName(kWidevineCdmLibraryName));
  media::CdmCapability capability;
  if (!base::PathExists(library) ||
      !ParseCdmManifestFromPath(dir.Append("manifest.json"), &capability)) {
    return std::nullopt;
  }
  base::Version version(dir.BaseName().value());
  if (!version.IsValid()) {
    return std::nullopt;
  }
  return Found{version, library, std::move(capability)};
}

}  // namespace

void RegisterWidevine() {
  std::vector<base::FilePath> roots = {GetHomeDir().Append("WidevineCdm")};
#if BUILDFLAG(IS_MAC)
  base::FilePath app_support;
  base::PathService::Get(base::DIR_APP_DATA, &app_support);
  for (const char* dir :
       {"Google/Chrome", "Chromium", "Dia/User Data", "Arc/User Data",
        "BraveSoftware/Brave-Browser", "Microsoft Edge", "net.imput.helium"}) {
    roots.push_back(app_support.Append(dir).Append("WidevineCdm"));
  }
#elif BUILDFLAG(IS_LINUX)
  // Where Chrome's component updater keeps it on Linux.
  base::FilePath config;
  base::PathService::Get(base::DIR_HOME, &config);
  for (const char* dir : {".config/google-chrome", ".config/chromium"}) {
    roots.push_back(config.Append(dir).Append("WidevineCdm"));
  }
#endif
  std::optional<Found> best;
  for (const base::FilePath& root : roots) {
    base::FileEnumerator versions(root, /*recursive=*/false,
                                  base::FileEnumerator::DIRECTORIES);
    for (base::FilePath dir = versions.Next(); !dir.empty();
         dir = versions.Next()) {
      std::optional<Found> found = Check(dir);
      if (found && (!best || found->version > best->version)) {
        best = std::move(found);
      }
    }
    if (best) {
      break;  // prefer our own copy, then the first browser that has one
    }
  }
  if (!best) {
    LOG(WARNING) << "tewaza: no Widevine CDM found; DRM key system unavailable";
    return;
  }
  LOG(INFO) << "tewaza: Widevine " << best->version << " at " << best->library;
  content::CdmRegistry::GetInstance()->RegisterCdm(content::CdmInfo(
      kWidevineKeySystem, content::CdmInfo::Robustness::kSoftwareSecure,
      std::move(best->capability), /*supports_sub_key_systems=*/false,
      kWidevineCdmDisplayName, kWidevineCdmType, best->version, best->library));
}

}  // namespace tewaza

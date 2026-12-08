#include "airside/browser/widevine.h"

#include <optional>

#include "base/logging.h"
#include "build/build_config.h"
#include "content/public/browser/cdm_registry.h"
#include "content/public/common/cdm_info.h"
#include "airside/common/widevine_cdm.h"

namespace airframe {

void RegisterWidevine() {
#if BUILDFLAG(IS_MAC)
  std::optional<content::CdmInfo> cdm = FindWidevineCdm();
  if (!cdm) {
    LOG(WARNING) << "airframe: no Widevine CDM found; DRM key system unavailable";
    return;
  }
  LOG(INFO) << "airframe: Widevine " << cdm->version << " at " << cdm->path.value();
  content::CdmRegistry::GetInstance()->RegisterCdm(std::move(*cdm));
#endif
  // Linux: ContentClient::AddContentDecryptionModules, so the zygote loads it
  // before its sandbox (as Chrome's AddSoftwareSecureWidevine).
}

}  // namespace airframe

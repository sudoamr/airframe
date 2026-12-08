#ifndef AIRSIDE_COMMON_WIDEVINE_CDM_H_
#define AIRSIDE_COMMON_WIDEVINE_CDM_H_

#include <optional>

#include "content/public/common/cdm_info.h"

namespace airframe {

// The Widevine CDM to use: the newest valid WidevineCdm/<version>/ folder in
// $AIRSIDE_HOME/WidevineCdm, else in another Chromium browser's user data
// (macOS: Application Support; Linux: ~/.config). Blocking file reads.
// (TODO: download it from Google's component updater like Chrome, so it
// never depends on another app.)
std::optional<content::CdmInfo> FindWidevineCdm();

}  // namespace airframe

#endif  // AIRSIDE_COMMON_WIDEVINE_CDM_H_

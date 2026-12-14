// The persona this build presents as (task 75): windows.h or mac.h, by the
// build's choice (airside_persona; //airside/build/win_text.gni). Both
// define the same names. Only code behind BUILDFLAG(AIRSIDE_PERSONA)
// includes it.

#ifndef AIRSIDE_PERSONA_PLATFORM_H_
#define AIRSIDE_PERSONA_PLATFORM_H_

#include "airside/text/buildflags.h"

#if BUILDFLAG(AIRSIDE_PERSONA_MAC)
#include "airside/persona/mac.h"  // IWYU pragma: export
#else
#include "airside/persona/windows.h"  // IWYU pragma: export
#endif

#endif  // AIRSIDE_PERSONA_PLATFORM_H_

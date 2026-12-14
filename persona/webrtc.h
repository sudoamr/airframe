// Copyright 2026 The Airside Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

// The persona's hardware WebRTC video codecs (webrtc_mac.h or
// webrtc_windows.h, by the build's persona; task 79). Linux has none, so
// Blink's RTCVideoEncoderFactory and RTCVideoDecoderFactory list these.
// Only code behind BUILDFLAG(AIRSIDE_PERSONA) includes it.

#ifndef AIRSIDE_PERSONA_WEBRTC_H_
#define AIRSIDE_PERSONA_WEBRTC_H_

#include <vector>

#include "airside/text/buildflags.h"

#if BUILDFLAG(AIRSIDE_PERSONA_MAC)
#include "airside/persona/webrtc_mac.h"
#else
#include "airside/persona/webrtc_windows.h"
#endif

namespace airside::persona {

inline std::vector<webrtc::SdpVideoFormat> WebRtcEncoderFormats() {
#if BUILDFLAG(AIRSIDE_PERSONA_MAC)
  return MacWebRtcEncoderFormats();
#else
  return WindowsWebRtcEncoderFormats();
#endif
}

inline std::vector<webrtc::SdpVideoFormat> WebRtcDecoderFormats() {
#if BUILDFLAG(AIRSIDE_PERSONA_MAC)
  return MacWebRtcDecoderFormats();
#else
  return WindowsWebRtcDecoderFormats();
#endif
}

}  // namespace airside::persona

#endif  // AIRSIDE_PERSONA_WEBRTC_H_

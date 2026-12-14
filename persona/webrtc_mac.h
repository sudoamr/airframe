// Copyright 2026 The Airside Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

// The Mac persona's WebRTC video codecs from VideoToolbox (task 76):
// what Chrome 159 on the reference M1 Pro adds to the software codecs, as
// RTCRtpSender/Receiver.getCapabilities('video') list them. Header only,
// for Blink's RTCVideoEncoderFactory and RTCVideoDecoderFactory (Linux has
// no hardware video codecs, so the persona's lists come from here).

#ifndef AIRSIDE_PERSONA_WEBRTC_MAC_H_
#define AIRSIDE_PERSONA_WEBRTC_MAC_H_

#include <vector>

#include "third_party/webrtc/api/video_codecs/sdp_video_format.h"

namespace airside::persona {

// Encoders: H.264 High 5.2 (packetization mode 1) and H.265 Main 6.2.
inline std::vector<webrtc::SdpVideoFormat> MacWebRtcEncoderFormats() {
  return {
      webrtc::SdpVideoFormat("H264", {{"level-asymmetry-allowed", "1"},
                                      {"packetization-mode", "1"},
                                      {"profile-level-id", "640034"}}),
      webrtc::SdpVideoFormat("H265", {{"level-id", "186"},
                                      {"profile-id", "1"},
                                      {"tier-flag", "0"},
                                      {"tx-mode", "SRST"}}),
  };
}

// Decoders: H.264 High 3.1 in both packetization modes, H.265 Main and
// Main 10 at 6.0.
inline std::vector<webrtc::SdpVideoFormat> MacWebRtcDecoderFormats() {
  std::vector<webrtc::SdpVideoFormat> formats;
  for (const char* mode : {"1", "0"}) {
    formats.emplace_back("H264", webrtc::CodecParameterMap{
                                     {"level-asymmetry-allowed", "1"},
                                     {"packetization-mode", mode},
                                     {"profile-level-id", "64001f"}});
  }
  for (const char* profile : {"1", "2"}) {
    formats.emplace_back("H265", webrtc::CodecParameterMap{
                                     {"level-id", "180"},
                                     {"profile-id", profile},
                                     {"tier-flag", "0"},
                                     {"tx-mode", "SRST"}});
  }
  return formats;
}

}  // namespace airside::persona

#endif  // AIRSIDE_PERSONA_WEBRTC_MAC_H_

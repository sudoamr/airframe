// Copyright 2026 The Airside Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

// The Windows persona's WebRTC video codecs from Media Foundation on its
// NVIDIA card (task 79): what Chrome on Windows with a Turing GPU adds to
// the software codecs, as RTCRtpSender/Receiver.getCapabilities('video')
// list them (encoders: Chrome 159 with a Tesla T4; decoders: Chrome 153
// with an RTX 3070 Ti, the same NVDEC lists). Header only, through
// webrtc.h.

#ifndef AIRSIDE_PERSONA_WEBRTC_WINDOWS_H_
#define AIRSIDE_PERSONA_WEBRTC_WINDOWS_H_

#include <vector>

#include "third_party/webrtc/api/video_codecs/sdp_video_format.h"

namespace airside::persona {

// Encoders (NVENC): H.264 High 5.1 (packetization mode 1), H.265 Main and
// Main 10 at 6.0.
inline std::vector<webrtc::SdpVideoFormat> WindowsWebRtcEncoderFormats() {
  std::vector<webrtc::SdpVideoFormat> formats = {
      webrtc::SdpVideoFormat("H264", {{"level-asymmetry-allowed", "1"},
                                      {"packetization-mode", "1"},
                                      {"profile-level-id", "640033"}}),
  };
  for (const char* profile : {"1", "2"}) {
    formats.emplace_back("H265", webrtc::CodecParameterMap{
                                     {"level-id", "180"},
                                     {"profile-id", profile},
                                     {"tier-flag", "0"},
                                     {"tx-mode", "SRST"}});
  }
  return formats;
}

// Decoders (NVDEC): H.264 High 3.1 in both packetization modes, H.265 Main
// and Main 10 at 6.0.
inline std::vector<webrtc::SdpVideoFormat> WindowsWebRtcDecoderFormats() {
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

#endif  // AIRSIDE_PERSONA_WEBRTC_WINDOWS_H_

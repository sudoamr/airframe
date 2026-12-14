// The Windows persona's audio devices (task 72; airside_win_text only,
// private experiment): what a stock Windows 11 PC with built-in speakers and
// a microphone shows pages, on a Linux host that may have no sound card.
//
// Chrome on Windows opens the default device in shared mode at its mix
// format: 48 kHz stereo, 10 ms (480 frames) per buffer, so AudioContext's
// sampleRate is 48000 and baseLatency 0.01. enumerateDevices lists one
// audio input and one audio output (labels and ids hidden until a page has
// permission), both on the same Realtek endpoint, so one group. The sound
// itself goes nowhere and the microphone is silent (media's fake streams).
//
// The Mac persona (task 75) has a MacBook Pro's built-in speakers and
// microphone instead, as CoreAudio names them, at 48 kHz with 256-frame
// buffers (baseLatency 0.00533).
//
// Used by media's Linux CreateAudioManager (patch 0030) instead of ALSA or
// PulseAudio; AIRSIDE_PERSONA_OFF=audio turns it off (ablate.h). Its .cc is a
// source of //media/audio (with the flag), which //airside can't depend on.

#ifndef AIRSIDE_PERSONA_PERSONA_AUDIO_MANAGER_H_
#define AIRSIDE_PERSONA_PERSONA_AUDIO_MANAGER_H_

#include <string>

#include "airside/text/buildflags.h"
#include "media/audio/audio_device_name.h"
#include "media/audio/fake_audio_manager.h"
#include "media/base/audio_parameters.h"

namespace airside::persona {

#if BUILDFLAG(AIRSIDE_PERSONA_MAC)
// CoreAudio's device UIDs for the built-in speakers and microphone, both of
// the built-in audio device (one group).
inline constexpr char kSpeakersId[] = "BuiltInSpeakerDevice";
inline constexpr char kMicrophoneId[] = "BuiltInMicrophoneDevice";
inline constexpr char kSpeakersName[] = "MacBook Pro Speakers";
inline constexpr char kMicrophoneName[] = "MacBook Pro Microphone";
inline constexpr char kRealtekGroup[] = "AppleHDAEngine:0";
inline constexpr int kSampleRate = 48000;
inline constexpr int kFramesPerBuffer = 256;
#else
// Windows' endpoint ids for a Realtek codec's speakers and microphone
// (IMMDevice::GetId: {0.0.0.00000000} render, {0.0.1.00000000} capture).
inline constexpr char kSpeakersId[] =
    "{0.0.0.00000000}.{6f5f1a7e-3c4b-4d8e-9a21-7d0c8b5e4f13}";
inline constexpr char kMicrophoneId[] =
    "{0.0.1.00000000}.{a3d2c9b4-58e1-4f6a-b7c0-2e9d4f1a6b85}";
inline constexpr char kSpeakersName[] = "Speakers (Realtek(R) Audio)";
inline constexpr char kMicrophoneName[] = "Microphone (Realtek(R) Audio)";
// Both endpoints sit on one device container (one physical codec).
inline constexpr char kRealtekGroup[] =
    "{00000000-0000-0000-ffff-ffffffffffff}";
inline constexpr int kSampleRate = 48000;
inline constexpr int kFramesPerBuffer = 480;
#endif

class AudioManager final : public media::FakeAudioManager {
 public:
  using media::FakeAudioManager::FakeAudioManager;

  bool HasAudioOutputDevices() override;
  bool HasAudioInputDevices() override;
  media::AudioParameters GetInputStreamParameters(
      const std::string& device_id) override;
  std::string GetDefaultOutputDeviceID() override;
  std::string GetDefaultInputDeviceID() override;

 protected:
  bool GetAudioOutputDeviceNames(media::AudioDeviceNames* names) override;
  bool GetAudioInputDeviceNames(media::AudioDeviceNames* names) override;
  std::string GetGroupIDOutput(const std::string& device_id) override;
  std::string GetGroupIDInput(const std::string& device_id) override;
  media::AudioParameters GetPreferredOutputStreamParameters(
      const std::string& output_device_id,
      const media::AudioParameters& input_params) override;
};

}  // namespace airside::persona

#endif  // AIRSIDE_PERSONA_PERSONA_AUDIO_MANAGER_H_

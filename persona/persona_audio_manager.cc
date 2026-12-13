// The Windows persona's audio devices: persona_audio_manager.h.

#include "airside/persona/persona_audio_manager.h"

#include "media/base/channel_layout.h"

namespace airside::persona {

namespace {

media::AudioParameters Params() {
  return media::AudioParameters(media::AudioParameters::AUDIO_PCM_LOW_LATENCY,
                                media::ChannelLayoutConfig::Stereo(),
                                kSampleRate, kFramesPerBuffer);
}

}  // namespace

bool AudioManager::HasAudioOutputDevices() {
  return true;
}

bool AudioManager::HasAudioInputDevices() {
  return true;
}

media::AudioParameters AudioManager::GetInputStreamParameters(
    const std::string& device_id) {
  return Params();
}

std::string AudioManager::GetDefaultOutputDeviceID() {
  return kSpeakersId;
}

std::string AudioManager::GetDefaultInputDeviceID() {
  return kMicrophoneId;
}

// As AudioManagerWin lists them: the default device, then the endpoints.
// (Windows also lists a communications device; Chromium's Linux code can't
// name one, and pages only see it after a permission.)
bool AudioManager::GetAudioOutputDeviceNames(media::AudioDeviceNames* names) {
  names->push_back(media::AudioDeviceName::CreateDefault());
  names->emplace_back(kSpeakersName, kSpeakersId);
  return true;
}

bool AudioManager::GetAudioInputDeviceNames(media::AudioDeviceNames* names) {
  names->push_back(media::AudioDeviceName::CreateDefault());
  names->emplace_back(kMicrophoneName, kMicrophoneId);
  return true;
}

std::string AudioManager::GetGroupIDOutput(const std::string& device_id) {
  return kRealtekGroup;
}

std::string AudioManager::GetGroupIDInput(const std::string& device_id) {
  return kRealtekGroup;
}

media::AudioParameters AudioManager::GetPreferredOutputStreamParameters(
    const std::string& output_device_id,
    const media::AudioParameters& input_params) {
  return Params();
}

}  // namespace airside::persona

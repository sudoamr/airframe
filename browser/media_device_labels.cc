#include "airside/browser/media_device_labels.h"

#include "base/strings/strcat.h"
#include "base/strings/utf_string_conversions.h"
#include "media/audio/audio_device_description.h"
#include "airside/browser/chrome_strings.h"
#include "third_party/blink/public/mojom/mediastream/media_stream.mojom.h"

namespace airframe {

namespace {

// IDS_DEFAULT_AUDIO_DEVICE_NAME in `locale`; en-US for a locale Chrome has
// no strings for.
std::u16string_view DefaultDeviceName(std::string_view locale) {
  for (const auto& t : chrome_strings::kDEFAULT_AUDIO_DEVICE_NAME_TRANSLATIONS) {
    if (locale == t.locale) {
      return t.text;
    }
  }
  return chrome_strings::kDEFAULT_AUDIO_DEVICE_NAME;
}

}  // namespace

std::string LocalizedAudioDeviceLabel(std::string_view locale,
                                      std::string_view device_id,
                                      const std::string& label) {
  if (!media::AudioDeviceDescription::IsDefaultDevice(device_id)) {
    return label;
  }
  // AudioDeviceDescription::GetDefaultDeviceName(real_device_name):
  // "<Default>" or "<Default> - <real device name>".
  const std::string en =
      base::UTF16ToUTF8(chrome_strings::kDEFAULT_AUDIO_DEVICE_NAME);
  std::string_view rest = label;
  if (!rest.starts_with(en)) {
    return label;
  }
  rest.remove_prefix(en.size());
  if (!rest.empty() && !rest.starts_with(" - ")) {
    return label;
  }
  return base::StrCat({base::UTF16ToUTF8(DefaultDeviceName(locale)), rest});
}

void LocalizeAudioDeviceInfos(std::string_view locale,
                              blink::WebMediaDeviceInfoArray& infos) {
  for (auto& info : infos) {
    info.label = LocalizedAudioDeviceLabel(locale, info.device_id, info.label);
  }
}

void LocalizeStreamDevices(std::string_view locale,
                           blink::mojom::StreamDevicesSet& devices) {
  for (auto& stream : devices.stream_devices) {
    if (stream && stream->audio_device &&
        stream->audio_device->type ==
            blink::mojom::MediaStreamType::DEVICE_AUDIO_CAPTURE) {
      blink::MediaStreamDevice& device = *stream->audio_device;
      device.name = LocalizedAudioDeviceLabel(locale, device.id, device.name);
    }
  }
}

}  // namespace airframe

#ifndef AIRSIDE_BROWSER_MEDIA_DEVICE_LABELS_H_
#define AIRSIDE_BROWSER_MEDIA_DEVICE_LABELS_H_

#include <string>
#include <string_view>

#include "third_party/blink/public/common/mediastream/media_devices.h"
#include "third_party/blink/public/mojom/mediastream/media_stream.mojom-forward.h"

namespace airframe {

// Chrome names the default audio devices in its UI language: "Default -
// MacBook Pro Microphone", "Standard - ..." in German. The browser's own
// names are en-US (media's localized strings, browser_main_parts.cc); these
// give them an install's `locale` instead.

// `label` of the audio device `device_id`, in `locale`.
std::string LocalizedAudioDeviceLabel(std::string_view locale,
                                      std::string_view device_id,
                                      const std::string& label);

// enumerateDevices() and devicechange (ContentBrowserClient::
// LocalizeAudioDeviceInfos).
void LocalizeAudioDeviceInfos(std::string_view locale,
                              blink::WebMediaDeviceInfoArray& infos);

// The audio devices getUserMedia() gives: its tracks' labels.
void LocalizeStreamDevices(std::string_view locale,
                           blink::mojom::StreamDevicesSet& devices);

}  // namespace airframe

#endif  // AIRSIDE_BROWSER_MEDIA_DEVICE_LABELS_H_

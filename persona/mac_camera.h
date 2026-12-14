// Copyright 2026 The Airside Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

// The Mac persona's camera (task 76): a MacBook Pro lists its built-in
// "FaceTime HD Camera", so the persona does too when the machine has none.
// A video capture device factory around Linux's: its cameras if it has any,
// else one fake device (Chrome's test pattern) under the Mac's name. The
// audio devices are untouched (unlike --use-fake-device-for-media-stream).
// Header only, for media/capture's create_video_capture_device_factory.cc.

#ifndef AIRSIDE_PERSONA_MAC_CAMERA_H_
#define AIRSIDE_PERSONA_MAC_CAMERA_H_

#include <memory>
#include <utility>
#include <vector>

#include "base/functional/bind.h"
#include "media/capture/video/fake_video_capture_device_factory.h"
#include "media/capture/video/video_capture_device_factory.h"

namespace airside::persona {

class MacCameraFactory : public media::VideoCaptureDeviceFactory {
 public:
  // The id is the persona's own; pages only see a salted hash of it.
  static constexpr char kDeviceId[] = "47B4B64B-7067-4B9C-AD2B-AE273A71F4B5";
  static constexpr char kName[] = "FaceTime HD Camera";

  explicit MacCameraFactory(
      std::unique_ptr<media::VideoCaptureDeviceFactory> platform)
      : platform_(std::move(platform)) {}

  media::VideoCaptureErrorOrDevice CreateDevice(
      const media::VideoCaptureDeviceDescriptor& descriptor) override {
    if (descriptor.device_id == kDeviceId) {
      return media::VideoCaptureErrorOrDevice(
          media::FakeVideoCaptureDeviceFactory::CreateDeviceWithSettings(
              Settings()));
    }
    return platform_->CreateDevice(descriptor);
  }

  void GetDevicesInfo(GetDevicesInfoCallback callback) override {
    platform_->GetDevicesInfo(base::BindOnce(
        [](GetDevicesInfoCallback callback,
           std::vector<media::VideoCaptureDeviceInfo> infos) {
          if (infos.empty()) {
            media::VideoCaptureDeviceInfo info(
                media::VideoCaptureDeviceDescriptor(kName, kDeviceId));
            info.supported_formats = Settings().supported_formats;
            infos.push_back(std::move(info));
          }
          std::move(callback).Run(std::move(infos));
        },
        std::move(callback)));
  }

 private:
  // The built-in camera's usual modes, 30 frames a second.
  static media::FakeVideoCaptureDeviceSettings Settings() {
    media::FakeVideoCaptureDeviceSettings settings;
    settings.device_id = kDeviceId;
    settings.delivery_mode =
        media::FakeVideoCaptureDevice::DeliveryMode::USE_DEVICE_INTERNAL_BUFFERS;
    for (const auto& size : {gfx::Size(1920, 1080), gfx::Size(1280, 720),
                             gfx::Size(640, 480)}) {
      settings.supported_formats.emplace_back(size, 30.0f,
                                              media::PIXEL_FORMAT_I420);
    }
    settings.display_media_type =
        media::FakeVideoCaptureDevice::DisplayMediaType::ANY;
    return settings;
  }

  std::unique_ptr<media::VideoCaptureDeviceFactory> platform_;
};

}  // namespace airside::persona

#endif  // AIRSIDE_PERSONA_MAC_CAMERA_H_

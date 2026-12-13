// The Windows persona (airside_win_text, Linux, private experiment;
// README.md here): WebCodecs' AAC AudioEncoder, as Chrome on Windows has it
// through Media Foundation (media/gpu/windows/mf_audio_encoder.cc), on
// FFmpeg's AAC-LC encoder. Task 73. Built into //media/filters with the
// flag; the GPU process' media client creates it (patch 0036).

#ifndef AIRSIDE_PERSONA_PERSONA_AAC_ENCODER_H_
#define AIRSIDE_PERSONA_PERSONA_AAC_ENCODER_H_

#include <array>
#include <memory>
#include <optional>
#include <vector>

#include "media/base/audio_encoder.h"
#include "media/base/audio_parameters.h"
#include "media/base/audio_timestamp_helper.h"
#include "media/base/media_export.h"
#include "media/ffmpeg/ffmpeg_deleters.h"

struct AVCodecContext;
struct AVFrame;

namespace airside::persona {

// Media Foundation's contract: 44.1 or 48 kHz; 1, 2 or 6 channels; 96, 128,
// 160 or 192 kbps (96 by default; per channel above stereo); 1024-sample
// frames timed from the first input; the AudioSpecificConfig with the first
// raw output, or ADTS frames. Synchronous: wrap it in an
// OffloadingAudioEncoder.
class MEDIA_EXPORT AacEncoder final : public media::AudioEncoder {
 public:
  AacEncoder();
  AacEncoder(const AacEncoder&) = delete;
  AacEncoder& operator=(const AacEncoder&) = delete;
  ~AacEncoder() override;

  // media::AudioEncoder:
  void Initialize(const Options& options,
                  OutputCB output_cb,
                  EncoderStatusCB done_cb) override;
  void Encode(std::unique_ptr<media::AudioBus> audio_bus,
              base::TimeTicks capture_time,
              EncoderStatusCB done_cb) override;
  void Flush(EncoderStatusCB done_cb) override;

 private:
  // A fresh FFmpeg encoder (after Initialize and after each flush, since an
  // FFmpeg encoder can't take input after its end of stream).
  bool OpenCodec();
  // Sends one 1024-sample frame from `pending_` (or the end of stream if
  // null), then emits every packet the encoder has ready.
  bool SendAndDrain(bool end_of_stream);
  void Emit(const uint8_t* data, size_t size);

  std::unique_ptr<AVCodecContext, media::ScopedPtrAVFreeContext> codec_;
  std::unique_ptr<AVFrame, media::ScopedPtrAVFreeFrame> frame_;
  media::AudioParameters audio_params_;
  std::unique_ptr<media::AudioTimestampHelper> timestamps_;
  bool adts_ = false;
  int bitrate_ = 0;
  // Samples not yet sent, per channel.
  std::vector<std::vector<float>> pending_;
  std::optional<CodecDescription> description_;
};

}  // namespace airside::persona

#endif  // AIRSIDE_PERSONA_PERSONA_AAC_ENCODER_H_

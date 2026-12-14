// airside_win_text and airside_persona = "mac" (Linux, private
// experiments): persona_aac_encoder.h.

#include "airside/persona/persona_aac_encoder.h"

#include <algorithm>
#include <utility>

#include "airside/text/buildflags.h"
#include "base/containers/heap_array.h"
#include "base/containers/span.h"
#include "media/base/audio_bus.h"
#include "media/base/channel_layout.h"
#include "media/base/encoder_status.h"
#include "media/ffmpeg/ffmpeg_common.h"

namespace airside::persona {

namespace {

using media::EncoderStatus;

// mf_audio_encoder.cc's.
constexpr int kSamplesPerFrame = 1024;
constexpr int kDefaultBitrate = 96000;
constexpr std::array<int, 4> kSupportedBitrates = {96000, 128000, 160000,
                                                   192000};
constexpr std::array<int, 2> kSupportedSampleRates = {44100, 48000};

// An ADTS header (ISO 14496-3 1.A.2) for a raw AAC-LC frame of `size` bytes.
std::array<uint8_t, 7> AdtsHeader(int sample_rate, int channels, size_t size) {
  const int frequency_index = sample_rate == 48000 ? 3 : 4;
  const int channel_config = channels;  // 1, 2, or 6 (5.1)
  const size_t length = size + 7;
  constexpr int kProfileLc = 1;  // object type 2, minus 1
  return {0xFF,
          0xF1,  // MPEG-4, layer 0, no CRC
          static_cast<uint8_t>((kProfileLc << 6) | (frequency_index << 2) |
                               (channel_config >> 2)),
          static_cast<uint8_t>(((channel_config & 3) << 6) | (length >> 11)),
          static_cast<uint8_t>((length >> 3) & 0xFF),
          static_cast<uint8_t>(((length & 7) << 5) | 0x1F),
          0xFC};
}

}  // namespace

AacEncoder::AacEncoder() = default;

AacEncoder::~AacEncoder() = default;

void AacEncoder::Initialize(const Options& options,
                            OutputCB output_cb,
                            EncoderStatusCB done_cb) {
  done_cb = BindCallbackToCurrentLoopIfNeeded(std::move(done_cb));
  if (codec_) {
    std::move(done_cb).Run(EncoderStatus::Codes::kEncoderInitializeTwice);
    return;
  }
  if (options.codec != media::AudioCodec::kAAC) {
    std::move(done_cb).Run(EncoderStatus::Codes::kEncoderUnsupportedCodec);
    return;
  }
  media::ChannelLayout layout;
  switch (options.channels) {
    case 1:
      layout = media::CHANNEL_LAYOUT_MONO;
      break;
    case 2:
      layout = media::CHANNEL_LAYOUT_STEREO;
      break;
    case 6:
      layout = media::CHANNEL_LAYOUT_5_1;
      break;
    default:
      std::move(done_cb).Run(EncoderStatus::Codes::kEncoderUnsupportedConfig);
      return;
  }
  const int bitrate = options.bitrate.value_or(kDefaultBitrate);
#if BUILDFLAG(AIRSIDE_PERSONA_MAC)
  // The Mac persona (task 75): AudioToolbox takes any bitrate (measured: 64k
  // and 320k configure), for the whole stream.
  if (!std::ranges::contains(kSupportedSampleRates, options.sample_rate)) {
    std::move(done_cb).Run(EncoderStatus::Codes::kEncoderUnsupportedConfig);
    return;
  }
  options_ = options;
  bitrate_ = bitrate;
#else
  if (!std::ranges::contains(kSupportedSampleRates, options.sample_rate) ||
      !std::ranges::contains(kSupportedBitrates, bitrate)) {
    std::move(done_cb).Run(EncoderStatus::Codes::kEncoderUnsupportedConfig);
    return;
  }
  options_ = options;
  // Media Foundation's bitrate is per channel above stereo.
  bitrate_ = options.channels > 2 ? bitrate * options.channels : bitrate;
#endif
  adts_ = options.aac.has_value() &&
          options.aac->format == media::AudioEncoder::AacOutputFormat::ADTS;
  if (!OpenCodec()) {
    std::move(done_cb).Run(EncoderStatus::Codes::kEncoderInitializationError);
    return;
  }
  audio_params_ = media::AudioParameters(
      media::AudioParameters::AUDIO_PCM_LOW_LATENCY,
      {layout, options.channels}, options.sample_rate, kSamplesPerFrame);
  timestamps_ =
      std::make_unique<media::AudioTimestampHelper>(options.sample_rate);
  pending_.assign(options.channels, {});
  if (!adts_) {
    // The AudioSpecificConfig as MF_MT_USER_DATA gives it after its header:
    // two bytes (AAC-LC, the rate's index, the channel configuration), not
    // FFmpeg's five (which add an SBR sync extension).
    const int frequency_index = options.sample_rate == 48000 ? 3 : 4;
    const int config = (2 << 11) | (frequency_index << 7) | (options.channels << 3);
    description_ = CodecDescription{static_cast<uint8_t>(config >> 8),
                                    static_cast<uint8_t>(config & 0xFF)};
  }
  output_cb_ = BindCallbackToCurrentLoopIfNeeded(std::move(output_cb));
  std::move(done_cb).Run(EncoderStatus::Codes::kOk);
}

bool AacEncoder::OpenCodec() {
  const AVCodec* encoder = avcodec_find_encoder(AV_CODEC_ID_AAC);
  if (!encoder) {
    return false;
  }
  codec_.reset(avcodec_alloc_context3(encoder));
  frame_.reset(av_frame_alloc());
  if (!codec_ || !frame_) {
    return false;
  }
  codec_->sample_rate = options_.sample_rate;
  av_channel_layout_default(&codec_->ch_layout, options_.channels);
  codec_->sample_fmt = AV_SAMPLE_FMT_FLTP;
  codec_->bit_rate = bitrate_;
  codec_->profile = AV_PROFILE_AAC_LOW;
  codec_->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
  if (avcodec_open2(codec_.get(), encoder, nullptr) < 0 ||
      codec_->frame_size != kSamplesPerFrame) {
    codec_.reset();
    return false;
  }
  return true;
}

void AacEncoder::Encode(std::unique_ptr<media::AudioBus> audio_bus,
                        base::TimeTicks capture_time,
                        EncoderStatusCB done_cb) {
  done_cb = BindCallbackToCurrentLoopIfNeeded(std::move(done_cb));
  if (!codec_) {
    std::move(done_cb).Run(
        EncoderStatus::Codes::kEncoderInitializeNeverCompleted);
    return;
  }
  if (audio_bus->channels() != options_.channels) {
    std::move(done_cb).Run(EncoderStatus::Codes::kEncoderFailedEncode);
    return;
  }
  if (!timestamps_->base_timestamp()) {
    timestamps_->SetBaseTimestamp(capture_time - base::TimeTicks());
  }
  for (int c = 0; c < audio_bus->channels(); c++) {
    const auto samples = std::as_const(*audio_bus).channel(c);
    pending_[c].insert(pending_[c].end(), samples.begin(), samples.end());
  }
  while (pending_[0].size() >= static_cast<size_t>(kSamplesPerFrame)) {
    if (!SendAndDrain(/*end_of_stream=*/false)) {
      std::move(done_cb).Run(EncoderStatus::Codes::kEncoderFailedEncode);
      return;
    }
  }
  std::move(done_cb).Run(EncoderStatus::Codes::kOk);
}

void AacEncoder::Flush(EncoderStatusCB done_cb) {
  done_cb = BindCallbackToCurrentLoopIfNeeded(std::move(done_cb));
  if (!codec_) {
    std::move(done_cb).Run(
        EncoderStatus::Codes::kEncoderInitializeNeverCompleted);
    return;
  }
  if (!timestamps_->base_timestamp()) {
    std::move(done_cb).Run(EncoderStatus::Codes::kOk);  // nothing to flush
    return;
  }
  // The last partial frame, padded with silence, then the end of stream.
  bool ok = true;
  if (!pending_[0].empty()) {
    for (std::vector<float>& channel : pending_) {
      channel.resize(kSamplesPerFrame, 0.0f);
    }
    ok = SendAndDrain(/*end_of_stream=*/false);
  }
  ok = ok && SendAndDrain(/*end_of_stream=*/true);
  // A new stream after a flush, timed from its first input, as Media
  // Foundation's.
  timestamps_ =
      std::make_unique<media::AudioTimestampHelper>(options_.sample_rate);
  ok = ok && OpenCodec();
  std::move(done_cb).Run(ok ? EncoderStatus::Codes::kOk
                            : EncoderStatus::Codes::kEncoderFailedFlush);
}

bool AacEncoder::SendAndDrain(bool end_of_stream) {
  int result;
  if (end_of_stream) {
    result = avcodec_send_frame(codec_.get(), nullptr);
  } else {
    av_frame_unref(frame_.get());
    frame_->nb_samples = kSamplesPerFrame;
    frame_->format = AV_SAMPLE_FMT_FLTP;
    frame_->sample_rate = options_.sample_rate;
    if (av_channel_layout_copy(&frame_->ch_layout, &codec_->ch_layout) < 0 ||
        av_frame_get_buffer(frame_.get(), 0) < 0) {
      return false;
    }
    for (int c = 0; c < options_.channels; c++) {
      std::vector<float>& channel = pending_[c];
      // SAFETY: av_frame_get_buffer allocated nb_samples floats per plane.
      UNSAFE_BUFFERS(base::span<float> plane(
          reinterpret_cast<float*>(frame_->extended_data[c]),
          static_cast<size_t>(kSamplesPerFrame)));
      std::copy_n(channel.begin(), kSamplesPerFrame, plane.begin());
      channel.erase(channel.begin(), channel.begin() + kSamplesPerFrame);
    }
    result = avcodec_send_frame(codec_.get(), frame_.get());
  }
  if (result < 0) {
    return false;
  }
  std::unique_ptr<AVPacket, media::ScopedPtrAVFreePacket> packet(
      av_packet_alloc());
  while (true) {
    result = avcodec_receive_packet(codec_.get(), packet.get());
    if (result == AVERROR(EAGAIN) || result == AVERROR_EOF) {
      return true;
    }
    if (result < 0) {
      return false;
    }
    Emit(packet->data, static_cast<size_t>(packet->size));
    av_packet_unref(packet.get());
  }
}

void AacEncoder::Emit(const uint8_t* data, size_t size) {
  // SAFETY: an AVPacket's data holds size bytes.
  const base::span<const uint8_t> payload =
      UNSAFE_BUFFERS(base::span<const uint8_t>(data, size));
  const size_t header = adts_ ? 7 : 0;
  auto encoded = base::HeapArray<uint8_t>::Uninit(header + size);
  if (adts_) {
    encoded.first(header).copy_from(
        AdtsHeader(options_.sample_rate, options_.channels, size));
  }
  encoded.last(size).copy_from(payload);
  const base::TimeTicks timestamp =
      base::TimeTicks() + timestamps_->GetTimestamp();
  const base::TimeDelta duration =
      timestamps_->GetFrameDuration(kSamplesPerFrame);
  timestamps_->AddFrames(kSamplesPerFrame);
  std::optional<CodecDescription> description = std::move(description_);
  description_.reset();
  output_cb_.Run(media::EncodedAudioBuffer(audio_params_, std::move(encoded),
                                           timestamp, duration),
                 std::move(description));
}

}  // namespace airside::persona

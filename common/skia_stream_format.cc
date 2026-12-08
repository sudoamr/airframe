#include "airside/common/skia_stream_format.h"

#include "base/containers/extend.h"
#include "base/numerics/byte_conversions.h"
#include "base/numerics/safe_conversions.h"
#include "base/strings/string_view_util.h"

namespace airframe::skia_stream {

Writer::Writer() = default;
Writer::~Writer() = default;

void Writer::U8(uint8_t v) {
  bytes_.push_back(v);
}
void Writer::U16(uint16_t v) {
  base::Extend(bytes_, base::U16ToLittleEndian(v));
}
void Writer::U32(uint32_t v) {
  base::Extend(bytes_, base::U32ToLittleEndian(v));
}
void Writer::U64(uint64_t v) {
  base::Extend(bytes_, base::U64ToLittleEndian(v));
}
void Writer::I32(int32_t v) {
  base::Extend(bytes_, base::I32ToLittleEndian(v));
}
void Writer::F32(float v) {
  base::Extend(bytes_, base::FloatToLittleEndian(v));
}
void Writer::Bytes(base::span<const uint8_t> bytes) {
  base::Extend(bytes_, bytes);
}
void Writer::String(std::string_view text) {
  U32(base::checked_cast<uint32_t>(text.size()));
  Bytes(base::as_byte_span(text));
}

void Writer::BeginRecord(Record type) {
  U16(static_cast<uint16_t>(type));
  U16(0);
  record_start_ = bytes_.size();
  U32(0);
}

void Writer::EndRecord() {
  const size_t length = bytes_.size() - record_start_ - 4;
  base::span(bytes_).subspan(record_start_, 4u).copy_from(
      base::U32ToLittleEndian(base::checked_cast<uint32_t>(length)));
  ++records_;
}

Reader::Reader(base::span<const uint8_t> bytes) : reader_(bytes) {}
Reader::~Reader() = default;

template <size_t N>
std::optional<base::span<const uint8_t, N>> Reader::Fixed() {
  std::optional<base::span<const uint8_t, N>> bytes = reader_.Read<N>();
  ok_ &= bytes.has_value();
  return bytes;
}

uint8_t Reader::U8() {
  auto bytes = Fixed<1>();
  return bytes ? base::U8FromLittleEndian(*bytes) : 0;
}
uint16_t Reader::U16() {
  auto bytes = Fixed<2>();
  return bytes ? base::U16FromLittleEndian(*bytes) : 0;
}
uint32_t Reader::U32() {
  auto bytes = Fixed<4>();
  return bytes ? base::U32FromLittleEndian(*bytes) : 0;
}
uint64_t Reader::U64() {
  auto bytes = Fixed<8>();
  return bytes ? base::U64FromLittleEndian(*bytes) : 0;
}
int32_t Reader::I32() {
  auto bytes = Fixed<4>();
  return bytes ? base::I32FromLittleEndian(*bytes) : 0;
}
float Reader::F32() {
  auto bytes = Fixed<4>();
  return bytes ? base::FloatFromLittleEndian(*bytes) : 0;
}

base::span<const uint8_t> Reader::Bytes(size_t n) {
  std::optional<base::span<const uint8_t>> bytes = reader_.Read(n);
  ok_ &= bytes.has_value();
  return bytes.value_or(base::span<const uint8_t>());
}

std::string Reader::String() {
  return std::string(base::as_string_view(Bytes(U32())));
}

base::span<const uint8_t> Reader::Rest() {
  return Bytes(reader_.remaining());
}

std::optional<Header> ReadHeader(Reader& reader) {
  if (base::as_string_view(reader.Bytes(4)) != std::string_view(kMagic, 4)) {
    return std::nullopt;
  }
  Header header;
  header.version = reader.U16();
  header.flags = reader.U16();
  header.number = reader.U64();
  header.time_us = reader.U64();
  header.width = reader.U32();
  header.height = reader.U32();
  header.scale = reader.F32();
  for (float& channel : header.background) {
    channel = reader.F32();
  }
  header.records = reader.U32();
  if (!reader.ok() || header.version != kVersion) {
    return std::nullopt;
  }
  return header;
}

void WriteHeader(Writer& writer, const Header& header) {
  writer.Bytes(base::as_byte_span(std::string_view(kMagic, 4)));
  writer.U16(header.version);
  writer.U16(header.flags);
  writer.U64(header.number);
  writer.U64(header.time_us);
  writer.U32(header.width);
  writer.U32(header.height);
  writer.F32(header.scale);
  for (float channel : header.background) {
    writer.F32(channel);
  }
  writer.U32(header.records);
}

}  // namespace airframe::skia_stream

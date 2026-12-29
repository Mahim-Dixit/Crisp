#include "crisp/protocol.hpp"

#include <bit>
#include <cstring>
#include <limits>

namespace crisp::wire {
namespace {
void put_le(std::vector<std::uint8_t>& out, std::uint64_t value, std::size_t count) {
    for (std::size_t i = 0; i < count; ++i) {
        out.push_back(static_cast<std::uint8_t>((value >> (8u * i)) & 0xFFu));
    }
}
std::uint64_t read_le(std::span<const std::uint8_t> data, std::size_t offset, std::size_t count) {
    std::uint64_t value = 0;
    for (std::size_t i = 0; i < count; ++i) {
        value |= static_cast<std::uint64_t>(data[offset + i]) << (8u * i);
    }
    return value;
}
}

std::uint32_t crc32(std::span<const std::uint8_t> bytes) noexcept {
    std::uint32_t crc = 0xFFFFFFFFu;
    for (const auto byte : bytes) {
        crc ^= byte;
        for (int bit = 0; bit < 8; ++bit) {
            const std::uint32_t mask = 0u - (crc & 1u);
            crc = (crc >> 1u) ^ (0xEDB88320u & mask);
        }
    }
    return ~crc;
}

std::vector<std::uint8_t> encode(const Frame& frame, bool response) {
    if (frame.payload.size() > kMaxPayload) throw DecodeError("payload too large");
    std::vector<std::uint8_t> out;
    out.reserve(kHeaderSize + frame.payload.size());
    out.insert(out.end(), {'C', 'R', 'S', 'P'});
    out.push_back(kVersion);
    auto kind = static_cast<std::uint8_t>(frame.kind);
    out.push_back(response ? static_cast<std::uint8_t>(kind | 0x80u) : kind);
    put_le(out, frame.flags, 2);
    put_le(out, frame.request_id, 8);
    put_le(out, frame.payload.size(), 4);
    put_le(out, crc32(frame.payload), 4);
    out.insert(out.end(), frame.payload.begin(), frame.payload.end());
    return out;
}

Frame decode(std::span<const std::uint8_t> bytes, bool expect_response) {
    if (bytes.size() < kHeaderSize) throw DecodeError("truncated frame header");
    if (std::memcmp(bytes.data(), "CRSP", 4) != 0) throw DecodeError("bad frame magic");
    if (bytes[4] != kVersion) throw DecodeError("unsupported protocol version");
    if (read_le(bytes, 6, 2) != 0) throw DecodeError("unsupported frame flags");
    const auto raw_kind = bytes[5];
    if (expect_response != ((raw_kind & 0x80u) != 0)) throw DecodeError("unexpected frame direction");
    const auto kind_value = static_cast<std::uint8_t>(raw_kind & 0x7Fu);
    if (kind_value < 1 || kind_value > 20) throw DecodeError("unknown message kind");
    const auto length = static_cast<std::size_t>(read_le(bytes, 16, 4));
    if (length > kMaxPayload) throw DecodeError("payload too large");
    if (bytes.size() != kHeaderSize + length) throw DecodeError("frame length mismatch");
    const auto payload = bytes.subspan(kHeaderSize, length);
    if (crc32(payload) != static_cast<std::uint32_t>(read_le(bytes, 20, 4)))
        throw DecodeError("payload checksum mismatch");
    Frame frame;
    frame.kind = static_cast<Kind>(kind_value);
    frame.flags = static_cast<std::uint16_t>(read_le(bytes, 6, 2));
    frame.request_id = read_le(bytes, 8, 8);
    frame.payload.assign(payload.begin(), payload.end());
    return frame;
}

void Writer::u8(std::uint8_t v) { data_.push_back(v); }
void Writer::u16(std::uint16_t v) { put_le(data_, v, 2); }
void Writer::u32(std::uint32_t v) { put_le(data_, v, 4); }
void Writer::u64(std::uint64_t v) { put_le(data_, v, 8); }
void Writer::f64(double v) { put_le(data_, std::bit_cast<std::uint64_t>(v), 8); }
void Writer::bytes(std::span<const std::uint8_t> v) { data_.insert(data_.end(), v.begin(), v.end()); }
void Writer::string16(const std::string& v) {
    if (v.size() > std::numeric_limits<std::uint16_t>::max()) throw DecodeError("string too long");
    u16(static_cast<std::uint16_t>(v.size()));
    data_.insert(data_.end(), v.begin(), v.end());
}
void Reader::require(std::size_t n) const {
    if (n > data_.size() - offset_) throw DecodeError("truncated payload");
}
std::uint8_t Reader::u8() { require(1); return data_[offset_++]; }
std::uint16_t Reader::u16() { require(2); auto v = static_cast<std::uint16_t>(read_le(data_, offset_, 2)); offset_ += 2; return v; }
std::uint32_t Reader::u32() { require(4); auto v = static_cast<std::uint32_t>(read_le(data_, offset_, 4)); offset_ += 4; return v; }
std::uint64_t Reader::u64() { require(8); auto v = read_le(data_, offset_, 8); offset_ += 8; return v; }
double Reader::f64() { return std::bit_cast<double>(u64()); }
std::span<const std::uint8_t> Reader::bytes(std::size_t n) { require(n); auto s = data_.subspan(offset_, n); offset_ += n; return s; }
std::string Reader::string16(std::size_t maximum) {
    const auto n = static_cast<std::size_t>(u16());
    if (n > maximum) throw DecodeError("string exceeds field limit");
    const auto s = bytes(n);
    return std::string(reinterpret_cast<const char*>(s.data()), s.size());
}
} // namespace crisp::wire

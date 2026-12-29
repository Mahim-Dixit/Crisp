#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

namespace crisp::wire {

inline constexpr std::uint8_t kVersion = 1;
inline constexpr std::size_t kHeaderSize = 24;
inline constexpr std::size_t kMaxPayload = 1024 * 1024;

enum class Kind : std::uint8_t {
    CreateNumeric = 1,
    SetNumber = 2,
    ReadObject = 3,
    DestroyObject = 4,
    ReadChanges = 5,
    ReadSnapshot = 6,
    CreateTyped = 7,
    ReadTyped = 8,
    MutateTyped = 9,
    DestroyTyped = 10,
    ReadTypedChanges = 11,
    ReadTypedSnapshot = 12,
    CompactTyped = 13,
    InvokeCustomMethod = 14,
    ListCustomMethods = 15,
    InvokeCustomMethodV2 = 16,
    InvokeCustomStatic = 17,
    ConstructCustom = 18,
    DescribeCustomSchema = 19,
    MigrateCustom = 20,
};

enum class Status : std::uint16_t {
    Ok = 0,
    Invalid = 1,
    NotFound = 2,
    Conflict = 3,
    TransactionReuse = 4,
    Capacity = 5,
    ResyncRequired = 6,
    Unsupported = 7,
    Unauthorized = 8,
    Internal = 9,
};

enum class Field : std::uint16_t {
    Value = 1,
    Minimum = 2,
    Maximum = 3,
};

struct Frame {
    Kind kind{};
    std::uint16_t flags{};
    std::uint64_t request_id{};
    std::vector<std::uint8_t> payload;
};

class DecodeError final : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

std::uint32_t crc32(std::span<const std::uint8_t> bytes) noexcept;
std::vector<std::uint8_t> encode(const Frame& frame, bool response = false);
Frame decode(std::span<const std::uint8_t> bytes, bool expect_response = false);

class Writer {
public:
    void u8(std::uint8_t value);
    void u16(std::uint16_t value);
    void u32(std::uint32_t value);
    void u64(std::uint64_t value);
    void f64(double value);
    void bytes(std::span<const std::uint8_t> value);
    void string16(const std::string& value);
    const std::vector<std::uint8_t>& data() const noexcept { return data_; }
    std::vector<std::uint8_t> take() && { return std::move(data_); }
private:
    std::vector<std::uint8_t> data_;
};

class Reader {
public:
    explicit Reader(std::span<const std::uint8_t> data) : data_(data) {}
    std::uint8_t u8();
    std::uint16_t u16();
    std::uint32_t u32();
    std::uint64_t u64();
    double f64();
    std::span<const std::uint8_t> bytes(std::size_t count);
    std::string string16(std::size_t maximum);
    bool empty() const noexcept { return offset_ == data_.size(); }
    std::size_t remaining() const noexcept { return data_.size() - offset_; }
private:
    void require(std::size_t count) const;
    std::span<const std::uint8_t> data_;
    std::size_t offset_{};
};

} // namespace crisp::wire

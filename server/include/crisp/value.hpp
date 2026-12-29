#pragma once

#include "crisp/protocol.hpp"

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace crisp {

enum class ValueType : std::uint8_t {
    Null = 0,
    Boolean = 1,
    Int64 = 2,
    UInt64 = 3,
    Float64 = 4,
    String = 5,
    Bytes = 6,
    Array = 7,
    Record = 8,
    Matrix = 9,
    Tensor = 10,
    Graph = 11,
    Custom = 12,
};

// A portable value tree. It deliberately contains values, never native pointers or ABI layouts.
struct Value {
    ValueType type{ValueType::Null};
    bool boolean{};
    std::int64_t signed_integer{};
    std::uint64_t unsigned_integer{};
    double floating{};
    std::string text;
    std::vector<std::uint8_t> bytes;
    std::vector<Value> elements;
    std::vector<std::pair<std::string, Value>> fields;
    std::vector<std::uint32_t> shape;
    std::string schema;

    static Value null();
    static Value boolean_value(bool value);
    static Value int64(std::int64_t value);
    static Value uint64(std::uint64_t value);
    static Value float64(double value);
    static Value string(std::string value);
    static Value binary(std::vector<std::uint8_t> value);
    static Value array(std::vector<Value> value = {});
    static Value record(std::vector<std::pair<std::string, Value>> value = {});
    static Value matrix(std::uint32_t rows, std::uint32_t columns, std::vector<double> value);
    static Value tensor(std::vector<std::uint32_t> dimensions, std::vector<double> value);
    static Value graph(std::vector<std::pair<std::string, Value>> value);
    static Value custom(std::string schema_name, std::vector<std::pair<std::string, Value>> value);
};

// Result of executing a trusted, explicitly registered C++ callable.
// `state` is committed only when mutates is true; `result` is returned to clients.
struct CustomInvocation {
    Value state;
    Value result{Value::null()};
    bool mutates{true};

    CustomInvocation() = default;
    // Compatibility adapter for state-transformer handlers from CRISP 0.4.
    CustomInvocation(Value next_state) : state(std::move(next_state)), result(Value::null()), mutates(true) {}
    CustomInvocation(Value next_state, Value return_value, bool changes_state)
        : state(std::move(next_state)), result(std::move(return_value)), mutates(changes_state) {}
};

struct PathSegment {
    enum class Kind : std::uint8_t { Key = 0, Index = 1 };
    Kind kind{Kind::Key};
    std::string key;
    std::uint32_t index{};
    static PathSegment key_segment(std::string value);
    static PathSegment index_segment(std::uint32_t value);
};
using ValuePath = std::vector<PathSegment>;

enum class PathMutation : std::uint8_t { Set = 1, Append = 2, Erase = 3 };

inline constexpr std::size_t kMaxValueDepth = 32;
inline constexpr std::size_t kMaxValueNodes = 100000;
inline constexpr std::size_t kMaxValueStringBytes = 65536;
inline constexpr std::size_t kMaxValueBinaryBytes = 256 * 1024;
inline constexpr std::size_t kMaxValueCollectionItems = 65536;
inline constexpr std::size_t kMaxValuePathDepth = 32;

void validate_value(const Value& value);
void write_value(wire::Writer& writer, const Value& value);
Value read_value(wire::Reader& reader);
void write_path(wire::Writer& writer, const ValuePath& path);
ValuePath read_path(wire::Reader& reader);
bool mutate_value(Value& root, const ValuePath& path, PathMutation operation,
                  const Value* replacement, std::string& error);
const Value* find_value(const Value& root, const ValuePath& path) noexcept;
std::string value_type_name(ValueType type);

} // namespace crisp

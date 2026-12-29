#pragma once

#include "crisp/value.hpp"

#include <array>
#include <concepts>
#include <cstdint>
#include <map>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace crisp {

// Specialize Codec<T> for application types. Functions and pointers are deliberately
// excluded: executable behavior is registered separately as server-side methods.
template <class T, class Enable = void>
struct Codec;

template <class T>
Value to_value(const T& value) {
    return Codec<std::remove_cv_t<T>>::encode(value);
}

template <class T>
T from_value(const Value& value) {
    return Codec<T>::decode(value);
}

template <>
struct Codec<Value> {
    static Value encode(const Value& value) { validate_value(value); return value; }
    static Value decode(const Value& value) { validate_value(value); return value; }
};

template <>
struct Codec<bool> {
    static Value encode(bool value) { return Value::boolean_value(value); }
    static bool decode(const Value& value) {
        if (value.type != ValueType::Boolean) throw wire::DecodeError("expected bool");
        return value.boolean;
    }
};

template <class T>
struct Codec<T, std::enable_if_t<std::is_enum_v<T>>> {
    using Underlying = std::underlying_type_t<T>;
    static Value encode(T value) { return to_value(static_cast<Underlying>(value)); }
    static T decode(const Value& value) { return static_cast<T>(from_value<Underlying>(value)); }
};

template <class T>
struct Codec<T, std::enable_if_t<std::is_integral_v<T> && std::is_signed_v<T> && !std::is_same_v<T, bool>>> {
    static Value encode(T value) { return Value::int64(static_cast<std::int64_t>(value)); }
    static T decode(const Value& value) {
        if (value.type != ValueType::Int64 || value.signed_integer < static_cast<std::int64_t>(std::numeric_limits<T>::min()) ||
            value.signed_integer > static_cast<std::int64_t>(std::numeric_limits<T>::max()))
            throw wire::DecodeError("signed integer type or range mismatch");
        return static_cast<T>(value.signed_integer);
    }
};

template <class T>
struct Codec<T, std::enable_if_t<std::is_integral_v<T> && std::is_unsigned_v<T>>> {
    static Value encode(T value) { return Value::uint64(static_cast<std::uint64_t>(value)); }
    static T decode(const Value& value) {
        if (value.type != ValueType::UInt64 || value.unsigned_integer > static_cast<std::uint64_t>(std::numeric_limits<T>::max()))
            throw wire::DecodeError("unsigned integer type or range mismatch");
        return static_cast<T>(value.unsigned_integer);
    }
};

template <class T>
struct Codec<T, std::enable_if_t<std::is_floating_point_v<T>>> {
    static Value encode(T value) { return Value::float64(static_cast<double>(value)); }
    static T decode(const Value& value) {
        if (value.type != ValueType::Float64) throw wire::DecodeError("expected floating-point value");
        return static_cast<T>(value.floating);
    }
};

template <>
struct Codec<std::string> {
    static Value encode(const std::string& value) { return Value::string(value); }
    static std::string decode(const Value& value) {
        if (value.type != ValueType::String) throw wire::DecodeError("expected string");
        return value.text;
    }
};

template <class T>
struct Codec<std::vector<T>> {
    static Value encode(const std::vector<T>& values) {
        std::vector<Value> result; result.reserve(values.size());
        for (const auto& item : values) result.push_back(to_value(item));
        return Value::array(std::move(result));
    }
    static std::vector<T> decode(const Value& value) {
        if (value.type != ValueType::Array) throw wire::DecodeError("expected array");
        std::vector<T> result; result.reserve(value.elements.size());
        for (const auto& item : value.elements) result.push_back(from_value<T>(item));
        return result;
    }
};

template <class T, std::size_t N>
struct Codec<std::array<T, N>> {
    static Value encode(const std::array<T, N>& values) {
        std::vector<Value> result; result.reserve(N);
        for (const auto& item : values) result.push_back(to_value(item));
        return Value::array(std::move(result));
    }
    static std::array<T, N> decode(const Value& value) {
        if (value.type != ValueType::Array || value.elements.size() != N) throw wire::DecodeError("array extent mismatch");
        std::array<T, N> result{};
        for (std::size_t i = 0; i < N; ++i) result[i] = from_value<T>(value.elements[i]);
        return result;
    }
};

template <class T>
struct Codec<std::optional<T>> {
    static Value encode(const std::optional<T>& value) { return value ? to_value(*value) : Value::null(); }
    static std::optional<T> decode(const Value& value) {
        if (value.type == ValueType::Null) return std::nullopt;
        return from_value<T>(value);
    }
};

template <class T>
struct Codec<std::map<std::string, T>> {
    static Value encode(const std::map<std::string, T>& values) {
        std::vector<std::pair<std::string, Value>> fields; fields.reserve(values.size());
        for (const auto& [key, item] : values) fields.emplace_back(key, to_value(item));
        return Value::record(std::move(fields));
    }
    static std::map<std::string, T> decode(const Value& value) {
        if (value.type != ValueType::Record && value.type != ValueType::Custom)
            throw wire::DecodeError("expected record");
        std::map<std::string, T> result;
        for (const auto& [key, item] : value.fields) result.emplace(key, from_value<T>(item));
        return result;
    }
};

template <class Owner, class Member>
struct MemberField {
    std::string_view name;
    Member Owner::* pointer;
};

template <class Owner, class Member>
constexpr MemberField<Owner, Member> member_field(std::string_view name, Member Owner::* pointer) {
    return {name, pointer};
}

namespace detail {
template <class Owner, class... Fields>
Value encode_members(const Owner& object, std::string_view schema, Fields... fields) {
    std::vector<std::pair<std::string, Value>> result;
    result.reserve(sizeof...(Fields));
    (result.emplace_back(std::string(fields.name), to_value(object.*(fields.pointer))), ...);
    return Value::custom(std::string(schema), std::move(result));
}

template <class Owner, class... Fields>
Owner decode_members(const Value& value, std::string_view schema, Fields... fields) {
    if (value.type != ValueType::Custom || value.schema != schema)
        throw wire::DecodeError("custom object schema mismatch");
    Owner object{};
    auto decode_one = [&](const auto& field) {
        const auto* item = find_value(value, {PathSegment::key_segment(std::string(field.name))});
        if (!item) throw wire::DecodeError("custom object is missing field: " + std::string(field.name));
        object.*(field.pointer) = from_value<std::remove_cv_t<std::remove_reference_t<decltype(object.*(field.pointer))>>>(*item);
    };
    (decode_one(fields), ...);
    return object;
}

template <class Owner, class Base, class... Fields>
Value encode_derived_members(const Owner& object, std::string_view schema, Fields... fields) {
    const auto base = to_value(static_cast<const Base&>(object));
    if (base.type != ValueType::Custom) throw wire::DecodeError("base codec must produce a custom value");
    auto result = base.fields;
    (result.emplace_back(std::string(fields.name), to_value(object.*(fields.pointer))), ...);
    return Value::custom(std::string(schema), std::move(result));
}

template <class Owner, class Base, class... Fields>
Owner decode_derived_members(const Value& value, std::string_view schema, Fields... fields) {
    if (value.type != ValueType::Custom || value.schema != schema)
        throw wire::DecodeError("derived custom object schema mismatch");
    Value base_value = Value::custom(std::string(Codec<Base>::schema), value.fields);
    Owner object{};
    static_cast<Base&>(object) = from_value<Base>(base_value);
    auto decode_one = [&](const auto& field) {
        const auto* item = find_value(value, {PathSegment::key_segment(std::string(field.name))});
        if (!item) throw wire::DecodeError("derived custom object is missing field: " + std::string(field.name));
        object.*(field.pointer) = from_value<std::remove_cv_t<std::remove_reference_t<decltype(object.*(field.pointer))>>>(*item);
    };
    (decode_one(fields), ...);
    return object;
}
} // namespace detail

} // namespace crisp

// Define a public-data struct codec at global namespace scope:
// CRISP_DEFINE_STRUCT(Point, "app.Point", CRISP_MEMBER(Point, x), CRISP_MEMBER(Point, y));
#define CRISP_MEMBER(Type, Member) ::crisp::member_field<Type>(#Member, &Type::Member)
#define CRISP_DEFINE_STRUCT(Type, Schema, ...) \
    template <> struct crisp::Codec<Type> { \
        static constexpr std::string_view schema = Schema; \
        static constexpr std::uint32_t schema_version = 1; \
        static ::crisp::Value encode(const Type& value) { return ::crisp::detail::encode_members(value, Schema, __VA_ARGS__); } \
        static Type decode(const ::crisp::Value& value) { return ::crisp::detail::decode_members<Type>(value, Schema, __VA_ARGS__); } \
    }

// Derived codecs explicitly embed the base codec's portable fields. This is
// schema inheritance, not native ABI or vtable serialization.
#define CRISP_DEFINE_DERIVED_STRUCT(Type, Base, Schema, ...) \
    template <> struct crisp::Codec<Type> { \
        static constexpr std::string_view schema = Schema; \
        static constexpr std::uint32_t schema_version = 1; \
        static ::crisp::Value encode(const Type& value) { return ::crisp::detail::encode_derived_members<Type, Base>(value, Schema, __VA_ARGS__); } \
        static Type decode(const ::crisp::Value& value) { return ::crisp::detail::decode_derived_members<Type, Base>(value, Schema, __VA_ARGS__); } \
    }

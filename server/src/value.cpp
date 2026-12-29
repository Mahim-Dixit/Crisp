#include "crisp/value.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>
#include <set>
#include <stdexcept>

namespace crisp {
namespace {
bool valid_utf8(std::string_view text) noexcept {
    const auto* p = reinterpret_cast<const unsigned char*>(text.data());
    std::size_t i = 0;
    while (i < text.size()) {
        const unsigned char c = p[i++];
        if (c <= 0x7Fu) continue;
        if (c >= 0xC2u && c <= 0xDFu) {
            if (i >= text.size() || (p[i++] & 0xC0u) != 0x80u) return false;
            continue;
        }
        if (c >= 0xE0u && c <= 0xEFu) {
            if (i + 1 >= text.size()) return false;
            const unsigned char c1 = p[i++], c2 = p[i++];
            if ((c1 & 0xC0u) != 0x80u || (c2 & 0xC0u) != 0x80u) return false;
            if ((c == 0xE0u && c1 < 0xA0u) || (c == 0xEDu && c1 >= 0xA0u)) return false;
            continue;
        }
        if (c >= 0xF0u && c <= 0xF4u) {
            if (i + 2 >= text.size()) return false;
            const unsigned char c1 = p[i++], c2 = p[i++], c3 = p[i++];
            if ((c1 & 0xC0u) != 0x80u || (c2 & 0xC0u) != 0x80u || (c3 & 0xC0u) != 0x80u) return false;
            if ((c == 0xF0u && c1 < 0x90u) || (c == 0xF4u && c1 >= 0x90u)) return false;
            continue;
        }
        return false;
    }
    return true;
}
void validate_impl(const Value& value, std::size_t depth, std::size_t& nodes) {
    if (depth > kMaxValueDepth) throw wire::DecodeError("value nesting exceeds depth limit");
    if (++nodes > kMaxValueNodes) throw wire::DecodeError("value contains too many nodes");
    switch (value.type) {
        case ValueType::Null:
        case ValueType::Boolean:
        case ValueType::Int64:
        case ValueType::UInt64:
            break;
        case ValueType::Float64:
            if (!std::isfinite(value.floating)) throw wire::DecodeError("non-finite floating point value");
            break;
        case ValueType::String:
            if (value.text.size() > kMaxValueStringBytes || value.text.find('\0') != std::string::npos || !valid_utf8(value.text))
                throw wire::DecodeError("invalid or oversized string value");
            break;
        case ValueType::Bytes:
            if (value.bytes.size() > kMaxValueBinaryBytes) throw wire::DecodeError("binary value exceeds size limit");
            break;
        case ValueType::Array:
            if (value.elements.size() > kMaxValueCollectionItems) throw wire::DecodeError("array exceeds item limit");
            for (const auto& child : value.elements) validate_impl(child, depth + 1, nodes);
            break;
        case ValueType::Record:
        case ValueType::Graph:
        case ValueType::Custom: {
            if (value.fields.size() > kMaxValueCollectionItems) throw wire::DecodeError("record exceeds field limit");
            if (value.type == ValueType::Custom && (value.schema.empty() || value.schema.size() > 128 || value.schema.find('\0') != std::string::npos || !valid_utf8(value.schema)))
                throw wire::DecodeError("custom value requires a valid schema name");
            std::set<std::string> names;
            for (const auto& [key, child] : value.fields) {
                if (key.empty() || key.size() > 128 || key.find('\0') != std::string::npos || !valid_utf8(key) || !names.insert(key).second)
                    throw wire::DecodeError("record contains an invalid or duplicate field name");
                validate_impl(child, depth + 1, nodes);
            }
            if (value.type == ValueType::Graph) {
                const auto nodes_it = std::find_if(value.fields.begin(), value.fields.end(), [](const auto& p) { return p.first == "nodes"; });
                const auto edges_it = std::find_if(value.fields.begin(), value.fields.end(), [](const auto& p) { return p.first == "edges"; });
                if (nodes_it == value.fields.end() || edges_it == value.fields.end() ||
                    nodes_it->second.type != ValueType::Array || edges_it->second.type != ValueType::Array)
                    throw wire::DecodeError("graph requires array fields named nodes and edges");
            }
            break;
        }
        case ValueType::Matrix:
        case ValueType::Tensor: {
            const auto dimensions = value.shape.size();
            if (dimensions == 0 || dimensions > 16 || (value.type == ValueType::Matrix && dimensions != 2))
                throw wire::DecodeError("invalid matrix/tensor rank");
            std::uint64_t product = 1;
            for (const auto dim : value.shape) {
                if (dim == 0 || product > 1000000ull / dim) throw wire::DecodeError("invalid matrix/tensor dimensions");
                product *= dim;
            }
            if (product != value.elements.size() || product > 1000000ull)
                throw wire::DecodeError("matrix/tensor shape does not match data length");
            for (const auto& child : value.elements) {
                if (child.type != ValueType::Float64)
                    throw wire::DecodeError("matrix/tensor elements must be Float64 values");
                validate_impl(child, depth + 1, nodes);
            }
            break;
        }
        default:
            throw wire::DecodeError("unknown value type");
    }
}

void write_string32(wire::Writer& w, const std::string& value, std::size_t maximum) {
    if (value.size() > maximum) throw wire::DecodeError("string exceeds encoding limit");
    w.u32(static_cast<std::uint32_t>(value.size()));
    w.bytes(std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(value.data()), value.size()));
}
std::string read_string32(wire::Reader& r, std::size_t maximum) {
    const auto size = static_cast<std::size_t>(r.u32());
    if (size > maximum) throw wire::DecodeError("encoded string exceeds size limit");
    const auto data = r.bytes(size);
    std::string value(reinterpret_cast<const char*>(data.data()), data.size());
    if (value.find('\0') != std::string::npos) throw wire::DecodeError("embedded NUL in string");
    return value;
}

void write_impl(wire::Writer& w, const Value& value, std::size_t depth) {
    if (depth > kMaxValueDepth) throw wire::DecodeError("value nesting exceeds depth limit");
    w.u8(static_cast<std::uint8_t>(value.type));
    switch (value.type) {
        case ValueType::Null: break;
        case ValueType::Boolean: w.u8(value.boolean ? 1 : 0); break;
        case ValueType::Int64: w.u64(std::bit_cast<std::uint64_t>(value.signed_integer)); break;
        case ValueType::UInt64: w.u64(value.unsigned_integer); break;
        case ValueType::Float64: w.f64(value.floating); break;
        case ValueType::String: write_string32(w, value.text, kMaxValueStringBytes); break;
        case ValueType::Bytes:
            w.u32(static_cast<std::uint32_t>(value.bytes.size())); w.bytes(value.bytes); break;
        case ValueType::Array:
            w.u32(static_cast<std::uint32_t>(value.elements.size()));
            for (const auto& child : value.elements) write_impl(w, child, depth + 1);
            break;
        case ValueType::Record:
        case ValueType::Graph:
        case ValueType::Custom:
            if (value.type == ValueType::Custom) w.string16(value.schema);
            w.u32(static_cast<std::uint32_t>(value.fields.size()));
            for (const auto& [key, child] : value.fields) {
                w.string16(key); write_impl(w, child, depth + 1);
            }
            break;
        case ValueType::Matrix:
        case ValueType::Tensor:
            w.u8(static_cast<std::uint8_t>(value.shape.size()));
            for (const auto dim : value.shape) w.u32(dim);
            w.u32(static_cast<std::uint32_t>(value.elements.size()));
            for (const auto& child : value.elements) write_impl(w, child, depth + 1);
            break;
        default: throw wire::DecodeError("unknown value type");
    }
}

Value read_impl(wire::Reader& r, std::size_t depth, std::size_t& nodes) {
    if (depth > kMaxValueDepth || ++nodes > kMaxValueNodes) throw wire::DecodeError("value complexity limit exceeded");
    const auto raw = r.u8();
    if (raw > static_cast<std::uint8_t>(ValueType::Custom)) throw wire::DecodeError("unknown value type");
    Value value; value.type = static_cast<ValueType>(raw);
    switch (value.type) {
        case ValueType::Null: break;
        case ValueType::Boolean: {
            const auto b = r.u8(); if (b > 1) throw wire::DecodeError("invalid boolean encoding"); value.boolean = b != 0; break;
        }
        case ValueType::Int64: value.signed_integer = std::bit_cast<std::int64_t>(r.u64()); break;
        case ValueType::UInt64: value.unsigned_integer = r.u64(); break;
        case ValueType::Float64: value.floating = r.f64(); break;
        case ValueType::String: value.text = read_string32(r, kMaxValueStringBytes); break;
        case ValueType::Bytes: {
            const auto size = static_cast<std::size_t>(r.u32());
            if (size > kMaxValueBinaryBytes) throw wire::DecodeError("binary value exceeds size limit");
            const auto data = r.bytes(size); value.bytes.assign(data.begin(), data.end()); break;
        }
        case ValueType::Array: {
            const auto count = r.u32(); if (count > kMaxValueCollectionItems) throw wire::DecodeError("array exceeds item limit");
            value.elements.reserve(count);
            for (std::uint32_t i = 0; i < count; ++i) value.elements.push_back(read_impl(r, depth + 1, nodes));
            break;
        }
        case ValueType::Record:
        case ValueType::Graph:
        case ValueType::Custom: {
            if (value.type == ValueType::Custom) value.schema = r.string16(128);
            const auto count = r.u32(); if (count > kMaxValueCollectionItems) throw wire::DecodeError("record exceeds field limit");
            value.fields.reserve(count);
            std::set<std::string> names;
            for (std::uint32_t i = 0; i < count; ++i) {
                auto key = r.string16(128);
                if (key.empty() || !names.insert(key).second) throw wire::DecodeError("duplicate or empty record key");
                value.fields.emplace_back(std::move(key), read_impl(r, depth + 1, nodes));
            }
            break;
        }
        case ValueType::Matrix:
        case ValueType::Tensor: {
            const auto dimensions = r.u8(); if (dimensions == 0 || dimensions > 16 || (value.type == ValueType::Matrix && dimensions != 2))
                throw wire::DecodeError("invalid matrix/tensor rank");
            std::uint64_t product = 1;
            for (std::uint8_t i = 0; i < dimensions; ++i) {
                const auto dim = r.u32(); if (dim == 0 || product > 1000000ull / dim) throw wire::DecodeError("invalid tensor dimension");
                value.shape.push_back(dim); product *= dim;
            }
            const auto count = r.u32(); if (count != product || count > 1000000u) throw wire::DecodeError("matrix/tensor shape mismatch");
            value.elements.reserve(count);
            for (std::uint32_t i = 0; i < count; ++i) value.elements.push_back(read_impl(r, depth + 1, nodes));
            break;
        }
    }
    return value;
}

Value* child_at(Value& value, const PathSegment& segment) {
    if (segment.kind == PathSegment::Kind::Key) {
        if (value.type != ValueType::Record && value.type != ValueType::Graph && value.type != ValueType::Custom) return nullptr;
        const auto it = std::find_if(value.fields.begin(), value.fields.end(), [&](const auto& p) { return p.first == segment.key; });
        return it == value.fields.end() ? nullptr : &it->second;
    }
    if (value.type == ValueType::Array || value.type == ValueType::Matrix || value.type == ValueType::Tensor) {
        return segment.index < value.elements.size() ? &value.elements[segment.index] : nullptr;
    }
    return nullptr;
}
const Value* child_at(const Value& value, const PathSegment& segment) {
    return child_at(const_cast<Value&>(value), segment);
}
Value* parent_at(Value& root, const ValuePath& path) {
    Value* current = &root;
    for (std::size_t i = 0; i + 1 < path.size(); ++i) {
        current = child_at(*current, path[i]);
        if (!current) return nullptr;
    }
    return current;
}
bool numeric(const Value& value) {
    return value.type == ValueType::Float64 || value.type == ValueType::Int64 || value.type == ValueType::UInt64;
}
}

Value Value::null() { return {}; }
Value Value::boolean_value(bool v) { Value x; x.type = ValueType::Boolean; x.boolean = v; return x; }
Value Value::int64(std::int64_t v) { Value x; x.type = ValueType::Int64; x.signed_integer = v; return x; }
Value Value::uint64(std::uint64_t v) { Value x; x.type = ValueType::UInt64; x.unsigned_integer = v; return x; }
Value Value::float64(double v) { Value x; x.type = ValueType::Float64; x.floating = v; return x; }
Value Value::string(std::string v) { Value x; x.type = ValueType::String; x.text = std::move(v); return x; }
Value Value::binary(std::vector<std::uint8_t> v) { Value x; x.type = ValueType::Bytes; x.bytes = std::move(v); return x; }
Value Value::array(std::vector<Value> v) { Value x; x.type = ValueType::Array; x.elements = std::move(v); return x; }
Value Value::record(std::vector<std::pair<std::string, Value>> v) { Value x; x.type = ValueType::Record; x.fields = std::move(v); return x; }
Value Value::matrix(std::uint32_t rows, std::uint32_t columns, std::vector<double> v) {
    Value x; x.type = ValueType::Matrix; x.shape = {rows, columns};
    x.elements.reserve(v.size()); for (const auto n : v) x.elements.push_back(float64(n)); return x;
}
Value Value::tensor(std::vector<std::uint32_t> dims, std::vector<double> v) {
    Value x; x.type = ValueType::Tensor; x.shape = std::move(dims);
    x.elements.reserve(v.size()); for (const auto n : v) x.elements.push_back(float64(n)); return x;
}
Value Value::graph(std::vector<std::pair<std::string, Value>> v) { Value x; x.type = ValueType::Graph; x.fields = std::move(v); return x; }
Value Value::custom(std::string name, std::vector<std::pair<std::string, Value>> v) { Value x; x.type = ValueType::Custom; x.schema = std::move(name); x.fields = std::move(v); return x; }
PathSegment PathSegment::key_segment(std::string v) { PathSegment s; s.kind = Kind::Key; s.key = std::move(v); return s; }
PathSegment PathSegment::index_segment(std::uint32_t v) { PathSegment s; s.kind = Kind::Index; s.index = v; return s; }

void validate_value(const Value& value) { std::size_t nodes = 0; validate_impl(value, 0, nodes); }
void write_value(wire::Writer& writer, const Value& value) { validate_value(value); write_impl(writer, value, 0); }
Value read_value(wire::Reader& reader) {
    std::size_t nodes = 0; auto value = read_impl(reader, 0, nodes); validate_value(value); return value;
}
void write_path(wire::Writer& writer, const ValuePath& path) {
    if (path.size() > kMaxValuePathDepth) throw wire::DecodeError("path exceeds depth limit");
    writer.u8(static_cast<std::uint8_t>(path.size()));
    for (const auto& segment : path) {
        writer.u8(static_cast<std::uint8_t>(segment.kind));
        if (segment.kind == PathSegment::Kind::Key) writer.string16(segment.key);
        else writer.u32(segment.index);
    }
}
ValuePath read_path(wire::Reader& reader) {
    const auto count = reader.u8(); if (count > kMaxValuePathDepth) throw wire::DecodeError("path exceeds depth limit");
    ValuePath path; path.reserve(count);
    for (std::uint8_t i = 0; i < count; ++i) {
        const auto kind = reader.u8();
        if (kind == 0) { auto key = reader.string16(128); if (key.empty() || !valid_utf8(key)) throw wire::DecodeError("empty or invalid UTF-8 path key"); path.push_back(PathSegment::key_segment(std::move(key))); }
        else if (kind == 1) path.push_back(PathSegment::index_segment(reader.u32()));
        else throw wire::DecodeError("unknown path segment kind");
    }
    return path;
}
const Value* find_value(const Value& root, const ValuePath& path) noexcept {
    const Value* current = &root;
    for (const auto& segment : path) { current = child_at(*current, segment); if (!current) return nullptr; }
    return current;
}
static bool mutate_value_in_place(Value& root, const ValuePath& path, PathMutation operation,
                                  const Value* replacement, std::string& error) {
    try {
        if (operation == PathMutation::Set) {
            if (!replacement) { error = "set requires a replacement value"; return false; }
            validate_value(*replacement);
            if (path.empty()) { root = *replacement; validate_value(root); return true; }
            auto* parent = parent_at(root, path);
            if (!parent) { error = "path parent does not exist"; return false; }
            const auto& last = path.back();
            if (last.kind == PathSegment::Kind::Key) {
                if (parent->type != ValueType::Record && parent->type != ValueType::Graph && parent->type != ValueType::Custom) { error = "path parent is not a record"; return false; }
                const auto it = std::find_if(parent->fields.begin(), parent->fields.end(), [&](const auto& p) { return p.first == last.key; });
                if (it == parent->fields.end()) { error = "record field does not exist"; return false; }
                it->second = *replacement;
            } else {
                if (parent->type != ValueType::Array && parent->type != ValueType::Matrix && parent->type != ValueType::Tensor) { error = "path parent is not an array"; return false; }
                if (last.index >= parent->elements.size()) { error = "array index is out of range"; return false; }
                if ((parent->type == ValueType::Matrix || parent->type == ValueType::Tensor) && !numeric(*replacement)) { error = "matrix/tensor elements must remain numeric"; return false; }
                parent->elements[last.index] = *replacement;
            }
        } else {
            if (operation == PathMutation::Erase && path.empty()) { error = "erase cannot target the root"; return false; }
            if (operation == PathMutation::Append && path.empty()) {
                if (!replacement) { error = "append requires a value"; return false; }
                validate_value(*replacement);
                if (root.type != ValueType::Array) { error = "append target must be an array"; return false; }
                if (root.elements.size() >= kMaxValueCollectionItems) { error = "array item limit reached"; return false; }
                root.elements.push_back(*replacement);
                validate_value(root);
                return true;
            }
            auto* parent = parent_at(root, path);
            if (!parent) { error = "path parent does not exist"; return false; }
            const auto& last = path.back();
            if (operation == PathMutation::Append) {
                if (!replacement) { error = "append requires a value"; return false; }
                validate_value(*replacement);
                auto* target = child_at(*parent, last);
                if (!target || target->type != ValueType::Array) { error = "append target must be an array"; return false; }
                if (target->elements.size() >= kMaxValueCollectionItems) { error = "array item limit reached"; return false; }
                target->elements.push_back(*replacement);
            } else if (operation == PathMutation::Erase) {
                if (last.kind == PathSegment::Kind::Key) {
                    if (parent->type != ValueType::Record && parent->type != ValueType::Graph && parent->type != ValueType::Custom) { error = "erase parent is not a record"; return false; }
                    const auto it = std::find_if(parent->fields.begin(), parent->fields.end(), [&](const auto& p) { return p.first == last.key; });
                    if (it == parent->fields.end()) { error = "record field does not exist"; return false; }
                    if (parent->type == ValueType::Graph && (last.key == "nodes" || last.key == "edges")) {
                        error = "graph nodes/edges fields cannot be removed"; return false;
                    }
                    parent->fields.erase(it);
                } else {
                    if (parent->type != ValueType::Array) { error = "only ordinary arrays support element deletion"; return false; }
                    if (last.index >= parent->elements.size()) { error = "array index is out of range"; return false; }
                    parent->elements.erase(parent->elements.begin() + static_cast<std::ptrdiff_t>(last.index));
                }
            }
        }
        validate_value(root);
        return true;
    } catch (const std::exception& ex) { error = ex.what(); return false; }
}
bool mutate_value(Value& root, const ValuePath& path, PathMutation operation,
                  const Value* replacement, std::string& error) {
    try {
        Value candidate = root;
        if (!mutate_value_in_place(candidate, path, operation, replacement, error)) return false;
        validate_value(candidate);
        root = std::move(candidate);
        return true;
    } catch (const std::exception& ex) {
        error = ex.what();
        return false;
    }
}

std::string value_type_name(ValueType type) {
    switch (type) {
        case ValueType::Null: return "null"; case ValueType::Boolean: return "boolean";
        case ValueType::Int64: return "int64"; case ValueType::UInt64: return "uint64";
        case ValueType::Float64: return "float64"; case ValueType::String: return "string";
        case ValueType::Bytes: return "bytes"; case ValueType::Array: return "array";
        case ValueType::Record: return "record"; case ValueType::Matrix: return "matrix";
        case ValueType::Tensor: return "tensor"; case ValueType::Graph: return "graph";
        case ValueType::Custom: return "custom";
    }
    return "unknown";
}
} // namespace crisp

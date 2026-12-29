#include "crisp/custom_registry.hpp"

#include <algorithm>
#include <mutex>
#include <stdexcept>
#include <unordered_set>

namespace crisp {
namespace {
bool valid_identifier(const std::string& value, bool allow_dots) {
    if (value.empty() || value.size() > 160) return false;
    for (const unsigned char c : value) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '_' || c == '-' ||
                        (allow_dots && (c == '.' || c == ':' || c == '+' || c == '(' || c == ')' || c == ','));
        if (!ok) return false;
    }
    return true;
}
bool valid_field_type(const std::string& type) {
    static const std::unordered_set<std::string> primitives{
        "any", "null", "boolean", "int64", "uint64", "float64", "string", "bytes",
        "array", "record", "matrix", "tensor", "graph", "value"
    };
    if (primitives.contains(type)) return true;
    constexpr std::string_view custom_prefix = "custom:";
    return type.rfind(custom_prefix.data(), 0) == 0 &&
           valid_identifier(type.substr(custom_prefix.size()), true);
}
bool values_equal(const Value& left, const Value& right) {
    wire::Writer a; wire::Writer b;
    write_value(a, left); write_value(b, right);
    return a.data() == b.data();
}
bool field_type_matches(const Value& value, const std::string& type) {
    if (type == "any" || type == "value") return true;
    if (type == "null") return value.type == ValueType::Null;
    if (type == "boolean") return value.type == ValueType::Boolean;
    if (type == "int64") return value.type == ValueType::Int64;
    if (type == "uint64") return value.type == ValueType::UInt64;
    if (type == "float64") return value.type == ValueType::Float64;
    if (type == "string") return value.type == ValueType::String;
    if (type == "bytes") return value.type == ValueType::Bytes;
    if (type == "array") return value.type == ValueType::Array;
    if (type == "record") return value.type == ValueType::Record;
    if (type == "matrix") return value.type == ValueType::Matrix;
    if (type == "tensor") return value.type == ValueType::Tensor;
    if (type == "graph") return value.type == ValueType::Graph;
    if (type.rfind("custom:", 0) == 0)
        return value.type == ValueType::Custom && value.schema == type.substr(7);
    return false;
}
}

void CustomTypeRegistry::register_type(CustomTypeInfo type) {
    if (!valid_identifier(type.schema, true) || type.version == 0 || type.description.size() > 512)
        throw std::invalid_argument("invalid CRISP custom type descriptor");
    if (!type.base_schema.empty() && !valid_identifier(type.base_schema, true))
        throw std::invalid_argument("invalid CRISP base schema identifier");
    if (type.fields.size() > 256) throw std::invalid_argument("CRISP custom type has too many fields");
    std::unordered_set<std::string> field_names;
    for (const auto& field : type.fields) {
        if (!valid_identifier(field.name, false) || !valid_field_type(field.type) ||
            !field_names.emplace(field.name).second)
            throw std::invalid_argument("invalid or duplicate CRISP custom field descriptor");
    }
    std::unique_lock lock(mutex_);
    if (types_.contains(type.schema)) throw std::invalid_argument("CRISP custom type already registered");
    if (!type.base_schema.empty() && !types_.contains(type.base_schema))
        throw std::invalid_argument("register the base CRISP schema before its derived schema");
    if (!type.base_schema.empty() && type.base_schema == type.schema)
        throw std::invalid_argument("CRISP type cannot inherit from itself");
    const auto schema_key = type.schema;
    types_.emplace(schema_key, RegisteredType{std::move(type), {}, {}});
}

void CustomTypeRegistry::register_migration(std::string from_schema, std::string to_schema, Migration migration) {
    if (!valid_identifier(from_schema, true) || !valid_identifier(to_schema, true) ||
        from_schema == to_schema || !migration)
        throw std::invalid_argument("invalid CRISP schema migration descriptor");
    std::unique_lock lock(mutex_);
    if (!types_.contains(from_schema) || !types_.contains(to_schema))
        throw std::invalid_argument("register both CRISP schema versions before their migration");
    const auto key = std::make_pair(std::move(from_schema), std::move(to_schema));
    if (!migrations_.emplace(key, std::move(migration)).second)
        throw std::invalid_argument("CRISP schema migration already registered");
}

Value CustomTypeRegistry::migrate(const std::string& from_schema, const std::string& to_schema,
                                  const Value& value) const {
    if (value.type != ValueType::Custom || value.schema != from_schema)
        throw wire::DecodeError("CRISP migration source schema mismatch");
    Migration migration;
    {
        std::shared_lock lock(mutex_);
        const auto it = migrations_.find({from_schema, to_schema});
        if (it == migrations_.end()) throw wire::DecodeError("no registered CRISP schema migration path");
        migration = it->second;
    }
    Value migrated = migration(value);
    validate_value(migrated);
    if (migrated.type != ValueType::Custom || migrated.schema != to_schema)
        throw wire::DecodeError("CRISP schema migration returned the wrong target schema");
    std::string error;
    if (!validate_object(migrated, error)) throw wire::DecodeError(error);
    return migrated;
}

std::vector<std::string> CustomTypeRegistry::migration_targets(const std::string& from_schema) const {
    std::shared_lock lock(mutex_);
    std::vector<std::string> targets;
    for (const auto& [edge, migration] : migrations_) {
        (void)migration;
        if (edge.first == from_schema) targets.push_back(edge.second);
    }
    return targets;
}

void CustomTypeRegistry::register_method(const std::string& schema, std::string id,
                                         CustomMethodInfo info, Method method_fn) {
    if (!valid_identifier(id, true) || info.name.empty() || info.name.size() > 160 ||
        info.description.size() > 512 || !method_fn || info.argument_types.size() > 32)
        throw std::invalid_argument("invalid CRISP custom method descriptor");
    for (const auto& argument : info.argument_types)
        if (!valid_field_type(argument)) throw std::invalid_argument("invalid CRISP method argument type");
    if (!valid_field_type(info.result_type)) throw std::invalid_argument("invalid CRISP method result type");
    std::unique_lock lock(mutex_);
    const auto type = types_.find(schema);
    if (type == types_.end()) throw std::invalid_argument("register the custom type before its methods");
    if (type->second.methods.size() >= 512) throw std::invalid_argument("CRISP custom type has too many registered methods");
    info.schema = schema; info.id = id;
    if (!type->second.methods.emplace(id, RegisteredMethod{std::move(info), std::move(method_fn), {}}).second)
        throw std::invalid_argument("CRISP custom method identifier already registered");
}

void CustomTypeRegistry::register_static(const std::string& schema, CustomMethodInfo info, StaticMethod method_fn) {
    if (!method_fn || !valid_identifier(info.id, true) || info.argument_types.size() > 32 || info.description.size() > 512)
        throw std::invalid_argument("invalid CRISP static method descriptor");
    for (const auto& argument : info.argument_types)
        if (!valid_field_type(argument)) throw std::invalid_argument("invalid CRISP static method argument type");
    if (!valid_field_type(info.result_type)) throw std::invalid_argument("invalid CRISP static method result type");
    std::unique_lock lock(mutex_);
    const auto type = types_.find(schema);
    if (type == types_.end()) throw std::invalid_argument("register the custom type before its static methods");
    info.schema = schema; info.is_static = true; info.mutates = false;
    const auto id = info.id;
    if (!type->second.methods.emplace(id, RegisteredMethod{std::move(info), {}, std::move(method_fn)}).second)
        throw std::invalid_argument("CRISP custom method identifier already registered");
}

void CustomTypeRegistry::register_constructor_impl(const std::string& schema, CustomConstructorInfo info,
                                                   Constructor factory) {
    if (!factory || !valid_identifier(info.id, true) || info.description.size() > 512 || info.argument_types.size() > 32)
        throw std::invalid_argument("invalid CRISP constructor descriptor");
    for (const auto& argument : info.argument_types)
        if (!valid_field_type(argument)) throw std::invalid_argument("invalid CRISP constructor argument type");
    std::unique_lock lock(mutex_);
    const auto type = types_.find(schema);
    if (type == types_.end()) throw std::invalid_argument("register the custom type before its constructors");
    info.schema = schema;
    const auto constructor_id = info.id;
    if (!type->second.constructors.emplace(constructor_id, std::make_pair(std::move(info), std::move(factory))).second)
        throw std::invalid_argument("CRISP constructor identifier already registered");
}

bool CustomTypeRegistry::has_type(const std::string& schema) const {
    std::shared_lock lock(mutex_); return types_.contains(schema);
}
bool CustomTypeRegistry::has_method(const std::string& schema, const std::string& id) const {
    std::shared_lock lock(mutex_); const auto it = types_.find(schema);
    return it != types_.end() && it->second.methods.contains(id);
}
CustomTypeRegistry::Method CustomTypeRegistry::method(const std::string& schema, const std::string& id) const {
    std::shared_lock lock(mutex_); const auto type = types_.find(schema);
    if (type == types_.end()) return {};
    const auto it = type->second.methods.find(id);
    return it == type->second.methods.end() ? Method{} : it->second.handler;
}
std::optional<CustomMethodInfo> CustomTypeRegistry::method_info(const std::string& schema, const std::string& id) const {
    std::shared_lock lock(mutex_); const auto type = types_.find(schema);
    if (type == types_.end()) return std::nullopt;
    const auto it = type->second.methods.find(id);
    if (it == type->second.methods.end()) return std::nullopt;
    return it->second.info;
}
CustomTypeRegistry::StaticMethod CustomTypeRegistry::static_method(const std::string& schema, const std::string& id) const {
    std::shared_lock lock(mutex_); const auto type = types_.find(schema);
    if (type == types_.end()) return {};
    const auto it = type->second.methods.find(id);
    return it == type->second.methods.end() ? StaticMethod{} : it->second.static_handler;
}
Value CustomTypeRegistry::construct(const std::string& schema, const std::string& constructor_id,
                                    const Value& arguments) const {
    Constructor factory;
    {
        std::shared_lock lock(mutex_); const auto type = types_.find(schema);
        if (type == types_.end()) throw wire::DecodeError("unknown CRISP custom schema");
        const auto it = type->second.constructors.find(constructor_id);
        if (it == type->second.constructors.end()) throw wire::DecodeError("unknown CRISP constructor");
        factory = it->second.second;
    }
    Value object = factory(arguments);
    validate_value(object);
    if (object.type != ValueType::Custom || object.schema != schema)
        throw wire::DecodeError("CRISP constructor produced the wrong object schema");
    std::string error;
    if (!validate_object(object, error)) throw wire::DecodeError(error);
    return object;
}
std::vector<CustomTypeInfo> CustomTypeRegistry::types() const {
    std::shared_lock lock(mutex_); std::vector<CustomTypeInfo> out; out.reserve(types_.size());
    for (const auto& [schema, type] : types_) { (void)schema; out.push_back(type.info); }
    return out;
}
std::vector<CustomMethodInfo> CustomTypeRegistry::methods(const std::string& schema) const {
    std::shared_lock lock(mutex_); std::vector<CustomMethodInfo> out;
    for (const auto& [type_name, type] : types_) {
        if (!schema.empty() && schema != type_name) continue;
        for (const auto& [id, method] : type.methods) { (void)id; out.push_back(method.info); }
    }
    return out;
}
std::vector<CustomConstructorInfo> CustomTypeRegistry::constructors(const std::string& schema) const {
    std::shared_lock lock(mutex_); std::vector<CustomConstructorInfo> out;
    for (const auto& [type_name, type] : types_) {
        if (!schema.empty() && schema != type_name) continue;
        for (const auto& [id, item] : type.constructors) { (void)id; out.push_back(item.first); }
    }
    return out;
}

bool CustomTypeRegistry::validate_object(const Value& value, std::string& error) const {
    if (value.type != ValueType::Custom) return true;
    std::shared_lock lock(mutex_);
    const auto type = types_.find(value.schema);
    if (type == types_.end()) return true;
    if (value.fields.size() != type->second.info.fields.size()) {
        error = "custom object field count does not match registered schema"; return false;
    }
    for (const auto& descriptor : type->second.info.fields) {
        const auto item = std::find_if(value.fields.begin(), value.fields.end(), [&](const auto& field) {
            return field.first == descriptor.name;
        });
        if (item == value.fields.end()) { error = "missing custom object field: " + descriptor.name; return false; }
        if (!field_type_matches(item->second, descriptor.type)) {
            error = "custom object field has incorrect type: " + descriptor.name; return false;
        }
    }
    return true;
}

bool CustomTypeRegistry::validate_user_mutation(const Value& before, const Value& after, std::string& error) const {
    if (before.type != ValueType::Custom) return true;
    if (after.type != ValueType::Custom || before.schema != after.schema) {
        error = "a registered custom object cannot change its schema"; return false;
    }
    if (!validate_object(after, error)) return false;
    std::shared_lock lock(mutex_);
    const auto type = types_.find(before.schema);
    if (type == types_.end()) return true;
    for (const auto& descriptor : type->second.info.fields) {
        if (descriptor.writable) continue;
        const auto old_item = std::find_if(before.fields.begin(), before.fields.end(), [&](const auto& field) { return field.first == descriptor.name; });
        const auto new_item = std::find_if(after.fields.begin(), after.fields.end(), [&](const auto& field) { return field.first == descriptor.name; });
        if (old_item == before.fields.end() || new_item == after.fields.end() || !values_equal(old_item->second, new_item->second)) {
            error = "custom object field is read-only: " + descriptor.name; return false;
        }
    }
    return true;
}

} // namespace crisp

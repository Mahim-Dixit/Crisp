#pragma once

#include "crisp/custom.hpp"

#include <functional>
#include <map>
#include <optional>
#include <shared_mutex>
#include <string>
#include <type_traits>
#include <tuple>
#include <utility>
#include <vector>

namespace crisp {

struct CustomFieldInfo {
    std::string name;
    std::string type;
    bool writable{true};
};
struct CustomMethodInfo {
    std::string schema;
    // Stable identifier for one overload, e.g. "set_i64" or "operator_add_f64".
    std::string id;
    std::string name;
    std::string description;
    std::vector<std::string> argument_types;
    std::string result_type{"null"};
    bool mutates{true};
    bool is_static{false};
};
struct CustomConstructorInfo {
    std::string schema;
    std::string id;
    std::string description;
    std::vector<std::string> argument_types;
};
struct CustomTypeInfo {
    std::string schema;
    std::uint32_t version{1};
    std::string description;
    std::vector<CustomFieldInfo> fields;
    // Base schema is descriptive and validated at registration. Derived codecs
    // must explicitly include base state; this avoids ABI/reflection assumptions.
    std::string base_schema;
};

class CustomTypeRegistry {
public:
    using Method = std::function<CustomInvocation(const Value&, const Value&)>;
    using StaticMethod = std::function<Value(const Value&)>;
    using Constructor = std::function<Value(const Value&)>;
    using Migration = std::function<Value(const Value&)>;

    void register_type(CustomTypeInfo type);
    void register_migration(std::string from_schema, std::string to_schema, Migration migration);
    Value migrate(const std::string& from_schema, const std::string& to_schema, const Value& value) const;
    std::vector<std::string> migration_targets(const std::string& from_schema) const;
    void register_method(const std::string& schema, std::string id, CustomMethodInfo info, Method method);

    // Backwards-compatible single-overload registration: the public name is also
    // the method id. Prefer the five-argument overload when registering overloads.
    template <class T, class... Args>
    void register_member_method(const std::string& schema, std::string name,
                                std::string description, void (T::*member)(Args...)) {
        const auto id = name;
        register_member_method<T, void, Args...>(schema, id, name, std::move(description), member);
    }

    // Non-const member method: updates object state. Non-void return values are
    // returned separately to the caller while the updated object is committed.
    template <class T, class R, class... Args>
    void register_member_method(const std::string& schema, std::string id, std::string name,
                                std::string description, R (T::*member)(Args...)) {
        CustomMethodInfo info{schema, id, name, description, {type_name<Args>()...}, type_name<R>(), true, false};
        register_method(schema, id, std::move(info),
            [member](const Value& state, const Value& arguments) {
                return invoke_mutating<T, R, decltype(member), Args...>(member, state, arguments,
                    std::index_sequence_for<Args...>{});
            });
    }

    // Const member method: query-only; it cannot replace the stored object.
    template <class T, class R, class... Args>
    void register_const_method(const std::string& schema, std::string id, std::string name,
                               std::string description, R (T::*member)(Args...) const) {
        CustomMethodInfo info{schema, id, name, description, {type_name<Args>()...}, type_name<R>(), false, false};
        register_method(schema, id, std::move(info),
            [member](const Value& state, const Value& arguments) {
                return invoke_query<T, R, decltype(member), Args...>(member, state, arguments,
                    std::index_sequence_for<Args...>{});
            });
    }

    // State-changing free function operating on T&.
    template <class T, class R, class... Args>
    void register_function(const std::string& schema, std::string id, std::string name,
                           std::string description, R (*function)(T&, Args...)) {
        CustomMethodInfo info{schema, id, name, description, {type_name<Args>()...}, type_name<R>(), true, false};
        register_method(schema, id, std::move(info),
            [function](const Value& state, const Value& arguments) {
                return invoke_mutating<T, R, decltype(function), Args...>(function, state, arguments,
                    std::index_sequence_for<Args...>{});
            });
    }
    template <class T, class... Args>
    void register_function(const std::string& schema, std::string name,
                           std::string description, void (*function)(T&, Args...)) {
        const auto id = name;
        register_function<T, void, Args...>(schema, id, name, std::move(description), function);
    }

    // Query free function operating on const T&.
    template <class T, class R, class... Args>
    void register_query_function(const std::string& schema, std::string id, std::string name,
                                 std::string description, R (*function)(const T&, Args...)) {
        CustomMethodInfo info{schema, id, name, description, {type_name<Args>()...}, type_name<R>(), false, false};
        register_method(schema, id, std::move(info),
            [function](const Value& state, const Value& arguments) {
                return invoke_query<T, R, decltype(function), Args...>(function, state, arguments,
                    std::index_sequence_for<Args...>{});
            });
    }

    // Static functions are schema-scoped and require no object handle.
    template <class R, class... Args>
    void register_static_method(const std::string& schema, std::string id, std::string name,
                                std::string description, R (*function)(Args...)) {
        CustomMethodInfo info{schema, id, name, description, {type_name<Args>()...}, type_name<R>(), false, true};
        register_static(schema, std::move(info), [function](const Value& arguments) {
            return invoke_static<R, decltype(function), Args...>(function, arguments,
                std::index_sequence_for<Args...>{});
        });
    }

    // Constructor factory: decodes positional arguments and invokes T(args...).
    // The resulting object's Codec<T> state is stored in the normal object vault.
    template <class T, class... Args>
    void register_constructor(const std::string& schema, std::string constructor_id,
                              std::string description) {
        static_assert(std::is_constructible_v<T, Args...>,
                      "registered CRISP type must be constructible from declared arguments");
        register_constructor_factory<T, Args...>(schema, std::move(constructor_id),
            std::move(description), [](Args... args) { return T(std::forward<Args>(args)...); });
    }

    // Factory registration supports private constructors, builder patterns, and validated construction.
    template <class T, class... Args, class Factory>
    void register_constructor_factory(const std::string& schema, std::string constructor_id,
                                      std::string description, Factory factory) {
        static_assert(std::is_invocable_r_v<T, Factory, Args...>,
                      "CRISP constructor factory must return T from the declared argument types");
        register_constructor_impl(schema, CustomConstructorInfo{schema, constructor_id,
            std::move(description), {type_name<Args>()...}},
            [factory = std::move(factory)](const Value& arguments) mutable {
                return construct_with_factory<T, Factory, Args...>(factory, arguments,
                    std::index_sequence_for<Args...>{});
            });
    }

    bool has_type(const std::string& schema) const;
    bool has_method(const std::string& schema, const std::string& id) const;
    Method method(const std::string& schema, const std::string& id) const;
    std::optional<CustomMethodInfo> method_info(const std::string& schema, const std::string& id) const;
    StaticMethod static_method(const std::string& schema, const std::string& id) const;
    Value construct(const std::string& schema, const std::string& constructor_id, const Value& arguments) const;
    std::vector<CustomTypeInfo> types() const;
    std::vector<CustomMethodInfo> methods(const std::string& schema = {}) const;
    std::vector<CustomConstructorInfo> constructors(const std::string& schema = {}) const;
    bool validate_object(const Value& value, std::string& error) const;
    bool validate_user_mutation(const Value& before, const Value& after, std::string& error) const;

private:
    template <class T> static std::string type_name() {
        using U = std::remove_cv_t<std::remove_reference_t<T>>;
        if constexpr (std::is_void_v<U>) return "null";
        else if constexpr (std::is_same_v<U, bool>) return "boolean";
        else if constexpr (std::is_integral_v<U> && std::is_signed_v<U>) return "int64";
        else if constexpr (std::is_integral_v<U> && std::is_unsigned_v<U>) return "uint64";
        else if constexpr (std::is_floating_point_v<U>) return "float64";
        else if constexpr (std::is_same_v<U, std::string>) return "string";
        else if constexpr (requires { Codec<U>::schema; }) return "custom:" + std::string(Codec<U>::schema);
        else return "value";
    }
    static void require_arity(const Value& arguments, std::size_t arity) {
        if (arguments.type != ValueType::Array || arguments.elements.size() != arity)
            throw wire::DecodeError("registered C++ callable received the wrong argument count");
    }
    template <class T, class... Args, std::size_t... I>
    static Value construct_value(const Value& arguments, std::index_sequence<I...>) {
        require_arity(arguments, sizeof...(Args));
        T object(from_value<std::remove_cv_t<std::remove_reference_t<Args>>>(arguments.elements[I])...);
        return to_value(object);
    }
    template <class T, class Factory, class... Args, std::size_t... I>
    static Value construct_with_factory(Factory& factory, const Value& arguments, std::index_sequence<I...>) {
        require_arity(arguments, sizeof...(Args));
        T object = std::invoke(factory, from_value<std::remove_cv_t<std::remove_reference_t<Args>>>(arguments.elements[I])...);
        return to_value(object);
    }
    template <class R, class Callable, class... Args, std::size_t... I>
    static Value invoke_static(Callable callable, const Value& arguments, std::index_sequence<I...>) {
        require_arity(arguments, sizeof...(Args));
        if constexpr (std::is_void_v<R>) { std::invoke(callable, from_value<std::remove_cv_t<std::remove_reference_t<Args>>>(arguments.elements[I])...); return Value::null(); }
        else return to_value(std::invoke(callable, from_value<std::remove_cv_t<std::remove_reference_t<Args>>>(arguments.elements[I])...));
    }
    template <class T, class R, class Callable, class... Args, std::size_t... I>
    static CustomInvocation invoke_mutating(Callable callable, const Value& state, const Value& arguments,
                                             std::index_sequence<I...>) {
        require_arity(arguments, sizeof...(Args));
        T object = from_value<T>(state);
        if constexpr (std::is_void_v<R>) {
            std::invoke(callable, object, from_value<std::remove_cv_t<std::remove_reference_t<Args>>>(arguments.elements[I])...);
            return CustomInvocation(to_value(object), Value::null(), true);
        } else {
            auto result = std::invoke(callable, object, from_value<std::remove_cv_t<std::remove_reference_t<Args>>>(arguments.elements[I])...);
            return CustomInvocation(to_value(object), to_value(result), true);
        }
    }
    template <class T, class R, class Callable, class... Args, std::size_t... I>
    static CustomInvocation invoke_query(Callable callable, const Value& state, const Value& arguments,
                                         std::index_sequence<I...>) {
        require_arity(arguments, sizeof...(Args));
        T object = from_value<T>(state);
        if constexpr (std::is_void_v<R>) {
            std::invoke(callable, std::as_const(object), from_value<std::remove_cv_t<std::remove_reference_t<Args>>>(arguments.elements[I])...);
            return CustomInvocation(state, Value::null(), false);
        } else {
            auto result = std::invoke(callable, std::as_const(object), from_value<std::remove_cv_t<std::remove_reference_t<Args>>>(arguments.elements[I])...);
            return CustomInvocation(state, to_value(result), false);
        }
    }

    void register_static(const std::string& schema, CustomMethodInfo info, StaticMethod method);
    void register_constructor_impl(const std::string& schema, CustomConstructorInfo info, Constructor factory);
    struct RegisteredMethod { CustomMethodInfo info; Method handler; StaticMethod static_handler; };
    struct RegisteredType {
        CustomTypeInfo info;
        std::map<std::string, RegisteredMethod> methods;
        std::map<std::string, std::pair<CustomConstructorInfo, Constructor>> constructors;
    };
    mutable std::shared_mutex mutex_;
    std::map<std::string, RegisteredType> types_;
    std::map<std::pair<std::string, std::string>, Migration> migrations_;
};

} // namespace crisp

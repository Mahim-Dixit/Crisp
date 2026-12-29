# CRISP 0.5.0 — custom C++ types, objects, and executable behavior

CRISP accepts application-defined C++ values through an explicit `crisp::Codec<T>` specialization. It can expose registered constructors, member methods, const queries, static functions, free functions, and operators through the same binary protocol used by React and native C++ clients.

The key boundary is deliberate:

- **Object state** is encoded as a portable schema-tagged `crisp::Value` and stored by the CRISP server.
- **Executable behavior** remains compiled into, and registered by, the trusted C++ server.
- **Clients** send stable method IDs plus typed arguments. They never send C++ function pointers, vtables, raw pointers, object memory layouts, or executable code.

This is a typed remote-object model, not transparent cross-process C++ ABI sharing. It avoids compiler/ABI coupling and gives CRISP explicit validation, revision control, and durable object state.

## 1. What is supported

| C++ concept | CRISP support | Notes |
|---|---|---|
| `struct` / public data class | Yes | `CRISP_DEFINE_STRUCT` for supported data structures |
| Encapsulated class with private state | Yes | Write an explicit `Codec<T>` using accessors and a constructor/factory |
| Nested application types | Yes | Each nested type needs a compatible codec |
| `std::vector<T>`, `std::array<T,N>` | Yes | Generic value codecs |
| `std::optional<T>`, `std::map<std::string,T>` | Yes | Generic value codecs |
| Enums | Yes | Encoded using the underlying integer; validate enum domain in the application |
| Template specializations | Yes, explicitly | Register/instantiate each supported concrete type; CRISP does not reflect arbitrary templates |
| Constructors and factory functions | Yes | `register_constructor` or `register_constructor_factory` |
| Non-void member functions | Yes | Return value travels separately from committed object state |
| `const` query methods | Yes | Query-only invocation; no object revision is advanced |
| Static functions | Yes | Schema-scoped and handle-free; must be pure/read-only by contract |
| Free functions | Yes | Mutable `T&` and query `const T&` adapters |
| Overloaded methods | Yes | Give each overload a stable distinct method ID |
| Operators | Yes | Register a stable ID such as `operator_add` |
| Schema inheritance metadata | Yes | Base fields are flattened explicitly by the derived codec |
| Schema migrations | Yes | Application registers a deterministic `from_schema → to_schema` conversion |
| Raw pointers, references as stored identity, vtables, machine code | No | Not portable and intentionally not transported |

## 2. Pass a struct

A simple public-data structure can use the member macro:

```cpp
#include "crisp/custom.hpp"

struct GeoPoint {
    double x{};
    double y{};
    double z{};
};

CRISP_DEFINE_STRUCT(GeoPoint, "com.example.GeoPoint.v1",
    CRISP_MEMBER(GeoPoint, x),
    CRISP_MEMBER(GeoPoint, y),
    CRISP_MEMBER(GeoPoint, z));
```

The macro creates an explicit codec for the listed members. The struct must satisfy the macro's construction and assignment requirements. For validation-sensitive fields, private state, invariants, or custom wire formats, write a manual specialization instead.

## 3. Pass a class with private state

CRISP never copies raw class memory. A manual codec serializes logical fields and reconstructs the class through its public constructor or a restore/builder method.

```cpp
class Motor {
public:
    Motor(std::string name, double rpm, double limit)
        : name_(std::move(name)), rpm_(rpm), limit_(limit) {
        if (rpm_ < 0 || limit_ < rpm_) throw std::invalid_argument("invalid speed");
    }

    const std::string& name() const noexcept { return name_; }
    double rpm() const noexcept { return rpm_; }
    double limit() const noexcept { return limit_; }
    void accelerate(double delta);
    double accelerate_and_report(double delta);
    double power_estimate() const;

private:
    std::string name_;
    double rpm_{};
    double limit_{};
};

template <> struct crisp::Codec<Motor> {
    static constexpr std::string_view schema = "com.example.Motor.v1";
    static constexpr std::uint32_t schema_version = 1;

    static crisp::Value encode(const Motor& motor) {
        return crisp::Value::custom(std::string(schema), {
            {"name", crisp::to_value(motor.name())},
            {"rpm", crisp::to_value(motor.rpm())},
            {"limit", crisp::to_value(motor.limit())}
        });
    }

    static Motor decode(const crisp::Value& value) {
        if (value.type != crisp::ValueType::Custom || value.schema != schema)
            throw crisp::wire::DecodeError("Motor schema mismatch");
        const auto* name = crisp::find_value(value, {crisp::PathSegment::key_segment("name")});
        const auto* rpm = crisp::find_value(value, {crisp::PathSegment::key_segment("rpm")});
        const auto* limit = crisp::find_value(value, {crisp::PathSegment::key_segment("limit")});
        if (!name || !rpm || !limit) throw crisp::wire::DecodeError("Motor fields missing");
        return Motor(crisp::from_value<std::string>(*name),
                     crisp::from_value<double>(*rpm),
                     crisp::from_value<double>(*limit));
    }
};
```

The server registers the matching `CustomTypeInfo` field list. That descriptor controls field existence/type validation and generic path-edit permissions. A `writable=false` field cannot be altered with React's generic typed editor or the C++ generic path mutation API; a registered trusted method may still update it if the application's validation rules allow it.

## 4. Register methods, queries, static functions and free functions

Register a type before its methods and constructors. All callables use stable method IDs (not C++ overload resolution over the network).

```cpp
crisp::CustomTypeRegistry registry;
registry.register_type({
    "com.example.Motor.v1", 1, "Motor state",
    {{"name", "string", false}, {"rpm", "float64", true}, {"limit", "float64", true}}
});

// State-changing void method.
registry.register_member_method<Motor>(
    "com.example.Motor.v1", "stop", "Stop motor", &Motor::stop);

// State-changing method returning a value.
registry.register_member_method<Motor, double, double>(
    "com.example.Motor.v1", "accelerate_report", "accelerate_and_report",
    "Accelerate and return the new RPM", &Motor::accelerate_and_report);

// Const query: the object revision is not changed.
registry.register_const_method<Motor, double>(
    "com.example.Motor.v1", "power_estimate", "power_estimate",
    "Calculate estimated power", &Motor::power_estimate);

// Free function that mutates T&.
void scale_point(GeoPoint& point, double factor);
registry.register_function<GeoPoint, void, double>(
    "com.example.GeoPoint.v1", "scale", "scale_point", "Scale coordinates", &scale_point);

// Free query function that accepts const T&.
double distance_from_origin(const GeoPoint& point);
registry.register_query_function<GeoPoint, double>(
    "com.example.GeoPoint.v1", "distance", "distance_from_origin",
    "Compute Euclidean distance", &distance_from_origin);

// Static function: no object handle is needed. Keep it pure/read-only.
registry.register_static_method<double, double>(
    "com.example.Motor.v1", "clamp_target", "clamp_target",
    "Clamp a target RPM", &Motor::clamp_target);
```

The helper templates support up to 32 positional arguments. Arguments are passed as a CRISP `Array`; use `[]` for no arguments. Argument and return codecs are determined from the registered C++ types. Non-void results are returned as typed `crisp::Value` data; they are not stored in the object's fields unless the method itself changes state.

### Overloaded methods and operators

Give each overload a stable unique ID. The C++ example uses `set_target_int` and `set_target_float` for two C++ overloads named `set_target`:

```cpp
registry.register_member_method<Motor, void, int>(
    schema, "set_target_int", "set_target", "Set using integer RPM",
    static_cast<void (Motor::*)(int)>(&Motor::set_target));

registry.register_member_method<Motor, void, double>(
    schema, "set_target_float", "set_target", "Set using floating RPM",
    static_cast<void (Motor::*)(double)>(&Motor::set_target));
```

Operators are ordinary registered callables with descriptive IDs. The example registers `GeoPoint::operator+` as `operator_add`; the returned `GeoPoint` is encoded and decoded like any other return value.

For custom dispatch, validation, or a function signature not covered by the adapters, use the lower-level `register_method(schema, id, descriptor, handler)` interface. The handler receives a detached portable state plus an argument `Value` and returns a `CustomInvocation` describing the next state, result, and whether state changes. Only trusted server code can be registered.

## 5. Constructor functions

A normal C++ constructor can be registered directly:

```cpp
registry.register_constructor<Motor, std::string, double, double>(
    schema, "motor_create", "Construct Motor(name, rpm, limit)");
```

For private constructors, builder patterns, defaults, or additional validation, register a factory:

```cpp
registry.register_constructor_factory<Motor, std::string, double, double>(
    schema, "motor_factory", "Create a validated Motor",
    [](std::string name, double rpm, double limit) {
        if (name.empty()) throw std::invalid_argument("name required");
        return Motor(std::move(name), rpm, limit);
    });
```

React and the C++ SDK discover constructor IDs and positional argument types from `DescribeCustomSchema`, then send a `ConstructCustom` request. The resulting portable state is stored under a normal generation-checked handle.

## 6. Use the C++ SDK as a typed proxy

```cpp
crisp::CrispClient client("127.0.0.1", 9080);
Motor initial("pump", 100.0, 2500.0);
const auto created = client.create_object("pump", initial);
if (created.status != crisp::wire::Status::Ok) throw std::runtime_error("create failed");

auto motor = crisp::RemoteObject<Motor>::open(client, created.handle);
if (!motor) throw std::runtime_error("open failed");

// A query returns a native double and does not advance the object revision.
const auto watts = motor->call<double>("power_estimate");

// A mutator can return a native value and refreshes the proxy snapshot atomically.
const auto new_rpm = motor->call<double>("accelerate_report", 50.0);

// Void mutator: inspect the mutation status and updated local projection.
const auto status = motor->invoke_v2("stop");
if (status.status != crisp::wire::Status::Ok) throw std::runtime_error("stop failed");
```

`RemoteObject<T>` contains a **local decoded snapshot**, not a live C++ reference into the server. The server remains authoritative. `call<R>()` is a convenience for registered non-void functions; use `invoke_v2()` or `CrispClient::invoke_custom_method_v2()` when you need the complete status receipt or a `void` result. Use `refresh()` after updates performed by other clients.

## 7. Inheritance, templates and polymorphism

`CRISP_DEFINE_DERIVED_STRUCT` flattens the explicitly listed derived fields together with fields encoded by the base codec. `CustomTypeInfo::base_schema` exposes the declared base schema to clients. Register the base descriptor before the derived descriptor.

This is **schema inheritance**, not C++ ABI inheritance across processes. Virtual tables, RTTI, dynamic dispatch, and base-class executable methods are not serialized or inherited automatically. A derived schema must explicitly register the methods that it exposes (which may be wrappers around base-class methods). For polymorphic hierarchies, use an explicit discriminated schema/tag and one codec per supported concrete type.

Generic codecs are provided for `std::vector<T>`, `std::array<T,N>`, `std::optional<T>`, `std::map<std::string,T>`, enums, and nested types with a codec. For a template such as `Matrix<T,Rows,Cols>`, provide a `Codec<Matrix<...>>` for the concrete specialization(s) that your application supports. CRISP does not parse C++ headers or perform automatic compile-time reflection over arbitrary classes/templates.

## 8. Schema versioning and migrations

Use versioned, stable schema IDs such as `com.example.Motor.v1` and `com.example.Motor.v2`. The descriptor `version` is metadata; CRISP never guesses how to rename, drop, or reinterpret a field. Register an explicit, deterministic migration:

```cpp
registry.register_migration("com.example.Motor.v1", "com.example.Motor.v2",
    [](const crisp::Value& old_value) {
        // Validate/read old fields, construct the new custom value, and supply
        // explicit defaults for any new fields. Never silently discard data.
        return crisp::Value::custom("com.example.Motor.v2", {
            /* destination fields */
        });
    });
```

Both source and target descriptors must be registered first. `DescribeCustomSchema` advertises direct migration targets. `MigrateCustom` runs the registered converter, validates the destination against its target descriptor, then commits the replacement only if the object's expected revision is still current. Migration is an explicit operation; there is no automatic multi-hop migration or implicit conversion chain. A migration callback is trusted server code and should be deterministic and side-effect-free.

## 9. Object lifetime and what is actually persistent

CRISP persists the **portable state value and its handle/revision**, not a permanently resident instance at a stable memory address. When a registered member method runs, CRISP decodes the stored state into a temporary C++ value, calls the registered method, encodes the resulting state and return value, commits the state if its revision is still current, and then destroys the temporary value. Constructors/factories similarly produce a value that is encoded into the store; destructors for those temporaries run normally.

Consequences:

- Constructors, destructors, and method bodies may execute more often than in a single-process object model. Keep them deterministic and avoid external side effects in decode/encode.
- Do not store raw pointers, references, mutex ownership, file descriptors, sockets, GPU contexts, or other process-local resources inside the portable `Codec<T>` state.
- For long-lived external resources, store a stable resource key in the CRISP object and manage the actual resource separately in an application-owned server resource manager with explicit create/close/recovery rules. That resource manager is not provided by the base 0.5 release.
- References and pointer return values are not transported as addresses. Return a value or an explicit CRISP handle instead.

## 10. Validation and security boundary

The server enforces value complexity limits, registered field descriptors, read-only fields, method arity/type conversion, object revision checks, tenant ownership, and read-only credentials. The method implementation itself is trusted C++ code compiled into the server. It is not sandboxed. A method marked as query/static is expected not to mutate the object or external state; the registration contract cannot prove purity of arbitrary C++ code.

A `Codec<T>` is a security boundary: validate all required fields, ranges, enum values, and class invariants when decoding. Mutating methods should validate all arguments before committing changes and should avoid irreversible external side effects because a concurrent revision change can cause their candidate state to be rejected.

The base SDK uses plain HTTP and does not provide TLS termination. Do not expose it directly to an untrusted network; use a trusted TLS gateway, strong identity, origin allowlists, and tenant-specific credentials. See `SECURITY.md` and `OPERATIONS.md`.

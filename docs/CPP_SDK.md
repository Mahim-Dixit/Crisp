# CRISP C++ application SDK — 0.5.0

The `crisp_client` library lets native C++ programs edit the same C++-owned object space as the React browser client. The SDK is a remote client, not a pointer bridge: it sends the CRISP binary protocol over ordinary HTTP request/response and receives portable `crisp::Value` projections. It does not create a second authoritative store and does not use WebSocket.

## Build

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
```

CMake produces:

- `crisp_core` — value model, protocol, numeric and typed stores;
- `crisp_client` — native HTTP/binary client SDK;
- `crisp_server` — C++ server;
- `crisp_cpp_editor` — legacy numeric editor example;
- `crisp_typed_editor` — typed object example;
- `crisp_custom_object_demo` — struct/class codec, member-method and free-function integration example;
- `crisp_tests` — native test executable when `CRISP_BUILD_TESTS=ON`.

## Typed object model

`crisp::Value` supports `Null`, `Boolean`, `Int64`, `UInt64`, `Float64`, `String`, `Bytes`, `Array`, `Record`, `Matrix`, `Tensor`, `Graph`, and `Custom`. Factories are declared in `server/include/crisp/value.hpp`.

```cpp
#include "crisp/client.hpp"
#include <utility>

int main() {
    crisp::CrispClient client("127.0.0.1", 9080);

    auto asset = crisp::Value::custom("example.Device", {
        {"name", crisp::Value::string("pump-01")},
        {"active", crisp::Value::boolean_value(true)},
        {"counter", crisp::Value::uint64(9007199254740993ull)},
        {"limits", crisp::Value::record({
            {"minimum", crisp::Value::float64(0.0)},
            {"maximum", crisp::Value::float64(100.0)}
        })},
        {"samples", crisp::Value::array({
            crisp::Value::float64(1.25), crisp::Value::float64(2.5)
        })},
        {"identity", crisp::Value::matrix(2, 2, {1.0, 0.0, 0.0, 1.0})},
        {"cube", crisp::Value::tensor({2, 2, 2}, {0, 1, 2, 3, 4, 5, 6, 7})}
    });

    const auto created = client.create_value("pump", std::move(asset));
    if (created.status != crisp::wire::Status::Ok) return 1;

    const auto current = client.read_value(created.handle);
    if (current.status != crisp::wire::Status::Ok) return 2;

    const auto new_speed = crisp::Value::float64(42.5);
    const auto changed = client.mutate_value(
        current.object.handle,
        current.object.revision,
        {crisp::PathSegment::key_segment("speed")},
        crisp::PathMutation::Set,
        &new_speed
    );
    return changed.status == crisp::wire::Status::Ok ? 0 : 3;
}
```

The example above demonstrates the value constructors and typed mutation API. The `speed` field must already exist for `Set`; `Append` targets an existing array; `Erase` removes an existing record field or array element. An empty path for `Set` replaces the complete root value.

## Native application-defined types

Include `crisp/custom.hpp` and define `Codec<T>` for each application type. `CRISP_DEFINE_STRUCT` and `CRISP_MEMBER` generate a codec for a default-constructible, assignable public-data struct. For a class with private fields, manually specialize `Codec<T>` and serialize through explicit accessors/constructors; see `examples/custom_types/custom_types.hpp`.

Generic codecs are provided for enums (underlying integer representation), vectors, arrays, optionals, string-keyed maps, and nested types that have a codec. `create_object<T>(label, object)` converts the object to a portable custom `Value` and sends it to the server. `decode_object<T>(handle)` reads and reconstructs it. The client must compile the same compatible codec/schema definition as the server.

The server must register the schema before it can enforce its field descriptors or expose executable methods. Add a call to your registration function in the server startup path before constructing/running `HttpServer`. Example registration is in `examples/custom_types/custom_types.cpp`.

```cpp
crisp::CustomTypeRegistry registry;
registry.register_type({"com.example.Point.v1", 1, "3D point",
    {{"x", "float64", true}, {"y", "float64", true}, {"z", "float64", true}}});
registry.register_member_method<Point, double, double, double>(
    "com.example.Point.v1", "translate", "Move point", &Point::translate);
registry.register_function<Point, double>(
    "com.example.Point.v1", "scale", "Scale point", &scale_point);
```

These helpers register `void` mutators. Their method argument payload is a CRISP Array in positional order; a zero-argument method uses an empty array. For custom argument rules, register a low-level `Method` handler that receives portable state and arguments and returns the replacement custom value.

```cpp
crisp::CrispClient client("127.0.0.1", 9080);
MyClass value(/* constructor args */);
auto created = client.create_object("instance", value);
auto remote = crisp::RemoteObject<MyClass>::open(client, created.handle);
if (remote) {
    auto result = remote->invoke("recalculate", crisp::Value::array({
        crisp::to_value(0.25), crisp::to_value(std::uint32_t{8})
    }));
    if (result.status == crisp::wire::Status::Ok) {
        const MyClass& local_snapshot = remote->get();
    }
}
```

`RemoteObject<T>::get()` is a local decoded snapshot, not a pointer or live reference into the server. `RemoteObject<T>::invoke()` updates its snapshot from the committed projection returned by the server. Call `refresh()` after unrelated external changes. `CrispClient::invoke_custom_method()` returns a `CustomMethodResult` containing both the mutation receipt and optional committed `TypedObjectView`. For a full guide, limitations, constructor factories, overloads, static/query functions, operator registration, inheritance metadata, schema migrations, lifecycle semantics and security requirements, see [CUSTOM_TYPES.md](CUSTOM_TYPES.md).

## SDK operations

```cpp
CrispClient client(host, port, bearer_token, timeout_ms);

TypedMutationResult create_value(label, value, transaction_id = 0);
CustomSchemaDescriptor describe_custom_schema(schema);
TypedMutationResult construct_custom_object(label, schema, constructor_id, args, transaction_id = 0);
CustomMethodResult invoke_custom_method_v2(handle, expected_revision, method_id, args, transaction_id = 0);
Value invoke_custom_static(schema, method_id, args);
TypedMutationResult migrate_custom_object(handle, expected_revision, target_schema, transaction_id = 0);
TypedReadResult read_value(handle);
TypedMutationResult mutate_value(handle, expected_revision, path, operation,
                                 replacement = nullptr, transaction_id = 0);
TypedMutationResult destroy_value(handle, expected_revision, transaction_id = 0);
TypedChangesResult read_typed_changes(after_sequence, limit = 256);
TypedSnapshotResult read_typed_snapshot(cursor = 0, limit = 250,
                                        snapshot_sequence = UINT64_MAX);
bool compact_typed_store();
```

`transaction_id == 0` causes the SDK to generate a client-local transaction ID. For application-managed retries after an uncertain response, retain the exact non-zero transaction ID and replay the identical operation bytes. Never reuse a transaction ID for different content.

`compact_typed_store()` is an administrative operation restricted to the `default` tenant. A false return indicates compaction did not complete; treat it as an operational failure and inspect logs, filesystem permissions, and available disk space.

## Path examples

```cpp
using crisp::PathSegment;
using crisp::PathMutation;

// Set an existing record field: settings.speed = 55.0
crisp::Value speed = crisp::Value::float64(55.0);
client.mutate_value(handle, revision,
    {PathSegment::key_segment("settings"), PathSegment::key_segment("speed")},
    PathMutation::Set, &speed);

// Append to samples array
crisp::Value sample = crisp::Value::float64(4.5);
client.mutate_value(handle, revision,
    {PathSegment::key_segment("samples")}, PathMutation::Append, &sample);

// Erase array element samples[0]
client.mutate_value(handle, revision,
    {PathSegment::key_segment("samples"), PathSegment::index_segment(0)},
    PathMutation::Erase);
```

## Concurrency and conflict handling

Typed objects use whole-object revision compare-and-set. Read the current object and include `object.revision` in a mutation. If another React or C++ client commits first, the stale mutation returns `wire::Status::Conflict`. Re-read the current value and resolve the application intent; do not blindly update the expected revision and replay the old replacement because that would turn a deliberate conflict into an overwrite.

The server serializes typed store access with one mutex in this release. It assigns a single global commit sequence and writes the durable journal before making a successful change visible. Different clients see each other's changes through `read_typed_changes()` or `read_typed_snapshot()`.

The change feed is bounded. If `read_typed_changes()` returns `ResyncRequired`, load a new snapshot. A multi-page typed snapshot must use the sequence from its first page. If any store write happens between pages, the server returns `ResyncRequired`; restart the snapshot from page zero.

Transactions are idempotent only within the retained cache/checkpoint window. Once an ID is evicted, an ancient retry is no longer guaranteed to resolve to its original result. Applications should not retry old transactions after that window.

## Example command-line editor

```bash
# Create a sample nested custom value and print its handle.
./build/crisp_typed_editor 127.0.0.1 9080 demo

# Read it.
./build/crisp_typed_editor 127.0.0.1 9080 read HANDLE

# Set/append/erase a top-level field (CLI scalar parser accepts null, Boolean,
# finite floating-point values, or otherwise treats the argument as a string).
./build/crisp_typed_editor 127.0.0.1 9080 set HANDLE name replacement
./build/crisp_typed_editor 127.0.0.1 9080 append HANDLE samples 3.5
./build/crisp_typed_editor 127.0.0.1 9080 erase HANDLE obsoleteField
./build/crisp_typed_editor 127.0.0.1 9080 delete HANDLE
```

The CLI is intentionally a simple example; use the C++ SDK to construct nested records, matrices, tensors, byte arrays, and precise 64-bit values.

## Authentication and transport

The SDK accepts the bearer token as the third constructor argument. The example executable reads `CRISP_API_TOKEN` from its process environment. Configure a token from `CRISP_API_TOKEN` for the default tenant or from a tenant entry in `CRISP_TENANT_TOKENS` / `CRISP_READONLY_TENANT_TOKENS`.

The SDK currently supports IPv4 host/port and plain HTTP. It does not implement TLS. Connect over loopback or a trusted private network, or place a trusted TLS-terminating gateway in front of the service. Do not ship a tenant-wide token in browser assets. See [SECURITY.md](SECURITY.md).


### Typed change-feed pagination

`read_typed_changes(after, limit)` returns `latest_sequence`, `oldest_sequence`, `changes`, and `next_sequence`. Use `next_sequence` for the next request. If the page is full, it is the sequence of the last returned tenant-visible change; otherwise it advances to the global latest sequence. This prevents a tenant-filtered page from skipping events belonging to that tenant when other tenants also generate changes.

# CRISP — shared C++ object runtime with React and native C++ editors

**Release:** 0.5.0  
**Core:** C++20  
**Browser client:** React + TypeScript  
**Native client:** C++ SDK  
**Transport:** HTTP/1.1 request/response carrying the CRISP binary protocol  
**WebSocket:** Not used  
**Persistence:** CRC-protected write-ahead journal plus typed-store checkpoints

CRISP provides one C++-owned object space that can be edited by a browser React client and independent native C++ applications. Both clients submit the same typed operations to the same server process. The server validates the operation, serializes commits, persists successful mutations, and exposes bounded projections and change records.

React and native C++ applications are equal editing clients. They do not hold pointers into the server process; they hold opaque handles and portable values. The C++ server is the single commit authority, which prevents two independent copies from silently drifting apart.

## Release 0.5.0 highlights

- General recursive value model: null, Boolean, signed/unsigned 64-bit integer, Float64, UTF-8 string, bytes, arrays, records, matrices, tensors, graphs, and schema-tagged custom records.
- Application-defined C++ `struct` and `class` support through explicit `Codec<T>` adapters, including nested custom types, containers, optional fields, and enums.
- Path-based `Set`, `Append`, and `Erase` operations, including nested record keys and array indexes.
- Cross-client mutation through the React client and `crisp::CrispClient` C++ SDK.
- Typed registration for constructors/factories, overloaded member methods, non-void mutators, const query methods, static methods, free functions, and operator adapters.
- Method catalogues include stable overload IDs, typed positional argument descriptions, return types, mutability, constructors, schema fields, inheritance metadata, and migration targets.
- C++ `RemoteObject<T>::call<R>()` decodes return values into native C++ result types; React can discover, invoke, and display the same registered callables.
- Explicit schema migration functions convert old schema-tagged objects to registered target schemas under revision checking.
- Registered custom handlers execute outside the vault mutex against detached snapshots; revision is checked again before commit.
- Whole-object revision compare-and-set for typed objects. A stale edit is rejected rather than silently rebased.
- Tenant-scoped handles, write and read-only bearer credentials, bounded encoded-storage budgets, and strict input limits.
- Durable typed-object journal, checksum-verified checkpoint, restart replay, torn-tail recovery, and explicit compaction.
- Stable paged snapshots: if the store changes during a multi-page snapshot, the client receives `ResyncRequired` and starts again.
- Safe tenant-filtered change pagination: full pages resume from the last returned event, avoiding skipped events when other tenants are active.
- Browser-side binary codec and JSON editor markers that preserve large integers, bytes, matrices, tensors, graph values, and custom schema tags.
- Explicit object construction from the React interface, schema descriptor inspection, static/query invocation, return-value viewing, and registered migration actions.
- Dependency-free C++/Python cross-client smoke test and browser codec test.

## Repository layout

```text
crisp/
├── CMakeLists.txt
├── server/
│   ├── include/crisp/       # Public engine, protocol, and C++ SDK headers
│   ├── src/                 # C++ engine, journal, HTTP listener, SDK
│   └── tests/               # Native unit and failure-mode tests
├── examples/
│   ├── cpp_editor/          # Legacy numeric editor example
│   ├── typed_editor/        # General typed-value C++ editor example
│   └── custom_types/        # Struct/class codecs and registered methods
├── web/
│   ├── src/crisp/           # Browser codec, client, and value conversion
│   ├── scripts/             # Dependency-light browser codec verification
│   └── src/                 # React control surface
├── scripts/                 # Cross-runtime and integration tests
├── docs/                    # Architecture, protocol, custom types, fuzzing, security, operations, reports
├── docker/                  # Container and reverse-proxy configuration
└── docker-compose.yml        # Local-only demonstration profile
```

## Quick start — Linux

Prerequisites: CMake 3.20+, a C++20 compiler, Python 3.10+ for the integration test, Node.js 22+ and npm for the React interface.

```bash
# Build the C++ server, SDK, examples, and tests
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
# CTest includes the custom struct/class/function live HTTP integration test.
python3 scripts/typed_smoke_test.py --server ./build/crisp_server --typed-editor ./build/crisp_typed_editor

# Start the C++ server from the repository root
./build/crisp_server

# In a second terminal, install and run React
cd web
npm ci
npm run test:codec
npm run build
npm run dev
```

Open `http://127.0.0.1:5173`. The server listens on `127.0.0.1:9080` by default. For local development only, a loopback server can run without authentication. The React client calls `/health` and sends frames to `/crisp/v1`.

## Edit the same typed object from C++

The C++ client SDK and React client use the same server-owned typed object store. A C++ program does not create a local shadow copy of the object space.

```cpp
#include "crisp/client.hpp"

int main() {
    crisp::CrispClient client("127.0.0.1", 9080);

    auto value = crisp::Value::record({
        {"name", crisp::Value::string("motor-01")},
        {"speed", crisp::Value::float64(25.0)},
        {"active", crisp::Value::boolean_value(true)},
        {"samples", crisp::Value::array({
            crisp::Value::float64(1.0), crisp::Value::float64(2.0)
        })}
    });

    const auto created = client.create_value("motor", std::move(value));
    if (created.status != crisp::wire::Status::Ok) return 1;

    const auto current = client.read_value(created.handle);
    if (current.status != crisp::wire::Status::Ok) return 2;

    const crisp::Value replacement = crisp::Value::float64(42.5);
    const auto updated = client.mutate_value(
        current.object.handle,
        current.object.revision,
        {crisp::PathSegment::key_segment("speed")},
        crisp::PathMutation::Set,
        &replacement
    );
    return updated.status == crisp::wire::Status::Ok ? 0 : 3;
}
```

Build your application against `crisp_client` and include `server/include`. See [docs/CPP_SDK.md](docs/CPP_SDK.md) for full operations and error handling. The `crisp_typed_editor` executable is a runnable command-line example:

```bash
./build/crisp_typed_editor 127.0.0.1 9080 demo
./build/crisp_typed_editor 127.0.0.1 9080 read HANDLE
./build/crisp_typed_editor 127.0.0.1 9080 set HANDLE speed 42.5
```

For a server configured with bearer authentication, set `CRISP_API_TOKEN` in the native client process environment or pass the token to the `CrispClient` constructor. Never put a production shared token into browser JavaScript.

## Pass custom C++ structs, classes, methods, and functions

CRISP 0.5.0 stores application-defined C++ types through explicit `Codec<T>` adapters. Constructors/factories, member methods, const queries, static functions, free functions, overloads, operators, and explicit schema migration functions are registered in the trusted server. Both React and the native C++ SDK discover and invoke those registrations over the same CRISP protocol.

For a simple public-data struct:

```cpp
#include "crisp/custom.hpp"

struct Point { double x{}, y{}, z{}; };
CRISP_DEFINE_STRUCT(Point, "com.example.Point.v1",
    CRISP_MEMBER(Point, x), CRISP_MEMBER(Point, y), CRISP_MEMBER(Point, z));
```

For a class with private members, define a `crisp::Codec<MyClass>` specialization that serializes through public accessors and reconstructs through a valid constructor. Then register the schema and trusted server operations:

```cpp
registry.register_type({"com.example.Point.v1", 1, "3D point",
    {{"x", "float64", true}, {"y", "float64", true}, {"z", "float64", true}}});
registry.register_member_method<Point, double, double, double>(
    "com.example.Point.v1", "translate", "Move the point", &Point::translate);
registry.register_function<Point, double>(
    "com.example.Point.v1", "scale", "Scale the point", &scale_point);
```

C++ clients call `client.create_object("point", point)` and use `RemoteObject<Point>::open(...)` plus `invoke(...)`. React discovers methods for the selected schema and sends positional arguments as a CRISP array (for example `[1, 2, 3]`). See [Custom C++ types, classes, and functions](docs/CUSTOM_TYPES.md) for a complete working implementation.

**Executable code is not transmitted.** C++ methods/functions must be compiled into and registered by the trusted server application. CRISP transmits portable object state, a stable registered operation ID, and typed arguments. It never serializes raw pointers, vtables, `std::function` objects, or machine code. Registered `const` query methods and query free functions can return independent typed results without advancing the object's revision; mutating methods can also return a typed result alongside the committed object projection.

## Supported value families

| Value | Semantics |
|---|---|
| `null`, `boolean` | Scalar values |
| `int64`, `uint64` | Exact 64-bit integers; browser representation uses `bigint` |
| `float64` | Finite IEEE-754 double |
| `string` | Bounded, valid UTF-8 text without embedded NUL |
| `bytes` | Bounded opaque byte sequence |
| `array` | Ordered recursive values |
| `record` | Named recursive fields with unique keys |
| `matrix` | Rank-2 Float64 data with validated dimensions |
| `tensor` | Rank-1 to rank-16 Float64 data with validated dimensions |
| `graph` | Record-like value requiring `nodes` and `edges` array fields |
| `custom` | Record-like value with a required schema identifier |

Matrices and tensors currently store Float64 elements only. Graph validation guarantees the required `nodes` and `edges` arrays exist; it does not impose one universal node-ID or edge-reference convention. Custom schema identifiers are portable type tags. In 0.5.0, registered schemas additionally have server-side descriptors for field-count, field-name, and field-type validation. Unregistered custom values remain opaque and cannot invoke server methods.

In the React JSON editor, use explicit markers for values that ordinary JSON cannot represent exactly:

```json
{ "$type": "int64", "value": "9223372036854775807" }
{ "$type": "bytes", "data": [0, 1, 127, 255] }
{ "$type": "matrix", "shape": [2, 2], "data": [1, 0, 0, 1] }
{ "$type": "tensor", "shape": [2, 2, 2], "data": [0, 1, 2, 3, 4, 5, 6, 7] }
{ "$type": "graph", "nodes": [], "edges": [] }
{ "$type": "custom", "$schema": "example.Device", "fields": { "active": true } }
```

## Configuration

The server reads environment variables directly; it does not parse `.env`. Copy `.env.example` as a reference and export the values through your shell, process manager, or container runtime.

| Variable | Default | Description |
|---|---:|---|
| `CRISP_HOST` | `127.0.0.1` | IPv4 bind address. Any non-loopback bind requires configured authentication. |
| `CRISP_PORT` | `9080` | HTTP listener port |
| `CRISP_WORKERS` | `4` | Fixed worker count |
| `CRISP_QUEUE_CAPACITY` | `256` | Maximum queued accepted sockets |
| `CRISP_OBJECT_CAPACITY` | `100000` | Maximum object slots per store |
| `CRISP_CHANGE_CAPACITY` | `65536` | Retained in-memory change records |
| `CRISP_TRANSACTION_CAPACITY` | `100000` | Recent idempotency records retained |
| `CRISP_MAX_REQUEST_BYTES` | `1048600` | Maximum HTTP request body |
| `CRISP_TYPED_STORE_BYTES` | `536870912` | Global encoded typed-object storage budget |
| `CRISP_TENANT_STORE_BYTES` | `134217728` | Encoded typed-object budget per tenant; cannot exceed global budget |
| `CRISP_DATA_DIR` | `./data` | Directory containing numeric and typed journals/checkpoints |
| `CRISP_ALLOWED_ORIGINS` | localhost Vite origins | Exact comma-separated CORS origins |
| `CRISP_API_TOKEN` | empty | Read-write token for the `default` tenant; mainly local/service-to-service |
| `CRISP_TENANT_TOKENS` | empty | `tenant=token;other=token` read-write credentials |
| `CRISP_READONLY_TENANT_TOKENS` | empty | `tenant=token` read-only credentials |

Tokens must be 16–512 characters. Tenant identifiers are 1–64 ASCII letters, digits, `.`, `_`, or `-`. Duplicate bearer tokens are rejected. Configure distinct secrets per tenant and do not reuse credentials between read-write and read-only identities.

### Browser credential warning

`VITE_CRISP_API_TOKEN` is compiled into downloadable browser assets. It is acceptable only for a loopback-only development/demo environment. A public deployment must not distribute a tenant-wide CRISP token to every browser user. Put an identity-aware backend-for-frontend or trusted reverse proxy in front of CRISP and issue/forward principal-scoped credentials server-side. See [docs/SECURITY.md](docs/SECURITY.md).

## HTTP endpoints

- `GET /health` — authenticated process health check when credentials are enabled.
- `GET /metrics` — basic Prometheus-style process/store counters; restricted to a non-read-only `default` identity.
- `POST /crisp/v1` — one CRISP binary request frame per HTTP request.
- `OPTIONS /crisp/v1` — CORS preflight.

Each accepted connection serves one request and closes. Keep-alive and chunked transfer encoding are not supported. The listener applies header/body limits, a bounded accepted-socket queue, fixed workers, and socket I/O timeouts. HTTP is a browser-compatible transport only; CRISP defines its own operation and binary-value format. No WebSocket is used.

## Data consistency model

- C++ is the only commit authority.
- All successful mutations receive a monotonically increasing global sequence.
- Typed object writes carry an expected whole-object revision. Concurrent writes based on the same revision: one commits and later stale writes receive `Conflict`.
- Legacy numeric objects retain field-level compare-and-set stamps for compatibility.
- A successful transaction ID is idempotent while it remains in the bounded transaction cache/checkpoint. Reusing it with different content returns `TransactionReuse`.
- Change history is bounded. If a client falls behind the retained window, it must reload a snapshot.
- Paged typed snapshots abort with `ResyncRequired` if any store commit occurs between pages, avoiding a mixed-time snapshot.

## Persistence and compaction

Numeric objects use `crisp.wal`. General typed objects use `typed.wal` and `typed.wal.snapshot`. Journal records have checksums and sequence numbers. The typed checkpoint is written to a temporary file, flushed, atomically replaced, and directory-synchronized on POSIX before the WAL is truncated. Startup loads the checkpoint and replays later journal records. A torn final WAL record is discarded; a complete record with a checksum or sequence error causes startup to fail closed.

Compaction is an explicit administrative CRISP operation exposed by `CrispClient::compact_typed_store()`. It is currently restricted to the `default` tenant. See [docs/OPERATIONS.md](docs/OPERATIONS.md) before using it with valuable data.

## Run the verification suite

```bash
# Native unit tests
ctest --test-dir build --output-on-failure

# Cross-client test: C++ SDK and React-compatible binary operations
python3 scripts/typed_smoke_test.py \
  --server ./build/crisp_server \
  --typed-editor ./build/crisp_typed_editor

# Browser binary codec and JSON type-marker round-trips
cd web
npm ci
npm run test:codec
npm run build
```

`npm run test:codec` uses the pinned TypeScript dependency to transpile/syntax-check application modules and exercises all typed binary/JSON representations. It is not a substitute for `npm run build`, which runs TypeScript's full type checker and Vite's production bundler.

For a sanitizer build:

```bash
cmake -S . -B build-asan -DCMAKE_BUILD_TYPE=Debug \
  -DCMAKE_CXX_FLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer" \
  -DCMAKE_EXE_LINKER_FLAGS="-fsanitize=address,undefined"
cmake --build build-asan --parallel
ctest --test-dir build-asan --output-on-failure
```

## Container demo

The Compose profile is deliberately local-only. It binds published ports to `127.0.0.1`, uses one shared development token embedded in the browser bundle, and places the C++ service on a private container network. Configure a strong `CRISP_API_TOKEN` in `.env`, then run `docker compose up --build`. Do not change the port bindings or expose this profile publicly.

## Production readiness statement

CRISP 0.5.0 is a tested C++ engineering prototype with generalized typed values, explicit custom C++ codecs, registered constructors, method calls and query results, explicit schema migrations, and shared React/native editing. It is **not security-certified or ready to expose directly to the public Internet**. The listener is plain HTTP, bearer credentials are static configuration, typed authorization is tenant-level rather than per-object/per-field, custom executable methods must be compiled into the trusted server, and the journal assumes exactly one server process owns a data directory. The 2026-12-30 main CI matrix passed Linux native tests, frontend codec/type-check/production build, ASan/UBSan, Windows/MSVC Release build and CTest, and Docker/Compose image builds. The reliability suite includes deterministic malformed-input, concurrent CAS and clean-stop backup/restore regression tests. A bounded Clang libFuzzer smoke campaign is added in the current verification PR; it is not a substitute for sustained fuzz campaigns. Identity integration, TLS ingress, per-principal rate limits, audit retention, HTTP load/soak testing, independent-host restore drills, external security review, HA/replication and multi-hop automatic migration chains remain verification gates. These CI results are not a security certification or proof of production readiness.

See [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md), [docs/PROTOCOL.md](docs/PROTOCOL.md), [docs/FUZZING.md](docs/FUZZING.md), [docs/SECURITY.md](docs/SECURITY.md), [docs/OPERATIONS.md](docs/OPERATIONS.md), and [docs/BUILD_REPORT.md](docs/BUILD_REPORT.md).

## Open-source project

CRISP is distributed under the **MIT License**; see [`LICENSE`](LICENSE).
Contributions are governed by [`CONTRIBUTING.md`](CONTRIBUTING.md) and the
[`Code of Conduct`](CODE_OF_CONDUCT.md). Security reports must follow
[`SECURITY.md`](SECURITY.md), not public issue reporting. See [`SUPPORT.md`](SUPPORT.md)
for support routes and [`docs/RELEASING.md`](docs/RELEASING.md) for the release process.

Before using CRISP with valuable or public-facing data, read the security and
operations documents. The current release is an actively developed project,
not a production certification or a guarantee of support for every platform.

## Repository topics

Suggested GitHub topics: `cpp`, `cplusplus`, `react`, `typescript`, `object-store`,
`binary-protocol`, `http`, `shared-state`, `remote-objects`, `cpp-server`.

## Publish your own GitHub remote

The source tree is a local Git repository when obtained from the Git bundle
provided with this release. To publish it, create an empty public GitHub
repository and follow [`docs/GITHUB_PUBLISHING.md`](docs/GITHUB_PUBLISHING.md).
The project is not automatically uploaded to any user's account.

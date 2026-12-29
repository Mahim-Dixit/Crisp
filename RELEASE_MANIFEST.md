# CRISP 0.5.0 release manifest

Release date: 2026-12-29

## Purpose

CRISP is a C++20 server-owned typed object runtime with React and native C++ editing clients. It uses a custom binary protocol over HTTP request/response and does not use WebSocket.

## Custom application types and behavior

- `crisp::Codec<T>` supports explicit codecs for application `struct` and `class` types.
- `CRISP_DEFINE_STRUCT` and `CRISP_MEMBER` adapt simple public-data structs.
- Explicit `Codec<T>` specializations support private class state and constructor-based reconstruction.
- Generic adapters cover supported containers, optionals and enums; template specializations must be explicitly instantiated for each concrete type.
- Registered constructors and application factories create typed objects.
- `register_member_method` supports void and non-void member methods.
- `register_const_method` exposes query methods returning typed values without changing object revision.
- `register_function` and `register_query_function` expose trusted free functions that respectively mutate an object or read it.
- `register_static_method` exposes schema-scoped static calls, which are expected to be pure/read-only by contract.
- Overloads use stable distinct method IDs; operators can be exposed as ordinary registered methods.
- Schema metadata includes field descriptors, mutability, version and optional base schema.
- Explicit application-defined schema migrations are revision-checked and durable. Replaying a migration transaction ID returns the original receipt without creating another revision.
- Executable methods are compiled into and registered by the trusted C++ server; code, pointers, vtables and machine layouts are never transmitted to clients.

## Verification recorded for this source tree

- C++ Debug build and CTest: 3/3 passed.
- C++ optimized Release build and CTest: 3/3 passed.
- AddressSanitizer + UndefinedBehaviorSanitizer build and CTest: 3/3 passed.
- Live custom-struct/class HTTP integration, constructor/factory, member/free/static/query methods and typed return values: passed.
- Explicit schema migration and idempotent retry: passed.
- Cross-client mutation, revision conflict, tenant isolation, read-only authorization, cursor pagination and restart recovery tests: passed.
- Browser binary codec/protocol and TypeScript/TSX syntax/transpile test: passed using global TypeScript 5.8.3.

## Known unverified items

- Full npm dependency installation, actual React/Vite semantic type-check and Vite production build (package registry resolution timed out; no lockfile is included).
- Docker image/Compose build, Windows/MSVC build, public TLS deployment, production identity integration, load/soak tests, broad fuzzing, backup/restore on an independent host and external security audit.

CRISP 0.5.0 is a tested engineering prototype, not a security-certified public-Internet service. See `docs/BUILD_REPORT.md`, `docs/SECURITY.md`, `docs/OPERATIONS.md` and `README.md` for limitations.

## 0.5.0 additions

- Registered constructors and custom constructor factories.
- Non-void member results, const query methods, static functions, mutable/query free functions, overloaded method IDs and operator adapters.
- Typed C++ `RemoteObject<T>::call<R>()` and richer React method catalogue/invocation UI.
- Full schema descriptor metadata and explicit schema migration targets/operations.
- Idempotent durable migration retry behavior.
- Three-target CTest suite including live integration and browser codec tests.

## Object model boundary

The project serializes portable state values, not C++ ABI object instances, pointer graphs, virtual tables, function pointers or executable code. Registered behavior executes in the trusted server as temporary decoded C++ values. Methods marked as queries/static are expected to be pure by application contract; arbitrary code purity is not sandbox-enforced. Schema inheritance and template support require explicit codecs/registrations; no general C++ reflection is claimed.

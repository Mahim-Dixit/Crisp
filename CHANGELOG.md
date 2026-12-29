# Changelog

## 0.5.0 — Typed custom callables, factories, schema descriptors and migration

- Added registered non-void member mutators and separately returned typed values.
- Added const member queries, query free functions, static functions, stable overload IDs, and operator adapters.
- Added typed constructor registration plus custom constructor factories for validated/private/builder construction.
- Added expanded `DescribeCustomSchema` metadata: fields, read-only flags, schema version, description, base schema, methods, constructors, and migration targets.
- Added explicit application-registered schema migrations; the server validates the destination schema and commits under object revision checking.
- Added C++ `RemoteObject<T>::call<R>()` and `invoke_v2()` helpers.
- Added React schema inspection, constructors, stable method invocation, static/query calls, typed return-value display, and migration selection.
- Added browser protocol tests for descriptor, constructor, method-return, static-call, and migration frames.
- Added examples/tests for a class with private state, struct, constructor factory, derived schema metadata, overloaded methods, operator return, and GeoPoint-to-NamedGeoPoint migration.
- Documented the portable-state boundary: CRISP stores encoded state, not persistent C++ addresses/instances; each method invocation materializes a temporary typed object.
- Retained binary protocol version 1 and previous kinds; added operation kinds 16–20 for V2 methods, static calls, construction, schema description, and migration.

## 0.4.0 — Application-defined C++ types and registered behavior

- Added explicit `crisp::Codec<T>` adapters for custom structs and classes, including public-member macro support and manual codecs for encapsulated/private class state.
- Added generic codecs for enums, vectors, fixed arrays, optionals, string-keyed maps, and nested registered custom values.
- Added a custom type registry with schema versions, field descriptors, primitive/container field validation, and read-only field enforcement for generic path edits.
- Added server-registered C++ member-method and free-function adapters with typed positional argument arrays.
- Added `RemoteObject<T>` and C++ `create_object<T>` / `decode_object<T>` helpers.
- Added React custom-method discovery and invocation UI; results refresh the committed typed projection.
- Custom handlers now execute against detached snapshots outside the vault mutex; a second revision check rejects stale results before journaling and commit.
- Added working `GeoPoint` struct, `Motor` private-state class, member-method, and free-function examples.
- Added tests for struct/class/enum codecs, method idempotency and WAL replay, read-only fields, optimistic revision conflicts, and proving concurrent store writes are not blocked by a long-running handler.
- Documented the executable-code boundary: methods are trusted server-registered code; only portable state and arguments cross the network.

## 0.3.0 — Generalized typed object space and hardened shared editing

- Added a recursive portable value model: null, Boolean, signed/unsigned 64-bit integers, Float64, UTF-8 string, bytes, array, record, matrix, tensor, graph, and schema-tagged custom record.
- Added path-based `Set`, `Append`, and `Erase` operations shared by React and the C++ SDK.
- Added tenant-scoped typed handles, read-write/read-only bearer credentials, strict token validation, and per-tenant/global encoded-storage budgets.
- Added strict UTF-8, recursive depth/node, collection, byte, shape, path, and graph-container validation.
- Made typed path mutation strongly exception-safe and added snapshot invalidation when the store changes between pages.
- Strengthened journal commit staging, added typed checkpoint/compaction, startup replay, checksum/sequence validation, semantic checkpoint validation, and torn-tail recovery.
- Added safe change-feed continuation cursors for tenant-filtered full pages, preventing cross-tenant activity from causing skipped updates.
- Added a React JSON editor with explicit markers for exact 64-bit integers, byte arrays, matrices, tensors, graphs, and custom values.
- Added a typed C++ editor example, cross-tenant/authentication integration test, and dependency-light TypeScript codec test.
- Retained CRISP wire protocol v1 and legacy numeric operations for compatibility; typed operations are kinds 7–13.
- Documented remaining deployment gates and clarified that static browser tokens are development-only.

## 0.2.0 — Bidirectional numeric editing

- Added `crisp::CrispClient`, a native C++ application SDK for the shared CRISP server.
- Added a C++ command-line editor and exposed numeric field editing in React.
- Added cross-client tests for shared reads/writes, stale-write conflicts, and journal recovery.

## 0.1.0 — Initial object runtime

- Added the C++ Object Vault, generation-checked handles, binary operations, projections, change retrieval, and an append-only journal.
- Added the React control surface and HTTP server.

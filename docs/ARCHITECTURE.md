# CRISP 0.5.0 architecture

## Purpose

CRISP is a C++-owned object runtime edited by multiple kinds of clients. The React browser UI and native C++ applications are peers at the operation boundary. Neither client owns the authoritative object state. They submit typed operations to one C++ process and retrieve projections/change records from that process.

The C++ service is the single commit authority. It serializes mutations, checks authorization and revision preconditions, journals successful changes, and then publishes the committed state to subsequent reads. This is bidirectional editing without sharing raw pointers or sharing an ABI-dependent C++ object layout.

## Non-negotiable invariants

1. The C++ server is the only authority for mutable state.
2. React and native C++ clients use the same CRISP binary contract.
3. No raw C++ pointer, vtable, STL container, allocator address, destructor, or compiler ABI crosses the process boundary.
4. Every mutation is bounded, typed, validated, and revision-checked before commit.
5. Successful typed mutations are durably journaled before becoming visible in memory.
6. A failed path mutation leaves the original value unchanged.
7. Tenant checks apply at every typed object read and mutation.
8. A stale typed revision is rejected. The engine does not silently merge or rebase it.
9. Clients only advance their change cursors using committed sequence records; history gaps require resynchronization.
10. No WebSocket, Web Worker message bus, shared-memory ring, or network push channel is part of this release.

## Topology

```text
                    one logical object space

  React browser                              Native C++ application
  ┌──────────────────────┐                  ┌──────────────────────┐
  │ CRISP TS client      │                  │ crisp::CrispClient   │
  │ binary codec         │                  │ binary codec         │
  │ local projections    │                  │ local projections    │
  └──────────┬───────────┘                  └──────────┬───────────┘
             │ HTTP POST /crisp/v1                    │ HTTP POST /crisp/v1
             └─────────────────┬──────────────────────┘
                               ▼
                    ┌──────────────────────┐
                    │ C++ HTTP adapter     │
                    │ auth / bounds / CORS │
                    │ bounded socket queue │
                    └──────────┬───────────┘
                               ▼
                    ┌──────────────────────┐
                    │ CRISP operation gate │
                    │ decode / validate    │
                    │ revision / tenant    │
                    └──────────┬───────────┘
                               ▼
                    ┌──────────────────────┐
                    │ Typed Object Vault   │
                    │ one mutex / commit   │
                    │ tenant-scoped slots  │
                    └──────────┬───────────┘
                               ▼
                    ┌──────────────────────┐
                    │ typed.wal + snapshot │
                    │ durable commit log   │
                    └──────────────────────┘
```

HTTP is the browser-compatible delivery mechanism. CRISP defines its own request kinds, value tags, validation rules, handles, revisions, transaction IDs, and change semantics. The C++ SDK uses the same ordinary HTTP endpoint; it is not a separate local store.

## Data model

### Portable recursive values

`crisp::Value` is a tagged, recursively composed portable value. It contains owned values only and has no raw pointers.

| Tag | Data | Validation |
|---|---|---|
| Null | no payload | — |
| Boolean | one byte | exactly 0 or 1 |
| Int64 | signed 64-bit | exact range |
| UInt64 | unsigned 64-bit | exact range |
| Float64 | IEEE-754 double | finite only |
| String | UTF-8 bytes | ≤ 64 KiB; no embedded NUL |
| Bytes | opaque bytes | ≤ 256 KiB |
| Array | recursive values | ≤ 65,536 items |
| Record | unique named fields | ≤ 65,536 fields; key ≤ 128 bytes |
| Matrix | rank-2 shape and Float64 elements | positive dimensions; ≤ 1,000,000 elements |
| Tensor | rank-1..16 shape and Float64 elements | positive dimensions; ≤ 1,000,000 elements |
| Graph | named fields | `nodes` and `edges` must both be arrays |
| Custom | schema string and named fields | schema tag required, ≤ 128 bytes |

Maximum recursive depth is 32 and maximum visited nodes is 100,000. Matrix/tensor elements are Float64-only in this release. Graph validation is structural: it requires `nodes` and `edges` arrays but does not prescribe a universal node-ID or edge-reference scheme. Custom schema tags identify application data. In 0.5.0 a `CustomTypeRegistry` can register a versioned field descriptor and named server-side methods. Registered values are checked against their field descriptors; unregistered custom values remain opaque portable records. Executable methods are not part of the value payload. In 0.5.0 the registry also describes typed constructors, overload IDs, query/static results, inheritance metadata and explicit migration targets; invocation messages carry only a registered method ID and portable arguments.

The React editor represents values with an explicit TypeScript union. JSON markers preserve data that JSON cannot represent faithfully, including signed/unsigned 64-bit integers and raw bytes. Regular JSON numbers become Float64 values.

### Handles

Typed handles are 64-bit opaque values:

```text
63                 56 55                    32 31                     0
+--------------------+------------------------+------------------------+
| type (8 bits)      | generation (24 bits)   | slot (32 bits)          |
+--------------------+------------------------+------------------------+
```

Type 2 identifies typed objects. Generation zero is invalid. Deleting an object increments its generation; a slot is retired rather than wrapping at the generation maximum. A tenant is checked separately when resolving the handle, so knowing another tenant's handle does not grant access.

Legacy numeric handles use type 1 and remain in a separate compatibility store. Numeric access is restricted to the `default` tenant in the current release because that store predates tenant scoping. New applications should use the generalized typed API.

## Editing and concurrency model

Typed operations are `CreateTyped`, `ReadTyped`, `MutateTyped`, and `DestroyTyped`. A path contains key and index segments. `Set`, `Append`, and `Erase` modify one target; an empty path replaces the root value.

Each typed object has a revision equal to its successful mutation sequence. A client sends the revision it observed. Under the store mutex, the engine:

1. authenticates tenant and write permission at the HTTP boundary;
2. resolves the generation-checked handle within that tenant;
3. checks the expected revision;
4. stages the changed value and validates its entire recursive structure;
5. checks global and tenant encoded-storage budgets;
6. stages idempotency/change metadata and writes the durable journal record;
7. commits the new value/revision and publishes the change record.

If two clients read revision 8 and both edit, one can commit revision 9. The other receives `Conflict` and must read revision 9 and submit a new intent. This deliberately conservative whole-object compare-and-set avoids silent lost updates. Field-level merging is not implemented for typed values; applications that need concurrent field-level edits should model those fields as separate objects until a future, explicit merge contract exists.

Transactions have caller-generated non-zero IDs and content fingerprints. A duplicate successful transaction with identical content returns the original result while it remains in the bounded retained transaction window. Reusing an ID with different content returns `TransactionReuse`. This is bounded idempotency, not infinite exactly-once delivery; once an entry ages out of the retained window, clients must not replay an old transaction ID.

### Change feed

Every committed typed create/update/delete receives a monotonic global sequence. A bounded in-memory deque retains recent changes. Tenant-filtered readers query after a sequence. If the requested cursor is older than retained history, the server returns `ResyncRequired`. When a page fills its requested limit, clients must continue from the last returned event sequence rather than the global latest sequence; the C++ SDK exposes this as `next_sequence`, and the React client derives the same safe cursor. This matters because other tenants' events can advance the global sequence beyond the final event in a tenant-filtered page.

A paged typed snapshot captures a global sequence on its first page. Subsequent pages must present that exact sequence. If any mutation occurs during pagination, the server returns `ResyncRequired` and the client restarts. This gives a consistent point-in-time traversal but can require retries under sustained write load.

The React client polls the change feed over bounded HTTP requests, reads the referenced projections, and replaces only affected local projections. Polling is not a second source of truth. A delayed read cannot replace a projection with an older revision. Native C++ clients use the same change/snapshot APIs.

## Persistence model

`typed.wal` is a write-ahead journal of committed typed mutations. A record contains magic/version/op, payload length, CRC-32, tenant, transaction ID/fingerprint, resulting sequence, handle, and the value or metadata required to replay the operation. The server flushes each record before publishing the in-memory mutation.

Startup loads `typed.wal.snapshot` first, validates the header, payload size and CRC, then replays WAL records with a sequence greater than the checkpoint. A torn final record is truncated to the last complete record. Complete records with invalid headers, checksum, schema, or sequence continuity cause startup to fail closed.

Compaction writes a checksummed checkpoint to a temporary file, flushes it, atomically replaces the checkpoint, syncs the containing directory on POSIX, and then truncates the WAL. The checkpoint is durable before WAL truncation; if the process crashes during truncation, older WAL records are skipped during recovery using the checkpoint sequence. CRISP uses one server process per data directory; multiple processes must never append to the same WAL.

The global and per-tenant quotas track encoded value plus bounded metadata estimates, not exact allocator/RSS usage. Operators should leave additional memory headroom for vector capacity, indexes, snapshots, worker stacks, and transient copies.

`crisp.wal` is the legacy numeric journal. The current compaction operation applies to the typed store, not the legacy numeric store.

## Execution and locking

The HTTP adapter has a bounded accepted-socket queue and fixed worker count. The typed vault currently uses one mutex to serialize typed object access and commit ordering. This is the deliberately simple consistency baseline. It is not a claim of maximum throughput or lock-free execution.

The server uses synchronous HTTP/1.1 request/response and closes each connection after one request. The C++ client currently supports an IPv4 host/port endpoint and a bearer token. TLS must be terminated by a trusted ingress or reverse proxy; the C++ listener itself is plain HTTP.

## Security boundaries

Implemented in 0.5.0:

- static bearer token authentication;
- tenant-level read-write and read-only identities;
- tenant-scoped typed object resolution;
- bounded body, recursive values, paths, labels, slot capacity, transaction cache, change history, workers, and encoded typed storage;
- finite-number, UTF-8, unique-key, dimensions, graph-container, handle-generation, CRC, and sequence checks;
- no native pointers or ABI layouts in the protocol;
- exact CORS origin allowlist.

Not implemented / not certified:

- end-user identity provider, credential issuance/rotation/revocation workflow;
- per-object or per-field authorization inside a tenant;
- TLS in the C++ listener;
- per-user/IP rate limiting and request quotas beyond bounded workers/queues/payloads;
- tamper-evident audit log and centralized audit retention;
- multi-process clustering, replication, leader election, or HA;
- formal protocol fuzzing, external penetration test, load test, or disaster-recovery certification.

Browser-bundled `VITE_CRISP_API_TOKEN` is visible to users and is permitted only in the loopback-only Compose demo. A public application must use an identity-aware backend-for-frontend or trusted gateway that authenticates users and forwards server-side credentials.

## Current deliberate limits

- No WebSocket or server push; changes are retrieved by bounded polling.
- No optimistic mutation merge; stale typed revisions fail.
- No nested transaction spanning multiple objects.
- No automatic custom schema migrations or dynamic native plugin loading; custom schemas and methods are compiled and registered by the server.
- Matrix/tensor are Float64-only.
- Graph node/edge referential consistency is application-defined.
- No multi-server consistency or sharded storage.
- No built-in user-management UI.

These are explicit release boundaries, not hidden capabilities.


## Application-defined C++ types and behavior

An application-defined struct or class is adapted through `crisp::Codec<T>`. A simple public struct can use `CRISP_DEFINE_STRUCT` and `CRISP_MEMBER`; an encapsulated class provides a manual codec that serializes through accessors and reconstructs through a valid constructor. Generic codecs support enums, vectors, arrays, optionals, string-keyed maps and nested types with codecs.

The server registers custom schemas and executable behavior at startup through `CustomTypeRegistry`. Member methods (`register_member_method`) and free functions (`register_function`) are adapters around trusted C++ code. Their built-in helper form accepts a positional CRISP Array and supports `void` state mutators. A lower-level registered handler can define a more complex typed argument contract. React discovers the registered method catalogue and invokes a method with a custom binary request; native C++ clients use `CrispClient` and `RemoteObject<T>`.

The method path copies the current custom value under the vault mutex, invokes the handler on that detached copy outside the mutex, then reacquires the mutex and checks the expected revision before committing. This keeps application code from blocking unrelated vault reads/writes and rejects any stale method result. Handlers must be deterministic, side-effect-free, thread-safe/reentrant and bounded. External side effects need a separate idempotent workflow; CRISP's journal only makes the object-state transition durable.

No `struct` memory layout, pointer, vtable, `std::function`, machine code, or arbitrary client-supplied function is serialized. The server must contain and register executable code. A client-side custom type without a compatible server codec/schema registration can be stored only as an opaque custom value and cannot execute server methods.

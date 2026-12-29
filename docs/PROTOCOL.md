# CRISP binary protocol v1 — release 0.5.0

## Transport contract

The wire protocol is transported as one binary HTTP request per operation:

- `POST /crisp/v1`
- `Content-Type: application/vnd.crisp.v1`
- optional/required `Authorization: Bearer <token>` depending on server configuration
- one CRSP frame in the request body and one response frame in the response body
- HTTP connection closes after the response

No WebSocket upgrade, WebSocket frame, JSON RPC, or persistent push channel is used. HTTP is only the delivery layer; operation kinds, values, handles, revisions, status codes, and checksums belong to CRISP.

## Frame layout

All integers are little-endian. The fixed header is 24 bytes:

| Offset | Width | Field | Meaning |
|---:|---:|---|---|
| 0 | 4 | Magic | ASCII `CRSP` |
| 4 | 1 | Version | `1` |
| 5 | 1 | Kind | Request kind; response sets high bit `0x80` |
| 6 | 2 | Flags | Must be zero |
| 8 | 8 | Request ID | Opaque client request correlation ID |
| 16 | 4 | Payload length | Exact payload bytes, maximum 1 MiB |
| 20 | 4 | CRC-32 | CRC-32/ISO-HDLC over payload only |
| 24 | N | Payload | Kind-specific binary fields |

A decoder rejects wrong magic/version/direction, non-zero flags, unknown kinds, oversized or mismatched lengths, trailing bytes at operation-level parsing, and CRC mismatch. The response repeats the request kind with bit 7 set and echoes the request ID. The first two response-payload bytes are the `Status` enum.

## Message kinds

| Kind | Name | Request fields | Response payload after status |
|---:|---|---|---|
| 1 | CreateNumeric | transaction u64, value/min/max f64, label string16 | handle u64, sequence u64, duplicate u8 |
| 2 | SetNumber | handle u64, field u16, expected field stamp u64, transaction u64, value f64 | handle u64, sequence u64, duplicate u8 |
| 3 | ReadObject | handle u64 | numeric projection |
| 4 | DestroyObject | handle u64, transaction u64 | handle u64, sequence u64, duplicate u8 |
| 5 | ReadChanges | after sequence u64, limit u32 | latest u64, oldest u64, count u32, change records |
| 6 | ReadSnapshot | cursor u32, limit u32, snapshot sequence u64 | snapshot sequence u64, next cursor u32, count u32, numeric projections |
| 7 | CreateTyped | transaction u64, label string16, typed value | handle u64, sequence u64, duplicate u8 |
| 8 | ReadTyped | handle u64 | typed object projection |
| 9 | MutateTyped | handle u64, expected revision u64, transaction u64, operation u8, path, optional replacement value | handle u64, sequence u64, duplicate u8 |
| 10 | DestroyTyped | handle u64, expected revision u64, transaction u64 | handle u64, sequence u64, duplicate u8 |
| 11 | ReadTypedChanges | after sequence u64, limit u32 | latest u64, oldest u64, count u32, typed change records |
| 12 | ReadTypedSnapshot | cursor u32, limit u32, snapshot sequence u64 | snapshot sequence u64, next cursor u32, count u32, length-prefixed typed object projections |
| 13 | CompactTyped | empty payload | success u8; admin operation, restricted to `default` tenant |
| 14 | InvokeCustomMethod | handle u64, expected revision u64, transaction u64, method string16, typed argument value | mutation result (handle, sequence, duplicate) followed by committed typed object projection on success |
| 15 | ListCustomMethods | schema string16 (empty means all registered schemas) | count u32, then repeated schema string16, method name string16, description string16 |
| 16 | InvokeCustomMethodV2 | handle u64, expected revision u64, transaction u64, stable method ID string16, typed argument value | mutation receipt; on success the committed/read object projection and typed return value |
| 17 | InvokeCustomStatic | schema string16, stable method ID string16, typed argument value | typed return value; registered static functions are expected to be pure/read-only |
| 18 | ConstructCustom | transaction u64, label string16, schema string16, constructor ID string16, typed argument value | handle u64, sequence u64, duplicate u8 |
| 19 | DescribeCustomSchema | schema string16 | method catalogue, constructor catalogue, optional type descriptor (schema/version/description/base/fields), direct migration-target catalogue |
| 20 | MigrateCustom | handle u64, expected revision u64, transaction u64, target schema string16 | handle u64, sequence u64, duplicate u8 |

Numeric message kinds 1–6 are the legacy compatibility store. Generalized applications should use typed kinds 7–20. The numeric store is not tenant-scoped and is accessible only to the `default` tenant. Typed custom method arguments are portable values; the built-in typed C++ registration helpers expect an Array of positional arguments, while low-level handlers may define another argument shape. Overloads use application-assigned stable method IDs, not remote C++ name resolution. Constructors and executable methods run only in the trusted server process; the protocol carries state, method IDs, and arguments, never code pointers or ABI memory.

## Status values

| Value | Name | Meaning |
|---:|---|---|
| 0 | Ok | Accepted/read completed |
| 1 | Invalid | Malformed or semantically invalid operation |
| 2 | NotFound | Handle missing, stale, or not visible to this tenant |
| 3 | Conflict | Expected field stamp or object revision is stale |
| 4 | TransactionReuse | Transaction ID was reused with different request content |
| 5 | Capacity | Slot, encoded byte budget, or response capacity exceeded |
| 6 | ResyncRequired | Change history expired or paged snapshot became unstable |
| 7 | Unsupported | Unknown operation for this implementation |
| 8 | Unauthorized | Credential/tenant is not permitted to perform operation |
| 9 | Internal | Durable operation or internal processing failed |

## Typed value encoding

Each typed value begins with one byte type tag. Recursive data follows the tag:

| Tag | Type | Payload |
|---:|---|---|
| 0 | Null | none |
| 1 | Boolean | u8, only 0 or 1 |
| 2 | Int64 | two's-complement bits as u64 |
| 3 | UInt64 | u64 |
| 4 | Float64 | f64; finite only |
| 5 | String | byte length u32 + UTF-8 bytes |
| 6 | Bytes | byte length u32 + opaque bytes |
| 7 | Array | item count u32 + recursive values |
| 8 | Record | field count u32 + repeated string16 key + recursive value |
| 9 | Matrix | rank u8 (=2), dimensions u32[], item count u32, Float64 typed values |
| 10 | Tensor | rank u8 (1..16), dimensions u32[], item count u32, Float64 typed values |
| 11 | Graph | field count u32 + record-style fields; `nodes` and `edges` arrays required |
| 12 | Custom | schema string16 + field count u32 + record-style fields |

`string16` is a u16 byte length followed by UTF-8 bytes. `string32` is a u32 byte length followed by UTF-8 bytes. Record fields must be unique. Matrix/tensor shape products must match item count and remain within one million elements. Maximum recursive depth is 32, maximum visited value nodes 100,000, array/record field count 65,536, string bytes 64 KiB, bytes payload 256 KiB, and path depth 32. The outer 1 MiB frame limit is still authoritative.

## Paths and mutations

A path begins with a u8 segment count (0–32). Each segment is one of:

- key: segment kind u8 `0`, then string16 key;
- index: segment kind u8 `1`, then u32 array index.

Mutation operation codes:

- `1 Set`: replace the value at the path; with an empty path, replace the whole object root;
- `2 Append`: append the replacement value to the array at the path;
- `3 Erase`: remove the selected record key or array element; replacement is omitted.

For typed mutation, the caller includes the object's expected whole-object revision. On a valid commit the object receives the next global sequence as its new revision. A stale expected revision returns `Conflict`; the server does not perform field-level or three-way merge for typed objects.

## Object projection

Typed object projections contain handle u64, object revision u64, label string16, then the recursively encoded value. Typed snapshot entries are each wrapped in a u32 byte length so a page can be bounded without parsing past an entry. A snapshot cursor is the slot index from which the next page resumes; `0xFFFFFFFF` means complete. The first page may request an unpinned snapshot with `UINT64_MAX`; the returned sequence pins the remaining pages. If the global commit sequence changes before a later page, the response status is `ResyncRequired` and the caller restarts from page zero.

## Change record

A typed change record is sequence u64, handle u64, operation u8 (`1=create`, `2=update`, `3=destroy`). The typed feed is filtered to the authenticated tenant. The sequence is global, so gaps caused by other tenants are possible and are not themselves an error; `ResyncRequired` means the requested position precedes retained history.

## Transaction IDs and replay

Every mutation uses a non-zero transaction ID. The server stores a fingerprint of the request and the successful result in a bounded idempotency cache and persists retained successful records to the checkpoint/WAL. Repeating identical content within the retained window returns the prior result. Reusing the ID with different content returns `TransactionReuse`. Clients should generate random or monotonic unique 64-bit IDs and never reuse a transaction ID for a distinct operation. The bounded cache is not unlimited exactly-once delivery.

## Compatibility

CRISP v1 includes both the legacy numeric operations (1–6) and typed operations (7–15). Additive value tags or message kinds require a compatibility policy before deployment to mixed client/server versions. Unknown message kinds and value tags are rejected, not ignored. A client and server should be upgraded as a coordinated release unless a future capability-negotiation message is introduced.


## Registered custom behavior (kinds 14–15)

`ListCustomMethods` returns only operations compiled into and explicitly registered by the trusted server application. An empty schema filter lists all registered methods; otherwise it filters by one custom schema. A method descriptor exposes a schema, name and human-readable description, not arbitrary executable code.

`InvokeCustomMethod` includes the target handle and the revision the caller read. The server copies the custom state, executes the registered handler on that detached snapshot outside the vault mutex, then rechecks the original revision. If another client committed in the meantime, the method result is discarded with `Conflict`. On success the new value is journaled and the response carries the committed object projection.

The built-in member-method/free-function adapters use a typed Array for positional arguments. A no-argument method passes an empty Array. Registered handlers must be deterministic, side-effect-free, thread-safe/reentrant and bounded; the protocol cannot make arbitrary external side effects atomic with the object journal. Function pointers, lambdas, `std::function`, vtables, raw object memory and machine code are never transmitted.

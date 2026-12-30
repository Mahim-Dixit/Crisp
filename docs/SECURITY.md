# CRISP security model and deployment gates

## Security posture

CRISP 0.5.0 implements bounded inputs, static bearer authentication, tenant-level read/write identities, typed object tenant isolation, read-only restrictions, storage quotas, and strict binary/value validation. These controls reduce common accidental and malformed-input risks. They do not constitute an external security audit or certification.

## Implemented controls

### Authentication and tenant routing

- `CRISP_API_TOKEN` authenticates as a read-write identity for tenant `default`.
- `CRISP_TENANT_TOKENS` configures tenant-scoped read-write bearer credentials: `tenant=token;other=token`.
- `CRISP_READONLY_TENANT_TOKENS` configures tenant-scoped read-only credentials.
- Tokens must be 16–512 characters. Duplicate tokens across all configured identities are rejected.
- Authentication is mandatory for any configured bind address other than `127.0.0.1`.
- Authorization is checked before typed operations. Read-only identities cannot create, mutate, destroy, or compact.
- Typed handles are resolved together with the authenticated tenant. A handle from another tenant is not readable or mutable.
- Metrics are restricted to a non-read-only `default` identity.

The legacy numeric compatibility store predates tenant scoping. Numeric operations are therefore denied for non-default tenants. New systems should use typed operations.

### Input and resource bounds

- HTTP header block maximum: 16 KiB.
- HTTP request body maximum: configurable, default close to 1 MiB.
- CRISP frame payload maximum: 1 MiB.
- Fixed worker count and bounded accepted-socket queue.
- Five-second socket send/receive timeout.
- Typed object count bounded by `CRISP_OBJECT_CAPACITY`.
- Typed encoded storage bounded globally and per tenant.
- Recursive values bounded by depth, node count, collection count, string/bytes length, and path depth.
- Strict tag, boolean, UTF-8, duplicate-key, graph-container, finite Float64, matrix/tensor rank/shape, handle-generation, frame-length, CRC, and sequence checks.
- No raw process pointers, vtables, allocator addresses, or compiler-specific C++ layout crosses the binary boundary.
- CORS uses exact configured origin strings.

Storage quotas are based on encoded typed-value size plus a fixed metadata estimate. They are not a hard limit on process RSS; allocator overhead, vector capacity, temporary copies, snapshots, indexes, thread stacks, and runtime overhead require additional host memory.

### Persistence integrity

Typed WAL records and checkpoints include CRC-32 checks. The journal sequence is validated at startup. Incomplete trailing records are discarded; complete malformed or corrupt records fail startup rather than silently rolling forward from damaged state. A checkpoint is written durably and atomically before the journal is truncated.

CRC-32 detects accidental corruption; it is not a cryptographic authenticity or tamper-proof mechanism. The journal is not encrypted or signed.

## Required deployment controls

### Do not publish browser-wide credentials

`VITE_CRISP_API_TOKEN` is compiled into the browser bundle and can be extracted by every application user. It is only intended for a loopback-only development or demo deployment. Do not use a shared tenant credential in a public React build.

A public deployment should use an identity-aware backend-for-frontend or trusted API gateway that:

1. authenticates the end user with the organization's identity system;
2. authorizes the user against application roles and tenant membership;
3. obtains or uses server-side CRISP credentials that are not shipped to browsers;
4. maps the user to a tenant and forwards only permitted operations;
5. applies per-user/IP quotas and request rate limits;
6. logs security-relevant actions without logging bearer tokens or sensitive payloads.

The current server does not implement an OAuth/OIDC login flow, credential rotation UI, or user-to-tenant membership database.

### TLS and network exposure

The C++ listener speaks plain HTTP. Bind it to a private interface/network and terminate TLS at a trusted reverse proxy or ingress. Restrict inbound access to that proxy and native application hosts. Do not expose port 9080 directly to the public Internet. The included Compose configuration is loopback-only and must remain a local demo profile.

### Data directory

- Use a dedicated operating-system service account.
- Restrict directory and file permissions to that account.
- Do not mount the same data directory into multiple CRISP server processes.
- Use encrypted disks or volumes when data confidentiality at rest is required.
- Back up both `typed.wal` and `typed.wal.snapshot` consistently. Backups should be made after a clean stop or through a controlled filesystem snapshot.
- Treat journal and checkpoint files as sensitive application data.

### Secrets

Store tokens in a secret manager or protected service environment. Do not commit `.env`, print tokens in logs, embed them in source, or use the same value across environments. There is no token expiry/rotation protocol in this release; rotate credentials through a coordinated configuration change and process restart.

## Known gaps / not implemented

- End-user identity provider, OAuth/OIDC, session management, token issuance/rotation/revocation.
- Per-object and per-field access-control lists within a tenant.
- TLS inside the C++ HTTP server.
- Per-user, per-IP, or per-operation rate limiting.
- Persistent audit trail with tamper evidence and retention management.
- Multi-process or multi-region replication, clustering, leader election, failover, or distributed transactions.
- Encrypted/authenticated WAL records and schema migration tooling.
- A deterministic 8,192-sample malformed-input regression test now exercises frame, recursive value and path decoders. An optional Clang libFuzzer harness and bounded 20-second CI smoke campaign are implemented; long-duration coverage-guided campaigns across WAL recovery and all parser surfaces, plus independent penetration testing, remain outstanding.
- The 2026-12-30 CI matrix passed Docker/Compose image builds and a Windows Server 2025 / Visual Studio 2026 MSVC Release build plus CTest. This is a bounded CI result, not verification of every supported host/toolchain.
- The frontend passed CI type-check, codec tests, and Vite production build. `web/package-lock.json` is committed, TypeScript is pinned to 5.8.3, and CI uses `npm ci` for lockfile-based dependency installation.

## Production release gates

Before public or sensitive-data deployment, complete and independently verify:

- identity-aware proxy/BFF and server-side credentials;
- TLS, network segmentation, firewall rules, secure headers, and secret management;
- per-principal request/rate quotas and audit retention;
- object/field authorization appropriate to the data classification;
- long-duration fuzzing/property testing for protocol, value decoder, WAL recovery, and path mutation (the current deterministic smoke test is not a substitute);
- concurrency stress, long-duration load and resource exhaustion testing;
- backup restore drills and disk-full / failed-fsync fault injection;
- dependency/SBOM review and vulnerability scanning;
- external security review and incident/rollback runbooks.


## Custom native types and registered methods

Custom object codecs are serialization adapters and must validate every required field before constructing an application object. A server `CustomTypeRegistry` descriptor validates registered custom schema field names, field counts and portable field types. Generic React/C++ path mutation enforces fields marked `writable=false`; registered methods may update encapsulated fields only through their application invariants and returned-state validation.

Executable methods are compiled into and explicitly registered by the trusted server. CRISP does not accept uploaded C++ code, lambdas, function pointers, shared libraries supplied by clients, or serialized object memory. Method handlers execute outside the vault mutex on detached state, but still consume a server worker and must be bounded, deterministic, side-effect-free and thread-safe/reentrant. Do not make network, database, filesystem, or other external side-effect calls inside a registered handler. The object WAL cannot atomically commit those external effects.

A custom schema that is not registered is stored as an opaque custom value; it has no registered field-level validation or executable method catalogue. Keep schema versions explicit and do not reuse a schema identifier for a breaking layout or semantic change. See [CUSTOM_TYPES.md](CUSTOM_TYPES.md).

## Registered custom code

C++ constructors, factories, methods, static functions, query functions, and schema migrations are compiled into the trusted server. The protocol cannot upload or execute arbitrary client code. This is not a sandbox: a registered function can still perform process or external side effects. Treat all registrations as trusted code, review them like server-side application code, keep query/static methods pure, and make migration callbacks deterministic. Object values are reconstructed from portable state for invocation and destroyed after the call; process-local resources belong in an application-managed resource manager, not in `Codec<T>` state. Read-only credentials can invoke const/static query paths but cannot construct, mutate, or migrate objects.

# CRISP 0.5.0 — build and verification report

**Verification date:** 2026-12-29  
**Host:** Linux x86-64  
**Compiler:** GCC 14.2.0  
**CMake:** 3.31.6  
**Node:** v22.16.0  
**Global TypeScript:** 5.8.3  
**Release:** 0.5.0

## Final native verification

The exact final source tree, including the idempotent schema-migration retry regression, was built and tested in three configurations:

| Configuration | Build | CTest | Result |
|---|---:|---:|---|
| Debug | Passed | 3/3 passed | Passed |
| Optimized Release | Passed | 3/3 passed | Passed |
| AddressSanitizer + UndefinedBehaviorSanitizer | Passed | 3/3 passed | Passed |

Each CTest run includes:

1. `crisp_tests` — native engine, typed-store, registry, protocol, journal, security and concurrency tests.
2. `crisp_custom_types_integration` — starts a fresh loopback server and exercises the native C++ client through the real HTTP/binary protocol.
3. `crisp_browser_codec` — executes the dependency-light browser protocol/value-codec test suite and parses the React TypeScript/TSX source using the globally installed TypeScript compiler.

Reproduce the Debug build with:

```bash
cmake -S . -B build-debug -DCMAKE_BUILD_TYPE=Debug -DCRISP_BUILD_TESTS=ON
cmake --build build-debug --parallel 2
ctest --test-dir build-debug --output-on-failure
```

Reproduce Release with:

```bash
cmake -S . -B build-release -DCMAKE_BUILD_TYPE=Release -DCRISP_BUILD_TESTS=ON
cmake --build build-release --parallel 2
ctest --test-dir build-release --output-on-failure
```

Reproduce ASan/UBSan with:

```bash
cmake -S . -B build-asan -DCMAKE_BUILD_TYPE=Debug -DCRISP_BUILD_TESTS=ON \
  -DCMAKE_CXX_FLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer" \
  -DCMAKE_EXE_LINKER_FLAGS="-fsanitize=address,undefined"
cmake --build build-asan --parallel 2
ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 \
UBSAN_OPTIONS=halt_on_error=1 \
ctest --test-dir build-asan --output-on-failure
```

## Custom C++ object and function integration

The live integration test verifies the following through actual client/server HTTP requests using the CRISP binary protocol:

- Public-data `GeoPoint` struct codec and private-state `Motor` class codec.
- Constructors and registered constructor factories.
- `void` member mutators, non-void member mutators, `const` member queries, query free functions, mutating free functions, and schema-scoped static functions.
- Overloaded operations exposed using stable distinct method IDs.
- Operator adapter `GeoPoint::operator+` returning a typed `GeoPoint` value.
- C++ `RemoteObject<T>::call<R>()` decoding typed return values and updating its local projection on mutation.
- Inheritance-aware schema descriptors, with base fields flattened through an explicit derived codec.
- Explicit `GeoPoint.v1 → NamedGeoPoint.v1` schema migration.
- Replaying the exact migration transaction ID returns the cached receipt and does not create an additional object revision.
- Read-only field restrictions and rejection of invalid mutator arguments without partial state changes.
- Atomic committed projection in mutation responses, so a follow-up concurrent update cannot race the receipt construction.

The registry/unit suite additionally tests registration validation, method argument validation, stale revision conflict behavior, mutating method journal replay, query calls that do not advance revisions, migration validation, and concurrency where a registered handler executes outside the vault mutex and then rechecks the expected revision before commit.

## Engine, persistence and security regression coverage

The native suite covers:

- Binary frame round-trip, frame direction and CRC/corruption rejection.
- Legacy numeric lifecycle and React-compatible/C++ bidirectional editing.
- All portable typed value families, exact 64-bit integer handling, UTF-8 validation and recursive decoding limits.
- Matrix/tensor shape validation, graph required-field validation, nested object paths and strong exception safety.
- Generation-checked handles, stale-handle rejection, tenant isolation and read-only bearer credentials.
- Per-tenant and global storage limits, field-level writability and revision compare-and-set.
- Durable write-ahead journal, checksum validation, checkpoint compaction, restart replay, idempotent transaction replay and torn-tail recovery.
- Checkpoint semantic validation, including impossible revisions and duplicate/invalid transaction entries.
- Snapshot invalidation on intervening writes and tenant-filtered change-feed pagination across interleaved tenant changes.
- Server startup refusal for unauthenticated non-loopback binding.
- Schema migration retry idempotency and revision preservation.

## Browser client checks

`web/scripts/codec-test.mjs` is run by CTest and uses global TypeScript 5.8.3 when the package-local TypeScript installation is absent. It checks:

- All 13 portable value families, JSON editor markers and signed/unsigned 64-bit boundaries.
- Bytes, matrices, tensors, graphs, custom schema values, nested/quoted paths and frame checksums.
- Tenant-filtered change cursor behavior.
- Custom method catalogue descriptors, constructors, non-void method results, static invocation, schema descriptors and migration protocol frames.
- TypeScript/TSX transpilation/syntax parsing, including `App.tsx`.

Additional dependency-free type checks were run for the core browser protocol/value/UI modules. A separate App TSX semantic pass used minimal React/JSX type stubs; this is not equivalent to checking the application against the actual installed React type packages.

**Not verified:** `npm install` did not complete because package-registry resolution timed out, so the complete `npm run build` (project-wide `tsc --noEmit` with actual React/Vite dependencies plus the Vite production bundle) could not be run. There is no generated `node_modules` tree and no npm lockfile in this release archive. The codec test remains useful but is not a substitute for the full production build.

## Platform and operational checks not run

- Docker / Docker Compose image build: Docker CLI was unavailable in the environment.
- Windows/MSVC build.
- Public TLS ingress, production identity provider and per-principal/per-object authorization.
- Load/soak/capacity benchmarks and multi-process or replicated operation.
- Broad protocol/value/WAL fuzzing, external penetration testing and independent security audit.
- Backup/restore drill on an independent host.

## Runtime and object model limitations

CRISP stores **portable encoded object state**, not a permanently resident C++ instance at a stable address. A registered method invocation decodes a temporary value, runs trusted application code, validates/encodes the result, and conditionally commits the new state. The temporary's normal C++ destructor then runs. Persistent pointers, references, vtables, RTTI state, process-local resources and machine code are not transported.

Custom types require explicit `Codec<T>` definitions. Templates need explicit concrete instantiations/codecs; there is no general C++ reflection or automatic support for arbitrary headers. Schema inheritance metadata and field flattening are explicit; C++ virtual dispatch/base-method registration is not automatic. Query/static methods are expected by contract to be pure/read-only; the runtime cannot prove arbitrary C++ code has no side effects. Schema migrations are explicit application-defined direct conversions; there is no automatic multi-hop migration chain.

## Release assessment

CRISP 0.5.0 is a tested C++ engineering prototype with a portable typed object model, explicit custom struct/class codecs, registered constructors and trusted executable behavior, query and mutation return values, React/native C++ clients, revision conflict protection, tenant-scoped bearer controls, and durable journal/checkpoint recovery. Debug, Release and ASan/UBSan builds each pass all three CTest targets on Linux/GCC.

It is **not security-certified and must not be exposed directly to the public Internet**. Before public deployment, add TLS and a trusted identity-aware gateway, fine-grained principal/object/field authorization, rate limits, audit controls, load and fuzz testing, backup/restore validation, and platform-specific release verification. Run the full React build in CI with pinned dependencies and a committed lockfile.

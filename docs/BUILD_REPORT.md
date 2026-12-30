# CRISP 0.5.0 — build and verification report

**Local verification date:** 2026-12-29
**CI verification date:** 2026-12-30
**Latest merged-main CI run:** [GitHub Actions run 52720139703](https://github.com/Mahim-Dixit/Crisp/actions/runs/52720139703)  
**Verified main commit:** `476f71fcfe80add6dacd0b0a5d60ec3546cfaa28`  
**Host:** Linux x86-64  
**Compiler:** GCC 14.2.0  
**CMake:** 3.31.6  
**Node:** v22.16.0  
**Global TypeScript:** 5.8.3  
**Release:** 0.5.0

## Latest cross-platform CI verification

The complete six-job matrix passed on merged `main` commit `476f71fcfe80add6dacd0b0a5d60ec3546cfaa28` on 2026-12-30:

| Job | Result | Coverage |
|---|---|---|
| `native` | Passed | Linux CMake build, CTest and native integration |
| `frontend` | Passed | TypeScript dependency check, browser codec suite, TypeScript check and Vite production build |
| `sanitizers` | Passed | Linux ASan/UBSan build and tests |
| `windows-msvc` | Passed | Windows Server 2025 / Visual Studio 2026 MSVC Release build and CTest |
| `container-build` | Passed | Docker Compose configuration and server/web image builds |
| `fuzz-smoke` | Passed | Clang/libFuzzer instrumented parser build and bounded 20-second decoder campaign |

The Windows job exposed and helped correct Windows SDK `min`/`max` macro pollution. `NOMINMAX` and `WIN32_LEAN_AND_MEAN` are now propagated through the CMake target for Windows builds. These results verify the tested CI configuration and commit; they are not a security certification or a guarantee for every compiler/OS combination.

## Final native verification

The exact final source tree, including the idempotent schema-migration retry regression, was built and tested in three configurations:

| Configuration | Build | CTest | Result |
|---|---:|---:|---|
| Linux Release (CI native) | Passed | 2/2 passed | Passed |
| Linux ASan/UBSan (CI) | Passed | 2/2 passed | Passed |
| Windows MSVC Release (CI) | Passed | 2/2 passed | Passed |

The current CI CTest configuration contains two registered native targets, and the latest Linux native, Linux ASan/UBSan, and Windows/MSVC jobs each passed both tests (2/2). The CI layout keeps native CTest independent of npm packages. The two targets are:

1. `crisp_tests` — native engine, typed-store, registry, protocol, journal, security and concurrency tests.
2. `crisp_custom_types_integration` — starts a fresh loopback server and exercises the native C++ client through the real HTTP/binary protocol.

The browser codec suite is run in the dedicated frontend job after installing the web workspace dependencies.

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
- Deterministic malformed-input smoke testing with 8,192 generated byte sequences across the frame, recursive value and path decoders (regression smoke coverage; not a substitute for long-running coverage-guided fuzzing).
- Eight-thread typed-store compare-and-set stress with 800 successful increments and revision/value verification.
- Clean-stop backup/restore test that copies both typed WAL and checkpoint into an isolated directory and verifies recovered state and sequence.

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

## Read-only HTTP benchmark

`scripts/benchmark_typed_reads.py` provides a standard-library, read-only typed-object benchmark against the real HTTP/binary endpoint. It reports successful reads per second and p50/p95/p99/max latency for a specified handle and concurrency. It is a workload-specific measurement tool, not a pre-established performance result or capacity guarantee. See [OPERATIONS.md](OPERATIONS.md) for invocation and reporting requirements.

## Browser client checks

On 2026-12-30, the dedicated GitHub Actions frontend job installed the pinned TypeScript 5.8.3 package, passed `npm run test:codec`, and completed `npm run build` (`tsc --noEmit && vite build`). Vite emitted the production JavaScript and CSS bundles successfully. The codec suite checks:

- All 13 portable value families, JSON editor markers and signed/unsigned 64-bit boundaries.
- Bytes, matrices, tensors, graphs, custom schema values, nested/quoted paths and frame checksums.
- Tenant-filtered change cursor behavior.
- Custom method catalogue descriptors, constructors, non-void method results, static invocation, schema descriptors and migration protocol frames.
- TypeScript/TSX transpilation/syntax parsing, including `App.tsx`.

Additional dependency-free type checks were run for the core browser protocol/value/UI modules. A separate App TSX semantic pass used minimal React/JSX type stubs; this is not equivalent to checking the application against the actual installed React type packages.

**Reproducible frontend installation:** `web/package-lock.json` is committed (lockfile version 3), TypeScript is pinned to 5.8.3, and CI uses `npm ci` with the lockfile as its cache dependency. The merged `main` commit passed the full five-job CI matrix, including the lockfile-based frontend install, browser codec tests, TypeScript check, and Vite production build.

## Platform and operational checks not run

- Public TLS ingress, production identity provider and per-principal/per-object authorization.
- Load/soak/capacity benchmarks and multi-process or replicated operation.
- Long-duration coverage-guided fuzz campaigns across protocol, value, path and WAL recovery; the CI fuzzer job is a 20-second harness smoke campaign, not a sustained security campaign.
- Collected HTTP throughput/latency baselines, long-duration soak, resource-exhaustion and disk-full/failed-write fault-injection tests. A read-only benchmark script is provided, but no benchmark result is claimed.
- External penetration testing, independent security audit and backup/restore drill on an independent host.

## Runtime and object model limitations

CRISP stores **portable encoded object state**, not a permanently resident C++ instance at a stable address. A registered method invocation decodes a temporary value, runs trusted application code, validates/encodes the result, and conditionally commits the new state. The temporary's normal C++ destructor then runs. Persistent pointers, references, vtables, RTTI state, process-local resources and machine code are not transported.

Custom types require explicit `Codec<T>` definitions. Templates need explicit concrete instantiations/codecs; there is no general C++ reflection or automatic support for arbitrary headers. Schema inheritance metadata and field flattening are explicit; C++ virtual dispatch/base-method registration is not automatic. Query/static methods are expected by contract to be pure/read-only; the runtime cannot prove arbitrary C++ code has no side effects. Schema migrations are explicit application-defined direct conversions; there is no automatic multi-hop migration chain.

## Release assessment

CRISP 0.5.0 is a tested C++ engineering prototype with a portable typed object model, explicit custom struct/class codecs, registered constructors and trusted executable behavior, query and mutation return values, React/native C++ clients, revision conflict protection, tenant-scoped bearer controls, and durable journal/checkpoint recovery. Local Debug, Release and ASan/UBSan builds passed their then-current CTest suite. The 2026-12-30 GitHub Actions six-job matrix passed Linux native, frontend, ASan/UBSan, Windows/MSVC, Docker/Compose, and the bounded Clang/libFuzzer smoke campaign on the documented main commit. The merged test suite includes deterministic malformed-input, concurrency, and clean-stop backup/restore regression tests.

It is **not security-certified and must not be exposed directly to the public Internet**. Before public deployment, add TLS and a trusted identity-aware gateway, fine-grained principal/object/field authorization, rate limits, audit controls, load and fuzz testing, backup/restore validation, and platform-specific release verification. The npm lockfile and `npm ci` workflow are now implemented and passed in the merged-main CI run.

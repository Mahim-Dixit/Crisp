# Contributing to CRISP

## Required invariants

- C++ remains the sole commit authority for mutable object state.
- React and native C++ programs use the same versioned binary operations.
- Never expose a server pointer, vtable, STL layout, allocator address, or compiler ABI in the protocol.
- Never mutate a stored value before validation, quota checks, staged metadata allocation, and durable journal append succeed.
- Never wrap a handle generation; retire exhausted slots.
- Typed mutation must remain strongly exception-safe: a failed change cannot partially alter the stored root.
- Typed writes must include the revision observed by the client; do not silently rebase stale edits.
- Never advance a client cursor beyond changes actually applied; handle `ResyncRequired` by loading a new snapshot.
- Validate all external lengths, tags, paths, strings, dimensions, and numeric values before accessing memory.
- Keep React and C++ binary codecs aligned and test exact cross-runtime round trips.
- Keep tenant checks on every typed read/mutation. Do not add a client-supplied tenant field as an authority source; the authenticated identity selects the tenant.
- Do not run multiple server processes against one data directory.

## Local checks

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
python3 scripts/typed_smoke_test.py --server ./build/crisp_server --typed-editor ./build/crisp_typed_editor

cd web
npm install
npm run test:codec
npm run build
```

For native memory checks:

```bash
cmake -S . -B build-asan -DCMAKE_BUILD_TYPE=Debug \
  -DCMAKE_CXX_FLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer" \
  -DCMAKE_EXE_LINKER_FLAGS="-fsanitize=address,undefined"
cmake --build build-asan --parallel
ctest --test-dir build-asan --output-on-failure
```

## Protocol change discipline

Protocol changes require an explicit compatibility decision. Update `docs/PROTOCOL.md`, C++ encoder/decoder, browser encoder/decoder, C++ client, React client, and cross-runtime tests together. Do not silently reinterpret a v1 field. Unknown flags, operation kinds, tags, malformed payloads, and out-of-bounds lengths must remain explicit errors.

## Persistence change discipline

Any change to typed WAL/checkpoint formats must include:

- format/version documentation;
- startup recovery tests for clean, truncated, and checksum-corrupt records;
- transaction replay/idempotency tests;
- checkpoint-before-WAL-truncate crash ordering review;
- quota/accounting recovery tests;
- an explicit migration/compatibility policy.

## Concurrency change discipline

Do not replace the current serialized mutation path with sharded locks, parallel commits, or optimistic merging without defining a total commit order and preserving journal order, handle lifetime, per-tenant visibility, idempotency, and snapshot semantics. Add race/property tests before changing the locking model.

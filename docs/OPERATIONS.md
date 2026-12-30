# CRISP operations guide — 0.5.0

## Process model

Run exactly one `crisp_server` process against a given `CRISP_DATA_DIR`. The server owns two stores:

- legacy numeric store: `crisp.wal`;
- generalized typed store: `typed.wal` plus `typed.wal.snapshot`.

Do not start two server processes with the same data directory. There is no inter-process lock, replication, or shared-journal coordination in this release.

## Configuration and credentials

The server reads environment variables directly; it does not load `.env`. `CRISP_HOST` defaults to `127.0.0.1` and unauthenticated mode is allowed only for that exact loopback bind. Any other bind requires credentials.

For a local native C++ integration, use an environment token:

```bash
export CRISP_TENANT_TOKENS='lab=replace-with-a-long-random-token'
export CRISP_DATA_DIR=/var/lib/crisp
./build/crisp_server
```

The `CrispClient` constructor accepts a bearer token as its third argument. The typed C++ editor example reads `CRISP_API_TOKEN`. Do not use `VITE_CRISP_API_TOKEN` except in the loopback-only Compose demo; browser build variables are public.

See `.env.example` and [SECURITY.md](SECURITY.md).

## Health and metrics

- `GET /health`: authenticated health response when credentials are configured.
- `GET /metrics`: limited process counters and legacy store capacity/sequence; only a non-read-only `default` identity can access it.

The metrics endpoint is intentionally small. It is not a complete telemetry or alerting solution.

## Storage budgets

`CRISP_TYPED_STORE_BYTES` defaults to 512 MiB. `CRISP_TENANT_STORE_BYTES` defaults to 128 MiB and cannot exceed the global value. The accounting uses encoded value length plus tenant/label and a fixed metadata overhead; it is not an exact heap/RSS limit. Leave enough memory headroom for the largest operation, snapshot page, process allocator overhead, worker stacks, and transient copies.

Object capacity, worker count, request size, change history, and transaction cache are also bounded. Exceeding a store/object budget returns a capacity status without committing a partial mutation.

## WAL and checkpoint behavior

The typed store appends a checksummed record for each successful mutation and flushes it before publishing the committed in-memory state. On restart it loads the checkpoint first, then replays later journal records. An incomplete final record is treated as a torn write and truncated to the last valid byte. A complete record with invalid checksum/header/schema/sequence continuity causes startup to fail closed.

A compaction operation writes a checkpoint to `typed.wal.snapshot.tmp`, flushes it, atomically replaces `typed.wal.snapshot`, synchronizes the containing directory on POSIX, and then truncates `typed.wal`. The checkpoint contains current live slots, generations, sequence, and the retained transaction-idempotency window. It does not retain the change feed; after compaction a client with an old change cursor must reload a snapshot.

Compaction is explicit and is not scheduled automatically. Only a write-capable `default` tenant may invoke it in this release.

### Trigger compaction from C++

```cpp
crisp::CrispClient admin("127.0.0.1", 9080, "default-tenant-admin-token");
if (!admin.compact_typed_store()) {
    // Treat as an operational failure and inspect storage / permissions.
}
```

The endpoint is protocol kind 13. A failed compaction returns an internal status and a false result; clients should not assume the journal was reduced.

### Safe backup

Recommended simple backup procedure:

1. Stop the CRISP server cleanly.
2. Copy the entire `CRISP_DATA_DIR`, including both WALs and the typed snapshot, preserving file permissions.
3. Store the backup in an access-controlled location, preferably encrypted at rest.
4. Start the server and verify `/health` plus a sample object read.
5. Periodically restore a copy into an isolated test directory and verify object contents and sequence.

The native regression suite includes a clean-stop backup/restore test that copies both `typed.wal` and `typed.wal.snapshot` into a separate directory and verifies the recovered object value and journal sequence. This validates the tested file-pair procedure; it does not replace an independent-host restore drill or backup monitoring.

Do not copy only the checkpoint while ignoring a non-empty journal. Do not edit, truncate, rename, or delete WAL/checkpoint files while the server is running.

## Snapshot and change-feed clients

Typed clients should:

1. start a snapshot with cursor 0 and the unpinned sequence sentinel `UINT64_MAX`;
2. retain the returned snapshot sequence and use it for each following page;
3. restart from page zero if any later page returns `ResyncRequired`;
4. after snapshot completion, query changes after the snapshot sequence;
5. if the change feed returns `ResyncRequired`, reload a complete snapshot.

Paged typed snapshots are invalidated by any global store commit between pages. Under sustained writes, clients may need repeated snapshot retries. This is the intentional consistency/simplicity trade-off for 0.5.0.

## Read-only typed-object benchmark

For a workload-specific baseline, create or identify a typed object and run the standard-library benchmark:

```bash
export CRISP_BENCH_TOKEN='your-tenant-read-token'
python3 scripts/benchmark_typed_reads.py \
  --url http://127.0.0.1:9080 \
  --handle 1 \
  --requests 5000 \
  --concurrency 16 \
  --warmup 100
```

The benchmark performs read-only typed-object requests through the real HTTP/binary endpoint and reports successful reads per second plus p50/p95/p99/max request latency. It opens a new HTTP request for each operation, matching the server's `Connection: close` behavior. It does not benchmark mutation contention, large payloads, browser rendering, TLS/reverse-proxy overhead, or multi-process operation. Record host CPU, memory, compiler/build type, server worker count, object shape/size, and exact command alongside results. Do not publish a throughput number without those conditions.

## Graceful shutdown and restart

The process should be stopped through its service manager/container lifecycle. The main process joins worker threads on shutdown. The journal is flushed synchronously at each mutation. After restart, recovery validates checkpoint and journal. Preserve startup errors; do not delete a bad record to make the process start, because the complete corrupt-record case requires investigation or restore from a known-good backup.

## Container demo

The Compose configuration publishes only loopback ports and embeds one development credential into the browser assets. It is not a public deployment template. Keep the ports bound to localhost and never mount the volume into multiple replicas.

## Operational gaps

No built-in scheduler, automatic disk-pressure compaction, WAL encryption, backup manager, distributed replication, leader election, per-tenant metrics, automatic token rotation, or HA failover is included. Monitor disk space and process memory externally, and plan manual tested backup/restore procedures.


## Deploying custom type registrations

Custom schemas and registered C++ methods are compiled into the server application and added to `CustomTypeRegistry` during startup. Deploy server binaries and native clients with compatible codec/schema versions as a coordinated release. The browser method catalogue is loaded from the running server, so React does not need to contain native implementation code.

For a breaking custom schema change, register a new versioned schema (for example `com.example.Device.v2`), deploy a migration path, migrate stored objects, and only then retire the previous schema. Do not mutate an existing schema's field meanings in place. A restart loads the registered methods again from the server binary; journal/checkpoint data stores only portable object state, not executable handlers.

## Schema migration operations

Register both source and target `CustomTypeInfo` descriptors and a direct migration callback before serving requests. `DescribeCustomSchema` reports the available direct targets. A migration request is a normal revision-checked typed mutation and is written to the durable journal; back up/checkpoint the store before large migrations. Migration callbacks are trusted server code and should be deterministic, bounded, side-effect-free, and tested against representative old values. CRISP 0.5.0 does not infer field mappings or perform automatic multi-hop migration.

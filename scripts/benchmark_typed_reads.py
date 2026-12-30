#!/usr/bin/env python3
"""Read-only typed-object HTTP benchmark; reports latency, not a capacity guarantee."""
from __future__ import annotations

import argparse
import itertools
import os
import statistics
import sys
import time
from concurrent.futures import ThreadPoolExecutor
from typing import Any

from typed_smoke_test import OK, read_typed


def percentile(samples: list[float], p: float) -> float:
    ordered = sorted(samples)
    if not ordered:
        return 0.0
    index = max(0, min(len(ordered) - 1, int((p / 100.0) * len(ordered) + 0.999999) - 1))
    return ordered[index]


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--url", default="http://127.0.0.1:9080", help="CRISP server base URL")
    parser.add_argument("--handle", type=int, required=True, help="Existing typed-object handle to read")
    parser.add_argument("--requests", type=int, default=1000, help="Measured read count")
    parser.add_argument("--concurrency", type=int, default=8, help="Concurrent worker count")
    parser.add_argument("--warmup", type=int, default=50, help="Sequential warm-up reads")
    args = parser.parse_args()

    token = os.environ.get("CRISP_BENCH_TOKEN", "")
    if len(token) < 16:
        parser.error("set CRISP_BENCH_TOKEN to a valid bearer token (at least 16 characters)")
    if args.requests < 1 or args.concurrency < 1 or args.warmup < 0:
        parser.error("requests and concurrency must be positive; warmup cannot be negative")

    request_ids = itertools.count(9_000_000)
    def read_once() -> tuple[float, str | None]:
        started = time.perf_counter()
        try:
            status, actual_handle, _label, _object = read_typed(
                args.url.rstrip("/"), token, args.handle, next(request_ids)
            )
            if status != OK or actual_handle != args.handle:
                raise RuntimeError(f"unexpected read result: status={status}, handle={actual_handle}")
            return (time.perf_counter() - started) * 1000.0, None
        except Exception as exc:  # report transport/protocol failures as benchmark errors
            return (time.perf_counter() - started) * 1000.0, f"{type(exc).__name__}: {exc}"

    for _ in range(args.warmup):
        _, error = read_once()
        if error:
            print(f"Warm-up failed: {error}", file=sys.stderr)
            return 2

    started = time.perf_counter()
    with ThreadPoolExecutor(max_workers=args.concurrency) as pool:
        results = list(pool.map(lambda _index: read_once(), range(args.requests)))
    elapsed = time.perf_counter() - started

    latencies = [latency for latency, error in results if error is None]
    errors = [error for _latency, error in results if error is not None]
    print("CRISP typed read benchmark (read-only; one HTTP request per operation)")
    print(f"URL: {args.url.rstrip('/')}")
    print(f"Handle: {args.handle} | requests: {args.requests} | concurrency: {args.concurrency} | warm-up: {args.warmup}")
    print(f"Elapsed: {elapsed:.3f} s | successful reads: {len(latencies)} | errors: {len(errors)}")
    if latencies:
        print(f"Throughput: {len(latencies) / elapsed:.2f} successful reads/s")
        print(f"Latency ms: p50={percentile(latencies, 50):.3f} p95={percentile(latencies, 95):.3f} "
              f"p99={percentile(latencies, 99):.3f} max={max(latencies):.3f}")
    if errors:
        print("First errors:")
        for error in errors[:5]:
            print(f"  - {error}")
        return 1
    print("Note: this is a workload-specific local measurement, not a general capacity or SLA claim.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

#!/usr/bin/env python3
"""Cross-runtime CRISP v1 test using only Python stdlib + the native C++ editor."""
from __future__ import annotations

import argparse
import os
import re
import socket
import sys
import struct
import subprocess
import tempfile
import time
import zlib
from pathlib import Path
from typing import Any
from urllib.error import HTTPError
from urllib.request import Request, urlopen

MAGIC = b"CRSP"
VERSION = 1
HEADER = struct.Struct("<4sBBHQII")
K_CREATE_TYPED = 7
K_READ_TYPED = 8
K_MUTATE_TYPED = 9
K_COMPACT_TYPED = 13
OK, NOT_FOUND, CONFLICT, UNAUTHORIZED = 0, 2, 3, 8


def u16(value: int) -> bytes: return struct.pack("<H", value)
def u32(value: int) -> bytes: return struct.pack("<I", value)
def u64(value: int) -> bytes: return struct.pack("<Q", value)
def string16(value: str) -> bytes:
    data = value.encode("utf-8")
    if len(data) > 65535: raise ValueError("string16 too long")
    return u16(len(data)) + data

def encode_value(value: Any) -> bytes:
    if value is None: return b"\x00"
    if isinstance(value, bool): return b"\x01" + (b"\x01" if value else b"\x00")
    if isinstance(value, int): return b"\x02" + u64(value & ((1 << 64) - 1))
    if isinstance(value, float): return b"\x04" + struct.pack("<d", value)
    if isinstance(value, str):
        data = value.encode("utf-8")
        return b"\x05" + u32(len(data)) + data
    if isinstance(value, list): return b"\x07" + u32(len(value)) + b"".join(encode_value(x) for x in value)
    if isinstance(value, dict):
        fields = sorted(value.items())
        return b"\x08" + u32(len(fields)) + b"".join(string16(k) + encode_value(v) for k, v in fields)
    raise TypeError(f"Unsupported test value: {type(value)!r}")


class Reader:
    def __init__(self, data: bytes): self.data, self.pos = data, 0
    def take(self, size: int) -> bytes:
        if size < 0 or self.pos + size > len(self.data): raise ValueError("truncated binary data")
        value = self.data[self.pos:self.pos + size]; self.pos += size; return value
    def num(self, fmt: str) -> int | float:
        return struct.unpack(fmt, self.take(struct.calcsize(fmt)))[0]
    def s16(self) -> str: return self.take(int(self.num("<H"))).decode("utf-8")
    def value(self) -> Any:
        tag = int(self.num("<B"))
        if tag == 0: return None
        if tag == 1: return bool(self.num("<B"))
        if tag == 2: return self.num("<q")
        if tag == 3: return self.num("<Q")
        if tag == 4: return self.num("<d")
        if tag == 5: return self.take(int(self.num("<I"))).decode("utf-8")
        if tag == 6: return self.take(int(self.num("<I")))
        if tag == 7: return [self.value() for _ in range(int(self.num("<I")))]
        if tag in (8, 11, 12):
            schema = self.s16() if tag == 12 else None
            fields = {self.s16(): self.value() for _ in range(int(self.num("<I")))}
            if tag == 11: return {"$type": "graph", **fields}
            if tag == 12: return {"$type": "custom", "$schema": schema, "fields": fields}
            return fields
        if tag in (9, 10):
            rank = int(self.num("<B")); shape = [int(self.num("<I")) for _ in range(rank)]
            count = int(self.num("<I")); data = [self.value() for _ in range(count)]
            return {"$type": "matrix" if tag == 9 else "tensor", "shape": shape, "data": data}
        raise ValueError(f"unknown CRISP value tag {tag}")


def http_request(base: str, path: str, token: str | None = None, body: bytes | None = None) -> tuple[int, bytes]:
    headers = {}
    if token: headers["Authorization"] = f"Bearer {token}"
    if body is not None: headers["Content-Type"] = "application/vnd.crisp.v1"
    request = Request(base + path, data=body, headers=headers, method="POST" if body is not None else "GET")
    try:
        with urlopen(request, timeout=4) as response: return response.status, response.read()
    except HTTPError as error: return error.code, error.read()


def crisp_call(base: str, token: str, kind: int, payload: bytes, request_id: int) -> tuple[int, Reader]:
    frame = HEADER.pack(MAGIC, VERSION, kind, 0, request_id, len(payload), zlib.crc32(payload)) + payload
    http_status, response = http_request(base, "/crisp/v1", token, frame)
    if http_status != 200: raise AssertionError(f"CRISP HTTP status {http_status}: {response!r}")
    if len(response) < HEADER.size: raise AssertionError("truncated CRISP response frame")
    magic, version, raw_kind, flags, reply_id, length, checksum = HEADER.unpack_from(response)
    body = response[HEADER.size:]
    if magic != MAGIC or version != VERSION or raw_kind != (kind | 0x80) or flags != 0 or reply_id != request_id:
        raise AssertionError("CRISP response frame header mismatch")
    if length != len(body) or zlib.crc32(body) != checksum: raise AssertionError("CRISP response checksum/length mismatch")
    reader = Reader(body)
    status = int(reader.num("<H"))
    return status, reader


def create_typed(base: str, token: str, label: str, value: Any, tx: int) -> tuple[int, int]:
    payload = u64(tx) + string16(label) + encode_value(value)
    status, reader = crisp_call(base, token, K_CREATE_TYPED, payload, tx + 100000)
    if status != OK: raise AssertionError(f"create typed failed: status={status}")
    handle = int(reader.num("<Q")); sequence = int(reader.num("<Q")); reader.num("<B")
    return handle, sequence


def read_typed(base: str, token: str, handle: int, request_id: int) -> tuple[int, int, str, Any]:
    status, reader = crisp_call(base, token, K_READ_TYPED, u64(handle), request_id)
    if status != OK: return status, 0, "", None
    actual_handle = int(reader.num("<Q")); revision = int(reader.num("<Q")); label = reader.s16(); value = reader.value()
    if reader.pos != len(reader.data): raise AssertionError("extra bytes in typed read response")
    return status, actual_handle, label, {"revision": revision, "value": value}


def mutate_name(base: str, token: str, handle: int, revision: int, new_name: str, tx: int) -> int:
    path = b"\x01\x00" + string16("name")
    payload = u64(handle) + u64(revision) + u64(tx) + b"\x01" + path + encode_value(new_name)
    status, _ = crisp_call(base, token, K_MUTATE_TYPED, payload, tx + 200000)
    return status


def free_port() -> int:
    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        return int(sock.getsockname()[1])


def wait_health(base: str, token: str, process: subprocess.Popen[bytes]) -> None:
    deadline = time.time() + 8
    while time.time() < deadline:
        if process.poll() is not None: raise RuntimeError(f"server exited unexpectedly: {process.returncode}")
        try:
            status, _ = http_request(base, "/health", token)
            if status == 200: return
        except Exception: pass
        time.sleep(0.1)
    raise TimeoutError("CRISP server did not become healthy")


def run_server(server: Path, port: int, data_dir: Path, env: dict[str, str]) -> subprocess.Popen[bytes]:
    config = os.environ.copy()
    config.update({
        "CRISP_HOST": "127.0.0.1", "CRISP_PORT": str(port), "CRISP_DATA_DIR": str(data_dir),
        "CRISP_WORKERS": "4", "CRISP_TENANT_TOKENS": env["CRISP_TENANT_TOKENS"],
        "CRISP_READONLY_TENANT_TOKENS": env["CRISP_READONLY_TENANT_TOKENS"],
        "CRISP_API_TOKEN": "", "CRISP_ALLOWED_ORIGINS": "http://127.0.0.1:5173",
    })
    return subprocess.Popen([str(server)], cwd=server.parent.parent, env=config,
                            stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--server", type=Path, required=True)
    parser.add_argument("--typed-editor", type=Path, required=True)
    args = parser.parse_args()
    server = args.server.resolve(); editor = args.typed_editor.resolve()
    if not server.exists() or not editor.exists(): raise SystemExit("server or typed editor executable does not exist")

    write_token = "alpha-write-token-0123456789"
    beta_token = "beta-write-token-0123456789"
    read_token = "alpha-read-token-0123456789"
    credentials = {"CRISP_TENANT_TOKENS": f"alpha={write_token};beta={beta_token}",
                   "CRISP_READONLY_TENANT_TOKENS": f"alpha={read_token}"}
    with tempfile.TemporaryDirectory(prefix="crisp-typed-") as temp:
        # A non-loopback bind must fail closed unless at least one credential is configured.
        remote_env = os.environ.copy()
        for key in ("CRISP_API_TOKEN", "CRISP_TENANT_TOKENS", "CRISP_READONLY_TENANT_TOKENS"):
            remote_env.pop(key, None)
        remote_env.update({"CRISP_HOST": "0.0.0.0", "CRISP_PORT": str(free_port()),
                           "CRISP_DATA_DIR": str(Path(temp) / "remote-guard"),
                           "CRISP_API_TOKEN": "", "CRISP_TENANT_TOKENS": "",
                           "CRISP_READONLY_TENANT_TOKENS": ""})
        remote_guard = subprocess.run([str(server)], env=remote_env, text=True,
                                      capture_output=True, timeout=5)
        assert remote_guard.returncode != 0 and "authentication is mandatory" in remote_guard.stderr, \
            f"unauthenticated non-loopback bind did not fail closed: {remote_guard.returncode} {remote_guard.stderr}"
        data_dir = Path(temp) / "data"; port = free_port(); base = f"http://127.0.0.1:{port}"
        process = run_server(server, port, data_dir, credentials)
        try:
            wait_health(base, write_token, process)
            unauth, _ = http_request(base, "/health")
            assert unauth == 401, f"expected unauthenticated health to return 401, got {unauth}"

            # C++ creates an object; the browser-compatible binary reader observes it.
            cpp_env = os.environ.copy(); cpp_env["CRISP_API_TOKEN"] = write_token
            demo = subprocess.run([str(editor), "127.0.0.1", str(port), "demo"], env=cpp_env,
                                  text=True, capture_output=True, timeout=8, check=True)
            match = re.search(r"handle=0x([0-9a-fA-F]+)", demo.stdout)
            assert match, f"C++ demo did not print handle: {demo.stdout} {demo.stderr}"
            cpp_handle = int(match.group(1), 16)
            status, _, cpp_label, cpp_object = read_typed(base, write_token, cpp_handle, 21)
            assert status == OK and cpp_label == "Typed SDK demo" and cpp_object["value"]["$type"] == "custom"

            # A React-compatible binary request creates a recursive typed record.
            react_handle, _ = create_typed(base, write_token, "React-created", {
                "name": "created-in-react-protocol", "count": -17,
                "samples": [1.25, 2.5], "enabled": True,
            }, time.time_ns() & ((1 << 63) - 1))
            read = subprocess.run([str(editor), "127.0.0.1", str(port), "read", str(react_handle)],
                                  env=cpp_env, text=True, capture_output=True, timeout=8, check=True)
            assert "created-in-react-protocol" in read.stdout, read.stdout

            # C++ edits the object. The React-compatible protocol sees the same commit.
            status, _, _, before = read_typed(base, write_token, react_handle, 22)
            assert status == OK
            old_revision = before["revision"]
            subprocess.run([str(editor), "127.0.0.1", str(port), "set", str(react_handle), "name", "cpp-edited"],
                           env=cpp_env, text=True, capture_output=True, timeout=8, check=True)
            status, _, _, after = read_typed(base, write_token, react_handle, 23)
            assert status == OK and after["value"]["name"] == "cpp-edited"

            # Exercise the published read-only benchmark against the live typed HTTP endpoint.
            benchmark_env = os.environ.copy()
            benchmark_env["CRISP_BENCH_TOKEN"] = write_token
            benchmark = subprocess.run([
                sys.executable, str(Path(__file__).with_name("benchmark_typed_reads.py")),
                "--url", base, "--handle", str(react_handle),
                "--requests", "32", "--concurrency", "4", "--warmup", "4",
            ], env=benchmark_env, text=True, capture_output=True, timeout=20, check=True)
            assert "successful reads: 32" in benchmark.stdout and "errors: 0" in benchmark.stdout, benchmark.stdout

            # The native SDK returns a safe continuation cursor when a tenant-filtered page is full.
            changes_page = subprocess.run([str(editor), "127.0.0.1", str(port), "changes", "0", "1"],
                                          env=cpp_env, text=True, capture_output=True, timeout=8, check=True)
            assert "latest_sequence=3" in changes_page.stdout and "next_sequence=1" in changes_page.stdout \
                and "count=1" in changes_page.stdout, changes_page.stdout
            assert mutate_name(base, write_token, react_handle, old_revision, "stale-browser-edit",
                               time.time_ns() & ((1 << 63) - 1)) == CONFLICT

            # Tenant isolation and the read-only credential are enforced by the same boundary.
            status, _, _, _ = read_typed(base, beta_token, react_handle, 24)
            assert status == NOT_FOUND, f"tenant data leak: beta read returned {status}"
            status, _ = crisp_call(base, read_token, K_CREATE_TYPED,
                                   u64(811) + string16("read-only-denied") + encode_value({"x": 1}), 812)
            assert status == UNAUTHORIZED, f"read-only credential mutation returned {status}"
            status, _ = crisp_call(base, read_token, K_COMPACT_TYPED, b"", 813)
            assert status == UNAUTHORIZED, f"read-only credential compaction returned {status}"

            process.terminate(); process.wait(timeout=5)
            process = run_server(server, port, data_dir, credentials)
            wait_health(base, write_token, process)
            status, _, _, recovered = read_typed(base, write_token, react_handle, 25)
            assert status == OK and recovered["value"]["name"] == "cpp-edited"
            print("CRISP typed cross-runtime smoke test passed: bidirectional edits, safe native change cursor, stale-write conflict, tenant isolation, read-only create/compaction denial, remote-bind auth guard, and restart recovery.")
        finally:
            if process.poll() is None:
                process.terminate()
                try: process.wait(timeout=5)
                except subprocess.TimeoutExpired: process.kill(); process.wait(timeout=5)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

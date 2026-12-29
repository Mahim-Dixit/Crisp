#!/usr/bin/env python3
"""End-to-end CRISP API smoke test. Uses only Python's standard library."""
from __future__ import annotations
import argparse
import http.client
import os
import socket
import struct
import subprocess
import tempfile
import time
import zlib
from pathlib import Path

MAGIC = b"CRSP"
CONTENT_TYPE = "application/vnd.crisp.v1"


def frame(kind: int, request_id: int, payload: bytes) -> bytes:
    header = struct.pack("<4sBBHQII", MAGIC, 1, kind, 0, request_id, len(payload), zlib.crc32(payload) & 0xFFFFFFFF)
    return header + payload


def decode(data: bytes, kind: int, request_id: int) -> bytes:
    if len(data) < 24:
        raise AssertionError("response shorter than CRISP header")
    magic, version, response_kind, flags, actual_id, size, checksum = struct.unpack("<4sBBHQII", data[:24])
    if magic != MAGIC or version != 1 or response_kind != (kind | 0x80):
        raise AssertionError("invalid response envelope")
    if actual_id != request_id or size != len(data) - 24:
        raise AssertionError("response id/size mismatch")
    payload = data[24:]
    if zlib.crc32(payload) & 0xFFFFFFFF != checksum:
        raise AssertionError("response checksum mismatch")
    if len(payload) < 2:
        raise AssertionError("missing response status")
    status = struct.unpack_from("<H", payload)[0]
    if status != 0:
        raise AssertionError(f"CRISP status {status}")
    return payload[2:]


class Client:
    def __init__(self, port: int):
        self.port = port
        self.req = 100

    def call(self, kind: int, payload: bytes, expected_status: int = 0) -> bytes:
        self.req += 1
        conn = http.client.HTTPConnection("127.0.0.1", self.port, timeout=5)
        conn.request("POST", "/crisp/v1", body=frame(kind, self.req, payload),
                     headers={"Content-Type": CONTENT_TYPE})
        response = conn.getresponse()
        body = response.read()
        conn.close()
        if response.status != 200:
            raise AssertionError(f"HTTP {response.status}: {body!r}")
        # For expected stale-handle errors, decode the status without requiring zero.
        data = body
        if len(data) < 26:
            raise AssertionError("short framed response")
        magic, version, response_kind, _, rid, size, checksum = struct.unpack("<4sBBHQII", data[:24])
        assert magic == MAGIC and version == 1 and response_kind == (kind | 0x80) and rid == self.req
        payload_out = data[24:]
        assert size == len(payload_out) and (zlib.crc32(payload_out) & 0xFFFFFFFF) == checksum
        status = struct.unpack_from("<H", payload_out)[0]
        if status != expected_status:
            raise AssertionError(f"expected status {expected_status}, got {status}")
        return payload_out[2:]


def wait_health(port: int, process: subprocess.Popen[bytes]) -> None:
    for _ in range(60):
        if process.poll() is not None:
            raise RuntimeError(f"CRISP server exited with code {process.returncode}")
        try:
            conn = http.client.HTTPConnection("127.0.0.1", port, timeout=1)
            conn.request("GET", "/health")
            response = conn.getresponse()
            body = response.read()
            conn.close()
            if response.status == 200 and b'"status":"ok"' in body:
                return
        except OSError:
            pass
        time.sleep(0.1)
    raise TimeoutError("CRISP server did not become healthy")


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--server", required=True, help="Path to crisp_server executable")
    args = parser.parse_args()
    server = str(Path(args.server).resolve())
    if not Path(server).exists():
        raise SystemExit(f"server executable not found: {server}")
    with socket.socket() as probe:
        probe.bind(("127.0.0.1", 0))
        port = probe.getsockname()[1]
    with tempfile.TemporaryDirectory(prefix="crisp-smoke-") as data_dir:
        env = os.environ.copy()
        env.update({"CRISP_HOST": "127.0.0.1", "CRISP_PORT": str(port), "CRISP_DATA_DIR": data_dir,
                    "CRISP_WORKERS": "2", "CRISP_ALLOWED_ORIGINS": "http://localhost:5173"})
        process = subprocess.Popen([server], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
        try:
            wait_health(port, process)
            client = Client(port)
            label = b"smoke-object"
            create_payload = struct.pack("<QdddH", 7001, 12.5, 0.0, 100.0, len(label)) + label
            created = client.call(1, create_payload)
            handle, sequence, duplicate = struct.unpack_from("<QQB", created)
            assert handle != 0 and sequence == 1 and duplicate == 0

            read = client.call(3, struct.pack("<Q", handle))
            read_handle, stamp, value = struct.unpack_from("<QQd", read)
            assert read_handle == handle and value == 12.5 and stamp == 1
            # Object projection field stamps begin after handle, object stamp, and 3 doubles + flags.
            value_stamp = struct.unpack_from("<Q", read, 8 + 8 + 8 + 8 + 8 + 4)[0]

            set_payload = struct.pack("<QHQQd", handle, 1, value_stamp, 7002, 33.75)
            changed = client.call(2, set_payload)
            _, update_sequence, _ = struct.unpack_from("<QQB", changed)
            assert update_sequence == 2

            read_after = client.call(3, struct.pack("<Q", handle))
            assert struct.unpack_from("<d", read_after, 16)[0] == 33.75

            changes = client.call(5, struct.pack("<QI", 0, 16))
            latest, oldest, count = struct.unpack_from("<QQI", changes)
            assert latest == 2 and oldest == 1 and count == 2

            destroyed = client.call(4, struct.pack("<QQ", handle, 7003))
            _, destroy_sequence, _ = struct.unpack_from("<QQB", destroyed)
            assert destroy_sequence == 3
            client.call(3, struct.pack("<Q", handle), expected_status=2)

            # Restart against the same journal and verify the deleted handle stays invalid.
            process.terminate()
            process.wait(timeout=5)
            process = subprocess.Popen([server], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
            wait_health(port, process)
            recovered = Client(port)
            recovered.call(3, struct.pack("<Q", handle), expected_status=2)
            recovered_changes = recovered.call(5, struct.pack("<QI", 0, 16))
            recovered_latest, _, recovered_count = struct.unpack_from("<QQI", recovered_changes)
            assert recovered_latest == 3 and recovered_count == 3
            print("CRISP integration smoke test passed: health/create/read/update/changes/destroy/stale-handle/journal-restart")
            return 0
        finally:
            process.terminate()
            try:
                process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait(timeout=5)


if __name__ == "__main__":
    raise SystemExit(main())

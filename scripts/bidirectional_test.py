#!/usr/bin/env python3
"""Cross-client integration test: React-compatible protocol client <-> C++ SDK."""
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


def decode(data: bytes, kind: int, request_id: int) -> tuple[int, bytes]:
    if len(data) < 26:
        raise AssertionError("response shorter than CRISP frame")
    magic, version, response_kind, flags, actual_id, size, checksum = struct.unpack("<4sBBHQII", data[:24])
    if magic != MAGIC or version != 1 or response_kind != (kind | 0x80) or flags != 0:
        raise AssertionError("invalid CRISP response frame")
    if actual_id != request_id or size != len(data) - 24:
        raise AssertionError("response request id or declared size mismatch")
    payload = data[24:]
    if zlib.crc32(payload) & 0xFFFFFFFF != checksum:
        raise AssertionError("response checksum mismatch")
    return struct.unpack_from("<H", payload)[0], payload[2:]


class ProtocolClient:
    """Uses the exact binary envelope and operation layout used by the React client."""
    def __init__(self, port: int):
        self.port = port
        self.request_id = 500
        self.transaction_id = 9000

    def call(self, kind: int, payload: bytes, expected_status: int = 0) -> bytes:
        self.request_id += 1
        conn = http.client.HTTPConnection("127.0.0.1", self.port, timeout=5)
        conn.request("POST", "/crisp/v1", body=frame(kind, self.request_id, payload),
                     headers={"Content-Type": CONTENT_TYPE})
        response = conn.getresponse()
        body = response.read()
        conn.close()
        if response.status != 200:
            raise AssertionError(f"HTTP {response.status}: {body!r}")
        status, result = decode(body, kind, self.request_id)
        if status != expected_status:
            raise AssertionError(f"expected CRISP status {expected_status}, got {status}")
        return result

    def create(self) -> int:
        self.transaction_id += 1
        label = b"shared-react-cpp"
        payload = struct.pack("<QdddH", self.transaction_id, 20.0, 0.0, 100.0, len(label)) + label
        result = self.call(1, payload)
        handle, _, _ = struct.unpack_from("<QQB", result)
        return handle

    def read(self, handle: int) -> dict[str, float | int]:
        result = self.call(3, struct.pack("<Q", handle))
        return {
            "handle": struct.unpack_from("<Q", result, 0)[0],
            "value": struct.unpack_from("<d", result, 16)[0],
            "minimum": struct.unpack_from("<d", result, 24)[0],
            "maximum": struct.unpack_from("<d", result, 32)[0],
            "value_stamp": struct.unpack_from("<Q", result, 44)[0],
            "minimum_stamp": struct.unpack_from("<Q", result, 52)[0],
            "maximum_stamp": struct.unpack_from("<Q", result, 60)[0],
        }

    def read_status(self, handle: int, expected_status: int) -> None:
        result = self.call_status(3, struct.pack("<Q", handle), expected_status)
        assert result == b""

    def call_status(self, kind: int, payload: bytes, expected_status: int) -> bytes:
        self.request_id += 1
        conn = http.client.HTTPConnection("127.0.0.1", self.port, timeout=5)
        conn.request("POST", "/crisp/v1", body=frame(kind, self.request_id, payload),
                     headers={"Content-Type": CONTENT_TYPE})
        response = conn.getresponse()
        body = response.read()
        conn.close()
        if response.status != 200:
            raise AssertionError(f"HTTP {response.status}: {body!r}")
        status, result = decode(body, kind, self.request_id)
        if status != expected_status:
            raise AssertionError(f"expected CRISP status {expected_status}, got {status}")
        return result

    def set(self, handle: int, field: int, stamp: int, value: float) -> int:
        self.transaction_id += 1
        result = self.call(2, struct.pack("<QHQQd", handle, field, stamp, self.transaction_id, value))
        _, sequence, _ = struct.unpack_from("<QQB", result)
        return sequence


def wait_health(port: int, process: subprocess.Popen[bytes]) -> None:
    for _ in range(80):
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


def run_cpp(editor: str, port: int, *args: str) -> str:
    result = subprocess.run([editor, "127.0.0.1", str(port), *args], check=True,
                            text=True, capture_output=True, timeout=10)
    return result.stdout


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--server", required=True)
    parser.add_argument("--cpp-editor", required=True)
    args = parser.parse_args()
    server = str(Path(args.server).resolve())
    editor = str(Path(args.cpp_editor).resolve())
    if not Path(server).exists() or not Path(editor).exists():
        raise SystemExit("server or C++ SDK editor executable not found")

    with socket.socket() as probe:
        probe.bind(("127.0.0.1", 0))
        port = probe.getsockname()[1]
    with tempfile.TemporaryDirectory(prefix="crisp-bidirectional-") as data_dir:
        env = os.environ.copy()
        env.update({"CRISP_HOST": "127.0.0.1", "CRISP_PORT": str(port), "CRISP_DATA_DIR": data_dir,
                    "CRISP_WORKERS": "3", "CRISP_ALLOWED_ORIGINS": "http://localhost:5173"})
        process = subprocess.Popen([server], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
        try:
            wait_health(port, process)
            react = ProtocolClient(port)

            # A React-compatible binary client creates the object; the C++ SDK reads it.
            handle = react.create()
            cpp_read = run_cpp(editor, port, "read", str(handle))
            assert "VALUE 20" in cpp_read and "MINIMUM 0" in cpp_read and "MAXIMUM 100" in cpp_read

            # C++ changes value; the React-compatible client sees the committed update.
            initial = react.read(handle)
            cpp_update = run_cpp(editor, port, "set", str(handle), "value", "37.5")
            assert "UPDATED SEQUENCE" in cpp_update
            after_cpp = react.read(handle)
            assert after_cpp["value"] == 37.5

            # React's old field stamp is now stale: it cannot overwrite the C++ commit.
            react.transaction_id += 1
            stale_payload = struct.pack("<QHQQd", handle, 1, int(initial["value_stamp"]), react.transaction_id, 88.0)
            react.call_status(2, stale_payload, expected_status=3)
            assert react.read(handle)["value"] == 37.5

            # React changes maximum; a C++ read observes it immediately.
            current = react.read(handle)
            react.set(handle, 3, int(current["maximum_stamp"]), 125.0)
            cpp_read = run_cpp(editor, port, "read", str(handle))
            assert "MAXIMUM 125" in cpp_read

            # C++ changes minimum; React-compatible read observes it.
            run_cpp(editor, port, "set", str(handle), "minimum", "-10")
            after_cpp = react.read(handle)
            assert after_cpp["minimum"] == -10.0

            # A native C++ program can also allocate and destroy objects in that same vault.
            cpp_created = run_cpp(editor, port, "create", "cpp-created", "8", "0", "10")
            created_line = next(line for line in cpp_created.splitlines() if line.startswith("CREATED HANDLE "))
            cpp_handle = int(created_line.split()[2])
            assert react.read(cpp_handle)["value"] == 8.0
            run_cpp(editor, port, "destroy", str(cpp_handle))
            react.read_status(cpp_handle, expected_status=2)

            cpp_changes = run_cpp(editor, port, "changes", "0")
            assert "LATEST 6" in cpp_changes

            # Durable restart preserves edits from both clients.
            process.terminate()
            process.wait(timeout=5)
            process = subprocess.Popen([server], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
            wait_health(port, process)
            recovered = ProtocolClient(port).read(handle)
            assert recovered["value"] == 37.5 and recovered["minimum"] == -10.0 and recovered["maximum"] == 125.0
            changes = ProtocolClient(port).call(5, struct.pack("<QI", 0, 32))
            latest, oldest, count = struct.unpack_from("<QQI", changes)
            assert latest == 6 and oldest == 1 and count == 6
            ProtocolClient(port).read_status(cpp_handle, expected_status=2)

            print("CRISP bidirectional test passed: React-protocol and C++ SDK create/read/update/delete, cross-client visibility, stale-write conflict, WAL restart recovery")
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

#!/usr/bin/env python3
"""Run the compiled custom struct/class/method example against a fresh server."""
from __future__ import annotations

import os
import socket
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.request
from pathlib import Path


def free_port() -> int:
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as sock:
        sock.bind(("127.0.0.1", 0))
        return int(sock.getsockname()[1])


def wait_for_server(port: int, process: subprocess.Popen[str]) -> None:
    url = f"http://127.0.0.1:{port}/health"
    deadline = time.monotonic() + 10.0
    last_error: Exception | None = None
    while time.monotonic() < deadline:
        if process.poll() is not None:
            raise RuntimeError(f"CRISP server exited early with code {process.returncode}")
        try:
            with urllib.request.urlopen(url, timeout=0.5) as response:
                if response.status == 200:
                    return
        except (OSError, urllib.error.URLError) as error:
            last_error = error
        time.sleep(0.05)
    raise TimeoutError(f"CRISP server did not become ready: {last_error}")


def main() -> int:
    if len(sys.argv) != 3:
        print("usage: custom_types_smoke_test.py SERVER DEMO", file=sys.stderr)
        return 2
    server = Path(sys.argv[1]).resolve()
    demo = Path(sys.argv[2]).resolve()
    if not server.is_file() or not demo.is_file():
        print("server or custom demo executable does not exist", file=sys.stderr)
        return 2

    port = free_port()
    with tempfile.TemporaryDirectory(prefix="crisp-custom-types-") as data_dir:
        env = os.environ.copy()
        env.update({
            "CRISP_HOST": "127.0.0.1",
            "CRISP_PORT": str(port),
            "CRISP_DATA_DIR": data_dir,
        })
        process = subprocess.Popen(
            [str(server)], cwd=server.parent.parent, env=env,
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
        )
        try:
            wait_for_server(port, process)
            result = subprocess.run(
                [str(demo), "127.0.0.1", str(port)],
                cwd=server.parent.parent, env=env, text=True,
                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=15,
            )
            print(result.stdout, end="")
            if result.returncode != 0:
                raise RuntimeError(f"custom object demo exited with code {result.returncode}")
            print("CRISP custom type HTTP integration test passed")
            return 0
        finally:
            process.terminate()
            try:
                output, _ = process.communicate(timeout=3)
            except subprocess.TimeoutExpired:
                process.kill()
                output, _ = process.communicate(timeout=3)
            if process.returncode not in (0, -15, 143, None) and output:
                print(output, file=sys.stderr)


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except Exception as exc:  # test helper: print actionable failure to CTest
        print(f"custom type integration failed: {exc}", file=sys.stderr)
        raise SystemExit(1)

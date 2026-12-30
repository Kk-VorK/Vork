#!/usr/bin/env python3
"""Integration tests for sdk/python/vork_migrate.py.

Covers JSON/NDJSON snapshot round-trips through a live vorkd + vork-http pair
and Redis RESP import against a local mock RESP2 server.
"""

from __future__ import annotations

import base64
import contextlib
import io
import json
import os
import socket
import subprocess
import sys
import tempfile
import threading
import time
import unittest
import uuid
from pathlib import Path
from typing import Any

IS_WINDOWS = os.name == "nt"

if IS_WINDOWS:
    import ctypes
    from ctypes import wintypes

    _kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
    _create_file_w = _kernel32.CreateFileW
    _create_file_w.argtypes = [
        wintypes.LPCWSTR,
        wintypes.DWORD,
        wintypes.DWORD,
        wintypes.LPVOID,
        wintypes.DWORD,
        wintypes.DWORD,
        wintypes.HANDLE,
    ]
    _create_file_w.restype = wintypes.HANDLE
    _close_handle = _kernel32.CloseHandle
    _close_handle.argtypes = [wintypes.HANDLE]
    _close_handle.restype = wintypes.BOOL
    _INVALID_HANDLE_VALUE = ctypes.c_void_p(-1).value

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "sdk" / "python"))

import vork_migrate  # noqa: E402
from vork_client import (  # noqa: E402
    VorkClient,
    VorkError,
    VorkNotFoundError,
)

if len(sys.argv) >= 3:
    VORKD_BIN = sys.argv[1]
    VORK_HTTP_BIN = sys.argv[2]
    sys.argv = [sys.argv[0]]
else:
    VORKD_BIN = "vorkd"
    VORK_HTTP_BIN = "vork-http"


def free_port() -> int:
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as sock:
        sock.bind(("127.0.0.1", 0))
        return int(sock.getsockname()[1])


def _is_named_pipe(path: str) -> bool:
    normalized = path.replace("/", "\\").lower()
    return normalized.startswith("\\\\.\\pipe\\")


def _windows_pipe_connectable(path: str) -> bool:
    GENERIC_READ = 0x80000000
    GENERIC_WRITE = 0x40000000
    OPEN_EXISTING = 3
    handle = _create_file_w(
        path,
        GENERIC_READ | GENERIC_WRITE,
        0,
        None,
        OPEN_EXISTING,
        0,
        None,
    )
    if not handle or handle in (-1, _INVALID_HANDLE_VALUE):
        return False
    _close_handle(handle)
    return True


def wait_for_socket(path: str, timeout: float = 5.0) -> None:
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if IS_WINDOWS and _is_named_pipe(path):
            if _windows_pipe_connectable(path):
                return
        elif path and Path(path).exists() and hasattr(socket, "AF_UNIX"):
            try:
                with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as sock:
                    sock.settimeout(0.5)
                    sock.connect(path)
                    return
            except OSError:
                pass
        time.sleep(0.05)
    raise RuntimeError(f"timed out waiting for socket {path}")


def wait_for_port(port: int, timeout: float = 5.0) -> None:
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        try:
            with socket.create_connection(("127.0.0.1", port), timeout=0.5):
                return
        except OSError:
            time.sleep(0.05)
    raise RuntimeError(f"timed out waiting for port {port}")


class VorkServices:
    """Starts a temporary vorkd + vork-http pair and cleans them up."""

    def __init__(self) -> None:
        self._tmp = tempfile.TemporaryDirectory(prefix="vork_migrate_test_")
        self.tmp = Path(self._tmp.name)
        if IS_WINDOWS:
            self.socket_path = (
                f"\\\\.\\pipe\\vork-migrate-{os.getpid()}-{uuid.uuid4().hex[:8]}"
            )
        else:
            self.socket_path = str(self.tmp / "vortex.sock")
        self.data_dir = self.tmp / "data"
        self.token = "vork_migrate_integration_token_0123456789abcdef"
        self.port = free_port()
        self.base_url = f"http://127.0.0.1:{self.port}"
        self._daemon: subprocess.Popen[bytes] | None = None
        self._http: subprocess.Popen[bytes] | None = None

    @staticmethod
    def _clean_env() -> dict[str, str]:
        env = os.environ.copy()
        if not IS_WINDOWS:
            env["PATH"] = "/usr/local/bin:/usr/bin:/bin"
        for key in (
            "VORK_HTTP_TOKEN",
            "KLIB_HTTP_TOKEN",
            "VORK_SOCKET",
            "KLIB_SOCKET",
            "VORK_ACL_FILE",
            "KLIB_ACL_FILE",
            "VORK_VAULT",
            "KLIB_VAULT",
            "VORK_DATA_DIR",
            "KLIB_DATA_DIR",
        ):
            env.pop(key, None)
        return env

    def __enter__(self) -> "VorkServices":
        env = self._clean_env()
        self._daemon = subprocess.Popen(
            [
                VORKD_BIN,
                "--socket",
                self.socket_path,
                "--data-dir",
                str(self.data_dir),
                "--save-interval",
                "1",
            ],
            env=env,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )
        wait_for_socket(self.socket_path)

        token_file = self.tmp / "http.token"
        token_file.write_text(self.token + "\n", encoding="utf-8")
        self._http = subprocess.Popen(
            [
                VORK_HTTP_BIN,
                "--host",
                "127.0.0.1",
                "--port",
                str(self.port),
                "--socket",
                self.socket_path,
                "--token-file",
                str(token_file),
            ],
            env=env,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )
        wait_for_port(self.port)
        return self

    def __exit__(self, exc_type: Any, exc: Any, tb: Any) -> None:
        for proc in (self._http, self._daemon):
            if proc is None:
                continue
            proc.terminate()
            try:
                proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait(timeout=5)
        self._tmp.cleanup()

    def client(self, vault: str) -> VorkClient:
        return VorkClient(
            base_url=self.base_url,
            token=self.token,
            vault=vault,
            timeout=5.0,
        )


class MockRedisServer:
    """Tiny RESP2 server for SCAN/TYPE/GET/PTTL/AUTH/SELECT tests."""

    def __init__(self, data: dict[bytes, tuple[str, bytes, int]], password: str | None = None) -> None:
        self.data = data
        self.password = password
        self.page_size = 2
        self._sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self._sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self._sock.bind(("127.0.0.1", 0))
        self.port = int(self._sock.getsockname()[1])
        self._sock.listen(4)
        self._sock.settimeout(0.2)
        self._stop = threading.Event()
        self._thread = threading.Thread(target=self._serve, daemon=True)
        self._error: BaseException | None = None

    def __enter__(self) -> "MockRedisServer":
        self._thread.start()
        return self

    def __exit__(self, exc_type: Any, exc: Any, tb: Any) -> None:
        self._stop.set()
        self._thread.join(timeout=3)
        self._sock.close()
        if self._error is not None and exc is None:
            raise self._error

    @staticmethod
    def _bulk(data: bytes) -> bytes:
        return f"${len(data)}\r\n".encode("ascii") + data + b"\r\n"

    @staticmethod
    def _array(items: list[bytes]) -> bytes:
        return f"*{len(items)}\r\n".encode("ascii") + b"".join(items)

    def _serve(self) -> None:
        try:
            while not self._stop.is_set():
                try:
                    conn, _ = self._sock.accept()
                except socket.timeout:
                    continue
                except OSError:
                    break
                with conn:
                    conn.settimeout(2.0)
                    self._handle_connection(conn)
        except BaseException as exc:  # surfaced in __exit__
            self._error = exc

    def _handle_connection(self, conn: socket.socket) -> None:
        rfile = conn.makefile("rb")
        authenticated = self.password is None
        try:
            while not self._stop.is_set():
                command = self._read_command(rfile)
                if command is None:
                    return
                name = command[0].decode("ascii", errors="ignore").upper()
                if name == "AUTH":
                    password = command[1].decode("utf-8") if len(command) > 1 else ""
                    if self.password is not None and password == self.password:
                        authenticated = True
                        conn.sendall(b"+OK\r\n")
                    else:
                        conn.sendall(b"-WRONGPASS invalid password\r\n")
                elif not authenticated:
                    conn.sendall(b"-NOAUTH Authentication required.\r\n")
                elif name == "SELECT":
                    conn.sendall(b"+OK\r\n")
                elif name == "SCAN":
                    conn.sendall(self._scan(command))
                elif name == "TYPE":
                    key = command[1]
                    if key in self.data:
                        conn.sendall(b"+" + self.data[key][0].encode("ascii") + b"\r\n")
                    else:
                        conn.sendall(b"+none\r\n")
                elif name == "GET":
                    item = self.data.get(command[1])
                    if item is None or item[0] != "string":
                        conn.sendall(b"$-1\r\n")
                    else:
                        conn.sendall(self._bulk(item[1]))
                elif name == "PTTL":
                    item = self.data.get(command[1])
                    if item is None:
                        conn.sendall(b":-2\r\n")
                    else:
                        conn.sendall(f":{item[2]}\r\n".encode("ascii"))
                elif name == "QUIT":
                    conn.sendall(b"+OK\r\n")
                    return
                else:
                    conn.sendall(b"-ERR unknown command in mock Redis\r\n")
        finally:
            rfile.close()

    def _scan(self, command: list[bytes]) -> bytes:
        cursor = int(command[1].decode("ascii"))
        keys = sorted(self.data.keys())
        start = max(0, cursor)
        page = keys[start:start + self.page_size]
        next_index = start + len(page)
        next_cursor = "0" if next_index >= len(keys) else str(next_index)
        return self._array([
            self._bulk(next_cursor.encode("ascii")),
            self._array([self._bulk(key) for key in page]),
        ])

    @staticmethod
    def _read_command(rfile: Any) -> list[bytes] | None:
        prefix = rfile.read(1)
        if not prefix:
            return None
        if prefix != b"*":
            raise RuntimeError(f"unexpected RESP command prefix {prefix!r}")
        line = rfile.readline()
        if not line:
            return None
        count = int(line.strip())
        args: list[bytes] = []
        for _ in range(count):
            header = rfile.readline()
            if header[:1] != b"$":
                raise RuntimeError("expected RESP bulk argument")
            length = int(header[1:].strip())
            data = rfile.read(length)
            if rfile.read(2) != b"\r\n":
                raise RuntimeError("malformed RESP argument")
            args.append(data)
        return args


class MigrationTests(unittest.TestCase):
    def test_json_and_ndjson_snapshot_roundtrip(self) -> None:
        with VorkServices() as svc:
            src = svc.client("mig_src")
            self.assertTrue(src.create_table("records"))
            src.put("records", "int", 42, type_hint="i64")
            src.put("records", "float", 3.5, type_hint="f64")
            src.put("records", "flag", True, type_hint="bool")
            src.put("records", "text", "hello vork", type_hint="string")
            src.put("records", "vec", (1.5, -2.0, 9.81), type_hint="r3")
            src.put("records", "blob", b"\x00\x01\xfe\xff", type_hint="bytes")
            for idx in range(115):
                src.put("records", f"bulk_{idx:03d}", f"v{idx}", type_hint="string")

            json_path = svc.tmp / "snapshot.json"
            ndjson_path = svc.tmp / "snapshot.ndjson"
            json_summary = vork_migrate.export_vault(
                src, json_path, fmt="auto", page_size=50
            )
            self.assertEqual(json_summary, {"tables": 1, "records": 121})

            doc = json.loads(json_path.read_text(encoding="utf-8"))
            self.assertEqual(doc["format"], vork_migrate.SNAPSHOT_FORMAT)
            self.assertEqual(doc["version"], vork_migrate.SNAPSHOT_VERSION)
            by_key = {row["key"]: row for row in doc["tables"]["records"]}
            self.assertEqual(by_key["int"]["value"], 42)
            self.assertEqual(by_key["blob"]["value"], base64.b64encode(b"\x00\x01\xfe\xff").decode("ascii"))

            ndjson_summary = vork_migrate.export_vault(
                src, ndjson_path, fmt="auto", page_size=37
            )
            self.assertEqual(ndjson_summary, {"tables": 1, "records": 121})
            lines = ndjson_path.read_text(encoding="utf-8").splitlines()
            self.assertEqual(len(lines), 122)
            self.assertEqual(json.loads(lines[0])["kind"], "meta")

            dst = svc.client("mig_dst")
            summary = vork_migrate.import_snapshot(dst, json_path)
            self.assertEqual(summary, {"tables": 1, "records": 121})
            self.assertEqual(dst.get("records", "int"), 42)
            self.assertEqual(dst.get("records", "float"), 3.5)
            self.assertIs(dst.get("records", "flag"), True)
            self.assertEqual(dst.get("records", "text"), "hello vork")
            self.assertEqual(dst.get("records", "vec"), (1.5, -2.0, 9.81))
            self.assertEqual(dst.get("records", "blob"), b"\x00\x01\xfe\xff")
            self.assertEqual(dst.get("records", "bulk_000"), "v0")
            self.assertEqual(dst.get("records", "bulk_114"), "v114")

            dst2 = svc.client("mig_dst2")
            dry = vork_migrate.import_snapshot(dst2, ndjson_path, dry_run=True)
            self.assertEqual(dry, {"tables": 1, "records": 121})
            self.assertNotIn("records", dst2.tables())

            summary2 = vork_migrate.import_snapshot(dst2, ndjson_path)
            self.assertEqual(summary2, {"tables": 1, "records": 121})
            self.assertEqual(dst2.get("records", "blob"), b"\x00\x01\xfe\xff")
            self.assertEqual(dst2.get("records", "vec"), (1.5, -2.0, 9.81))
            self.assertEqual(dst2.get("records", "bulk_042"), "v42")

    def test_mock_resp_import_into_vorkd(self) -> None:
        mock_data: dict[bytes, tuple[str, bytes, int]] = {
            b"alpha": ("string", b"value-one", -1),
            b"beta": ("string", b"value-two", 60000),
            b"binary": ("string", b"\xff\x00\xfe", -1),
            b"mylist": ("list", b"", -1),
            b"expired": ("string", b"old", -2),
        }
        with VorkServices() as svc, MockRedisServer(mock_data, password="redis-secret") as mock:
            dst = svc.client("redis_mig")
            summary = vork_migrate.import_redis(
                dst,
                "imported",
                host="127.0.0.1",
                port=mock.port,
                db=2,
                password="redis-secret",
                scan_count=2,
            )
            self.assertEqual(summary["scanned"], 5)
            self.assertEqual(summary["imported"], 3)
            self.assertEqual(summary["ttl_imported"], 1)
            self.assertEqual(summary["skipped_non_string"], 1)
            self.assertEqual(summary["skipped_expired"], 1)
            self.assertEqual(summary["skipped_invalid"], 0)

            self.assertEqual(dst.get("imported", "alpha"), "value-one")
            self.assertEqual(dst.get("imported", "beta"), "value-two")
            self.assertEqual(dst.get("imported", "binary"), b"\xff\x00\xfe")
            with self.assertRaises(VorkNotFoundError):
                dst.get("imported", "mylist")
            with self.assertRaises(VorkNotFoundError):
                dst.get("imported", "expired")
            expiry = dst.get("imported", "__ttl__:beta")
            self.assertIsInstance(expiry, int)
            self.assertGreaterEqual(expiry, int(time.time()) + 55)
            self.assertLessEqual(expiry, int(time.time()) + 62)

            # CLI entrypoint smoke test (dry-run against the same mock server)
            out = io.StringIO()
            with contextlib.redirect_stdout(out):
                code = vork_migrate.main([
                    "import-redis",
                    "--url", svc.base_url,
                    "--token", svc.token,
                    "--vault", "cli_mig",
                    "--table", "imported",
                    "--host", "127.0.0.1",
                    "--port", str(mock.port),
                    "--redis-password", "redis-secret",
                    "--dry-run",
                ])
            self.assertEqual(code, 0)
            payload = json.loads(out.getvalue())
            self.assertEqual(payload["imported"], 3)


if __name__ == "__main__":
    unittest.main(verbosity=2)

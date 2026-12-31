#!/usr/bin/env python3
"""Integration tests for the zero-dependency Vork SDKs.

Starts a temporary ``vorkd`` (cluster-enabled) and ``vork-http`` pair, exercises
the Python SDK directly, and runs the TypeScript/JavaScript, Go and Rust SDK
tests against the same live service when those toolchains are available.
"""

from __future__ import annotations

import os
import shutil
import socket
import subprocess
import sys
import tempfile
import time
import unittest
import uuid
from pathlib import Path
from typing import Any
from unittest import mock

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

from vork_client import (  # noqa: E402
    VorkAuthError,
    VorkClient,
    VorkError,
    VorkNotFoundError,
)
from vork_store import VorkStore  # noqa: E402

if len(sys.argv) >= 3:
    VORKD_BIN = sys.argv[1]
    VORK_HTTP_BIN = sys.argv[2]
    sys.argv = [sys.argv[0]]
else:
    VORKD_BIN = os.environ.get("VORKD_BIN", "vorkd")
    VORK_HTTP_BIN = os.environ.get("VORK_HTTP_BIN", "vork-http")

CLUSTER_KEY = "0123456789abcdef" * 4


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

    SEED_BASE_VAULT = "sdk_seedbase"

    def __init__(self, cluster: bool = True, seed_base: bool = True) -> None:
        self._tmp = tempfile.TemporaryDirectory(prefix="vork_sdk_test_")
        self.tmp = Path(self._tmp.name)
        if IS_WINDOWS:
            self.socket_path = (
                f"\\\\.\\pipe\\vork-sdk-{os.getpid()}-{uuid.uuid4().hex[:8]}"
            )
        else:
            self.socket_path = str(self.tmp / "vortex.sock")
        self.data_dir = self.tmp / "data"
        self.token = "vork_sdk_integration_token_0123456789abcdef"
        self.port = free_port()
        self.base_url = f"http://127.0.0.1:{self.port}"
        self.cluster = cluster
        self.cluster_port = free_port() if cluster else 0
        self.seed_base = seed_base
        self._daemon: subprocess.Popen[bytes] | None = None
        self._http: subprocess.Popen[bytes] | None = None

    def _clean_env(self) -> dict[str, str]:
        env = os.environ.copy()
        if not IS_WINDOWS:
            env["PATH"] = "/usr/local/bin:/usr/bin:/bin"
        for key in list(env):
            if key.startswith(("VORK_", "KLIB_")):
                env.pop(key, None)
        if self.cluster:
            env.update(
                {
                    "VORK_CLUSTER_ENABLED": "1",
                    "VORK_NODE_ID": "sdk-node",
                    "VORK_CLUSTER_BIND": f"127.0.0.1:{self.cluster_port}",
                    "VORK_CLUSTER_ADVERTISE": f"127.0.0.1:{self.cluster_port}",
                    "VORK_CLUSTER_KEY": CLUSTER_KEY,
                    "VORK_CLUSTER_WRITE_QUORUM": "async",
                }
            )
        return env

    def _start_processes(self) -> None:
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

        token_file = self.token_file()
        token_file.write_text(f"VORK_HTTP_TOKEN={self.token}\n", encoding="utf-8")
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

    def _stop_processes(self) -> None:
        for proc in (self._http, self._daemon):
            if proc is None:
                continue
            proc.terminate()
            try:
                proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait(timeout=5)
        self._http = None
        self._daemon = None

    def __enter__(self) -> "VorkServices":
        self._start_processes()
        if self.seed_base:
            # Create a base vault on disk, then restart before mounting any
            # overlay: vorkd only mounts a base vault that is not loaded.
            seed = VorkClient(
                base_url=self.base_url,
                token=self.token,
                vault=self.SEED_BASE_VAULT,
                timeout=5.0,
            )
            seed.create_table("items")
            seed.put("items", "base_key", "base_value")
            seed.save()
            self._stop_processes()
            self.port = free_port()
            self.base_url = f"http://127.0.0.1:{self.port}"
            if self.cluster:
                self.cluster_port = free_port()
            self._start_processes()
        return self

    def __exit__(self, exc_type: Any, exc: Any, tb: Any) -> None:
        self._stop_processes()
        self._tmp.cleanup()

    def client(self, vault: str, token: str | None = None) -> VorkClient:
        return VorkClient(
            base_url=self.base_url,
            token=self.token if token is None else token,
            vault=vault,
            timeout=5.0,
        )

    def token_file(self) -> Path:
        return self.tmp / "http.token"

    def sdk_env(self, vault: str) -> dict[str, str]:
        env = os.environ.copy()
        for key in list(env):
            if key.startswith(("VORK_", "KLIB_")):
                env.pop(key, None)
        env.update(
            {
                "VORK_SDK_TEST_URL": self.base_url,
                "VORK_SDK_TEST_TOKEN": self.token,
                "VORK_SDK_TEST_VAULT": vault,
                "VORK_SDK_TEST_CLUSTER": "1" if self.cluster else "0",
                "VORK_HTTP_URL": self.base_url,
                "VORK_HTTP_TOKEN": self.token,
                "VORK_VAULT": vault,
            }
        )
        return env


def unique_name(prefix: str) -> str:
    return f"{prefix}_{uuid.uuid4().hex[:12]}"


class PythonSdkTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.services = VorkServices(cluster=True)
        cls.services.__enter__()

    @classmethod
    def tearDownClass(cls) -> None:
        cls.services.__exit__(None, None, None)

    def test_client_full_surface(self) -> None:
        svc = self.services
        vault = unique_name("sdk_py")
        client = svc.client(vault)
        self.assertTrue(client.ping())

        stats = client.stats()
        self.assertEqual(stats.vault, vault)
        self.assertGreater(stats.page_size_bytes, 0)
        self.assertGreaterEqual(stats.active_vaults, 0)
        self.assertGreaterEqual(stats.total_records, 0)

        hardware = client.hardware()
        self.assertTrue(hardware.label)
        self.assertTrue(hardware.timestamp)
        self.assertIsInstance(hardware.cpu_freq_mhz, (int, float))
        self.assertTrue(client.save())

        table = unique_name("sdk_py_table")
        self.assertTrue(client.create_table(table))
        self.assertFalse(client.create_table(table))
        self.assertIn(table, client.tables())

        client.put(table, "str", "hello")
        client.put(table, "int", 42)
        client.put(table, "float", 3.25)
        client.put(table, "bool", True)
        client.put(table, "vec", (1.0, -2.5, 9.75))
        client.put(table, "blob", b"\x00\x01\xfe\xff")
        client.capture_moment(table, "mom", label="sdk-label")

        self.assertEqual(client.get(table, "str"), "hello")
        self.assertEqual(client.get(table, "int"), 42)
        self.assertEqual(client.get(table, "float"), 3.25)
        self.assertIs(client.get(table, "bool"), True)
        self.assertEqual(client.get(table, "vec"), (1.0, -2.5, 9.75))
        self.assertEqual(client.get(table, "blob"), b"\x00\x01\xfe\xff")
        moment = client.get(table, "mom")
        self.assertIsInstance(moment, dict)
        self.assertEqual(moment.get("label"), "sdk-label")

        records = client.scan_prefix(table, "s", limit=10)
        self.assertTrue(any(record.key == "str" and record.value == "hello" for record in records))
        self.assertTrue(all(record.timestamp_ns > 0 for record in records))
        last = client.last_n(table, 2)
        self.assertEqual(len(last), 2)

        purged = client.purge_before(table, time.time_ns() + 3_600_000_000_000)
        self.assertGreaterEqual(purged, 1)
        with self.assertRaises(VorkNotFoundError):
            client.get(table, "str")

        client.put(table, "gone", "bye")
        self.assertTrue(client.delete(table, "gone"))
        with self.assertRaises(VorkNotFoundError):
            client.get(table, "gone")
        with self.assertRaises(VorkNotFoundError):
            client.delete(table, "gone")

        cluster = client.cluster_status()
        self.assertTrue(cluster.enabled)
        self.assertEqual(cluster.node_id, "sdk-node")
        self.assertEqual(cluster.write_mode, "async")
        self.assertIsInstance(cluster.peers, tuple)
        self.assertEqual(cluster.bind_address, f"127.0.0.1:{svc.cluster_port}")
        self.assertIsInstance(client.cluster_sync(), int)

        base = svc.SEED_BASE_VAULT

        view = unique_name("sdk_py_view")
        upper = unique_name("sdk_py_upper")
        mounted = client.mount_overlay(view, upper, base)
        self.assertTrue(mounted.mounted)
        self.assertEqual(mounted.view, view)
        self.assertEqual(mounted.upper, upper)
        self.assertEqual(mounted.base, base)
        status = client.overlay_status(view)
        self.assertTrue(status.mounted)
        self.assertEqual(status.upper, upper)
        view_client = svc.client(view)
        self.assertEqual(view_client.get("items", "base_key"), "base_value")
        view_client.put("items", "staged", "value")
        merged = client.merge_overlay(view)
        self.assertTrue(merged.merged)
        self.assertEqual(merged.view, view)
        self.assertGreaterEqual(merged.records, 1)
        self.assertFalse(client.unmount_overlay(view))
        self.assertFalse(client.overlay_status(view).mounted)

        view2 = unique_name("sdk_py_view")
        upper2 = unique_name("sdk_py_upper")
        promoted = unique_name("sdk_py_promoted")
        client.mount_overlay(view2, upper2, base)
        view2_client = svc.client(view2)
        view2_client.put("items", "staged2", "value2")
        merged2 = client.merge_overlay(view2, target=promoted)
        self.assertTrue(merged2.merged)
        self.assertEqual(merged2.target, promoted)
        self.assertEqual(svc.client(promoted).get("items", "staged2"), "value2")
        self.assertTrue(client.unmount_overlay(view2))

        self.assertTrue(client.drop_table(table))

        # Verified backups, hot rekey and latency metrics.
        backup_path = str(svc.tmp / f"{vault}_backup.k")
        backup = client.backup(backup_path)
        self.assertTrue(backup["ok"])
        self.assertTrue(Path(backup["path"]).exists())
        self.assertTrue(Path(backup["manifest_path"]).exists())
        verified = client.backup_verify(backup_path)
        self.assertTrue(verified["ok"])
        self.assertTrue(verified["manifest_ok"])
        metrics = client.metrics()
        self.assertTrue(metrics["ok"])
        self.assertIn("ipc", metrics)
        self.assertIn("http", metrics)
        self.assertIsInstance(metrics["ipc"], dict)
        new_key = "ab" * 32
        safety_path = str(svc.tmp / f"{vault}_safety.k")
        rekey = client.rekey(new_key, safety_backup=safety_path)
        self.assertTrue(rekey["ok"])
        self.assertEqual(len(rekey["new_fingerprint"]), 64)
        self.assertTrue(Path(safety_path).exists())

    def test_authentication_errors_and_token_resolution(self) -> None:
        svc = self.services
        with self.assertRaises(VorkAuthError):
            VorkClient(base_url=svc.base_url, token="short", vault="auth")
        wrong = svc.client("auth", token="wrong-token-" * 4)
        with self.assertRaises(VorkAuthError) as ctx:
            wrong.ping()
        self.assertEqual(ctx.exception.status_code, 401)
        self.assertIn("unauthorized", str(ctx.exception).lower())

        token_file = svc.token_file()
        with mock.patch.dict(
            os.environ, {"VORK_HTTP_TOKEN": "", "KLIB_HTTP_TOKEN": ""}, clear=False
        ):
            from_file = VorkClient(
                base_url=svc.base_url,
                token=None,
                vault="auth_file",
                token_file=str(token_file),
            )
            self.assertTrue(from_file.ping())

        with mock.patch.dict(
            os.environ, {"VORK_HTTP_TOKEN": svc.token}, clear=False
        ):
            from_env = VorkClient(
                base_url=svc.base_url,
                token=None,
                vault="auth_env",
                token_file="/nonexistent/token",
            )
            self.assertTrue(from_env.ping())

    def test_store_rows_queries_and_cache(self) -> None:
        svc = self.services
        vault = unique_name("sdk_py_store")
        store = VorkStore(
            base_url=svc.base_url,
            token=svc.token,
            vault=vault,
            timeout=5.0,
        )
        self.assertTrue(store.is_available())

        table = unique_name("sdk_py_rows")
        store.put_row(table, "a1", {"name": "Alice", "active": True})
        store.put_row(table, "a2", {"name": "Ada", "active": False})
        store.put_row(table, "b1", {"name": "Bob", "active": True})
        self.assertEqual(
            store.get_row(table, "a1"), {"name": "Alice", "active": True}
        )
        self.assertIsNone(store.get_row(table, "missing"))

        by_prefix = store.query_rows(table, prefix="a")
        self.assertEqual(len(by_prefix), 2)
        self.assertTrue(all(row["_key"].startswith("a") for row in by_prefix))
        self.assertTrue(all(row["_ts_ns"] > 0 for row in by_prefix))
        by_range = store.query_rows(table, start="a", end="b")
        self.assertEqual({row["_key"] for row in by_range}, {"a1", "a2"})
        by_last = store.query_rows(table, last=1)
        self.assertEqual(len(by_last), 1)

        self.assertTrue(store.delete_row(table, "a1"))
        self.assertFalse(store.delete_row(table, "a1"))
        self.assertEqual(store.query_rows("missing_table", prefix=""), [])

        typed_table = unique_name("sdk_py_typed")
        store.put_typed(typed_table, "vec", (1.0, 2.0, 3.0))
        self.assertEqual(store.get_typed(typed_table, "vec"), (1.0, 2.0, 3.0))
        self.assertEqual(store.get_typed(typed_table, "nope", default="fallback"), "fallback")

        cache_table = unique_name("sdk_py_cache")
        store.set_cache("k1", {"nested": [1, 2, 3]}, table=cache_table)
        self.assertEqual(
            store.get_cache("k1", ttl_seconds=60, table=cache_table),
            {"nested": [1, 2, 3]},
        )
        time.sleep(0.02)
        self.assertIsNone(store.get_cache("k1", ttl_seconds=0, table=cache_table))
        self.assertTrue(store.save_now())

        # In-RAM fallback keeps serving when vork-http is unreachable.
        offline = VorkStore(
            base_url="http://127.0.0.1:1",
            token=svc.token,
            vault=vault,
            timeout=0.2,
        )
        offline.set_cache("k2", {"offline": True}, table=cache_table)
        self.assertEqual(
            offline.get_cache("k2", ttl_seconds=60, table=cache_table),
            {"offline": True},
        )

    def test_cluster_disabled_paths(self) -> None:
        with VorkServices(cluster=False, seed_base=False) as svc:
            client = svc.client("sdk_py_nocluster")
            status = client.cluster_status()
            self.assertFalse(status.enabled)
            self.assertEqual(status.write_mode, "async")
            with self.assertRaises(VorkError) as ctx:
                client.cluster_sync()
            self.assertEqual(ctx.exception.status_code, 502)
            self.assertIn("cluster_sync_failed", str(ctx.exception))


class ToolchainSdkTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.services = VorkServices(cluster=True)
        cls.services.__enter__()

    @classmethod
    def tearDownClass(cls) -> None:
        cls.services.__exit__(None, None, None)

    def _resolve_tool(self, env_var: str, names: list[str]) -> str:
        if os.environ.get("VORK_SDK_SKIP_TOOLCHAINS") == "1":
            self.skipTest("VORK_SDK_SKIP_TOOLCHAINS=1")
        override = os.environ.get(env_var)
        if override:
            if Path(override).exists():
                return override
            if os.environ.get("VORK_SDK_REQUIRE_ALL") == "1":
                self.fail(f"{env_var}={override} does not exist")
            self.skipTest(f"{env_var}={override} does not exist")
        for name in names:
            found = shutil.which(name)
            if found:
                return found
        if os.environ.get("VORK_SDK_REQUIRE_ALL") == "1":
            self.fail(f"required toolchain not found: {'/'.join(names)}")
        self.skipTest(f"toolchain not found: {'/'.join(names)}")

    def _run(self, cmd: list[str], cwd: Path, vault: str, extra_env: dict[str, str] | None = None) -> None:
        env = self.services.sdk_env(vault)
        if extra_env:
            env.update(extra_env)
        result = subprocess.run(
            cmd,
            cwd=str(cwd),
            env=env,
            capture_output=True,
            text=True,
            timeout=300,
        )
        if result.returncode != 0:
            self.fail(
                f"command failed ({result.returncode}): {' '.join(cmd)}\n"
                f"--- stdout ---\n{result.stdout}\n--- stderr ---\n{result.stderr}"
            )

    def test_typescript_sdk(self) -> None:
        node = self._resolve_tool("VORK_NODE_BIN", ["node", "nodejs"])
        sdk_dir = ROOT / "sdk" / "typescript"
        self._run(
            [node, "--test", "test/vork_client.test.mjs"],
            sdk_dir,
            unique_name("sdk_ts"),
        )

    def test_go_sdk(self) -> None:
        go = self._resolve_tool("VORK_GO_BIN", ["go"])
        sdk_dir = ROOT / "sdk" / "go"
        self._run(
            [go, "test", "./..."],
            sdk_dir,
            unique_name("sdk_go"),
            extra_env={"GOTOOLCHAIN": "local"},
        )

    def test_rust_sdk(self) -> None:
        cargo = self._resolve_tool("VORK_CARGO_BIN", ["cargo"])
        sdk_dir = ROOT / "sdk" / "rust"
        with tempfile.TemporaryDirectory(prefix="vork_rust_target_") as target_dir:
            self._run(
                [cargo, "test", "--offline", "--quiet"],
                sdk_dir,
                unique_name("sdk_rs"),
                extra_env={"CARGO_TARGET_DIR": target_dir},
            )


if __name__ == "__main__":
    unittest.main(verbosity=2)

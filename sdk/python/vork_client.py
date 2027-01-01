"""
vork_client.py — Lightweight SDK for the REST/JSON Plasma Membrane (vork-http v3.2.1)
Zero external dependencies (Python 3.11+ standard library only).
"""

from __future__ import annotations

import json
import os
import urllib.error
import urllib.parse
import urllib.request
from dataclasses import dataclass
from pathlib import Path
from typing import Any, Union

R3Tuple = tuple[float, float, float]
CellValue = Union[int, float, bool, str, R3Tuple, bytes, dict[str, Any]]


class VorkError(Exception):
    """Base error for the vork-http client."""
    def __init__(self, message: str, status_code: int = 0) -> None:
        super().__init__(message)
        self.status_code = status_code


class VorkAuthError(VorkError):
    """Missing or invalid Bearer token (HTTP 401)."""


class VorkNotFoundError(VorkError):
    """Table or key not found (HTTP 404)."""


@dataclass(slots=True, frozen=True)
class QueryRecord:
    key: str
    type: str
    value: Any
    timestamp_ns: int


@dataclass(slots=True, frozen=True)
class MemoryTelemetry:
    vault: str
    page_size_bytes: int
    mlock_locked_blocks: int
    dump_excluded_blocks: int
    mlock_degradations: int
    active_vaults: int
    total_records: int


@dataclass(slots=True, frozen=True)
class HardwareSnapshot:
    label: str
    timestamp: str
    cpu_temp_c: float
    cpu_freq_mhz: int
    load_1m: float
    mem_used_mb: int
    mem_total_mb: int
    mem_percent: float
    disk_used_gb: float
    disk_total_gb: float
    disk_percent: float
    uptime: str


@dataclass(slots=True, frozen=True)
class ClusterPeer:
    node_id: str
    address: str
    state: str
    incarnation: int
    last_seen_ms_ago: int


@dataclass(slots=True, frozen=True)
class ClusterStatus:
    enabled: bool
    node_id: str
    bind_address: str
    advertise_address: str
    heartbeat_ms: int
    suspect_timeout_ms: int
    dead_timeout_ms: int
    alive_peers: int
    suspect_peers: int
    dead_peers: int
    queued_messages: int
    dropped_messages: int
    applied_mutations: int
    ignored_mutations: int
    mutations_sent: int
    mutations_received: int
    conflicts_resolved: int
    anti_entropy_syncs: int
    replication_lag_ms: int
    tracked_keys: int
    write_mode: str
    ack_timeout_ms: int
    peers: tuple[ClusterPeer, ...] = ()


@dataclass(slots=True, frozen=True)
class OverlayStatus:
    mounted: bool
    view: str
    upper: str
    base: str


@dataclass(slots=True, frozen=True)
class OverlayMergeResult:
    merged: bool
    view: str
    target: str
    records: int


class VorkClient:
    """Typed client to communicate with vork-http without external dependencies."""

    def __init__(
        self,
        base_url: str = "http://127.0.0.1:8085",
        token: str | None = None,
        vault: str = "default",
        token_file: str = "/etc/vorkd/http.token",
        timeout: float = 5.0,
    ) -> None:
        self.base_url = base_url.rstrip("/")
        self.vault = vault
        self.timeout = timeout
        self._token = token or self._resolve_token(token_file)
        if not self._token or len(self._token) < 32:
            raise VorkAuthError("Bearer token not configured or too short (<32 chars).")

    @staticmethod
    def _resolve_token(token_file: str) -> str:
        env_tok = (os.getenv("VORK_HTTP_TOKEN") or os.getenv("KLIB_HTTP_TOKEN") or "").strip()
        if env_tok:
            return env_tok
        path = Path(token_file)
        if path.is_file():
            for line in path.read_text(encoding="utf-8").splitlines():
                line = line.strip()
                if not line or line.startswith("#"):
                    continue
                if line.startswith(("VORK_HTTP_TOKEN=", "KLIB_HTTP_TOKEN=")):
                    return line.split("=", 1)[1].strip()
                return line
        return ""

    def _request(
        self,
        method: str,
        path: str,
        query: dict[str, Any] | None = None,
        body: dict[str, Any] | None = None,
    ) -> dict[str, Any]:
        params = {"vault": self.vault}
        if query:
            for k, v in query.items():
                if v is not None:
                    params[k] = str(v)

        qs = urllib.parse.urlencode(params)
        url = f"{self.base_url}{path}?{qs}"

        data_bytes = json.dumps(body).encode("utf-8") if body is not None else None
        headers = {
            "Authorization": f"Bearer {self._token}",
            "Content-Type": "application/json",
            "Accept": "application/json",
        }

        req = urllib.request.Request(url, data=data_bytes, headers=headers, method=method)
        try:
            with urllib.request.urlopen(req, timeout=self.timeout) as resp:
                raw = resp.read().decode("utf-8")
                return json.loads(raw) if raw else {"ok": True}
        except urllib.error.HTTPError as exc:
            raw_err = exc.read().decode("utf-8", errors="replace")
            try:
                err_body = json.loads(raw_err)
                err_msg = err_body.get("error", raw_err)
                detail = err_body.get("detail")
                if detail:
                    err_msg = f"{err_msg}: {detail}"
            except Exception:
                err_msg = raw_err or exc.reason
            if exc.code == 401:
                raise VorkAuthError(f"Unauthorized: {err_msg}", 401) from exc
            if exc.code == 404:
                raise VorkNotFoundError(f"Not found: {err_msg}", 404) from exc
            raise VorkError(f"HTTP error {exc.code}: {err_msg}", exc.code) from exc
        except urllib.error.URLError as exc:
            raise VorkError(f"Connection error to {self.base_url}: {exc.reason}") from exc

    # --- Health, Telemetry and Persistence ---
    def ping(self) -> bool:
        return bool(self._request("GET", "/v1/health").get("ok", False))

    def stats(self) -> MemoryTelemetry:
        d = self._request("GET", "/v1/stats")
        return MemoryTelemetry(
            vault=d["vault"],
            page_size_bytes=d["page_size_bytes"],
            mlock_locked_blocks=d["mlock_locked_blocks"],
            dump_excluded_blocks=d["dump_excluded_blocks"],
            mlock_degradations=d["mlock_degradations"],
            active_vaults=d["active_vaults"],
            total_records=d["total_records"],
        )

    def hardware(self) -> HardwareSnapshot:
        m = self._request("GET", "/v1/hardware")["moment"]
        return HardwareSnapshot(
            label=m["label"],
            timestamp=m["timestamp"],
            cpu_temp_c=m["cpu_temp_c"],
            cpu_freq_mhz=m["cpu_freq_mhz"],
            load_1m=m["load_1m"],
            mem_used_mb=m["mem_used_mb"],
            mem_total_mb=m["mem_total_mb"],
            mem_percent=m["mem_percent"],
            disk_used_gb=m["disk_used_gb"],
            disk_total_gb=m["disk_total_gb"],
            disk_percent=m["disk_percent"],
            uptime=m["uptime"],
        )

    def save(self) -> bool:
        return bool(self._request("POST", "/v1/save").get("saved", False))

    # --- Table Management ---
    def tables(self) -> list[str]:
        return list(self._request("GET", "/v1/tables").get("tables", []))

    def create_table(self, table: str) -> bool:
        t = urllib.parse.quote(table, safe="")
        try:
            return bool(self._request("POST", f"/v1/tables/{t}").get("ok", False))
        except VorkError as exc:
            if exc.status_code == 400:
                return False
            raise

    def drop_table(self, table: str) -> bool:
        t = urllib.parse.quote(table, safe="")
        return bool(self._request("DELETE", f"/v1/tables/{t}").get("ok", False))

    # --- Typed Key-Value Operations ---
    @staticmethod
    def _infer_payload(value: CellValue, force_type: str | None = None) -> dict[str, Any]:
        if force_type:
            if force_type == "bytes" and isinstance(value, (bytes, bytearray)):
                return {"type": "bytes", "value": "0x" + bytes(value).hex()}
            if force_type == "r3" and isinstance(value, (tuple, list)):
                return {"type": "r3", "value": list(value)}
            return {"type": force_type, "value": value}

        if isinstance(value, bool):
            return {"type": "bool", "value": value}
        if isinstance(value, int):
            return {"type": "i64", "value": value}
        if isinstance(value, float):
            return {"type": "f64", "value": value}
        if isinstance(value, (bytes, bytearray)):
            return {"type": "bytes", "value": "0x" + bytes(value).hex()}
        if isinstance(value, tuple) and len(value) == 3 and all(isinstance(c, (int, float)) for c in value):
            return {"type": "r3", "value": [float(value[0]), float(value[1]), float(value[2])]}
        return {"type": "string", "value": str(value)}

    def put(self, table: str, key: str, value: CellValue, type_hint: str | None = None) -> dict[str, Any]:
        t = urllib.parse.quote(table, safe="")
        k = urllib.parse.quote(key, safe="")
        payload = self._infer_payload(value, type_hint)
        return self._request("PUT", f"/v1/kv/{t}/{k}", body=payload)

    def capture_moment(self, table: str, key: str, label: str = "sdk_snapshot") -> dict[str, Any]:
        return self.put(table, key, label, type_hint="moment")

    def get(self, table: str, key: str) -> Any:
        t = urllib.parse.quote(table, safe="")
        k = urllib.parse.quote(key, safe="")
        res = self._request("GET", f"/v1/kv/{t}/{k}")
        val = res["value"]
        if res.get("type") == "r3" and isinstance(val, list) and len(val) == 3:
            return (float(val[0]), float(val[1]), float(val[2]))
        if res.get("type") == "bytes" and isinstance(val, str) and val.startswith("0x"):
            return bytes.fromhex(val[2:])
        return val

    def delete(self, table: str, key: str) -> bool:
        t = urllib.parse.quote(table, safe="")
        k = urllib.parse.quote(key, safe="")
        return bool(self._request("DELETE", f"/v1/kv/{t}/{k}").get("deleted", False))

    # --- Chronological and Prefix Queries ---
    def scan_prefix(self, table: str, prefix: str = "", limit: int | None = None) -> list[QueryRecord]:
        t = urllib.parse.quote(table, safe="")
        res = self._request("GET", f"/v1/kv/{t}", query={"prefix": prefix, "limit": limit})
        return [
            QueryRecord(i["key"], i["type"], i["value"], i["timestamp_ns"])
            for i in res.get("items", [])
        ]

    def last_n(self, table: str, n: int = 10) -> list[QueryRecord]:
        t = urllib.parse.quote(table, safe="")
        res = self._request("GET", f"/v1/kv/{t}", query={"last": n})
        return [
            QueryRecord(i["key"], i["type"], i["value"], i["timestamp_ns"])
            for i in res.get("items", [])
        ]

    def purge_before(self, table: str, before_ns: int) -> int:
        t = urllib.parse.quote(table, safe="")
        res = self._request("POST", f"/v1/kv/{t}/purge", body={"before_ns": before_ns})
        return int(res.get("purged", 0))

    # --- Cluster Diagnostics and Anti-Entropy ---
    def cluster_status(self) -> ClusterStatus:
        d = self._request("GET", "/v1/cluster/status")
        peers = tuple(
            ClusterPeer(
                node_id=str(p["node_id"]),
                address=str(p["address"]),
                state=str(p["state"]),
                incarnation=int(p.get("incarnation", 0)),
                last_seen_ms_ago=int(p.get("last_seen_ms_ago", 0)),
            )
            for p in d.get("peers", [])
        )
        return ClusterStatus(
            enabled=bool(d.get("enabled", False)),
            node_id=str(d.get("node_id", "")),
            bind_address=str(d.get("bind_address", "")),
            advertise_address=str(d.get("advertise_address", "")),
            heartbeat_ms=int(d.get("heartbeat_ms", 0)),
            suspect_timeout_ms=int(d.get("suspect_timeout_ms", 0)),
            dead_timeout_ms=int(d.get("dead_timeout_ms", 0)),
            alive_peers=int(d.get("alive_peers", 0)),
            suspect_peers=int(d.get("suspect_peers", 0)),
            dead_peers=int(d.get("dead_peers", 0)),
            queued_messages=int(d.get("queued_messages", 0)),
            dropped_messages=int(d.get("dropped_messages", 0)),
            applied_mutations=int(d.get("applied_mutations", 0)),
            ignored_mutations=int(d.get("ignored_mutations", 0)),
            mutations_sent=int(d.get("mutations_sent", 0)),
            mutations_received=int(d.get("mutations_received", 0)),
            conflicts_resolved=int(d.get("conflicts_resolved", 0)),
            anti_entropy_syncs=int(d.get("anti_entropy_syncs", 0)),
            replication_lag_ms=int(d.get("replication_lag_ms", 0)),
            tracked_keys=int(d.get("tracked_keys", 0)),
            write_mode=str(d.get("write_mode", "")),
            ack_timeout_ms=int(d.get("ack_timeout_ms", 0)),
            peers=peers,
        )

    def cluster_sync(self) -> int:
        res = self._request("POST", "/v1/cluster/sync")
        return int(res.get("targeted_peers", 0))

    # --- Overlay Administration ---
    def overlay_status(self, view: str) -> OverlayStatus:
        v = urllib.parse.quote(view, safe="")
        d = self._request("GET", f"/v1/overlay/{v}")
        return OverlayStatus(
            mounted=bool(d.get("mounted", False)),
            view=str(d.get("view", "")),
            upper=str(d.get("upper", "")),
            base=str(d.get("base", "")),
        )

    def mount_overlay(self, view: str, upper: str, base: str) -> OverlayStatus:
        v = urllib.parse.quote(view, safe="")
        d = self._request("POST", f"/v1/overlay/{v}", body={"upper": upper, "base": base})
        return OverlayStatus(
            mounted=bool(d.get("mounted", False)),
            view=str(d.get("view", "")),
            upper=str(d.get("upper", "")),
            base=str(d.get("base", "")),
        )

    def unmount_overlay(self, view: str) -> bool:
        v = urllib.parse.quote(view, safe="")
        try:
            return bool(self._request("DELETE", f"/v1/overlay/{v}").get("unmounted", False))
        except VorkNotFoundError:
            return False

    # --- Verified backups, key rotation and latency metrics ---
    def backup(self, path: str = "") -> dict[str, Any]:
        body: dict[str, Any] = {}
        if path:
            body["path"] = path
        return self._request("POST", "/v1/admin/backup", body=body)

    def backup_verify(self, path: str = "") -> dict[str, Any]:
        body: dict[str, Any] = {}
        if path:
            body["path"] = path
        return self._request("POST", "/v1/admin/backup/verify", body=body)

    def rekey(
        self,
        new_key: str,
        old_key: str = "",
        safety_backup: str = "",
    ) -> dict[str, Any]:
        body: dict[str, Any] = {"new_key": new_key}
        if old_key:
            body["old_key"] = old_key
        if safety_backup:
            body["safety_backup"] = safety_backup
        return self._request("POST", "/v1/admin/rekey", body=body)

    def metrics(self) -> dict[str, Any]:
        return self._request("GET", "/v1/metrics")

    def merge_overlay(self, view: str, target: str = "") -> OverlayMergeResult:
        v = urllib.parse.quote(view, safe="")
        body = {"target": target} if target else {}
        d = self._request("POST", f"/v1/overlay/{v}/merge", body=body)
        return OverlayMergeResult(
            merged=bool(d.get("merged", False)),
            view=str(d.get("view", "")),
            target=str(d.get("target", "")),
            records=int(d.get("records", 0)),
        )

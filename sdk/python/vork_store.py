"""
vork_store.py — High-Level Layer (JSON Tables, Queries and TTL Cache)
Built directly on vork_client.py (zero external dependencies).
"""

from __future__ import annotations

import json
import os
import time
import urllib.parse
from typing import Any

try:
    from .vork_client import (
        CellValue,
        VorkAuthError,
        VorkClient,
        VorkError,
        VorkNotFoundError,
        QueryRecord,
    )
except ImportError:
    from vork_client import (  # type: ignore
        CellValue,
        VorkAuthError,
        VorkClient,
        VorkError,
        VorkNotFoundError,
        QueryRecord,
    )


class VorkStore:
    """High-level store to replace PostgreSQL/SQLite and volatile in-RAM caches."""

    def __init__(
        self,
        base_url: str | None = None,
        token: str | None = None,
        vault: str | None = None,
        timeout: float = 5.0,
    ) -> None:
        env_url = os.getenv("VORK_HTTP_URL") or os.getenv("KLIB_HTTP_URL")
        env_vault = os.getenv("VORK_VAULT") or os.getenv("KLIB_VAULT")
        self.base_url = (base_url or env_url or "http://host.docker.internal:8085").rstrip("/")
        self.vault = vault or env_vault or "default"
        self.timeout = timeout
        self._explicit_token = token
        self._client: VorkClient | None = None
        self._known_tables: set[str] = set()
        self._ram_fallback: dict[tuple[str, str], dict[str, Any]] = {}

    @property
    def client(self) -> VorkClient:
        """Lazy VorkClient initialization to avoid failures when importing the module."""
        if self._client is None:
            self._client = VorkClient(
                base_url=self.base_url,
                token=self._explicit_token,
                vault=self.vault,
                timeout=self.timeout,
            )
        return self._client

    def is_available(self) -> bool:
        """Checks whether vork-http is reachable and authenticated."""
        try:
            return self.client.ping()
        except Exception:
            return False

    def ensure_table(self, table: str) -> None:
        """Creates the table in the vault if it has not been verified yet."""
        if table in self._known_tables:
            return
        self.client.create_table(table)
        self._known_tables.add(table)

    # --- SQL-like Table Operations (JSON Rows) ---

    def put_row(self, table: str, key: str, row: dict[str, Any]) -> dict[str, Any]:
        """Inserts or updates a dict record serialized as JSON."""
        self.ensure_table(table)
        serialized = json.dumps(row, ensure_ascii=False, default=str)
        return self.client.put(table, key, serialized, type_hint="string")

    def get_row(self, table: str, key: str) -> dict[str, Any] | None:
        """Gets a row by its exact key; returns None if it does not exist."""
        try:
            raw = self.client.get(table, key)
        except VorkNotFoundError:
            return None
        if isinstance(raw, dict):
            return raw
        if isinstance(raw, str):
            try:
                parsed = json.loads(raw)
                return parsed if isinstance(parsed, dict) else {"value": parsed}
            except json.JSONDecodeError:
                return {"value": raw}
        return {"value": raw}

    def delete_row(self, table: str, key: str) -> bool:
        """Deletes a row by its key."""
        try:
            return self.client.delete(table, key)
        except VorkNotFoundError:
            return False

    def query_rows(
        self,
        table: str,
        prefix: str = "",
        start: str | None = None,
        end: str | None = None,
        last: int | None = None,
        limit: int | None = None,
    ) -> list[dict[str, Any]]:
        """Queries rows ordered by prefix, range or last N records."""
        try:
            if start is not None or end is not None:
                t = urllib.parse.quote(table, safe="")
                res = self.client._request(
                    "GET",
                    f"/v1/kv/{t}",
                    query={"start": start, "end": end, "limit": limit},
                )
                records = [
                    QueryRecord(i["key"], i["type"], i["value"], i["timestamp_ns"])
                    for i in res.get("items", [])
                ]
            elif last is not None:
                records = self.client.last_n(table, n=last)
            else:
                records = self.client.scan_prefix(table, prefix=prefix, limit=limit)
        except VorkNotFoundError:
            return []

        rows: list[dict[str, Any]] = []
        for record in records:
            base = {"_key": record.key, "_ts_ns": record.timestamp_ns}
            if isinstance(record.value, str):
                try:
                    parsed = json.loads(record.value)
                    if isinstance(parsed, dict):
                        rows.append({**base, **parsed})
                        continue
                except json.JSONDecodeError:
                    pass
            rows.append({**base, "value": record.value})
        return rows

    # --- Native Typed Operations (i64, f64, bool, r3, moment, bytes) ---

    def put_typed(self, table: str, key: str, value: CellValue, type_hint: str | None = None) -> dict[str, Any]:
        """Stores a value using inference or a native VorCell type."""
        self.ensure_table(table)
        return self.client.put(table, key, value, type_hint=type_hint)

    def get_typed(self, table: str, key: str, default: Any = None) -> Any:
        """Retrieves a native value; returns `default` if it does not exist."""
        try:
            return self.client.get(table, key)
        except VorkNotFoundError:
            return default

    def save_now(self) -> bool:
        """Forces an atomic .k flush and WAL .w compaction."""
        return self.client.save()

    # --- TTL Cache with Automatic In-RAM Fallback ---

    def get_cache(self, key: str, ttl_seconds: int = 900, table: str = "cache") -> Any:
        """Reads a cached object while checking its age (TTL in seconds)."""
        now = time.time()
        ram_entry = self._ram_fallback.get((table, key))
        if ram_entry and (now - ram_entry["ts"] < ttl_seconds):
            return ram_entry["data"]
        if ttl_seconds <= 0:
            return None

        try:
            t = urllib.parse.quote(table, safe="")
            k = urllib.parse.quote(key, safe="")
            res = self.client._request("GET", f"/v1/kv/{t}/{k}")
            raw = json.loads(res["value"]) if isinstance(res["value"], str) else res["value"]
            data = raw
            if isinstance(raw, dict) and isinstance(raw.get("_vork_cache"), dict):
                meta = raw["_vork_cache"]
                ts_ns = int(meta.get("timestamp_ns", 0) or 0)
                if ts_ns and (time.time_ns() - ts_ns) > (ttl_seconds * 1_000_000_000):
                    return None
                data = meta.get("data")
            self._ram_fallback[(table, key)] = {"ts": now, "data": data}
            return data
        except Exception:
            return None

    def set_cache(self, key: str, data: Any, table: str = "cache") -> None:
        """Stores any JSON structure in the persistent cache and updates the RAM backup."""
        now_ns = time.time_ns()
        self._ram_fallback[(table, key)] = {"ts": time.time(), "data": data}
        try:
            self.ensure_table(table)
            envelope = {"_vork_cache": {"timestamp_ns": now_ns, "data": data}}
            serialized = json.dumps(envelope, ensure_ascii=False, default=str)
            self.client.put(table, key, serialized, type_hint="string")
        except Exception:
            pass


# Global instance ready to import in any container:
# from vork_sdk.vork_store import db
db = VorkStore()

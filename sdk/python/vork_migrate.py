#!/usr/bin/env python3
"""
vork_migrate.py - Portable vault snapshots and Redis import for vork.

Zero external dependencies: uses only the Python standard library plus vork_sdk.

Supported workflows:
  * export a vork vault to portable JSON or NDJSON snapshots over vork-http
  * import JSON/NDJSON snapshots into any vork vault without stopping vorkd
  * import live Redis string keys directly into a vork vault/table over RESP2
    (SCAN/TYPE/GET/PTTL) while preserving TTLs as vork-redis auxiliary keys
"""

from __future__ import annotations

import argparse
import base64
import json
import os
import socket
import sys
import time
import urllib.parse
from dataclasses import dataclass
from datetime import datetime, timezone
from pathlib import Path
from typing import Any, Iterator, Sequence

try:
    from .vork_client import VorkClient, VorkError, VorkNotFoundError, QueryRecord
except ImportError:  # direct execution / PYTHONPATH=sdk/python
    from vork_client import VorkClient, VorkError, VorkNotFoundError, QueryRecord

SNAPSHOT_FORMAT = "klib.snapshot/v1"
SNAPSHOT_VERSION = 1
TTL_PREFIX = "__ttl__:"
SUPPORTED_TYPES = frozenset({"i64", "f64", "bool", "string", "r3", "moment", "bytes"})
TABLE_CHARS = frozenset(
    "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-"
)
MAX_KEY_BYTES = 256
MAX_TABLE_LEN = 64


class MigrationError(Exception):
    """Raised for invalid snapshots, RESP failures or import errors."""


class RedisError(MigrationError):
    """Raised when an external Redis server returns an error or closes."""


@dataclass(slots=True)
class SnapshotRecord:
    table: str
    key: str
    type: str
    value: Any
    timestamp_ns: int = 0


# ---------------------------------------------------------------------------
# Validation and snapshot value encoding
# ---------------------------------------------------------------------------

def _is_valid_table_name(name: str) -> bool:
    return 0 < len(name) <= MAX_TABLE_LEN and all(ch in TABLE_CHARS for ch in name)


def _is_valid_key_text(key: str) -> bool:
    raw = key.encode("utf-8")
    if not raw or len(raw) > MAX_KEY_BYTES:
        return False
    return all(b >= 0x20 and b != 0x7F for b in raw)


def _utc_now() -> str:
    return datetime.now(timezone.utc).isoformat().replace("+00:00", "Z")


def _resolve_export_format(fmt: str, output: Path) -> str:
    fmt = (fmt or "auto").lower()
    if fmt in ("json", "ndjson"):
        return fmt
    if fmt != "auto":
        raise MigrationError(f"unsupported snapshot format: {fmt}")
    return "ndjson" if output.suffix.lower() in (".ndjson", ".jsonl") else "json"


def _encode_value(type_name: str, value: Any) -> Any:
    if type_name == "bytes":
        if isinstance(value, str):
            raw = value[2:] if value.startswith(("0x", "0X")) else value
            try:
                data = bytes.fromhex(raw)
            except ValueError as exc:
                raise MigrationError(f"invalid hex bytes value: {exc}") from exc
        elif isinstance(value, (bytes, bytearray, memoryview)):
            data = bytes(value)
        else:
            raise MigrationError(f"unsupported bytes value: {value!r}")
        return base64.b64encode(data).decode("ascii")
    if type_name == "r3":
        if not isinstance(value, (list, tuple)) or len(value) != 3:
            raise MigrationError(f"invalid R3 value: {value!r}")
        return [float(v) for v in value]
    if type_name == "moment":
        if isinstance(value, dict):
            return value
        return str(value)
    if type_name in ("i64", "f64", "bool", "string"):
        return value
    raise MigrationError(f"unsupported record type: {type_name}")


def _decode_value(type_name: str, value: Any) -> Any:
    if type_name not in SUPPORTED_TYPES:
        raise MigrationError(f"unsupported record type: {type_name}")
    if type_name == "bytes":
        if isinstance(value, str) and value.startswith(("0x", "0X")):
            return bytes.fromhex(value[2:])
        if isinstance(value, str):
            try:
                return base64.b64decode(value.encode("ascii"), validate=True)
            except Exception as exc:
                raise MigrationError(f"invalid base64 bytes value: {exc}") from exc
        if isinstance(value, (bytes, bytearray, list)):
            return bytes(value)
        raise MigrationError(f"unsupported bytes snapshot value: {value!r}")
    if type_name == "r3":
        if not isinstance(value, (list, tuple)) or len(value) != 3:
            raise MigrationError(f"invalid R3 snapshot value: {value!r}")
        return [float(v) for v in value]
    if type_name == "moment":
        if isinstance(value, dict):
            label = value.get("label") or value.get("name") or "snapshot"
            return str(label)
        return str(value)
    if type_name == "i64":
        return int(value)
    if type_name == "f64":
        return float(value)
    if type_name == "bool":
        if isinstance(value, str):
            return value.strip().lower() in ("1", "true", "yes", "on")
        return bool(value)
    return str(value)


def _record_to_dict(table: str, record: SnapshotRecord) -> dict[str, Any]:
    return {
        "table": table,
        "key": record.key,
        "type": record.type,
        "value": _encode_value(record.type, record.value),
        "timestamp_ns": int(record.timestamp_ns),
    }


# ---------------------------------------------------------------------------
# HTTP pagination and snapshot export
# ---------------------------------------------------------------------------

def iter_table_records(
    client: VorkClient,
    table: str,
    *,
    page_size: int = 1000,
) -> Iterator[QueryRecord]:
    """Iterate every record in a table with inclusive-start pagination."""
    if not _is_valid_table_name(table):
        raise MigrationError(f"invalid table name: {table!r}")
    limit = max(1, min(int(page_size), 1000))
    quoted = urllib.parse.quote(table, safe="")
    start: str | None = None

    while True:
        query: dict[str, Any] = {"limit": limit}
        if start is not None:
            query["start"] = start
        res = client._request("GET", f"/v1/kv/{quoted}", query=query)
        items = res.get("items", [])
        if not items:
            break

        new_items = 0
        skipped_start = False
        for item in items:
            key = str(item["key"])
            if start is not None and key == start and not skipped_start:
                skipped_start = True
                continue
            new_items += 1
            yield QueryRecord(
                key,
                str(item.get("type", "string")),
                item.get("value"),
                int(item.get("timestamp_ns", 0)),
            )

        if len(items) < limit or new_items == 0:
            break
        start = str(items[-1]["key"])


def export_vault(
    client: VorkClient,
    output: str | Path,
    *,
    fmt: str = "auto",
    tables: Sequence[str] | None = None,
    page_size: int = 1000,
) -> dict[str, int]:
    """Export a vault through vork-http to a JSON or NDJSON snapshot file."""
    out_path = Path(output)
    out_path.parent.mkdir(parents=True, exist_ok=True)
    resolved_fmt = _resolve_export_format(fmt, out_path)
    selected = sorted(tables) if tables else sorted(client.tables())
    for table in selected:
        if not _is_valid_table_name(table):
            raise MigrationError(f"invalid table name: {table!r}")

    exported_at = _utc_now()
    record_count = 0

    if resolved_fmt == "ndjson":
        with out_path.open("w", encoding="utf-8") as fh:
            meta = {
                "kind": "meta",
                "format": SNAPSHOT_FORMAT,
                "version": SNAPSHOT_VERSION,
                "vault": client.vault,
                "exported_at": exported_at,
                "tables": selected,
            }
            fh.write(json.dumps(meta, ensure_ascii=False) + "\n")
            for table in selected:
                for rec in iter_table_records(client, table, page_size=page_size):
                    line = {"kind": "record", **_record_to_dict(table, rec)}
                    fh.write(json.dumps(line, ensure_ascii=False) + "\n")
                    record_count += 1
    else:
        dump: dict[str, Any] = {
            "format": SNAPSHOT_FORMAT,
            "version": SNAPSHOT_VERSION,
            "vault": client.vault,
            "exported_at": exported_at,
            "tables": {},
        }
        for table in selected:
            rows = []
            for rec in iter_table_records(client, table, page_size=page_size):
                rows.append({
                    "key": rec.key,
                    "type": rec.type,
                    "value": _encode_value(rec.type, rec.value),
                    "timestamp_ns": int(rec.timestamp_ns),
                })
                record_count += 1
            dump["tables"][table] = rows
        with out_path.open("w", encoding="utf-8") as fh:
            json.dump(dump, fh, ensure_ascii=False, indent=2)
            fh.write("\n")

    return {"tables": len(selected), "records": record_count}


# ---------------------------------------------------------------------------
# Snapshot parsing and import
# ---------------------------------------------------------------------------

def _validate_meta(meta: dict[str, Any]) -> None:
    if meta.get("format") != SNAPSHOT_FORMAT:
        raise MigrationError(f"unsupported snapshot format: {meta.get('format')!r}")
    if int(meta.get("version", 0)) != SNAPSHOT_VERSION:
        raise MigrationError(f"unsupported snapshot version: {meta.get('version')!r}")


def iter_snapshot(
    source: str | Path,
    *,
    fmt: str = "auto",
) -> Iterator[dict[str, Any]]:
    """Yield a meta dict followed by snapshot record dicts."""
    path = Path(source)
    fmt = (fmt or "auto").lower()
    if fmt == "auto":
        if path.suffix.lower() in (".ndjson", ".jsonl"):
            fmt = "ndjson"
        elif path.suffix.lower() == ".json":
            fmt = "json"
        else:
            text = path.read_text(encoding="utf-8")
            try:
                json.loads(text)
                fmt = "json"
            except json.JSONDecodeError:
                fmt = "ndjson"

    if fmt == "json":
        try:
            doc = json.loads(path.read_text(encoding="utf-8"))
        except (OSError, json.JSONDecodeError) as exc:
            raise MigrationError(f"cannot read JSON snapshot: {exc}") from exc
        if not isinstance(doc, dict):
            raise MigrationError("JSON snapshot root must be an object")
        _validate_meta(doc)
        meta = {
            "kind": "meta",
            "format": doc.get("format"),
            "version": doc.get("version"),
            "vault": doc.get("vault", ""),
            "exported_at": doc.get("exported_at", ""),
        }
        yield meta
        tables = doc.get("tables", {})
        if not isinstance(tables, dict):
            raise MigrationError("JSON snapshot 'tables' must be an object")
        for table, rows in tables.items():
            if not isinstance(rows, list):
                raise MigrationError(f"snapshot table {table!r} must be a list")
            for row in rows:
                if not isinstance(row, dict):
                    raise MigrationError(f"invalid record in table {table!r}")
                yield {
                    "table": str(table),
                    "key": str(row.get("key", "")),
                    "type": str(row.get("type", "")),
                    "value": row.get("value"),
                    "timestamp_ns": int(row.get("timestamp_ns", 0)),
                }
        return

    if fmt != "ndjson":
        raise MigrationError(f"unsupported snapshot format: {fmt}")

    try:
        fh = path.open("r", encoding="utf-8")
    except OSError as exc:
        raise MigrationError(f"cannot open NDJSON snapshot: {exc}") from exc
    with fh:
        saw_meta = False
        for line_no, raw_line in enumerate(fh, 1):
            line = raw_line.strip()
            if not line:
                continue
            try:
                obj = json.loads(line)
            except json.JSONDecodeError as exc:
                raise MigrationError(f"invalid NDJSON on line {line_no}: {exc}") from exc
            if not isinstance(obj, dict):
                raise MigrationError(f"invalid NDJSON object on line {line_no}")
            kind = obj.get("kind")
            if kind == "meta":
                _validate_meta(obj)
                saw_meta = True
                yield obj
            elif kind == "record":
                if not saw_meta:
                    raise MigrationError("NDJSON snapshot is missing the meta line")
                yield {
                    "table": str(obj.get("table", "")),
                    "key": str(obj.get("key", "")),
                    "type": str(obj.get("type", "")),
                    "value": obj.get("value"),
                    "timestamp_ns": int(obj.get("timestamp_ns", 0)),
                }
            else:
                raise MigrationError(f"unknown NDJSON record kind {kind!r} on line {line_no}")


def import_snapshot(
    client: VorkClient,
    source: str | Path,
    *,
    fmt: str = "auto",
    dry_run: bool = False,
) -> dict[str, int]:
    """Import a JSON/NDJSON snapshot into the client's vault via vork-http."""
    created_tables: set[str] = set()
    tables_seen: set[str] = set()
    imported = 0

    for obj in iter_snapshot(source, fmt=fmt):
        if obj.get("kind") == "meta":
            continue
        table = str(obj.get("table", ""))
        key = str(obj.get("key", ""))
        type_name = str(obj.get("type", ""))
        if not _is_valid_table_name(table):
            raise MigrationError(f"invalid table name in snapshot: {table!r}")
        if not _is_valid_key_text(key):
            raise MigrationError(f"invalid key in snapshot for table {table!r}: {key!r}")
        value = _decode_value(type_name, obj.get("value"))
        tables_seen.add(table)

        if dry_run:
            imported += 1
            continue

        try:
            if table not in created_tables:
                client.create_table(table)
                created_tables.add(table)
            client.put(table, key, value, type_hint=type_name)
        except (VorkError, OSError, ValueError) as exc:
            raise MigrationError(
                f"failed to import {table}/{key} ({type_name}): {exc}"
            ) from exc
        imported += 1

    return {"tables": len(tables_seen), "records": imported}


# ---------------------------------------------------------------------------
# Minimal RESP2 client and Redis import
# ---------------------------------------------------------------------------

class RespConnection:
    """Small RESP2 client over stdlib socket (no external dependencies)."""

    def __init__(self, host: str, port: int, timeout: float = 5.0) -> None:
        self._sock = socket.create_connection((host, int(port)), timeout=timeout)
        self._sock.settimeout(timeout)
        self._rfile = self._sock.makefile("rb")

    def close(self) -> None:
        try:
            self._rfile.close()
        finally:
            self._sock.close()

    def __enter__(self) -> "RespConnection":
        return self

    def __exit__(self, exc_type: Any, exc: Any, tb: Any) -> None:
        self.close()

    @staticmethod
    def _encode_command(args: Sequence[Any]) -> bytes:
        parts = [f"*{len(args)}\r\n".encode("ascii")]
        for arg in args:
            if isinstance(arg, bytes):
                raw = arg
            else:
                raw = str(arg).encode("utf-8")
            parts.append(f"${len(raw)}\r\n".encode("ascii"))
            parts.append(raw)
            parts.append(b"\r\n")
        return b"".join(parts)

    def _read_line(self) -> bytes:
        line = self._rfile.readline()
        if not line:
            raise RedisError("REDIS connection closed while reading response")
        if line.endswith(b"\r\n"):
            return line[:-2]
        return line.rstrip(b"\r\n")

    def _read_reply(self) -> Any:
        prefix = self._rfile.read(1)
        if not prefix:
            raise RedisError("REDIS connection closed")
        if prefix == b"+":
            return self._read_line().decode("utf-8", errors="replace")
        if prefix == b"-":
            raise RedisError(self._read_line().decode("utf-8", errors="replace"))
        if prefix == b":":
            try:
                return int(self._read_line())
            except ValueError as exc:
                raise RedisError(f"invalid RESP integer: {exc}") from exc
        if prefix == b"$":
            try:
                length = int(self._read_line())
            except ValueError as exc:
                raise RedisError(f"invalid RESP bulk length: {exc}") from exc
            if length == -1:
                return None
            if length < 0:
                raise RedisError(f"invalid RESP bulk length: {length}")
            data = self._rfile.read(length)
            trailer = self._rfile.read(2)
            if len(data) != length or trailer != b"\r\n":
                raise RedisError("truncated RESP bulk string")
            return data
        if prefix == b"*":
            try:
                count = int(self._read_line())
            except ValueError as exc:
                raise RedisError(f"invalid RESP array length: {exc}") from exc
            if count == -1:
                return None
            if count < 0:
                raise RedisError(f"invalid RESP array length: {count}")
            return [self._read_reply() for _ in range(count)]
        raise RedisError(f"unknown RESP prefix byte: {prefix!r}")

    def execute(self, *args: Any) -> Any:
        try:
            self._sock.sendall(self._encode_command(args))
            return self._read_reply()
        except OSError as exc:
            raise RedisError(f"REDIS I/O error: {exc}") from exc


def _decode_reply_text(value: Any) -> str:
    if isinstance(value, bytes):
        return value.decode("utf-8", errors="replace")
    return str(value)


def import_redis(
    client: VorkClient,
    table: str,
    *,
    host: str = "127.0.0.1",
    port: int = 6379,
    db: int = 0,
    password: str | None = None,
    match: str = "*",
    scan_count: int = 1000,
    preserve_ttl: bool = True,
    dry_run: bool = False,
    timeout: float = 5.0,
) -> dict[str, int]:
    """Import live Redis string keys into a vork vault/table over RESP2."""
    if not _is_valid_table_name(table):
        raise MigrationError(f"invalid target table name: {table!r}")
    if not (0 <= int(db) <= 63):
        raise MigrationError("Redis --db must be between 0 and 63")

    summary = {
        "scanned": 0,
        "imported": 0,
        "ttl_imported": 0,
        "skipped_non_string": 0,
        "skipped_invalid": 0,
        "skipped_expired": 0,
    }
    seen_keys: set[bytes] = set()
    table_ready = False

    try:
        conn = RespConnection(host, int(port), timeout=timeout)
    except OSError as exc:
        raise RedisError(f"cannot connect to Redis at {host}:{port}: {exc}") from exc

    with conn:
        if password:
            conn.execute("AUTH", password)
        if int(db) != 0:
            conn.execute("SELECT", int(db))

        cursor = "0"
        while True:
            scan_args: list[Any] = ["SCAN", cursor]
            if match and match != "*":
                scan_args.extend(["MATCH", match])
            if scan_count and int(scan_count) > 0:
                scan_args.extend(["COUNT", int(scan_count)])
            reply = conn.execute(*scan_args)
            if not isinstance(reply, list) or len(reply) != 2:
                raise RedisError(f"unexpected SCAN reply: {reply!r}")
            cursor = _decode_reply_text(reply[0])
            keys = reply[1] or []
            if not isinstance(keys, list):
                raise RedisError(f"unexpected SCAN keys reply: {reply[1]!r}")

            for raw_key in keys:
                if isinstance(raw_key, str):
                    raw_key = raw_key.encode("utf-8")
                if not isinstance(raw_key, (bytes, bytearray)):
                    summary["skipped_invalid"] += 1
                    continue
                raw_key = bytes(raw_key)
                if raw_key in seen_keys:
                    continue
                seen_keys.add(raw_key)
                summary["scanned"] += 1

                try:
                    key = raw_key.decode("utf-8")
                except UnicodeDecodeError:
                    summary["skipped_invalid"] += 1
                    continue
                if not _is_valid_key_text(key):
                    summary["skipped_invalid"] += 1
                    continue

                key_type = _decode_reply_text(conn.execute("TYPE", raw_key))
                if key_type != "string":
                    summary["skipped_non_string"] += 1
                    continue

                raw_value = conn.execute("GET", raw_key)
                if raw_value is None:
                    summary["skipped_expired"] += 1
                    continue
                if isinstance(raw_value, str):
                    raw_value = raw_value.encode("utf-8")
                if not isinstance(raw_value, (bytes, bytearray)):
                    raw_value = str(raw_value).encode("utf-8")
                raw_value = bytes(raw_value)

                pttl = -1
                if preserve_ttl:
                    pttl_reply = conn.execute("PTTL", raw_key)
                    if isinstance(pttl_reply, int):
                        pttl = pttl_reply
                    elif isinstance(pttl_reply, bytes):
                        try:
                            pttl = int(pttl_reply)
                        except ValueError:
                            pttl = -1
                if pttl == -2:
                    summary["skipped_expired"] += 1
                    continue

                if dry_run:
                    summary["imported"] += 1
                    if preserve_ttl and pttl > 0:
                        summary["ttl_imported"] += 1
                    continue

                try:
                    text_value = raw_value.decode("utf-8")
                    put_type = "string"
                    put_value: Any = text_value
                except UnicodeDecodeError:
                    put_type = "bytes"
                    put_value = raw_value

                try:
                    if not table_ready:
                        client.create_table(table)
                        table_ready = True
                    client.put(table, key, put_value, type_hint=put_type)
                    summary["imported"] += 1
                    if preserve_ttl and pttl > 0:
                        ttl_key = TTL_PREFIX + key
                        if _is_valid_key_text(ttl_key):
                            expiry = int(time.time()) + max(1, (pttl + 999) // 1000)
                            client.put(table, ttl_key, expiry, type_hint="i64")
                            summary["ttl_imported"] += 1
                except (VorkError, OSError, ValueError) as exc:
                    raise MigrationError(
                        f"failed to import Redis key {key!r}: {exc}"
                    ) from exc

            if cursor in ("0", "") or cursor == b"0":
                break

    return summary


# ---------------------------------------------------------------------------
# CLI
# ---------------------------------------------------------------------------

def _add_client_args(parser: argparse.ArgumentParser) -> None:
    parser.add_argument(
        "--url",
        default=os.getenv("VORK_HTTP_URL") or os.getenv("KLIB_HTTP_URL") or "http://127.0.0.1:8085",
        help="vork-http base URL (default: VORK_HTTP_URL/KLIB_HTTP_URL or http://127.0.0.1:8085)",
    )
    parser.add_argument("--token", default=None, help="vork-http Bearer token")
    parser.add_argument(
        "--token-file",
        default="/etc/vorkd/http.token",
        help="vork-http token file (plain or sealed .x)",
    )
    parser.add_argument(
        "--vault",
        default=os.getenv("VORK_VAULT") or os.getenv("KLIB_VAULT") or "default",
        help="vork vault name",
    )
    parser.add_argument("--timeout", type=float, default=5.0, help="HTTP timeout seconds")


def _make_client(args: argparse.Namespace) -> VorkClient:
    return VorkClient(
        base_url=args.url,
        token=args.token,
        vault=args.vault,
        token_file=args.token_file,
        timeout=args.timeout,
    )


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        prog="vork_migrate",
        description="Portable vork vault snapshots and Redis import tool",
    )
    sub = parser.add_subparsers(dest="command", required=True)

    p_export = sub.add_parser("export", help="Export a vault to JSON/NDJSON")
    _add_client_args(p_export)
    p_export.add_argument("-o", "--output", required=True, help="Snapshot file path")
    p_export.add_argument(
        "--format", choices=("auto", "json", "ndjson"), default="auto"
    )
    p_export.add_argument(
        "--table", action="append", dest="tables", help="Limit export to a table (repeatable)"
    )
    p_export.add_argument("--page-size", type=int, default=1000)

    p_import = sub.add_parser("import", help="Import a JSON/NDJSON vault snapshot")
    _add_client_args(p_import)
    p_import.add_argument("-i", "--input", required=True, help="Snapshot file path")
    p_import.add_argument(
        "--format", choices=("auto", "json", "ndjson"), default="auto"
    )
    p_import.add_argument("--dry-run", action="store_true")

    p_redis = sub.add_parser(
        "import-redis", help="Import live string keys from a Redis server"
    )
    _add_client_args(p_redis)
    p_redis.add_argument(
        "--table",
        default="default",
        help="Target vork table (default: default)",
    )
    p_redis.add_argument("--host", default="127.0.0.1", help="Source Redis host")
    p_redis.add_argument("--port", type=int, default=6379, help="Source Redis port")
    p_redis.add_argument("--db", type=int, default=0, help="Source Redis DB index")
    p_redis.add_argument("--redis-password", default=None, help="Source Redis AUTH password")
    p_redis.add_argument("--match", default="*", help="SCAN MATCH pattern")
    p_redis.add_argument("--scan-count", type=int, default=1000, help="SCAN COUNT hint")
    p_redis.add_argument("--no-ttl", action="store_true", help="Do not import TTLs")
    p_redis.add_argument("--dry-run", action="store_true")
    p_redis.add_argument(
        "--redis-timeout", type=float, default=5.0, help="Source Redis socket timeout"
    )

    return parser


def main(argv: Sequence[str] | None = None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)
    try:
        client = _make_client(args)
        if args.command == "export":
            summary = export_vault(
                client,
                args.output,
                fmt=args.format,
                tables=args.tables,
                page_size=args.page_size,
            )
        elif args.command == "import":
            summary = import_snapshot(
                client,
                args.input,
                fmt=args.format,
                dry_run=args.dry_run,
            )
        elif args.command == "import-redis":
            summary = import_redis(
                client,
                args.table,
                host=args.host,
                port=args.port,
                db=args.db,
                password=args.redis_password,
                match=args.match,
                scan_count=args.scan_count,
                preserve_ttl=not args.no_ttl,
                dry_run=args.dry_run,
                timeout=args.redis_timeout,
            )
        else:
            parser.error(f"unknown command: {args.command}")
            return 2
        print(json.dumps(summary, sort_keys=True))
        return 0
    except (MigrationError, VorkError, OSError, ValueError) as exc:
        print(f"vork_migrate: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())

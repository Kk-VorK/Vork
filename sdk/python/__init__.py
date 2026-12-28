"""
klib_sdk - Zero-dependency Python SDK and migration tools for klib.

Exports the HTTP client, high-level store helpers and portable migration
functions (JSON/NDJSON snapshots and Redis RESP import).
"""

from __future__ import annotations

from .klib_client import (
    HardwareSnapshot,
    KlibAuthError,
    KlibClient,
    KlibError,
    KlibNotFoundError,
    MemoryTelemetry,
    QueryRecord,
)
from .klib_migrate import (
    MigrationError,
    RedisError,
    SnapshotRecord,
    export_vault,
    import_redis,
    import_snapshot,
    iter_snapshot,
    iter_table_records,
)
from .klib_store import KlibStore

__all__ = [
    "HardwareSnapshot",
    "KlibAuthError",
    "KlibClient",
    "KlibError",
    "KlibNotFoundError",
    "KlibStore",
    "MemoryTelemetry",
    "MigrationError",
    "QueryRecord",
    "RedisError",
    "SnapshotRecord",
    "export_vault",
    "import_redis",
    "import_snapshot",
    "iter_snapshot",
    "iter_table_records",
]

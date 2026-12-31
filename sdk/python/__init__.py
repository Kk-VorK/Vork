"""
vork_sdk - Zero-dependency Python SDK and migration tools for vork.

Exports the HTTP client, high-level store helpers and portable migration
functions (JSON/NDJSON snapshots and Redis RESP import).
"""

from __future__ import annotations

from .vork_client import (
    ClusterPeer,
    ClusterStatus,
    HardwareSnapshot,
    MemoryTelemetry,
    OverlayMergeResult,
    OverlayStatus,
    QueryRecord,
    VorkAuthError,
    VorkClient,
    VorkError,
    VorkNotFoundError,
)
from .vork_migrate import (
    MigrationError,
    RedisError,
    SnapshotRecord,
    export_vault,
    import_redis,
    import_snapshot,
    iter_snapshot,
    iter_table_records,
)
from .vork_store import VorkStore

__all__ = [
    "ClusterPeer",
    "ClusterStatus",
    "HardwareSnapshot",
    "OverlayMergeResult",
    "OverlayStatus",
    "VorkAuthError",
    "VorkClient",
    "VorkError",
    "VorkNotFoundError",
    "VorkStore",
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

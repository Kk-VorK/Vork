"""
klib_sdk - Deprecated compatibility shim for the Vork Python SDK.

Use ``vork_sdk`` instead. This package keeps existing imports working while
emitting a ``DeprecationWarning``.
"""

from __future__ import annotations

import warnings

warnings.warn(
    "klib_sdk is deprecated; import vork_sdk instead",
    DeprecationWarning,
    stacklevel=2,
)

from vork_sdk import (
    ClusterPeer,
    ClusterStatus,
    HardwareSnapshot,
    MemoryTelemetry,
    MigrationError,
    OverlayMergeResult,
    OverlayStatus,
    QueryRecord,
    RedisError,
    SnapshotRecord,
    VorkAuthError as KlibAuthError,
    VorkClient as KlibClient,
    VorkError as KlibError,
    VorkNotFoundError as KlibNotFoundError,
    VorkStore as KlibStore,
    export_vault,
    import_redis,
    import_snapshot,
    iter_snapshot,
    iter_table_records,
)

__all__ = [
    "ClusterPeer",
    "ClusterStatus",
    "HardwareSnapshot",
    "KlibAuthError",
    "KlibClient",
    "KlibError",
    "KlibNotFoundError",
    "KlibStore",
    "MemoryTelemetry",
    "MigrationError",
    "OverlayMergeResult",
    "OverlayStatus",
    "QueryRecord",
    "RedisError",
    "SnapshotRecord",
    "export_vault",
    "import_redis",
    "import_snapshot",
    "iter_snapshot",
    "iter_table_records",
]

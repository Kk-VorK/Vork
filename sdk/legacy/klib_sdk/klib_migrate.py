"""Deprecated compatibility shim for ``vork_sdk.vork_migrate``."""

from __future__ import annotations

import warnings

warnings.warn(
    "klib_sdk.klib_migrate is deprecated; use vork_sdk.vork_migrate",
    DeprecationWarning,
    stacklevel=2,
)

from vork_sdk.vork_migrate import (
    MAX_KEY_BYTES,
    MAX_TABLE_LEN,
    SNAPSHOT_FORMAT,
    SNAPSHOT_VERSION,
    SUPPORTED_TYPES,
    TABLE_CHARS,
    TTL_PREFIX,
    MigrationError,
    RedisError,
    RespConnection,
    SnapshotRecord,
    build_parser,
    export_vault,
    import_redis,
    import_snapshot,
    iter_snapshot,
    iter_table_records,
    main,
)

__all__ = [
    "MAX_KEY_BYTES",
    "MAX_TABLE_LEN",
    "SNAPSHOT_FORMAT",
    "SNAPSHOT_VERSION",
    "SUPPORTED_TYPES",
    "TABLE_CHARS",
    "TTL_PREFIX",
    "MigrationError",
    "RedisError",
    "RespConnection",
    "SnapshotRecord",
    "build_parser",
    "export_vault",
    "import_redis",
    "import_snapshot",
    "iter_snapshot",
    "iter_table_records",
    "main",
]

if __name__ == "__main__":
    raise SystemExit(main())

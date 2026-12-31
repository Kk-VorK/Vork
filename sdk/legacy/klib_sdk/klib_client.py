"""Deprecated compatibility shim for ``vork_sdk.vork_client``."""

from __future__ import annotations

import warnings

warnings.warn(
    "klib_sdk.klib_client is deprecated; use vork_sdk.vork_client",
    DeprecationWarning,
    stacklevel=2,
)

from vork_sdk.vork_client import (
    ClusterPeer,
    ClusterStatus,
    HardwareSnapshot,
    MemoryTelemetry,
    OverlayMergeResult,
    OverlayStatus,
    QueryRecord,
    VorkAuthError as KlibAuthError,
    VorkClient as KlibClient,
    VorkError as KlibError,
    VorkNotFoundError as KlibNotFoundError,
)

__all__ = [
    "ClusterPeer",
    "ClusterStatus",
    "HardwareSnapshot",
    "KlibAuthError",
    "KlibClient",
    "KlibError",
    "KlibNotFoundError",
    "MemoryTelemetry",
    "OverlayMergeResult",
    "OverlayStatus",
    "QueryRecord",
]

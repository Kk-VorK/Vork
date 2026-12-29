"""Deprecated compatibility shim for ``vork_sdk.vork_client``."""

from __future__ import annotations

import warnings

warnings.warn(
    "klib_sdk.klib_client is deprecated; use vork_sdk.vork_client",
    DeprecationWarning,
    stacklevel=2,
)

from vork_sdk.vork_client import (
    HardwareSnapshot,
    MemoryTelemetry,
    QueryRecord,
    VorkAuthError as KlibAuthError,
    VorkClient as KlibClient,
    VorkError as KlibError,
    VorkNotFoundError as KlibNotFoundError,
)

__all__ = [
    "HardwareSnapshot",
    "KlibAuthError",
    "KlibClient",
    "KlibError",
    "KlibNotFoundError",
    "MemoryTelemetry",
    "QueryRecord",
]

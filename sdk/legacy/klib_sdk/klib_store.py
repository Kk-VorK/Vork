"""Deprecated compatibility shim for ``vork_sdk.vork_store``."""

from __future__ import annotations

import warnings

warnings.warn(
    "klib_sdk.klib_store is deprecated; use vork_sdk.vork_store",
    DeprecationWarning,
    stacklevel=2,
)

from vork_sdk.vork_store import VorkStore as KlibStore, db

__all__ = ["KlibStore", "db"]

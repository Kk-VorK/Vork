"""
klib_store.py — Capa de Alto Nivel (Tablas JSON, Consultas y Caché TTL)
Construido directamente sobre klib_client.py (Cero dependencias externas).
"""

from __future__ import annotations

import json
import os
import time
import urllib.parse
from typing import Any

try:
    from .klib_client import (
        CeldaValor,
        KlibAuthError,
        KlibClient,
        KlibError,
        KlibNotFoundError,
        RegistroConsulta,
    )
except ImportError:
    from klib_client import (  # type: ignore
        CeldaValor,
        KlibAuthError,
        KlibClient,
        KlibError,
        KlibNotFoundError,
        RegistroConsulta,
    )


class KlibStore:
    """Almacén de alto nivel para reemplazar PostgreSQL/SQLite y cachés volátiles en RAM."""

    def __init__(
        self,
        base_url: str | None = None,
        token: str | None = None,
        vault: str | None = None,
        timeout: float = 5.0,
    ) -> None:
        self.base_url = (base_url or os.getenv("KLIB_HTTP_URL") or "http://host.docker.internal:8085").rstrip("/")
        self.vault = vault or os.getenv("KLIB_VAULT") or "default"
        self.timeout = timeout
        self._explicit_token = token
        self._client: KlibClient | None = None
        self._tablas_listas: set[str] = set()
        self._ram_fallback: dict[tuple[str, str], dict[str, Any]] = {}

    @property
    def client(self) -> KlibClient:
        """Inicialización perezosa de KlibClient para evitar fallos al importar el módulo."""
        if self._client is None:
            self._client = KlibClient(
                base_url=self.base_url,
                token=self._explicit_token,
                vault=self.vault,
                timeout=self.timeout,
            )
        return self._client

    def disponible(self) -> bool:
        """Comprueba si klib-http está accesible y autenticado."""
        try:
            return self.client.ping()
        except Exception:
            return False

    def ensure_table(self, table: str) -> None:
        """Crea la tabla en la bóveda si aún no se ha verificado."""
        if table in self._tablas_listas:
            return
        self.client.create_table(table)
        self._tablas_listas.add(table)

    # --- Operaciones tipo Tabla SQL (Filas JSON) ---

    def put_row(self, table: str, key: str, row: dict[str, Any]) -> dict[str, Any]:
        """Inserta o actualiza un registro dict serializado como JSON."""
        self.ensure_table(table)
        serializado = json.dumps(row, ensure_ascii=False, default=str)
        return self.client.put(table, key, serializado, type_hint="string")

    def get_row(self, table: str, key: str) -> dict[str, Any] | None:
        """Obtiene una fila por su clave exacta; devuelve None si no existe."""
        try:
            raw = self.client.get(table, key)
        except KlibNotFoundError:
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
        """Elimina una fila por su clave."""
        try:
            return self.client.delete(table, key)
        except KlibNotFoundError:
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
        """Consulta filas ordenadas por prefijo, rango o últimos N registros."""
        try:
            if start is not None or end is not None:
                t = urllib.parse.quote(table, safe="")
                res = self.client._request(
                    "GET",
                    f"/v1/kv/{t}",
                    query={"start": start, "end": end, "limit": limit},
                )
                registros = [
                    RegistroConsulta(i["key"], i["type"], i["value"], i["timestamp_ns"])
                    for i in res.get("items", [])
                ]
            elif last is not None:
                registros = self.client.last_n(table, n=last)
            else:
                registros = self.client.scan_prefix(table, prefix=prefix, limit=limit)
        except KlibNotFoundError:
            return []

        filas: list[dict[str, Any]] = []
        for reg in registros:
            base = {"_key": reg.key, "_ts_ns": reg.timestamp_ns}
            if isinstance(reg.value, str):
                try:
                    parsed = json.loads(reg.value)
                    if isinstance(parsed, dict):
                        filas.append({**base, **parsed})
                        continue
                except json.JSONDecodeError:
                    pass
            filas.append({**base, "value": reg.value})
        return filas

    # --- Operaciones Tipadas Nativas (i64, f64, bool, r3, moment, bytes) ---

    def put_typed(self, table: str, key: str, value: CeldaValor, type_hint: str | None = None) -> dict[str, Any]:
        """Guarda un valor usando inferencia o tipo nativo de VorCelda."""
        self.ensure_table(table)
        return self.client.put(table, key, value, type_hint=type_hint)

    def get_typed(self, table: str, key: str, default: Any = None) -> Any:
        """Recupera un valor nativo; devuelve `default` si no existe."""
        try:
            return self.client.get(table, key)
        except KlibNotFoundError:
            return default

    def save_now(self) -> bool:
        """Fuerza volcado atómico a .k y compactación del WAL .w."""
        return self.client.save()

    # --- Caché con TTL y respaldo automático en RAM ---

    def get_cache(self, key: str, ttl_seconds: int = 900, table: str = "cache") -> Any:
        """Lee un objeto cacheado comprobando su antigüedad con timestamp_ns de klib."""
        ahora = time.time()
        ram_item = self._ram_fallback.get((table, key))
        if ram_item and (ahora - ram_item["ts"] < ttl_seconds):
            return ram_item["data"]

        try:
            t = urllib.parse.quote(table, safe="")
            k = urllib.parse.quote(key, safe="")
            res = self.client._request("GET", f"/v1/kv/{t}/{k}")
            ts_ns = int(res.get("timestamp_ns", 0))
            if ts_ns and (time.time_ns() - ts_ns) > (ttl_seconds * 1_000_000_000):
                return None
            data = json.loads(res["value"]) if isinstance(res["value"], str) else res["value"]
            self._ram_fallback[(table, key)] = {"ts": ahora, "data": data}
            return data
        except Exception:
            return None

    def set_cache(self, key: str, data: Any, table: str = "cache") -> None:
        """Guarda cualquier estructura JSON en caché persistente y actualiza respaldo en RAM."""
        self._ram_fallback[(table, key)] = {"ts": time.time(), "data": data}
        try:
            self.ensure_table(table)
            serializado = json.dumps(data, ensure_ascii=False, default=str)
            self.client.put(table, key, serializado, type_hint="string")
        except Exception:
            pass


# Instancia global lista para importar en cualquier contenedor:
# from klib_sdk.klib_store import db
db = KlibStore()

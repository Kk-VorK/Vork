"""
klib_client.py — SDK Ligero para la Membrana Plasmática REST/JSON (klib-http v2.5.0)
Cero dependencias externas (solo biblioteca estándar de Python 3.11+).
"""

from __future__ import annotations

import json
import os
import urllib.error
import urllib.parse
import urllib.request
from dataclasses import dataclass
from pathlib import Path
from typing import Any, Union

R3Tuple = tuple[float, float, float]
CeldaValor = Union[int, float, bool, str, R3Tuple, bytes, dict[str, Any]]


class KlibError(Exception):
    """Error base del cliente klib-http."""
    def __init__(self, message: str, status_code: int = 0) -> None:
        super().__init__(message)
        self.status_code = status_code


class KlibAuthError(KlibError):
    """Token Bearer ausente o inválido (HTTP 401)."""


class KlibNotFoundError(KlibError):
    """Tabla o clave no encontrada (HTTP 404)."""


@dataclass(slots=True, frozen=True)
class RegistroConsulta:
    key: str
    type: str
    value: Any
    timestamp_ns: int


@dataclass(slots=True, frozen=True)
class TelemetriaMemoria:
    vault: str
    tamano_pagina_bytes: int
    bloques_anclados_mlock: int
    bloques_excluidos_dump: int
    degradaciones_mlock: int
    bovedas_activas: int
    total_records: int


@dataclass(slots=True, frozen=True)
class InstantaneaHardware:
    label: str
    timestamp: str
    cpu_temp_c: float
    cpu_freq_mhz: int
    load_1m: float
    mem_used_mb: int
    mem_total_mb: int
    mem_percent: float
    disk_used_gb: float
    disk_total_gb: float
    disk_percent: float
    uptime: str


class KlibClient:
    """Cliente tipado para comunicarse con klib-http sin dependencias externas."""

    def __init__(
        self,
        base_url: str = "http://127.0.0.1:8085",
        token: str | None = None,
        vault: str = "default",
        token_file: str = "/etc/klibd/http.token",
        timeout: float = 5.0,
    ) -> None:
        self.base_url = base_url.rstrip("/")
        self.vault = vault
        self.timeout = timeout
        self._token = token or self._resolver_token(token_file)
        if not self._token or len(self._token) < 32:
            raise KlibAuthError("Token Bearer no configurado o demasiado corto (<32 chars).")

    @staticmethod
    def _resolver_token(token_file: str) -> str:
        env_tok = os.getenv("KLIB_HTTP_TOKEN", "").strip()
        if env_tok:
            return env_tok
        path = Path(token_file)
        if path.is_file():
            for line in path.read_text(encoding="utf-8").splitlines():
                line = line.strip()
                if not line or line.startswith("#"):
                    continue
                if line.startswith("KLIB_HTTP_TOKEN="):
                    return line.split("=", 1)[1].strip()
                return line
        return ""

    def _request(
        self,
        method: str,
        path: str,
        query: dict[str, Any] | None = None,
        body: dict[str, Any] | None = None,
    ) -> dict[str, Any]:
        params = {"vault": self.vault}
        if query:
            for k, v in query.items():
                if v is not None:
                    params[k] = str(v)

        qs = urllib.parse.urlencode(params)
        url = f"{self.base_url}{path}?{qs}"

        data_bytes = json.dumps(body).encode("utf-8") if body is not None else None
        headers = {
            "Authorization": f"Bearer {self._token}",
            "Content-Type": "application/json",
            "Accept": "application/json",
        }

        req = urllib.request.Request(url, data=data_bytes, headers=headers, method=method)
        try:
            with urllib.request.urlopen(req, timeout=self.timeout) as resp:
                raw = resp.read().decode("utf-8")
                return json.loads(raw) if raw else {"ok": True}
        except urllib.error.HTTPError as exc:
            raw_err = exc.read().decode("utf-8", errors="replace")
            try:
                err_msg = json.loads(raw_err).get("error", raw_err)
            except Exception:
                err_msg = raw_err or exc.reason
            if exc.code == 401:
                raise KlibAuthError(f"No autorizado: {err_msg}", 401) from exc
            if exc.code == 404:
                raise KlibNotFoundError(f"No encontrado: {err_msg}", 404) from exc
            raise KlibError(f"Error HTTP {exc.code}: {err_msg}", exc.code) from exc
        except urllib.error.URLError as exc:
            raise KlibError(f"Error de conexión con {self.base_url}: {exc.reason}") from exc

    # --- Salud, Telemetría y Persistencia ---
    def ping(self) -> bool:
        return bool(self._request("GET", "/v1/health").get("ok", False))

    def stats(self) -> TelemetriaMemoria:
        d = self._request("GET", "/v1/stats")
        return TelemetriaMemoria(
            vault=d["vault"],
            tamano_pagina_bytes=d["tamano_pagina_bytes"],
            bloques_anclados_mlock=d["bloques_anclados_mlock"],
            bloques_excluidos_dump=d["bloques_excluidos_dump"],
            degradaciones_mlock=d["degradaciones_mlock"],
            bovedas_activas=d["bovedas_activas"],
            total_records=d["total_records"],
        )

    def hardware(self) -> InstantaneaHardware:
        m = self._request("GET", "/v1/hardware")["moment"]
        return InstantaneaHardware(
            label=m["label"],
            timestamp=m["timestamp"],
            cpu_temp_c=m["cpu_temp_c"],
            cpu_freq_mhz=m["cpu_freq_mhz"],
            load_1m=m["load_1m"],
            mem_used_mb=m["mem_used_mb"],
            mem_total_mb=m["mem_total_mb"],
            mem_percent=m["mem_percent"],
            disk_used_gb=m["disk_used_gb"],
            disk_total_gb=m["disk_total_gb"],
            disk_percent=m["disk_percent"],
            uptime=m["uptime"],
        )

    def save(self) -> bool:
        return bool(self._request("POST", "/v1/save").get("saved", False))

    # --- Gestión de Tablas ---
    def tables(self) -> list[str]:
        return list(self._request("GET", "/v1/tables").get("tables", []))

    def create_table(self, table: str) -> bool:
        t = urllib.parse.quote(table, safe="")
        try:
            return bool(self._request("POST", f"/v1/tables/{t}").get("ok", False))
        except KlibError as exc:
            if exc.status_code == 400:
                return False
            raise

    def drop_table(self, table: str) -> bool:
        t = urllib.parse.quote(table, safe="")
        return bool(self._request("DELETE", f"/v1/tables/{t}").get("ok", False))

    # --- Operaciones Clave-Valor Tipadas ---
    @staticmethod
    def _inferir_payload(value: CeldaValor, force_type: str | None = None) -> dict[str, Any]:
        if force_type:
            if force_type == "bytes" and isinstance(value, (bytes, bytearray)):
                return {"type": "bytes", "value": "0x" + bytes(value).hex()}
            if force_type == "r3" and isinstance(value, (tuple, list)):
                return {"type": "r3", "value": list(value)}
            return {"type": force_type, "value": value}

        if isinstance(value, bool):
            return {"type": "bool", "value": value}
        if isinstance(value, int):
            return {"type": "i64", "value": value}
        if isinstance(value, float):
            return {"type": "f64", "value": value}
        if isinstance(value, (bytes, bytearray)):
            return {"type": "bytes", "value": "0x" + bytes(value).hex()}
        if isinstance(value, tuple) and len(value) == 3 and all(isinstance(c, (int, float)) for c in value):
            return {"type": "r3", "value": [float(value[0]), float(value[1]), float(value[2])]}
        return {"type": "string", "value": str(value)}

    def put(self, table: str, key: str, value: CeldaValor, type_hint: str | None = None) -> dict[str, Any]:
        t = urllib.parse.quote(table, safe="")
        k = urllib.parse.quote(key, safe="")
        payload = self._inferir_payload(value, type_hint)
        return self._request("PUT", f"/v1/kv/{t}/{k}", body=payload)

    def capture_moment(self, table: str, key: str, label: str = "sdk_snapshot") -> dict[str, Any]:
        return self.put(table, key, label, type_hint="moment")

    def get(self, table: str, key: str) -> Any:
        t = urllib.parse.quote(table, safe="")
        k = urllib.parse.quote(key, safe="")
        res = self._request("GET", f"/v1/kv/{t}/{k}")
        val = res["value"]
        if res.get("type") == "r3" and isinstance(val, list) and len(val) == 3:
            return (float(val[0]), float(val[1]), float(val[2]))
        if res.get("type") == "bytes" and isinstance(val, str) and val.startswith("0x"):
            return bytes.fromhex(val[2:])
        return val

    def delete(self, table: str, key: str) -> bool:
        t = urllib.parse.quote(table, safe="")
        k = urllib.parse.quote(key, safe="")
        return bool(self._request("DELETE", f"/v1/kv/{t}/{k}").get("deleted", False))

    # --- Consultas Cronológicas y por Prefijo ---
    def scan_prefix(self, table: str, prefix: str = "", limit: int | None = None) -> list[RegistroConsulta]:
        t = urllib.parse.quote(table, safe="")
        res = self._request("GET", f"/v1/kv/{t}", query={"prefix": prefix, "limit": limit})
        return [
            RegistroConsulta(i["key"], i["type"], i["value"], i["timestamp_ns"])
            for i in res.get("items", [])
        ]

    def last_n(self, table: str, n: int = 10) -> list[RegistroConsulta]:
        t = urllib.parse.quote(table, safe="")
        res = self._request("GET", f"/v1/kv/{t}", query={"last": n})
        return [
            RegistroConsulta(i["key"], i["type"], i["value"], i["timestamp_ns"])
            for i in res.get("items", [])
        ]

    def purge_before(self, table: str, before_ns: int) -> int:
        t = urllib.parse.quote(table, safe="")
        res = self._request("POST", f"/v1/kv/{t}/purge", body={"before_ns": before_ns})
        return int(res.get("purged", 0))

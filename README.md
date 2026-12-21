# klib — Motor de Memoria Blindada VorDB y Arquitectura Eucariota

[![C++23](https://img.shields.io/badge/C%2B%2B-23%20Puro-00599C?style=flat-square&logo=cplusplus)](https://isocpp.org/)
[![Platform](https://img.shields.io/badge/ARM64-Raspberry%20Pi%205%20%7C%20Debian%2013-C51A4A?style=flat-square&logo=raspberrypi)](https://www.raspberrypi.com/)
[![Version](https://img.shields.io/badge/release-v2.3.0-0ea5e9?style=flat-square)](https://github.com/kvrvkhvn/klib/releases)
[![Zero Dependencies](https://img.shields.io/badge/dependencias%20externas-0-16a34a?style=flat-square)](#)

**klib** es un ecosistema de almacenamiento en memoria blindada, comunicación entre procesos (IPC) de baja latencia y puentes de red en **C++23 puro** (con bindings nativos para Python mediante `pybind11`), diseñado y optimizado para **Raspberry Pi 5 (ARM64 / páginas de 16 KiB)** sobre **Debian 13 (Trixie)**.

---

## Arquitectura Eucariota en Tres Capas

El sistema organiza sus componentes en tres capas concéntricas que aíslan el núcleo cifrado en RAM física frente a las interfaces externas:

| Capa Celular y Geométrica | Módulos y Binarios | Responsabilidad Técnica | Estado (`v2.3.0`) |
| :--- | :--- | :--- | :---: |
| **Capa 1: Núcleo Celular**<br>*Centro (0,0,0) y Bipirámide Interior* | `core/`, `math/`, `sys/`, `db/`, `fs/`<br>(`libklib` / `klib.so`) | Validación en Aduana, cifrado XOR en RAM, blindaje POSIX (`mlock` 16 KB, `MADV_DONTDUMP`, `Nuller`), tablas ordenadas Big-Endian, WAL (`VORWAL01`) y bóvedas atómicas (`VORDB002`). | **100 % Cerrada** |
| **Capa 2: Membrana Nuclear**<br>*Frontera IPC y Tablero 3×3* | `ipc/`, `klibd`, `VorClient`, `k-cli` + enlaces `k-*` | Demonio residente sobre *Unix Domain Socket* (`/run/klibd/vortex.sock`), protocolo binario `KIPC0001`, aislamiento multi-bóveda por UID (`SO_PEERCRED`) y suite CLI estilo BusyBox. | **100 % Cerrada** |
| **Capa 3: Membrana Plasmática**<br>*Permeabilidad Selectiva de Red* | `klib-redis` (RESP)<br>`klib-http` (REST/JSON) | Puentes TCP locales en C++23 sin dependencias externas: compatibilidad con clientes Redis (`v2.2.0`) y API REST/JSON con autenticación Bearer en tiempo constante (`v2.3.0`). | **Operativa** |

---

## Características Principales

* **Blindaje Físico de Memoria (`memguard.hpp`):** Alineación exacta a página del kernel (`4096 B` / `16384 B`), exclusión de volcados *core dump* (`MADV_DONTDUMP`), anclaje en RAM física (`mlock`) y borrado explícito mediante punteros `volatile` (`Nuller`).
* **Motor Multi-Tabla y Cronológico (`vordb.hpp`):** Claves compuestas Big-Endian ordenables lexicográficamente, eje temporal en nanosegundos (`LineaTemporal`), consultas `scanPrefix`, `scanRange`, `ultimosN` y purga TTL `O(K)`.
* **Durabilidad y Recuperación ante Fallos (`wal.hpp` & `vault.hpp`):** Diario binario *append-only* (`.w`) con `fdatasync()` en cada escritura y volcado atómico (`.tmp` + `rename`) a archivos de bóveda `.k` con checksum FNV-1a de 64 bits.
* **Cero Dependencias Externas en Capa 3:** Tanto `klib-redis` como `klib-http` se compilan únicamente contra las cabeceras de `klib` y `Threads::Threads`, sin requerir OpenSSL ni librerías de terceros.

---

## Compilación e Instalación

### Requisitos del Sistema (Debian 13 / Trixie)
```bash
sudo apt update
sudo apt install -y build-essential cmake g++ python3-dev pybind11-dev
```

### Compilar e Instalar Todos los Componentes
```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j$(nproc)
sudo cmake --install build
```

Esto instala en `/usr/local/bin`:
* `klibd` — Demonio residente del núcleo y gestor de bóvedas.
* `k-cli` (y enlaces simbólicos `k-ping`, `k-stats`, `k-tables`, `k-keys`, `k-put`, `k-get`, `k-del`, `k-scan`, `k-last`, `k-save`) — Administración local estilo BusyBox.
* `klib-redis` — Puente de protocolo RESP sobre TCP.
* `klib-http` — Puente REST/JSON HTTP/1.1 sobre TCP.

---

## Despliegue de Servicios (`systemd`)

```bash
# 1. Activar el demonio central (Capa 2)
sudo systemctl enable --now klibd.service

# 2. Generar token de autenticación para la API HTTP (mínimo 32 caracteres)
sudo mkdir -p /etc/klibd
echo "KLIB_HTTP_TOKEN=$(head -c 32 /dev/urandom | od -An -tx1 | tr -d ' 
')" | sudo tee /etc/klibd/http.token > /dev/null
sudo chown root:klibd /etc/klibd/http.token
sudo chmod 640 /etc/klibd/http.token

# 3. Activar la Membrana Plasmática REST/JSON (Capa 3)
sudo systemctl enable --now klib-http.service
```

---

## Uso Rápido

### 1. Administración Local por CLI (`k-cli`)
```bash
k-ping
k-stats
k-put api_key "secreto_123" --vault produccion --type str
k-get api_key --vault produccion
k-save --vault produccion
```

### 2. API REST/JSON (`klib-http` en `127.0.0.1:8085`)
```bash
export KLIB_HTTP_TOKEN=$(grep '^KLIB_HTTP_TOKEN=' /etc/klibd/http.token | cut -d= -f2)

# Salud y telemetría mlock del kernel
curl -s -H "Authorization: Bearer $KLIB_HTTP_TOKEN" http://localhost:8085/v1/health
curl -s -H "Authorization: Bearer $KLIB_HTTP_TOKEN" http://localhost:8085/v1/stats

# Crear tabla, escribir valor tipado y consultar
curl -s -X POST -H "Authorization: Bearer $KLIB_HTTP_TOKEN" http://localhost:8085/v1/tables/sensores
curl -s -X PUT -H "Authorization: Bearer $KLIB_HTTP_TOKEN"      -d '{"value":"48.7","type":"float"}'      http://localhost:8085/v1/kv/sensores/cpu_temp
curl -s -H "Authorization: Bearer $KLIB_HTTP_TOKEN" "http://localhost:8085/v1/kv/sensores?prefix=cpu_"
```

#### Referencia de Endpoints `/v1`
* `GET /v1/health` — Comprueba disponibilidad de `klibd`.
* `GET /v1/stats` — Telemetría de memoria (`tamano_pagina_bytes`, `bloques_anclados_mlock`, `bloques_excluidos_dump`, `degradaciones_mlock`, `bovedas_activas`, `total_records`).
* `POST /v1/save` — Volcado atómico a `.k` y compactación del WAL `.w`.
* `GET /v1/tables` | `POST /v1/tables/{table}` | `DELETE /v1/tables/{table}` — Gestión de tablas.
* `GET /v1/kv/{table}` — Consultas por prefijo (`?prefix=`), rango (`?start=&end=`), últimos registros (`?last=N`) y límite (`?limit=M`).
* `GET | PUT | POST | DELETE /v1/kv/{table}/{key}` — Operaciones CRUD tipadas (`int`, `float`, `bool`, `string`).
* `POST /v1/kv/{table}/purge` — Purga cronológica `O(K)` (`{"before_ns": 1797875301237473409}`).

*(Todas las rutas admiten `?vault=<nombre>` o cabecera `X-Klib-Vault: <nombre>` para aislamiento multi-bóveda).*

### 3. Módulo Nativo Python (`klib.so`)
```python
import klib

db = klib.VorDB()
db.create_table("telemetria")
db.put("telemetria", "temp_rpi5", 48.7)
print(db.get("telemetria", "temp_rpi5"))  # 48.7
```

---

## Estructura del Repositorio

```text
k/
├── include/klib/
│   ├── core/        # Aduana VortexCompatible, memguard (mlock), LineaTemporal
│   ├── db/          # Motor VorDB multi-tabla, WAL (VORWAL01), índices secundarios
│   ├── fs/          # Persistencia atómica KFileVault (VORDB002)
│   ├── ipc/         # Protocolo binario KIPC0001 y cliente proxy VorClient
│   ├── math/        # Vectores espaciales R<3> y álgebra
│   └── sys/         # Relojes Instant y Moment
├── src/
│   ├── klibd.cpp    # Demonio residente del sistema (Capa 2)
│   ├── k_cli.cpp    # Herramienta CLI estilo BusyBox (Capa 2)
│   ├── klib_redis.cpp # Puente RESP compatible con Redis (Capa 3)
│   └── klib_http.cpp  # Puente REST/JSON HTTP/1.1 (Capa 3)
├── py/              # Bindings pybind11 con liberación del GIL
├── systemd/         # Unidades de servicio endurecidas
└── CMakeLists.txt   # Sistema de compilación unificado en C++23
```

---

## Hoja de Ruta

* **v2.4.0:** Soporte nativo en `klib-http` para vectores espaciales `R3` e instantes `Moment`, más panel web ligero de telemetría.
* **v2.5.0:** SDKs ligeros en Python/TypeScript y conectores de mensajería sobre `VorClient` / REST.
* **v3.0.0:** Replicación cifrada de bloques `VORDB002` entre nodos ARM64.

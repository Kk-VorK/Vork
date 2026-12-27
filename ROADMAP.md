# Hoja de Ruta — klib (Núcleo C++23, VorDB y Demonio klibd)

> **Arquitectura Celular de Tres Capas:**
> * **Capa 1 — Núcleo / ADN (`core/`, `math/`, `sys/`, `db/`, `fs/`):** Procesamiento validado en Aduana, ofuscación XOR en RAM, blindaje POSIX (`mlock` / `MADV_DONTDUMP`), tablas ordenadas y durabilidad WAL (`.w`).
> * **Capa 2 — Membrana Nuclear (`ipc/`, `klibd`, `k-cli`):** Poro IPC binario (`KIPC0001`) sobre *Unix Domain Socket* con permisos `0660` (namespace compartido para el grupo del socket) y control granular opcional por `UID` vía `--acl-file` y `SO_PEERCRED`; gestión de consola estilo BusyBox (`k-*`).
> * **Capa 3 — Membrana Plasmática (`klib-redis`, `klib-http`, `sdk/python/`, bindings `pybind11`):** Adaptadores hacia protocolos estándar del exterior (`RESP/Redis`, `HTTP/REST`), panel web endurecido, SDK Python `klib_sdk` y módulo nativo `klib.so`.

---

## Hitos Cerrados

### `v1.0.0` — Núcleo Fundacional y Bóveda v1
- **Núcleo `VorCore`:** Geometría de bipirámide triangular, telemetría 3×3 y limpieza física de RAM (`Nuller`).
- **Matemáticas y Sistema:** Espacio tridimensional `R3`, espacio-tiempo y telemetría de hardware (`Moment`).
- **Persistencia Inicial:** Motor `VorDB` v1 y almacenamiento binario `KFileVault` (`VORDB001`).

### `v1.1.0` — Migración a C++23, Multi-Tabla y Eje Temporal
- **Estándar C++23:** Modernización completa de la librería y bindings de Python (`pybind11`).
- **`VorDB` Multi-Tabla (`VORDB002`):** Espacios de nombres por tabla, claves compuestas ordenables Big-Endian (`ClaveVortice`), consultas por prefijo (`scanPrefix`), rango (`scanRange`) y últimos registros (`ultimosN`).
- **Eje Cronológico Nodal (`core/time.hpp`):** Lista doblemente enlazada de nanosegundos (`LineaTemporal`) separada de los relojes del sistema (`sys/instant.hpp`).

### `v1.2.0` — Blindaje Físico de RAM, Concurrencia y TTL
- **Escudo de Memoria POSIX (`core/memguard.hpp`):** Alineación dinámica al tamaño real de página del kernel (16 KB en Raspberry Pi 5 ARM64), exclusión de volcados *core dump* (`MADV_DONTDUMP`) y bloqueo en memoria física (`mlock`) con degradación elegante.
- **Concurrencia Multihilo:** Sincronización lector/escritor (`std::shared_mutex`) en `VorDB` y liberación del GIL (`py::gil_scoped_release`) en Python.
- **Purga Cronológica (TTL):** Limpieza en $O(K)$ de registros expirados (`purgarAnterioresA`).

### `v2.0.0` — Demonio Residente `klibd` y Protocolo IPC `KIPC0001`
- **Protocolo Binario (`ipc/protocol.hpp`):** Cabecera fija de 16 bytes, validación estricta de nombres de bóveda/clave y serialización tipada de `VorCelda`, con payload máximo de 32 MiB.
- **Demonio Multi-Bóveda (`src/klibd.cpp`):** Escucha sobre *Unix Domain Socket* (`/run/klibd/vortex.sock`, permisos `0660`), credenciales del cliente vía `SO_PEERCRED`, autoguardado selectivo y cierre atómico ante `SIGTERM`/`SIGINT`.
- **Cliente Proxy (`ipc/client.hpp` / `klib.VorClient`):** Interfaz idéntica a `VorDB` sobre *socket* con reconexión automática.

### `v2.1.0` — Durabilidad WAL (`.w`), Índices Secundarios, CLI `k-*` y Despliegue `systemd`
- **Write-Ahead Log (`db/wal.hpp`):** Diario binario *append-only* (`VORWAL01`, extensión `.w`) con firma FNV-1a de 64 bits y `fdatasync()`, garantizando recuperación automática ante cortes de luz (`SIGKILL`).
- **Índices Secundarios (`db/index.hpp`):** Búsqueda inversa en $O(1)$ por contenido de celda (`VorIndex`).
- **CLI Estilo BusyBox (`src/k_cli.cpp`):** Binario único `k-cli` con enlaces simbólicos directos (`k-ping`, `k-stats`, `k-put`, `k-get`, `k-del`, `k-scan`, `k-last`, `k-tables`, `k-keys`, `k-save`).
- **Despliegue en Producción (`systemd/klibd.service`):** Servicio activo en Raspberry Pi 5 (`Kk`) con `LimitMEMLOCK=infinity` y acceso por grupo `klib`.

### `v2.2.0` — Puente RESP / Redis (`klib-redis`)
- **Traductor RESP2 (`src/redis.cpp`):** Escucha en `127.0.0.1:6379` (configurable con `--host`/`--port`/`--socket`/`--vault`) y mapea comandos Redis (`PING`, `ECHO`, `GET`, `SET`, `DEL`, `EXISTS`, `EXPIRE`, `KEYS`, `DBSIZE`, `SELECT`, `SAVE`/`BGSAVE`, `INFO`) hacia tablas `dbN` (`db0`–`db63`) mediante `VorClient`.
- **TTL en Redis:** Claves auxiliares `__ttl__:<clave>` con soporte de expiración.

### `v2.3.0` — Puente HTTP / REST Local (`klib-http`)
- **Interfaz REST/JSON:** Binario `klib-http` (`src/http.cpp`) en `127.0.0.1:8085`, autenticación `Bearer` verificada en tiempo constante y hardening `systemd`.
- **Endpoints base:** `/v1/health`, `/v1/stats`, `/v1/save`, `/v1/tables`, `/v1/kv/...` y `/v1/hardware`.

### `v2.4.0` — Tipos Geométricos/Hardware y UI Embebida
- **Tipos nativos en JSON:** Vectores espaciales `klib::R3` (`[x,y,z]`), instantáneas `klib::Moment` (`GET /v1/hardware`) y blobs `bytes` (`0x...`).
- **Panel web autocontenido:** Servido por `klib-http` para observabilidad y exploración multi-tabla.

### `v2.5.0` — Cierre de Capa 3, SDK Python, Bindings, CTest y Hardening *(Actual)*
- **SDK Python (`sdk/python/klib_client.py`, `klib_store.py`):** Cliente HTTP y capa de alto nivel sin dependencias externas, con serialización binaria exacta de los campos crudos de fecha/hora en `Moment`; se instala como paquete `klib_sdk`.
- **Bindings nativos `pybind11`:** Módulo `klib.so` (`py/module.cpp`, `core.cpp`, `math.cpp`, `sys.cpp`) con liberación del GIL en operaciones de `VorDB`.
- **Suite CTest:** Pruebas unitarias (`vor`, `vordb`, `wal`, `vault`), de integración (`ipc`, `http`) y de seguridad (`security`), ejecutables con `ctest --test-dir build --output-on-failure`.
- **Hardening IPC/HTTP/Redis:**
  * `klibd`: ACL granular opcional por UID (`--acl-file`, formato `UID = boveda:rw|ro`, usando `SO_PEERCRED`), sin prefijos de UID en archivos `.k`/`.w`, timeouts de 15 s, límite de 128 clientes y apagado ordenado.
  * `klib-http`: shell mínimo de login en `/` y `/ui` sin filtrar rutas ni versión, panel y `/v1/*` protegidos por `Bearer`/cookie de sesión, cabeceras CSP y hardening, límites de consulta (`limit=100` por defecto, máximo `1000`), deadline de 15 s, 1 MiB de cuerpo y 64 KiB de cabeceras.
  * `klib-redis`: autenticación opcional (`AUTH`, `--token-file`, `KLIB_REDIS_TOKEN` con mínimo 32 caracteres), límites RESP (1024 args, 1 MiB bulk, 8 KiB línea), timeouts de 15 s, máximo 128 clientes y listados acotados a 1000 elementos.
- **Unificación de versiones:** `2.5.0` alineada en `CMakeLists.txt`, `src/http.cpp`, `README.md` y `ROADMAP.md`.

---

## Próximas Etapas

### `v2.6.0` — Inspección en Frío y Configuración Binaria Sellada (`.x`)
- **`k-inspect` (subcomando de `k-cli` / visor TUI ligero):** Inspección en modo solo lectura de archivos `.k` (`VORDB002`) y `.w` (`VORWAL01`) en frío, sin arrancar `klibd` ni interferir con él; verificación de checksums FNV-1a, métricas por tabla y exportación segura de contenidos.
- **Formato binario `.x` (`VORCFG01`):** Reutiliza `VorticeDato` y FNV-1a para sustituir configuraciones y ACLs en texto plano por artefactos sellados e íntegros.
- **Gestión con `k-cli config` (`compile` / `show`):** Administración de artefactos `.x` (compilación desde fuente y visualización/validación del contenido sellado).

### `v2.7.0` — Superposición de Bóvedas (*Overlay Vaults*)
- **Vistas por capas:** Evolución de `--acl-file` / configuración `.x` para montar bóvedas en capas (`base:ro` + `upper:rw`, estilo *union mount*).
- **Aislamiento para procesos no confiables/agentes IA:** Lectura de bóvedas base sin modificarlas y escritura en una capa superior independiente con soporte de borrados lógicos (*tombstones*).
- **Promoción controlada (`MERGE_OVERLAY`):** Comando administrativo para validar y promover los cambios de la capa superior hacia la bóveda base.

### `v3.0.0+` — Exterior Distribuido
- **Transporte cifrado inter-nodo (`klib/net`) y clustering:** Replicación y envío de bloques binarios `VORDB002` cifrados entre nodos, con TLS nativo o túneles cifrados para exposición remota segura.
- **Traductores (SDKs multi-lenguaje):** Expansión de Capa 3 hacia `TypeScript/JS`, `Rust` y `Go` sobre `klib-http`.
- **Operación avanzada y backups:** Rotación/exportación verificada de bóvedas `.k` y métricas de latencia por endpoint.

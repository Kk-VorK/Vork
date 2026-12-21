# Hoja de Ruta — klib (Núcleo C++23, VorDB y Demonio klibd)

> **Arquitectura Celular de Tres Capas:**
> * **Capa 1 — Núcleo / ADN (`core/`, `math/`, `sys/`, `db/`, `fs/`):** Procesamiento validado en Aduana, cifrado XOR en RAM, blindaje POSIX (`mlock` / `MADV_DONTDUMP`), tablas ordenadas y durabilidad WAL (`.w`).
> * **Capa 2 — Membrana Nuclear (`ipc/`, `klibd`, `k-cli`):** Poro IPC binario (`KIPC0001`) sobre *Unix Domain Socket*, aislamiento Multi-Bóveda por `UID` (`SO_PEERCRED`) y gestión de consola estilo BusyBox (`k-*`).
> * **Capa 3 — Membrana Plasmática (`bridges/` y aplicaciones):** Adaptadores hacia protocolos estándar del exterior (`RESP/Redis`, `HTTP/REST`) y aplicaciones nativas conectadas mediante `VorClient`.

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
- **Protocolo Binario (`ipc/protocol.hpp`):** Cabecera fija de 16 bytes, validación estricta de nombres de bóveda y serialización tipada de `VorCelda`.
- **Demonio Multi-Bóveda (`src/klibd.cpp`):** Escucha sobre *Unix Domain Socket* (`/run/klibd/vortex.sock`), aislamiento automático por `UID` del proceso cliente (`SO_PEERCRED`), autoguardado selectivo y cierre atómico ante `SIGTERM`/`SIGINT`.
- **Cliente Proxy (`ipc/client.hpp` / `klib.VorClient`):** Interfaz idéntica a `VorDB` sobre *socket* con reconexión automática.

### `v2.1.0` — Durabilidad WAL (`.w`), Índices Secundarios, CLI `k-*` y Despliegue `systemd` *(Actual)*
- **Write-Ahead Log (`db/wal.hpp`):** Diario binario *append-only* (`VORWAL01`, extensión `.w`) con firma FNV-1a de 64 bits y `fdatasync()`, garantizando recuperación automática ante cortes de luz (`SIGKILL`).
- **Índices Secundarios (`db/index.hpp`):** Búsqueda inversa en $O(1)$ por contenido de celda (`VorIndex`).
- **CLI Estilo BusyBox (`src/k_cli.cpp`):** Binario único `k-cli` con enlaces simbólicos directos (`k-ping`, `k-stats`, `k-put`, `k-get`, `k-del`, `k-scan`, `k-last`, `k-tables`, `k-keys`, `k-save`).
- **Despliegue en Producción (`systemd/klibd.service`):** Servicio activo en Raspberry Pi 5 (`Kk`) con `LimitMEMLOCK=infinity` y acceso por grupo `klib`.

---

## Próximas Etapas — Apertura de la Capa 3 (Membrana Plasmática)

### `v2.2.0` — Puente RESP / Redis (`klib-redis`)
- **Objetivo:** Permitir que aplicaciones externas ya existentes (como Forgejo, bots o librerías estándar en cualquier lenguaje) utilicen `klibd` como almacén clave-valor cifrado sin modificar su código fuente.
- **Implementación:** Traductor ligero en C++23 (`src/klib_redis.cpp`) que escucha en `127.0.0.1:6379` y mapea comandos Redis (`PING`, `GET`, `SET`, `DEL`, `EXPIRE`, `KEYS`, `SELECT`) hacia llamadas `VorClient`.

### `v2.3.0` — Puente HTTP / REST Local (`klib-http`)
- **Objetivo:** Exponer una interfaz HTTP/JSON mínima en `127.0.0.1:8080` para paneles web, *webhooks* y automatizaciones con autenticación por *Bearer Token* verificada contra una bóveda dedicada en `klibd`.

### `v2.4.0` — Ecosistema de Aplicaciones Nativas
- **Gestor de Contraseñas:** Utilidad local sobre bóveda aislada `passwords.k` con generación criptográfica de claves.
- **Conectores de Bots (Discord / Telegram):** Persistencia de sesiones y configuración mediante `klib.VorClient`.
- **Observabilidad del Sistema:** Panel web de telemetría consumiendo instantáneas `Moment` y métricas de páginas de `klibd`.

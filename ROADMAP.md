# klib: Arquitectura C++20, VorCore y Base de Datos VorDB
**Estado del Proyecto (v1.0.0 → v1.1.0-dev) · Raspberry Pi 5 (Debian Trixie ARM64)**

---

## 1. Hitos Consolidados

* **Release Oficial `v1.0.0` y Respaldo Privado:** Compilación limpia en `-O3` sobre C++20 (`GNU 14.2.0` en ARM64), limpieza del historial de Git (`build/` fuera de rastreo) y publicación bajo la organización `Cpp/klib` en Forgejo (`git.casa.kk`) con etiqueta anotada `v1.0.0`.
* **Módulo Python Unificado (`klib.so`):** Fusión de los tres subsistemas (`math_bindings.cpp`, `sys_bindings.cpp` y `core_bindings.cpp`) bajo un único punto de entrada maestro (`py/module.cpp`). Permite importar `klib` con sharing nativo de tipos entre `R3`, `SpacetimePoint`, `Moment`, `VorticeDato`, `VorDB` y `KFileVault`.
* **Motor de Base de Datos en RAM (`VorDB` — `include/klib/db/vordb.hpp`):** Almacén clave-valor polimórfico (`std::variant`) donde cada registro vive aislado dentro de su propio `VorticeDato` cifrado en memoria. Soporta `int64_t`, `double`, `bool`, `std::string`, `R3`, `Moment` y *blobs* binarios (`std::vector<uint8_t>`).
* **Super-Vórtice y Almacenamiento Atómico `.k` (`KFileVault` — `include/klib/fs/vault.hpp`):** Empaquetado binario con cabecera mágica `VORDB001`, semilla aleatoria de 64 bits (`std::random_device`), cifrado de flujo XOR derivado (`Xorshift64`) y verificación de integridad `FNV-1a`. Escrito en disco mediante llamadas **C POSIX** (`open` con permisos `0600`, `write` por puntero directo, `fsync` y `rename` atómico).

---

## 2. Arquitectura del Cubo Envolvente

La geometría lógica del sistema separa el procesamiento seguro en RAM de las vías de entrada/salida hacia el exterior:

| Capa Geométrica | Módulo en `klib` | Responsabilidad Técnica | Estado |
| :--- | :--- | :--- | :--- |
| **Punto Central `(0,0,0)`** | `Nuller` / `destructorSeguro` | Sobrescritura explícita de RAM con ceros antes de liberar memoria. | **Operativo** |
| **Bipirámide Interior (6 nodos)** | `klib/core` (`VorCore`) | Aduana de validación (`VortexCompatible`), cifrado en RAM y telemetría 3×3. | **Operativo** |
| **Vórtice Contenedor** | `klib/db` (`VorDB`) | Indexación clave-valor cifrada y empaquetado opaco en reposo. | **Operativo** |
| **Cubo — Cara Base (`fs`)** | `klib/fs` (`KFileVault`) | Persistencia atómica en archivos `.k` sobre llamadas C POSIX. | **Operativo** |
| **Cubo — Caras Laterales (`ipc`)** | `klib/ipc` (`bus.hpp`) | Comunicación ultrarrápida entre procesos locales vía *Unix Domain Sockets*. | **Pendiente** |
| **Cubo — Cara Frontal (`net`)** | `klib/net` (`tunnel.hpp`) | Transporte de flujos binarios cifrados por red TCP/UDP y WebSockets. | **Pendiente** |

---

## 3. Caminos de Evolución para Próximas Sesiones

### Camino 1: Demonio de Sistema `klibd` e IPC (`klib/ipc/bus.hpp`)
* **Objetivo:** Convertir `klib` en un servicio de fondo persistente en Debian Trixie (`/usr/local/bin/klibd`) que mantenga una o varias instancias de `VorDB` activas en RAM.
* **Implementación:** Servidor de *Unix Domain Sockets* (`/run/klib.sock`) escrito con llamadas POSIX (`socket`, `bind`, `listen`, `accept`) para que distintos programas locales (CLI, scripts Python, FastAPI) lean y escriban registros en microsegundos sin tocar el disco.

### Camino 2: Consultas Avanzadas y Blindaje de Kernel en `VorDB`
* **Objetivo:** Ampliar `VorDB` para sustituir motores tradicionales en proyectos propios y endurecer la protección de memoria física.
* **Implementación:**
  * Añadir espacios de nombres/tablas (`db.table("usuarios")`), búsqueda por prefijo de clave y series temporales indexadas por `Instant`/`Moment`.
  * Incorporar `mlock()` y `madvise(..., MADV_DONTDUMP)` en `vorcore.hpp` para impedir que el kernel vuelque páginas cifradas a la memoria *swap* del disco o a volcados *core dump*.

### Camino 3: Pasarela Web y API en Tiempo Real con FastAPI
* **Objetivo:** Exponer la telemetría de la Raspberry Pi 5 y las operaciones de `VorDB` hacia clientes web o aplicaciones móviles.
* **Implementación:** Integrar `klib.so` dentro de un backend FastAPI con endpoints REST y *WebSockets* que transmitan snapshots cifrados o estados de la bipirámide en tiempo real.

### Camino 4: Transporte de Red (`klib/net`) y Visualizador en Navegador (`.wasm`)
* **Objetivo:** Conectar múltiples nodos por red y permitir ejecutar el entorno visual 3D directamente desde cualquier navegador remoto.
* **Implementación:**
  * Crear `klib/net/tunnel.hpp` para enviar bloques `VORDB001` por TCP/UDP entre nodos.
  * Compilar `visualizer3d.cpp` + `vorcore.hpp` a **WebAssembly (`.wasm`)** con Emscripten para renderizar la bipirámide y el cubo envolvente directamente en el dispositivo cliente al abrir la URL.

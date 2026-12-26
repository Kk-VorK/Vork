# AGENTS.md — klib

## Build y verificación
- `cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DCMAKE_EXPORT_COMPILE_COMMANDS=ON && cmake --build build -j$(nproc)` (C++23, GCC 14, `-O3 -march=native`: binarios ligados a la CPU que compila).
- CMake exige Eigen3 ≥ 3.4, Python 3.13 y pybind11 **incluso para trabajar solo en C++** (Eigen solo lo incluyen `include/klib/math/analysis.hpp` y `py/math.cpp`, propagado por `klib_headers`).
- `ctest --test-dir build --output-on-failure`; 7 suites: `./build/klib_tests vor|vordb|wal|vault|ipc|http|security|all` (~10 s; `ipc`/`http`/`security` lanzan binarios propios vía `tests/test_process.hpp`, sin servicios externos; directorios temporales vía `tests/test_temp.hpp`).
- Módulo nativo: `PYTHONPATH=build python3 -c "import klib"`. `compile_commands.json` es symlink a `build/compile_commands.json` y solo se genera con `-DCMAKE_EXPORT_COMPILE_COMMANDS=ON`.
- `install()` usa rutas absolutas (`/usr/local/bin`, `${Python3_SITEARCH}`, `${Python3_SITELIB}/klib_sdk`): `--prefix` no las reubica; usa `DESTDIR` para staging.

## Arquitectura real (fuentes de verdad)
- `include/klib/` es header-only. `klib_headers` (INTERFACE, `include/` + `Eigen3::Eigen`) alimenta los 6 targets: `klibd`, `k-cli`, `klib-redis`, `klib-http` (un `.cpp` cada uno en `src/`), `klib` (`py/{module,core,math,sys}.cpp`) y `klib_tests` (`tests/`).
- **Solo `klibd` posee el estado de las `VorDB`**. `k-cli`, `klib-redis` y `klib-http` son clientes `VorClient` sobre `/run/klibd/vortex.sock` (`KIPC0001`, cabecera 16 B, máx. 32 MiB); abrir `VorDB` en otro proceso no comparte datos. `klibd` persiste `.k` (`VORDB002`, atómico con `.tmp`+`fsync`+`rename`) y `.w` (WAL `VORWAL01`, `fdatasync`+FNV-1a, replay al arrancar, autoguardado cada 15 s).
- `klib-redis` traduce RESP2 a tablas `dbN` (TTL en clave auxiliar `__ttl__:<clave>`), con límites `*1024` args / 1 MiB bulk / 8 KiB línea, timeout 15 s, máx. 128 clientes y AUTH opcional vía `KLIB_REDIS_TOKEN` o `--token-file` (≥32 chars). `klib-http` sirve REST/JSON y el panel web: `/` y `/ui` muestran un shell mínimo de login sin auth, y el panel/JS (`/ui/app.js`) y `/v1/*` requieren Bearer (`KLIB_HTTP_TOKEN` o `--token-file`, ≥32 chars) o cookie `klib_session` emitida por `POST /ui/login`; CSP `script-src 'self'`, `X-Frame-Options: DENY`, `Cache-Control: no-store`, deadline de 15 s y máx. 128 clientes.
- `sdk/python/*.py` habla HTTP con `klib-http` (no IPC ni bindings nativos): `KlibClient` apunta a `http://127.0.0.1:8085`, `KlibStore` a `http://host.docker.internal:8085`. Se instala como paquete `klib_sdk` porque en Debian `SITEARCH == SITELIB` y un paquete `klib/` taparía `klib.so`.
- `klibd`: `--socket`, `--data-dir`, `--save-interval`, `--acl-file`; `systemd/klibd.service` fija `LimitMEMLOCK=infinity`; nombres de bóveda `[A-Za-z0-9_-]` ≤64 (`nombreBovedaValido`), tabla ≤64 y clave ≤256 (`nombreTablaValido`, `claveValida`).

## Trampas verificadas (docs vs código)
- `README.md` (v2.5.0, "sin dependencias externas"), `ROADMAP.md` (v2.1.0) y `CMakeLists.txt` (`VERSION 2.3.0`) no coinciden; mandan código y CMake. En `klibd.cpp` se lee `SO_PEERCRED`, pero `construirClaveInterna` ignora el UID: los archivos `.k/.w` no llevan prefijo de UID; el control de acceso se activa explícitamente con `--acl-file RUTA` (`uid = boveda:rw|ro[,...]` o `*`), y sin esa opción cualquier proceso con acceso al socket comparte namespaces.
- `src/main.cpp`, `src/helix.cpp`, `src/visualizer3d.cpp`, `src/vortex_view.cpp` y `include/klib/core/visor_*.hpp` **no están en CMake** (demos raylib; `vortex_view.cpp` incluye `klib/sys/vortex.hpp`, inexistente). Para la API vigente, usa `tests/` o `py/core.cpp`.
- En pybind11, `VorDB.put(clave, valor, puerto=PythonIn, tabla='default')` invierte el orden frente a C++ `VorDB::put(tabla, clave, valor)`.
- `ipc::BufferWriter::extraer()` está calificado `&&`: invocar `std::move(w).extraer()`.
- El "cifrado" de RAM/.k es XOR con clave de sesión + FNV-1a: ofuscación e integridad, no cifrado autenticado.
- `.gitignore` ignora `*.k`, `*.so` y `build/`: bóvedas y artefactos no aparecen en `git status`.

## Convención de pruebas
- `tests/runner.hpp`: `KLIB_TEST("suite/nombre")` registra casos; `CHECK` acumula fallos y `REQUIRE` aborta el caso; `argv[1]` filtra por prefijo. Si se añaden lectores en bucle sobre `VorDB`, pausar el hilo (p. ej. `sleep_for(1ms)`): un `shared_lock` continuo hambra a los escritores de `std::shared_mutex`.

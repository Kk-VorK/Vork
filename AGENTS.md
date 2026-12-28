# AGENTS.md — klib

## Build and verification
- `cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DCMAKE_EXPORT_COMPILE_COMMANDS=ON && cmake --build build -j$(nproc)` (C++23, GCC 14, `-O3 -march=native`: binaries are tied to the CPU that compiles them).
- CMake requires Eigen3 ≥ 3.4, Python 3.13 and pybind11 **even when working only in C++** (Eigen is included only by `include/klib/math/analysis.hpp` and `py/math.cpp`, propagated through `klib_headers`).
- `ctest --test-dir build --output-on-failure`; 10 suites: `./build/klib_tests vor|vordb|wal|vault|config|inspector|ipc|http|security|platform|all` (~13 s; `ipc`/`http`/`security` launch their own binaries via `tests/test_process.hpp`, with no external services; temporary directories via `tests/test_temp.hpp`).
- Native module: `PYTHONPATH=build python3 -c "import klib"`. `compile_commands.json` is a symlink to `build/compile_commands.json` and is only generated with `-DCMAKE_EXPORT_COMPILE_COMMANDS=ON`.
- `install()` uses absolute paths (`/usr/local/bin`, `${Python3_SITEARCH}`, `${Python3_SITELIB}/klib_sdk`): `--prefix` does not relocate them; use `DESTDIR` for staging.

## Actual architecture (source of truth)
- `include/klib/` is header-only. `klib_headers` (INTERFACE, `include/` + `Eigen3::Eigen`) feeds the 6 targets: `klibd`, `k-cli`, `klib-redis`, `klib-http` (one `.cpp` each in `src/`), `klib` (`py/{module,core,math,sys}.cpp`) and `klib_tests` (`tests/`). The platform layer lives in `include/klib/core/platform.hpp`.
- **Only `klibd` owns `VorDB` state.** `k-cli`, `klib-redis` and `klib-http` are `VorClient` clients over `/run/klibd/vortex.sock` (`KIPC0001`, 16 B header, max 32 MiB); opening `VorDB` in another process does not share data. `klibd` persists `.k` (`VORDB002`, atomic with `.tmp`+`fsync`+`rename`) and `.w` (WAL `VORWAL01`, `fdatasync`+FNV-1a, replay on startup, autosave every 15 s).
- `klib-redis` translates RESP2 to `dbN` tables (TTL in auxiliary key `__ttl__:<key>`), with limits `*1024` args / 1 MiB bulk / 8 KiB line, 15 s timeout, max 128 clients and optional AUTH via `KLIB_REDIS_TOKEN` or `--token-file` (≥32 chars). `klib-http` serves REST/JSON and the web panel: `/` and `/ui` show a minimal login shell without auth, while the panel/JS (`/ui/app.js`) and `/v1/*` require Bearer (`KLIB_HTTP_TOKEN` or `--token-file`, ≥32 chars) or the `klib_session` cookie issued by `POST /ui/login`; CSP `script-src 'self'`, `X-Frame-Options: DENY`, `Cache-Control: no-store`, 15 s deadline and max 128 clients. `/v1/stats` uses the English keys `page_size_bytes`, `mlock_locked_blocks`, `dump_excluded_blocks`, `mlock_degradations` and `active_vaults`.
- `sdk/python/*.py` speaks HTTP with `klib-http` (no IPC or native bindings): `KlibClient` points to `http://127.0.0.1:8085`, `KlibStore` to `http://host.docker.internal:8085`. It is installed as package `klib_sdk` because on Debian `SITEARCH == SITELIB` and a `klib/` package would shadow `klib.so`.
- `klibd`: `--socket`, `--data-dir`, `--save-interval`, `--acl-file`; `systemd/klibd.service` sets `LimitMEMLOCK=infinity`; vault names `[A-Za-z0-9_-]` ≤64 (`isValidVaultName`), table ≤64 (`isValidTableName`) and key ≤256 (`isValidKey`).
- `include/klib/fs/config.hpp` defines `VORCFG01` (`.x`) sealed configuration (`ConfigFile::seal`/`unseal`/`writeFile`/`readDocument`/`loadTextAuto`; 32-byte header, FNV-1a plaintext checksum, XOR stream, `0600` atomic write). `klibd --acl-file`, `klib-http --token-file` and `klib-redis --token-file` accept plain text or sealed `.x` via magic detection and fail closed on corrupt `.x`.
- `include/klib/fs/inspector.hpp` is the read-only cold inspector for `.k` (`VORDB001`/`VORDB002`) and `.w` (`VORWAL01`), exposed through `k-cli inspect <file> [--table T] [--key K] [--json]` and `klib.fs::Inspector`; `k-cli config compile <in> [-o <out.x>] [--kind generic|acl|token]` and `k-cli config show <file.x>` manage `.x` artifacts.
- On-disk and wire compatibility is preserved: magic `VORDB001`, `VORDB002`, `VORWAL01`, `KIPC`/`KIPC0001`, `HEADER_SIZE = 16`, `PROTOCOL_VERSION = 0x01`, binary layouts, `WalOp` values and `OpCode` byte values (`LAST_N = 0x18`, `PURGE_TTL = 0x19`, `TELEMETRY = 0x31`).

## Verified gotchas (docs vs code)
- `README.md`, `ROADMAP.md`, `CMakeLists.txt`, `src/http.cpp` (`/v1/health`) and project version now agree on `2.6.0`; if they ever diverge, code and CMake are authoritative.
- In `klibd.cpp`, `SO_PEERCRED` is read, but `buildInternalKey` ignores the UID: `.k`/`.w` files do not carry a UID prefix. Access control is explicitly enabled with `--acl-file PATH` (`uid = vault:rw|ro[,...]` or `*`); without that option any process with access to the socket shares namespaces.
- `src/main.cpp`, `src/helix.cpp`, `src/visualizer3d.cpp`, `src/vortex_view.cpp` and the viewer headers (`include/klib/core/viewer_bipyramid.hpp`, `include/klib/core/viewer_board.hpp`) are **not in CMake** (raylib demos; `vortex_view.cpp` includes non-existent `klib/sys/vortex.hpp`). For the current API, use `tests/` or `py/core.cpp`.
- In pybind11, `VorDB.put(key, value, port=PythonIn, table='default')` reverses the order compared with C++ `VorDB::put(table, key, value)`.
- `ipc::BufferWriter::extract()` is `&&`-qualified: invoke `std::move(w).extract()`. The same pattern applies to `BufferReader::readCell` / `BufferWriter::writeCell`.
- RAM/`.k` "encryption" is XOR with a session key + FNV-1a: obfuscation and integrity, not authenticated encryption.
- `.gitignore` ignores `*.k`, `*.so` and `build/`: vaults and artifacts do not appear in `git status`.

## Testing convention
- `tests/runner.hpp`: `KLIB_TEST("suite/name")` registers cases; `CHECK` accumulates failures and `REQUIRE` aborts the case; `argv[1]` filters by prefix. If adding loop readers over `VorDB`, pause the thread (e.g. `sleep_for(1ms)`): a continuous `shared_lock` starves `std::shared_mutex` writers.

# Roadmap — klib (C++23 Core, VorDB and `klibd` Daemon)

> **Three-Layer Cellular Architecture:**
> * **Layer 1 — Nucleus / DNA (`core/`, `math/`, `sys/`, `db/`, `fs/`):** Processing validated at Customs, XOR obfuscation in RAM, POSIX memory locking (`mlock` / `MADV_DONTDUMP`), ordered tables and WAL durability (`.w`).
> * **Layer 2 — Nuclear Membrane (`ipc/`, `klibd`, `k-cli`):** Binary IPC pore (`KIPC0001`) over a *Unix Domain Socket* with `0660` permissions (namespace shared by the socket group) and optional granular per-`UID` control via `--acl-file` and `SO_PEERCRED`; BusyBox-style console management (`k-*`).
> * **Layer 3 — Plasma Membrane (`klib-redis`, `klib-http`, `sdk/python/`, `pybind11` bindings):** Adapters to standard external protocols (`RESP/Redis`, `HTTP/REST`), hardened web panel, `klib_sdk` Python SDK and native `klib.so` module.

---

## Completed Milestones

### `v1.0.0` — Foundational Core and v1 Vault
- **`VorCore` Core:** Triangular bipyramid geometry, 3×3 telemetry and physical RAM wiping (`Nuller`).
- **Mathematics and System:** Three-dimensional `R3` space, spacetime and hardware telemetry (`Moment`).
- **Initial Persistence:** `VorDB` v1 engine and `KFileVault` binary storage (`VORDB001`).

### `v1.1.0` — C++23 Migration, Multi-Table and Timeline Axis
- **C++23 Standard:** Complete modernization of the library and Python bindings (`pybind11`).
- **Multi-Table `VorDB` (`VORDB002`):** Per-table namespaces, sortable Big-Endian composite keys (`VorKey`), prefix queries (`scanPrefix`), range queries (`scanRange`) and last records (`lastN`).
- **Nodal Chronological Axis (`core/time.hpp`):** Doubly linked list of nanoseconds (`Timeline`) separate from system clocks (`sys/instant.hpp`).

### `v1.2.0` — Physical RAM Hardening, Concurrency and TTL
- **POSIX Memory Shield (`core/memguard.hpp`):** Dynamic alignment to the kernel's real page size (16 KB on Raspberry Pi 5 ARM64), core dump exclusion (`MADV_DONTDUMP`) and physical memory locking (`mlock`) with graceful degradation.
- **Multithreaded Concurrency:** Reader/writer synchronization (`std::shared_mutex`) in `VorDB` and GIL release (`py::gil_scoped_release`) in Python.
- **Chronological Purge (TTL):** $O(K)$ cleanup of expired records (`purgeBefore`).

### `v2.0.0` — `klibd` Resident Daemon and `KIPC0001` IPC Protocol
- **Binary Protocol (`ipc/protocol.hpp`):** Fixed 16-byte header, strict vault/key name validation and typed `VorCell` serialization, with a maximum 32 MiB payload.
- **Multi-Vault Daemon (`src/klibd.cpp`):** Listens on a *Unix Domain Socket* (`/run/klibd/vortex.sock`, `0660` permissions), client credentials via `SO_PEERCRED`, selective autosave and atomic shutdown on `SIGTERM`/`SIGINT`.
- **Proxy Client (`ipc/client.hpp` / `klib.VorClient`):** Interface identical to `VorDB` over a *socket* with automatic reconnection.

### `v2.1.0` — WAL Durability (`.w`), Secondary Indexes, `k-*` CLI and `systemd` Deployment
- **Write-Ahead Log (`db/wal.hpp`):** Append-only binary journal (`VORWAL01`, `.w` extension) with 64-bit FNV-1a signature and `fdatasync()`, guaranteeing automatic recovery after power loss (`SIGKILL`).
- **Secondary Indexes (`db/index.hpp`):** $O(1)$ reverse lookup by cell content (`VorIndex`).
- **BusyBox-Style CLI (`src/k_cli.cpp`):** Single `k-cli` binary with direct symbolic links (`k-ping`, `k-stats`, `k-put`, `k-get`, `k-del`, `k-scan`, `k-last`, `k-tables`, `k-keys`, `k-save`).
- **Production Deployment (`systemd/klibd.service`):** Active service on Raspberry Pi 5 (`Kk`) with `LimitMEMLOCK=infinity` and `klib` group access.

### `v2.2.0` — RESP / Redis Bridge (`klib-redis`)
- **RESP2 Translator (`src/redis.cpp`):** Listens on `127.0.0.1:6379` (configurable with `--host`/`--port`/`--socket`/`--vault`) and maps Redis commands (`PING`, `ECHO`, `GET`, `SET`, `DEL`, `EXISTS`, `EXPIRE`, `KEYS`, `DBSIZE`, `SELECT`, `SAVE`/`BGSAVE`, `INFO`) to `dbN` tables (`db0`–`db63`) through `VorClient`.
- **Redis TTL:** Auxiliary keys `__ttl__:<key>` with expiration support.

### `v2.3.0` — Local HTTP / REST Bridge (`klib-http`)
- **REST/JSON Interface:** `klib-http` binary (`src/http.cpp`) on `127.0.0.1:8085`, constant-time `Bearer` authentication and `systemd` hardening.
- **Base Endpoints:** `/v1/health`, `/v1/stats`, `/v1/save`, `/v1/tables`, `/v1/kv/...` and `/v1/hardware`.

### `v2.4.0` — Geometric/Hardware Types and Embedded UI
- **Native JSON Types:** Spatial vectors `klib::R3` (`[x,y,z]`), `klib::Moment` snapshots (`GET /v1/hardware`) and `bytes` blobs (`0x...`).
- **Self-Contained Web Panel:** Served by `klib-http` for observability and multi-table exploration.

### `v2.5.0` — Layer 3 Completed, Python SDK, Bindings, CTest and Hardening
- **Python SDK (`sdk/python/klib_client.py`, `klib_store.py`):** HTTP client and high-level layer with no external dependencies, with exact binary serialization of raw date/time fields in `Moment`; installed as package `klib_sdk`.
- **Native `pybind11` Bindings:** `klib.so` module (`py/module.cpp`, `core.cpp`, `math.cpp`, `sys.cpp`) with GIL release in `VorDB` operations.
- **CTest Suite:** Unit (`vor`, `vordb`, `wal`, `vault`, `platform`), integration (`ipc`, `http`) and security (`security`) tests, runnable with `ctest --test-dir build --output-on-failure` (8 suites total).
- **IPC/HTTP/Redis Hardening:**
  * `klibd`: optional granular per-UID ACL (`--acl-file`, format `UID = vault:rw|ro`, using `SO_PEERCRED`), no UID prefixes in `.k`/`.w` files, 15 s timeouts, 128-client limit and orderly shutdown.
  * `klib-http`: minimal login shell on `/` and `/ui` without leaking routes or version, panel and `/v1/*` protected by `Bearer`/session cookie, CSP and hardening headers, query limits (`limit=100` default, maximum `1000`), 15 s deadline, 1 MiB body and 64 KiB headers.
  * `klib-redis`: optional authentication (`AUTH`, `--token-file`, `KLIB_REDIS_TOKEN` with minimum 32 characters), RESP limits (1024 args, 1 MiB bulk, 8 KiB line), 15 s timeouts, maximum 128 clients and listings capped at 1000 elements.
- **Version Unification:** `2.5.0` aligned across `CMakeLists.txt`, `src/http.cpp`, `README.md` and `ROADMAP.md`.

### `v2.5.1` — English API Migration and Documentation Update *(Current)*
- **Complete Source Translation:** Identifiers, comments, logs, tests, Python bindings, SDK and documentation migrated from Spanish to English, preserving on-disk and network compatibility (`VORDB001`, `VORDB002`, `VORWAL01`, `KIPC0001`, `HEADER_SIZE = 16`, protocol byte values).
- **English Public Names:** `VorData`, `VorCompatible`, `VorTraits`, `VorCell`, `Timeline`/`TimeNode`, `MemoryTelemetry`, `MemoryLockStatus`, `VaultManager`, `packDB`/`unpackDB`, WAL `replay`/`truncate`, `isValidVaultName`/`isValidTableName`/`isValidKey`, `BufferWriter::writeCell`/`extract`, and `OpCode` identifiers `LAST_N`/`PURGE_TTL`/`TELEMETRY` (same byte values).
- **English Telemetry and SDK:** `/v1/stats` JSON keys and Python SDK dataclasses now use `page_size_bytes`, `mlock_locked_blocks`, `dump_excluded_blocks`, `mlock_degradations` and `active_vaults`.
- **Documentation and Versioning:** `CMakeLists.txt`, `src/http.cpp` (`/v1/health`), `README.md` and `ROADMAP.md` aligned to `2.5.1`; documentation reflects the 8 CTest suites including `platform`.

---

## Upcoming Stages

### `v2.6.0` — Cold Inspection and Sealed Binary Configuration (`.x`)
- **`k-inspect` (`k-cli` subcommand / lightweight TUI viewer):** Read-only cold inspection of `.k` (`VORDB002`) and `.w` (`VORWAL01`) files without starting or interfering with `klibd`; FNV-1a checksum verification, per-table metrics and safe content export.
- **Binary `.x` Format (`VORCFG01`):** Reuses `VorData` and FNV-1a to replace plain-text configuration and ACLs with sealed, integrity-protected artifacts.
- **`k-cli config` Management (`compile` / `show`):** Administration of `.x` artifacts (compilation from source and display/validation of sealed content).

### `v2.7.0` — Overlay Vaults
- **Layered Views:** Evolution of `--acl-file` / `.x` configuration to mount layered vaults (`base:ro` + `upper:rw`, *union mount* style).
- **Isolation for Untrusted Processes/AI Agents:** Read base vaults without modifying them and write to an independent upper layer with tombstone support for logical deletions.
- **Controlled Promotion (`MERGE_OVERLAY`):** Administrative command to validate and promote changes from the upper layer into the base vault.

### `v3.0.0+` — Distributed Exterior
- **Encrypted Inter-Node Transport (`klib/net`) and Clustering:** Replication and transmission of encrypted `VORDB002` binary blocks between nodes, with native TLS or encrypted tunnels for secure remote exposure.
- **Translators (Multi-Language SDKs):** Layer 3 expansion to `TypeScript/JS`, `Rust` and `Go` over `klib-http`.
- **Advanced Operations and Backups:** Verified rotation/export of `.k` vaults and per-endpoint latency metrics.

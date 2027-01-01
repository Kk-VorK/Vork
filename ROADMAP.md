# Roadmap — Vork (C++23 Core, VorDB and `vorkd` Daemon)

> **Three-Layer Cellular Architecture:**
> * **Layer 1 — Nucleus / DNA (`core/`, `math/`, `sys/`, `db/`, `fs/`):** Processing validated at Customs, XOR obfuscation in RAM, POSIX memory locking (`mlock` / `MADV_DONTDUMP`), ordered tables and WAL durability (`.w`).
> * **Layer 2 — Nuclear Membrane (`ipc/`, `vorkd`, `vork-cli`):** Binary IPC pore (`KIPC0002` `3×3-bit` `[Domain|Verb|Mode]` routing with `KIPC0001` ingress compatibility) over a *Unix Domain Socket* with `0660` permissions (namespace shared by the socket group) and optional granular per-`UID` control via `--acl-file` and `SO_PEERCRED`; BusyBox-style console management (`k-*`).
> * **Layer 3 — Plasma Membrane (`vork-redis`, `vork-http`, `sdk/python/`, `sdk/typescript/`, `sdk/go/`, `sdk/rust/`, `pybind11` bindings):** Adapters to standard external protocols (`RESP/Redis`, `HTTP/REST`), hardened web panel, `vork_sdk` SDKs for Python, TypeScript/JS, Go and Rust, and native `vork.so` module.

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

### `v2.0.0` — `vorkd` Resident Daemon and `KIPC0001` IPC Protocol
- **Binary Protocol (`ipc/protocol.hpp`):** Fixed 16-byte header, strict vault/key name validation and typed `VorCell` serialization, with a maximum 32 MiB payload.
- **Multi-Vault Daemon (`src/vorkd.cpp`):** Listens on a *Unix Domain Socket* (`/run/vorkd/vortex.sock`, `0660` permissions), client credentials via `SO_PEERCRED`, selective autosave and atomic shutdown on `SIGTERM`/`SIGINT`.
- **Proxy Client (`ipc/client.hpp` / `vork::VorClient`):** Interface identical to `VorDB` over a *socket* with automatic reconnection.

### `v2.1.0` — WAL Durability (`.w`), Secondary Indexes, `k-*` CLI and `systemd` Deployment
- **Write-Ahead Log (`db/wal.hpp`):** Append-only binary journal (`VORWAL01`, `.w` extension) with 64-bit FNV-1a signature and `fdatasync()`, guaranteeing automatic recovery after power loss (`SIGKILL`).
- **Secondary Indexes (`db/index.hpp`):** $O(1)$ reverse lookup by cell content (`VorIndex`).
- **BusyBox-Style CLI (`src/vork_cli.cpp`):** Single `vork-cli` binary with direct symbolic links (`k-ping`, `k-stats`, `k-put`, `k-get`, `k-del`, `k-scan`, `k-last`, `k-tables`, `k-keys`, `k-save`).
- **Production Deployment (`systemd/vorkd.service`):** Active service on Raspberry Pi 5 (`Kk`) with `LimitMEMLOCK=infinity` and `vork` group access.

### `v2.2.0` — RESP / Redis Bridge (`vork-redis`)
- **RESP2 Translator (`src/redis.cpp`):** Listens on `127.0.0.1:6379` (configurable with `--host`/`--port`/`--socket`/`--vault`) and maps Redis commands (`PING`, `ECHO`, `GET`, `SET`, `DEL`, `EXISTS`, `EXPIRE`, `KEYS`, `DBSIZE`, `SELECT`, `SAVE`/`BGSAVE`, `INFO`) to `dbN` tables (`db0`–`db63`) through `VorClient`.
- **Redis TTL:** Auxiliary keys `__ttl__:<key>` with expiration support.

### `v2.3.0` — Local HTTP / REST Bridge (`vork-http`)
- **REST/JSON Interface:** `vork-http` binary (`src/http.cpp`) on `127.0.0.1:8085`, constant-time `Bearer` authentication and `systemd` hardening.
- **Base Endpoints:** `/v1/health`, `/v1/stats`, `/v1/save`, `/v1/tables`, `/v1/kv/...` and `/v1/hardware`.

### `v2.4.0` — Geometric/Hardware Types and Embedded UI
- **Native JSON Types:** Spatial vectors `vork::R3` (`[x,y,z]`), `vork::Moment` snapshots (`GET /v1/hardware`) and `bytes` blobs (`0x...`).
- **Self-Contained Web Panel:** Served by `vork-http` for observability and multi-table exploration.

### `v2.5.0` — Layer 3 Completed, Python SDK, Bindings, CTest and Hardening
- **Python SDK (`sdk/python/vork_client.py`, `vork_store.py`):** HTTP client and high-level layer with no external dependencies, with exact binary serialization of raw date/time fields in `Moment`; installed as package `vork_sdk`.
- **Native `pybind11` Bindings:** `vork.so` module (`py/module.cpp`, `core.cpp`, `math.cpp`, `sys.cpp`) with GIL release in `VorDB` operations.
- **CTest Suite:** Unit (`vor`, `vordb`, `wal`, `vault`, `platform`), integration (`ipc`, `http`) and security (`security`) tests, runnable with `ctest --test-dir build --output-on-failure` (8 suites at v2.5.0; extended to 10 at v2.6.0, 11 at v2.7.0, 12 at v2.8.0 and 13 at v2.9.0).
- **IPC/HTTP/Redis Hardening:**
  * `vorkd`: optional granular per-UID ACL (`--acl-file`, format `UID = vault:rw|ro`, using `SO_PEERCRED`), no UID prefixes in `.k`/`.w` files, 15 s timeouts, 128-client limit and orderly shutdown.
  * `vork-http`: minimal login shell on `/` and `/ui` without leaking routes or version, panel and `/v1/*` protected by `Bearer`/session cookie, CSP and hardening headers, query limits (`limit=100` default, maximum `1000`), 15 s deadline, 1 MiB body and 64 KiB headers.
  * `vork-redis`: optional authentication (`AUTH`, `--token-file`, `VORK_REDIS_TOKEN` with minimum 32 characters), RESP limits (1024 args, 1 MiB bulk, 8 KiB line), 15 s timeouts, maximum 128 clients and listings capped at 1000 elements.
- **Version Unification:** `2.5.0` aligned across `CMakeLists.txt`, `src/http.cpp`, `README.md` and `ROADMAP.md`.

### `v2.5.1` — English API Migration and Documentation Update
- **Complete Source Translation:** Identifiers, comments, logs, tests, Python bindings, SDK and documentation migrated from Spanish to English, preserving on-disk and network compatibility (`VORDB001`, `VORDB002`, `VORWAL01`, `KIPC0001`, `HEADER_SIZE = 16`, protocol byte values).
- **English Public Names:** `VorData`, `VorCompatible`, `VorTraits`, `VorCell`, `Timeline`/`TimeNode`, `MemoryTelemetry`, `MemoryLockStatus`, `VaultManager`, `packDB`/`unpackDB`, WAL `replay`/`truncate`, `isValidVaultName`/`isValidTableName`/`isValidKey`, `BufferWriter::writeCell`/`extract`, and `OpCode` identifiers `LAST_N`/`PURGE_TTL`/`TELEMETRY` (same byte values).
- **English Telemetry and SDK:** `/v1/stats` JSON keys and Python SDK dataclasses now use `page_size_bytes`, `mlock_locked_blocks`, `dump_excluded_blocks`, `mlock_degradations` and `active_vaults`.
- **Documentation and Versioning:** `CMakeLists.txt`, `src/http.cpp` (`/v1/health`), `README.md` and `ROADMAP.md` aligned to `2.5.1`; documentation reflects the 8 CTest suites including `platform`.

### `v2.6.0` — Cold Inspection and Sealed Binary Configuration (`.x`)
- **Read-Only Cold Inspector (`include/vork/fs/inspector.hpp`):** Parses `.k` (`VORDB001`/`VORDB002`) and `.w` (`VORWAL01`) files without opening `vorkd` or modifying the file; verifies header, FNV-1a payload/frame checksums, structural schema, record counts, trailing bytes/truncation, per-table metrics, WAL operation counts and tables.
- **`vork-cli inspect`:** BusyBox-compatible `k-inspect <file.k|file.w> [--table TABLE] [--key KEY] [--json]` with human-readable or JSON output and exit code `0` only for healthy files (`1` for corruption, truncation or unknown format).
- **Sealed `.x` Format (`VORCFG01`, `include/vork/fs/config.hpp`):** 32-byte header (`VORCFG01` magic, version, flags, payload length, 64-bit seed, FNV-1a plaintext checksum) with XOR-stream sealing routed through `VorData` validation; written atomically with `0600` permissions and fails closed on corruption, invalid flags/version or malformed payload.
- **`vork-cli config` Management:** `k-config compile <in.txt> [-o <out.x>] [--kind generic|acl|token]` and `k-config show <file.x>` for validated display of sealed content.
- **Sealed ACL and Token Files in Bridges/Daemon:** `vorkd --acl-file`, `vork-http --token-file` and `vork-redis --token-file` accept either plain-text files or sealed `.x` artifacts via magic auto-detection; a corrupted sealed file aborts startup instead of falling back.
- **CTest Suite Expanded to 10 Suites:** Added `config` and `inspector` suites (unit, CLI and BusyBox invocations), extended `ipc` integration tests with cold inspection, and `security` tests for sealed ACL/token files and fail-closed startup.

### `v2.7.0` — Overlay Vaults
- **Layered Views (`OverlayDB`, `include/vork/db/overlay.hpp`):** Composes a read-only `base` `VorDB` with a writable `upper` `VorDB`; reads resolve `upper` active record → `upper` key tombstone (not found, no fallback) → `base` active record. Tables/keys support `Merged`, `Detached` and `Deleted` states, and scans/keys/size/lastN merge visible entries deterministically.
- **Upper-Only Mutations and Isolation:** `Put`, `Erase`, `DropTable`, `CreateTable`, `Clear` and purge operations write strictly to `upper`; base keys/tables remain untouched and deletions record key/table tombstones. Base `.k` is loaded read-only (optional base `.w` is replayed in memory only) and never saved; base/upper names are reserved while mounted.
- **On-Disk Compatibility (`VORDB003`, `VORWAL01`):** Plain vaults keep emitting `VORDB002`. Overlay snapshots with tombstones or non-`Merged` table modes use `VORDB003` (24-byte header, same checksum/XOR envelope, per-table mode/record/tombstone sections). `VORWAL01` keeps `PUT`/`ERASE`/`DROP_TABLE`/`CLEAR` byte values and appends `TOMBSTONE_KEY` (`0x05`), `TOMBSTONE_TABLE` (`0x06`), `CREATE_TABLE` (`0x07`) and `CLEAR_OVERLAY` (`0x08`). Cold inspector understands `VORDB003` and the new WAL operations.
- **Daemon, IPC, CLI and HTTP:** `vorkd --overlay <view>:<upper>:<base>` (or `<upper>:<base>`) mounts overlays at startup. `KIPC0001` gains `MOUNT_OVERLAY` (`0x32`), `UNMOUNT_OVERLAY` (`0x33`), `MERGE_OVERLAY` (`0x34`) and `OVERLAY_STATUS` (`0x35`) with matching `VorClient` methods. `vork-cli overlay mount|status|unmount|merge` and authenticated `/v1/overlay/{view}` (`POST`/`GET`/`DELETE`) plus `/v1/overlay/{view}/merge` (`POST`) expose administration.
- **Controlled Promotion (`MERGE_OVERLAY`):** Materializes a clean standalone `VorDB` (no tombstones/table modes, timestamps preserved, output `VORDB002`) under the per-vault lock. Default/empty or `upper` target atomically writes `<upper>.k`, truncates `<upper>.w` and detaches the view; `base` target promotes atomically into `<base>.k`, clears upper and keeps the overlay mounted; any other unused name writes a standalone snapshot without disturbing the mount.
- **CTest Suite Expanded to 11 Suites:** Added `overlay` covering layered reads/shadowing, key/table tombstones, clear/detach semantics, `VORDB003`/WAL roundtrips, daemon persistence across restart, base read-only verification, all merge targets, IPC/`VorClient`, CLI and HTTP routes.

### `v2.8.0` — Container Deployment, Zero-Copy Ingestion and Migration Tools
- **Zero-Copy Binary Ingestion (`VorData::ingestBinary`):** Added `std::span<const uint8_t>` ingestion and a span-based FNV-1a checksum overload; binary payloads are written directly into the reusable encrypted buffer without an intermediate `std::vector` copy. `VorDB` schema loading and Python bindings ingest borrowed byte ranges directly, eliminating GCC 14 `-Wfree-nonheap-object` warnings and reducing allocations.
- **Container & Cloud-Native Deployment (`deploy/`):** Multi-stage `deploy/docker/Dockerfile` producing a lean non-root OCI image compatible with `linux/amd64` and `linux/arm64` (native tuning disabled), with `/var/lib/vorkd` and `/run/vorkd` volumes and an authenticated native `HEALTHCHECK` against `/v1/health`. `deploy/docker/docker-compose.yml` orchestrates `vorkd`, `vork-http` and `vork-redis` on an internal network with persistent volumes and optional sealed `.x` config mounts (`acl.x`, `http.token.x`, `redis.token.x`). `deploy/k8s/statefulset.yaml` provides a single-replica StatefulSet with PVC, Service, non-root/read-only security contexts and liveness/readiness probes.
- **Data Migration Tool (`sdk/python/vork_migrate.py`):** Standalone zero-dependency tool using `vork_sdk`/HTTP for JSON and NDJSON vault snapshot export/import with typed value encoding and pagination, plus a minimal stdlib RESP2 client (`SCAN`/`TYPE`/`GET`/`PTTL`) to import live Redis string keys into a vork vault/table with `__ttl__:<key>` TTL preservation. Integrated into installed package `vork_sdk`.
- **CTest Suite Expanded to 12 Suites:** Added `vork_migrate` integration tests covering JSON/NDJSON round-trips through `vorkd` + `vork-http` and mock RESP2 server import with TTL and binary values.

### `v2.9.0` — `KIPC0002` 3×3-Bit Binary Routing Protocol
- **9-bit Orthogonal `RouteCode` (`include/vork/ipc/protocol.hpp`):** `uint16_t` packs `[Domain|Verb|Mode]` into bits `[8:0]` (each 3 bits: `System/KV/Table/TTL/Batch/Overlay/Config/Admin`, `Read/Write/Delete/List/Scan/Merge/Stats/Control`, `Auto/Int64/Double/Bool/String/R3/Moment/Bytes`); upper 7 bits reserved for protocol flags. Constexpr helpers (`encodeRoute`, `decodeRoute`, `isMutatingVerb`, `RouteCode::fromOpCode`, `RouteCode::toOpCode`, `RouteCode::isWrite`) and a 256-entry / 512-byte constexpr `LEGACY_OPCODE_ROUTES` lookup table translate every `KIPC0001` opcode to the same route.
- **`KIPC0002` 16-byte Header and `KIPC0001` Compatibility:** version `0x02` packs the 16-bit route at header bytes `5..6` while preserving `payload_len` at offset `8` and `sequence_id` at offset `12`; `KIPC0001` (`version = 0x01`) is accepted at ingress via the lookup table and receives v1-shaped responses, while v2 clients receive response status routes in the reserved `Admin/Control` subspace.
- **$O(1)$ Dispatch Matrix and Bitmask ACL (`src/vorkd.cpp`):** replaced the monolithic opcode switch with an `8×8` `dispatch_table[domain][verb]` handler matrix (mode-parameterized handlers for KV read/scan variants); `VaultAcl::Permission` is now a read/write bitmask checked through `RouteCode::isWrite()` (`Write`/`Delete`/`Merge`). `VorClient` and `vork-cli` resolve CLI commands directly to `RouteCode` before touching the Unix socket.
- **CTest Suite Expanded to 13 Suites:** Added `routing` (`tests/test_routing.cpp`) covering all 3×3 bit round-trips, `KIPC0002` wire frames, legacy `KIPC0001` translation and responses, dispatch coverage for every mapped operation and bitmask ACL enforcement for read-only vaults.

---

### `v2.10.0` — Vork Rebrand, MIT License and Cross-Platform CI
- **Vork Rebrand:** Project identity, C++ namespace (`vork`), headers (`include/vork/`), binaries (`vorkd`, `vork-cli`, `vork-http`, `vork-redis`), test targets (`vork_tests`, 13 `vork_*` suites), native module (`vork.so`) and Python SDK (`vork_sdk`) are renamed from `klib` to **Vork** while preserving binary wire/on-disk compatibility (`PONG_KLIBD_V2`, `KIPC*`, `VORDB*`, `VORWAL01`, `VORCFG01`, `klib.snapshot/v1`).
- **Legacy Compatibility:** The deprecated `klib_sdk` Python package re-exports `vork_sdk` with legacy `Klib*` aliases and emits a `DeprecationWarning`; the installer creates all `k-*` BusyBox aliases plus the `k-cli` symlink pointing at `vork-cli`; `VORK_*` environment variables are primary with `KLIB_*` fallbacks; `vork_session` and `x-vork-vault` accept `klib_session` and `x-klib-vault` as fallbacks.
- **MIT License and Policies:** Adopted the MIT License ("Vork Contributors") and added `CONTRIBUTING.md` and `SECURITY.md`.
- **Deployment Assets:** systemd units (`systemd/vorkd.service`, `systemd/vork-http.service`, `systemd/vork-redis.service`), Docker entrypoint/healthcheck scripts, the multi-stage image, Docker Compose stack and Kubernetes StatefulSet manifest are rebranded to Vork (`vork`/`vorkd` user/group, `/var/lib/vorkd`, `/run/vorkd`, `/etc/vorkd`).
- **Cross-Platform CI:** Added a GitHub Actions workflow building and testing Linux (GCC), macOS (AppleClang) and Windows (MSVC) with native tuning disabled.

---

### `v3.0.0` — Encrypted Transport, Clustering and Anti-Entropy Resilience
- **Encrypted Inter-Node Transport (`vork::net`):** TCP `NodeListener`/`NodeConnector` with mutually authenticated `X25519` + pre-shared-key handshake, HKDF-SHA256 directional keys, `ChaCha20-Poly1305` encrypted frames authenticated over the full 16-byte header, and sequence replay protection.
- **Encrypted Cluster Layer (`vork::cluster`):** HELLO/GOSSIP SWIM-style membership with suspect/dead liveness, deterministic LWW replication over hybrid logical clocks, encrypted ACK frames and optional `VORK_CLUSTER_WRITE_QUORUM=async|majority|quorum` writes with configurable ACK timeout.
- **Anti-Entropy Recovery:** Compact key/version digest exchange on peer reconnect (`SUSPECT`/`DEAD` → `ALIVE`), periodically (`VORK_CLUSTER_SYNC_INTERVAL_MS`) and on demand (`vork-cli cluster sync`, authenticated `POST /v1/cluster/sync`); missed PUT/UPDATE/DEL mutations synchronize bidirectionally and tombstones are retained for a cleanup TTL so stale partitions cannot resurrect deleted keys.
- **Diagnostics:** `CLUSTER_STATUS`, `vork-cli cluster status` and authenticated `GET /v1/cluster/status` expose `mutations_sent`, `mutations_received`, `conflicts_resolved`, `anti_entropy_syncs`, `replication_lag_ms`, `tracked_keys`, `write_mode` and `ack_timeout_ms`.
- **Tests:** CTest suite expanded to 15 suites (adding `vork_net` and `vork_cluster`) with real partition/reconnection convergence, tombstone non-resurrection and quorum success/rejection coverage.

---

### `v3.1.0` — Zero-Dependency Multi-Language SDKs
- **TypeScript/JavaScript SDK (`sdk/typescript/`):** Node.js 18+ ESM client and store with zero dependencies, no build step, TypeScript declarations (`src/index.d.ts`), `fetch`-based HTTP transport and `node:test` unit/integration tests.
- **Go SDK (`sdk/go/`):** Standard-library-only module (`git.casa.kk/Cpp/klib/sdk/go`) with `NewClient`/`NewStore`, functional options and PascalCase methods (`Put`, `Get`, `ScanPrefix`, `LastN`, `PurgeBefore`, `ClusterStatus`, `ClusterSync`, `MountOverlay`, `MergeOverlay`, ...).
- **Rust SDK (`sdk/rust/`):** `std`-only crate (`vork-sdk`) with a built-in JSON parser/serializer, plain HTTP/1.1 client over `TcpStream` (TLS out of scope), `VorkClient`/`VorkStore` and snake_case API.
- **Python SDK Parity and v3.0 Surface:** Python `VorkClient` gains `cluster_status`, `cluster_sync`, `overlay_status`, `mount_overlay`, `unmount_overlay` and `merge_overlay` plus typed `ClusterPeer`, `ClusterStatus`, `OverlayStatus` and `OverlayMergeResult`; error messages include JSON `detail` from `vork-http`. All SDKs share the typed value model, table/KV operations, prefix/range/last queries, purge/delete, row queries and TTL cache with in-RAM fallback, and all normalise cache entries through a timestamped envelope so TTL checks use server-side vork timestamps.
- **Tests, CI and Packaging:** Added `vork_sdks` CTest (`tests/test_sdks.py`) launching cluster-enabled `vorkd` + `vork-http`, exercising the Python SDK and running Node, Go and Rust suites when toolchains are available (`VORK_SDK_REQUIRE_ALL=1` to enforce). SDK sources install under `${CMAKE_INSTALL_DATADIR}/vork/sdk`; CI provisions Node, Go and Rust on Linux and requires all SDK toolchains. Unified version `3.1.0` across CMake, `/v1/health`, documentation, deployment manifests and SDK packages.

### `v3.2.0` — Verified Backups, Key Rotation and Latency Metrics
- **Verified `.k` Backups:** `include/vork/storage/backup.hpp` and `src/storage/backup.cpp` implement atomic backup creation with an adjacent `VORKBKP1` JSON manifest (SHA-256, size, format/inner format, encryption flag, UTC timestamp, table/key/tombstone counts and master-key fingerprint) plus online and offline verification that rejects magic/header/checksum/truncation/corruption/wrong-key failures without modifying active vaults. Exposed through `VAULT_BACKUP`/`VAULT_BACKUP_VERIFY`, `vork-cli backup create|verify`, `POST /v1/admin/backup`, `POST /v1/admin/backup/verify` and SDK `backup`/`backup_verify`.
- **Master-Key Envelope and Hot Rekey:** `VORDB004` seals standalone `.k` payloads with HKDF-SHA256 (`vork-vault-key-v1`) and ChaCha20-Poly1305 using a 16-byte random salt and 12-byte nonce, with the 44-byte header as AAD. `vorkd --master-key-file` / `VORK_MASTER_KEY` enables envelope mode; `VAULT_REKEY`, `vork-cli vault rekey` and authenticated `POST /v1/admin/rekey` serialize mutations, create an optional safety backup, write a temporary sibling vault, verify it with the new key, atomically rename it, compact the WAL and switch the active vault key; old keys are rejected on reload.
- **Latency Metrics:** `include/vork/core/metrics.hpp` and `src/core/metrics.cpp` provide a low-contention fixed atomic reservoir per IPC operation (`PUT`, `GET`, `DEL`, `SCAN`, `CLUSTER_*`, `OVERLAY_*`, ...) and per HTTP route (`/v1/kv/*`, `/v1/cluster/*`, `/v1/overlay/*`, `/v1/admin/*`, ...) with total requests, errors, mean, p50, p95, p99 and max in microseconds. Exposed via `METRICS`/`vork-cli stats --latency`, `GET /v1/metrics` JSON, `?format=prometheus`, and SDK `metrics`.
- **Remote Visualizer:** `include/vork/core/visualize.hpp` and the `k-visualize` / `vork-cli visualize` alias poll HTTP nodes or the IPC daemon for telemetry, cluster topology (`ALIVE`/`SUSPECT`/`DEAD`), replication flow and latency percentiles; with `VORK_ENABLE_MATH` + raylib it renders a lightweight graphical window, otherwise it compiles with no graphics dependency and prints a clear ASCII fallback while nodes have no raylib/math requirement.
- **Tests and Release:** Added `tests/test_ops_backups.cpp` (`vork_ops_backups`) covering hot backup under concurrent writes, positive/corrupt/truncated/wrong-key verification, rekey old-key rejection/new-key full-data reload, HTTP/IPC metrics percentiles and CLI latency output. SDKs updated across Python, TypeScript, Go and Rust; version unified at `3.2.0` (17 CTest suites).

### `v3.2.1` — Hot-Path Cleanup, Tombstone Pruning and Warning Audit
- **Zero-Copy Hot Paths:** `SecureChannel` reuses framing buffers instead of allocating per frame; `Replicator` encodes chunks and digests from `std::span` ranges without intermediate vector copies and forwards received mutations by span; backup manifest/key parsing uses `std::string_view` over raw bytes, duplicate payload SHA-256 hashing and temporary fingerprint buffers were removed, and `masterKeyFingerprint` hashes a stack array.
- **Lock Scope Reduction:** Overlay vault snapshots materialize under `op_mtx` but serialize/encrypt outside it; `vorkd` stages local replication mutations under the vault lock and dispatches (encode, broadcast, quorum wait) after releasing `op_mtx`; `PURGE_TTL` batches staged cluster erases for dispatch after unlock.
- **Automatic Tombstone Pruning:** Periodic `Replicator` anti-entropy cycles call `pruneExpiredTombstones()` even when no peers are alive, removing in-memory erase tombstones older than `VORK_CLUSTER_TOMBSTONE_TTL_MS` while keeping unexpired tombstones to block stale resurrection. Added direct `Replicator` and daemon-level TTL regression tests in `tests/test_cluster.cpp`.
- **Warning and Version Audit:** Verified warning-free GCC/Clang `-Wall -Wextra -Wpedantic` builds for `src/net/`, `src/cluster/`, `src/storage/` and `src/core/`; unified version `3.2.1` across CMake, `/v1/health`, SDKs, documentation, deployment manifests and the regenerated architecture PDF (17 CTest suites).

---

## Upcoming Stages

### `v3.3.0` — Witness Nodes, Prefix Filters and Encrypted WAL (Planned)
- **Witness role:** Read-only cluster member that participates in quorum/anti-entropy health without storing replicated vault data (`VORK_NODE_ROLE=witness`).
- **Prefix filters:** `VORK_CLUSTER_SYNC_PREFIXES` restricts replication/anti-entropy digests to selected key prefixes for multi-tenant clusters.
- **Encrypted WAL (`VORWAL02`):** Authenticated ChaCha20-Poly1305 WAL frames using the `VORDB004` master key/HKDF-SHA256, retaining `VORWAL01` read compatibility for migration.

### `v3.2.1+` — Distributed Exterior (Future)
- **Further Operations:** Extended observability, backup retention policies and additional distributed administration workflows.

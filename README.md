# vork — Eukaryotic Cellular Architecture, VorDB Engine and `vorkd` Daemon

**Version:** `v3.2.1` · **Platform:** Raspberry Pi 5 (ARM64) · **OS:** Debian 13 (Trixie) · **Standard:** C++23 / POSIX / Python 3.13 · **License:** MIT

`Vork` (formerly `klib`) is an ecosystem for hardened in-memory storage, atomic persistence and inter-process communication (IPC / REST / RESP) written in **C++23** on POSIX. The service binaries and the core native module compile with zero external C++ dependencies; building requires **Python 3** and **pybind11**, while **Eigen3** is optional and only needed for the math analyzer and visualizer support when `VORK_ENABLE_MATH=ON` (see section 4).

---

## 1. Geometry and Three-Layer Cellular Model (100% Closed)

The architecture organizes the system into three concentric layers inspired by a **eukaryotic cell** and by the geometry of an inner bipyramid with an enclosing cube:

| Layer | Cellular Analogy | Modules and Binaries | Technical Responsibility | Status (`v3.2.1`) |
| :--- | :--- | :--- | :--- | :--- |
| **Layer 1** | **Cell Nucleus**<br>*(Center 0,0,0 and Bipyramid)* | `core/`, `math/`, `sys/`, `db/`, `fs/`, `storage/` | `VorCompatible` customs check, XOR obfuscation in RAM, `mlock` pages (16 KiB) + `MADV_DONTDUMP`, Big-Endian tables, `VORWAL01` WAL with overlay tombstone operations, `.k` vaults (`VORDB002`; `VORDB003` when overlay metadata is present; `VORDB004` master-key envelope), composable overlay views (`OverlayDB`), cold read-only inspector, sealed `VORCFG01` (`.x`) configuration, verified backups, hot key rotation and per-operation latency metrics. | **100% CLOSED** |
| **Layer 2** | **Nuclear Membrane**<br>*(Local IPC Boundary)* | `ipc/`, `vorkd`, `VorClient`, `vork-cli` (`k-*`) | Resident daemon over a *Unix Domain Socket* (`/run/vorkd/vortex.sock`, `0660` permissions), `KIPC0002` 3×3-bit `[Domain|Verb|Mode]` binary routing protocol (`KIPC0001` translated at ingress via a 512-byte constexpr lookup table), $O(1)$ `8×8` dispatch matrix, namespace shared by the socket group + optional granular per-UID bitmask ACL (`SO_PEERCRED` + `--acl-file`, plain or sealed `.x`), startup/administrative overlay vaults (`--overlay`, `MOUNT_OVERLAY`, `UNMOUNT_OVERLAY`, `MERGE_OVERLAY`) and BusyBox-style CLI suite with `config`, `inspect`, `overlay`, `backup`, `vault rekey`, `stats --latency` and `visualize` commands. | **100% CLOSED** |
| **Layer 1.5** | **Gap Junction Network**<br>*(Inter-Node Boundary)* | `net/`, `cluster/`, `vorkd` cluster service | Mutually authenticated encrypted TCP transport (`X25519` + pre-shared cluster key, HKDF-SHA256 directional keys, `ChaCha20-Poly1305` frames with authenticated headers and replay protection), encrypted membership/gossip, deterministic HLC/LWW replication, anti-entropy digest sync with tombstone retention, optional majority/quorum writes and cluster diagnostics (`CLUSTER_STATUS`, CLI and HTTP). | **100% CLOSED** |
| **Layer 3** | **Plasma Membrane**<br>*(External Boundary)* | `vork-redis` (`src/redis.cpp`), `vork-http` (`src/http.cpp`), `sdk/python/` (`vork_sdk`), `sdk/typescript/`, `sdk/go/`, `sdk/rust/` | RESP2 gateway with optional AUTH and strict limits, typed REST/JSON API (`R3`, `Moment`, `bytes`) with a protected web panel and CSP headers, Prometheus/JSON latency metrics, and zero-dependency Python, TypeScript/JavaScript, Go and Rust SDKs over `vork-http` (including cluster, overlay, backup, rekey and metrics administration). | **100% CLOSED** |

---

## 2. Consolidated Evolution (`v1.0.0` → `v3.2.1`)

* **`v1.0.0` – `v2.1.0` (Layers 1 and 2 Completed):** Multi-table `VorDB` engine with `std::shared_mutex`, binary `VORWAL01` journal with `fdatasync()`, atomic `VORDB002` format (`.k`), `vorkd` daemon with `0660` socket and optional granular ACL (`--acl-file`), and `vork-cli` suite.
* **`v2.2.0` (Layer 3 Opens — RESP Bridge):** `vork-redis` binary (`src/redis.cpp`) in pure C++23 with RESP2 protocol support for standard Redis ecosystem clients.
* **`v2.3.0` (REST/JSON Plasma Membrane):** `vork-http` binary (`src/http.cpp`) with no external dependencies, constant-time `Bearer` authentication and `systemd` hardening.
* **`v2.4.0` (Geometric/Hardware Types and Embedded UI):** Native JSON support for spatial vectors `vork::R3` (`[x,y,z]`), hardware snapshots `vork::Moment` (`GET /v1/hardware`), `bytes` blobs (`0x...`) and a self-contained web panel at `GET /`.
* **`v2.5.0` (Layer 3 Completed, Hardening and Tests):** `sdk/python/vork_client.py` and `sdk/python/vork_store.py` clients with zero external dependencies and exact binary serialization of raw date/time fields in `Moment`; native `pybind11` bindings (`vork.so`) and Python package `vork_sdk`; CTest suite with unit, integration and security tests; IPC, HTTP and Redis hardening (optional ACL, limits, timeouts, unfiltered login shell, CSP and optional AUTH). Unified version `2.5.0` across build, binaries and documentation.
* **`v2.5.1` (English API Migration):** Full migration of source code, comments, logs, identifiers, tests and documentation to English while preserving on-disk/network compatibility (`VORDB001`, `VORDB002`, `VORWAL01`, `KIPC0001`), protocol byte values and external interfaces. `/v1/stats` keys and the Python SDK now use English names (`page_size_bytes`, `mlock_locked_blocks`, `dump_excluded_blocks`, `mlock_degradations`, `active_vaults`), and the CTest suite includes the `platform` suite.
* **`v2.6.0` (Cold Inspection and Sealed `.x` Configuration):** `VORCFG01` sealed binary configuration (`include/vork/fs/config.hpp`) with `vork-cli config compile|show` and `--kind generic|acl|token`, automatically loaded from sealed `.x` files by `vorkd --acl-file`, `vork-http --token-file` and `vork-redis --token-file` (failing closed on corruption); read-only cold inspector (`include/vork/fs/inspector.hpp`) and `vork-cli inspect` for `.k` (`VORDB001`/`VORDB002`) and `.w` (`VORWAL01`) with FNV-1a verification, per-table metrics, key lookup and text/JSON output. CTest now runs 10 suites (adding `config` and `inspector`).
* **`v2.7.0` (Overlay Vaults):** `OverlayDB` (`include/vork/db/overlay.hpp`) composes a read-only `base` vault with a writable `upper` vault; all mutations go to `upper`, and key/table tombstones hide base entries without touching base files. `VORDB003` extends the `.k` container with table modes and key tombstones (plain vaults remain `VORDB002`), and `VORWAL01` gains `TOMBSTONE_KEY`, `TOMBSTONE_TABLE`, `CREATE_TABLE` and `CLEAR_OVERLAY` operations. `vorkd --overlay` (and dynamic `MOUNT_OVERLAY`/`UNMOUNT_OVERLAY`/`MERGE_OVERLAY`/`OVERLAY_STATUS`), `vork-cli overlay` and `/v1/overlay/{view}` plus `/v1/overlay/{view}/merge` expose lifecycle and controlled promotion; `MERGE_OVERLAY` atomically materializes a clean merged snapshot (`VORDB002`). CTest now runs 11 suites (adding `overlay`).
* **`v2.8.0` (Containers, Zero-Copy Ingestion and Migration Tools):** `VorData::ingestBinary` accepts `std::span<const uint8_t>` and writes directly into the reusable encrypted payload buffer (no intermediate vector copy), eliminating GCC 14 `-Wfree-nonheap-object` warnings and avoiding per-record allocations in `VorDB` loading and Python bindings. Multi-stage non-root OCI image (`deploy/docker/Dockerfile`, amd64/arm64, `/var/lib/vorkd` and `/run/vorkd` volumes, authenticated `/v1/health` `HEALTHCHECK`), Docker Compose stack with optional sealed `.x` config mounts (`deploy/docker/docker-compose.yml`) and lightweight Kubernetes StatefulSet/PVC/Service manifest (`deploy/k8s/statefulset.yaml`). Zero-dependency `sdk/python/vork_migrate.py` exports/imports JSON/NDJSON vault snapshots and imports live Redis strings over RESP2 (`SCAN`/`TYPE`/`GET`/`PTTL`) with TTL preservation. CTest now runs 12 suites (adding `vork_migrate`).
* **`v2.9.0` (KIPC0002 3×3-Bit Binary Routing Protocol):** `RouteCode` packs a 9-bit `[Domain|Verb|Mode]` route (`uint16_t`, upper 7 bits reserved for protocol flags) with constexpr encode/decode helpers, `RouteCode::fromOpCode`/`toOpCode`, and a 256-entry (512-byte) constexpr `KIPC0001` opcode-to-route lookup table. The 16-byte `KIPC0002` header carries the 16-bit route directly while the daemon mirrors legacy `KIPC0001` responses for old clients. `vorkd` replaces its monolithic opcode switch with an $O(1)$ `8×8` `[domain][verb]` handler matrix and bitmask `VaultAcl` write checks driven by `RouteCode::isWrite()` (`Write`/`Delete`/`Merge`). `VorClient` and `vork-cli` resolve commands to `RouteCode` before socket I/O. CTest now runs 13 suites (adding `vork_routing`).
* **`v2.10.0` (Vork Rebrand, Optional Math and MIT License):** The project identity, C++ namespace, headers, binaries (`vorkd`, `vork-cli`, `vork-http`, `vork-redis`), Python module (`vork`), SDK (`vork_sdk`), deployment assets and documentation are rebranded from `klib` to **Vork** under the MIT License ("Vork Contributors"). Eigen3 is now optional behind `-DVORK_ENABLE_MATH=ON` (default `OFF`), so the core binaries, Python module and 13 default CTest suites build with zero external C++ dependencies. Legacy compatibility is preserved: `k-*` BusyBox aliases and the `k-cli` symlink point to `vork-cli`, the deprecated `klib_sdk` Python shim re-exports `vork_sdk`, `KLIB_*` environment variables and the `klib_session` cookie / `x-klib-vault` header remain accepted as fallbacks, and the `PONG_KLIBD_V2` wire greeting, `klib.snapshot/v1` snapshot format and all on-disk layouts are unchanged.
* **`v3.0.0` (Encrypted Clustering and Anti-Entropy Resilience):** Added the dependency-free `vork::net` encrypted node transport (`X25519` + pre-shared key handshake, HKDF-SHA256 directional session keys, ChaCha20-Poly1305 frames with authenticated headers and sequence replay protection) and the `vork::cluster` layer (SWIM-style membership, LWW HLC replication, tombstone-retaining anti-entropy digest synchronization on reconnect/periodically/on demand, optional majority/quorum writes with ACK timeouts, and diagnostics metrics). `CLUSTER_STATUS`, `vork-cli cluster status|sync`, `GET /v1/cluster/status` and authenticated `POST /v1/cluster/sync` expose the cluster state; CTest now runs 15 suites (adding `vork_net` and `vork_cluster`).
* **`v3.1.0` (Zero-Dependency Multi-Language SDKs):** Added TypeScript/JavaScript (Node 18+ ESM with `.d.ts` declarations and no build step), Go (standard library only) and Rust (`std` only, built-in JSON and plain HTTP/1.1) SDKs over `vork-http`, each providing `VorkClient` and `VorkStore` parity with Python: typed KV/Moment/R3/bytes operations, prefix/range/last queries, purge/delete, row queries and TTL cache with in-RAM fallback. Python, TypeScript/JS, Go and Rust SDKs expose `cluster_status`/`cluster_sync` plus overlay status/mount/unmount/merge over the v3.0 HTTP surface. CTest now runs 16 suites (adding `vork_sdks`, which starts `vorkd` + `vork-http` and runs all available SDK test suites).
* **`v3.2.0` (Verified Backups, Key Rotation and Latency Metrics):** Added `include/vork/storage/` and `vork_storage` with atomic verified `.k` backups (`VAULT_BACKUP` / `vork-cli backup create` / authenticated `POST /v1/admin/backup`) and adjacent `VORKBKP1` SHA-256 manifests, online/offline verification (`VAULT_BACKUP_VERIFY` / `vork-cli backup verify` / `POST /v1/admin/backup/verify`) detecting corruption, truncation and wrong-key decrypt failures without touching active vaults, the `VORDB004` ChaCha20-Poly1305 master-key envelope with HKDF-SHA256, hot atomic rekey (`VAULT_REKEY` / `vork-cli vault rekey` / `POST /v1/admin/rekey`) with optional safety backup and WAL compaction, and lock-free latency reservoirs (`include/vork/core/metrics.hpp`) reporting per-IPC-operation and per-HTTP-route requests, errors, mean, p50, p95, p99 and max in microseconds via `vork-cli stats --latency`, `GET /v1/metrics` JSON and `?format=prometheus`. Added `include/vork/core/visualize.hpp` and the `k-visualize` / `vork-cli visualize` remote node viewer (Raylib GUI with math+raylib; clear ASCII fallback otherwise). SDKs gained `backup`, `backup_verify`, `rekey` and `metrics`; CTest now runs 17 suites (adding `vork_ops_backups`).
* **`v3.2.1` (Hot-Path Cleanup, Tombstone Pruning and Warning Audit):** Reduced per-frame and per-message copies across `SecureChannel`, `Replicator`, backup verification and `vorkd` (reusable framing buffers, `std::span`/`std::string_view` views over encoded and manifest bytes, snapshotting/encryption outside vault locks, and cluster staging/dispatch split so quorum waits no longer hold `op_mtx`). Periodic anti-entropy cycles now prune in-memory replication tombstones older than `VORK_CLUSTER_TOMBSTONE_TTL_MS` even with no alive peers, preserving anti-resurrection within the TTL window. GCC/Clang `-Wall -Wextra -Wpedantic` builds are warning-free across the v3.x sources; CTest remains at 17 suites with new tombstone TTL pruning and resurrection-guard cases.

---

## 3. Repository Structure

```text
vork/
├── CMakeLists.txt                  # Unified C++23 build (vorkd, vork-cli, vork-redis, vork-http, vork.so, vork_tests)
├── README.md                       # Main documentation v3.2.1
├── ROADMAP.md                      # Roadmap and consolidated milestones
├── LICENSE                         # MIT License (Vork Contributors)
├── CONTRIBUTING.md                 # Development, compatibility and PR guidelines
├── SECURITY.md                     # Security policy and threat model
├── include/vork/
│   ├── core/                       # vor.hpp, memguard.hpp, platform.hpp, time.hpp, traits.hpp, metrics.hpp, visualize.hpp, viewers
│   ├── db/                         # vordb.hpp, overlay.hpp, wal.hpp, index.hpp
│   ├── fs/                         # vault.hpp (VORDB002/VORDB003/VORDB004), config.hpp (VORCFG01), inspector.hpp
│   ├── storage/                    # master_key.hpp (VORDB004 envelope), backup.hpp (backups/manifests/verify)
│   ├── net/                        # secure_channel.hpp (X25519/ChaCha20-Poly1305), node_transport.hpp
│   ├── cluster/                    # types.hpp, membership.hpp, replicator.hpp (anti-entropy/quorum)
│   ├── ipc/                        # protocol.hpp (KIPC0002/Routing), client.hpp (VorClient)
│   ├── math/                       # space.hpp, fields.hpp, analysis.hpp (Eigen optional via VORK_ENABLE_MATH)
│   └── sys/                        # instant.hpp, hardware.hpp, moment.hpp
├── src/
│   ├── vorkd.cpp                   # Resident system daemon (Layer 2 + cluster service)
│   ├── vork_cli.cpp                # BusyBox-style multifunction CLI suite (vork-cli)
│   ├── net/                        # crypto_primitives.cpp, secure_channel.cpp, node_transport.cpp
│   ├── cluster/                    # membership.cpp, replicator.cpp
│   ├── redis.cpp                   # RESP2 Redis-compatible bridge (Layer 3)
│   └── http.cpp                    # REST/JSON bridge + embedded Web Panel (Layer 3)
├── py/                             # Native pybind11 bindings (vork.so)
├── sdk/
│   ├── python/
│   │   ├── vork_client.py          # Self-contained Python SDK (zero external dependencies)
│   │   ├── vork_store.py           # High-level layer (JSON tables, TTL cache)
│   │   └── vork_migrate.py         # JSON/NDJSON vault snapshots and RESP Redis import tool
│   ├── typescript/                 # Zero-dependency Node 18+ ESM SDK with TypeScript declarations
│   ├── go/                         # Zero-dependency Go SDK (standard library only)
│   ├── rust/                       # Zero-dependency Rust SDK (std only, built-in JSON/HTTP)
│   └── legacy/klib_sdk/            # Deprecated compatibility shim for klib_sdk imports
├── deploy/
│   ├── docker/
│   │   ├── Dockerfile              # Multi-stage non-root OCI image (amd64/arm64)
│   │   ├── docker-compose.yml      # vorkd + vork-http + vork-redis + volumes + .x configs
│   │   ├── vork-entrypoint.sh      # Role defaults and optional sealed config wiring
│   │   └── vork-healthcheck.sh     # Authenticated GET /v1/health probe
│   └── k8s/
│       └── statefulset.yaml        # StatefulSet + PVC + Service (single-node/edge)
├── tests/                          # CTest suite (17 suites: vor, vordb, wal, vault, config, inspector, ipc, routing, overlay, http, security, platform, net, cluster, ops, migrate, sdks)
├── systemd/
│   ├── vorkd.service               # systemd service for the IPC core
│   ├── vork-http.service           # systemd service for the HTTP Plasma Membrane
│   └── vork-redis.service          # systemd service for the RESP bridge
└── PDF/                            # Versioned technical PDFs (generate_pdf.py -> Vork_Arquitectura_v3.2.1.pdf)
```

---

## 4. Dependencies, Build, Installation and Tests

### Actual dependencies

* **C++23 compiler** (GCC 14 on Debian 13) and **CMake ≥ 3.25**; release builds use `-O3` and opt-in `-march=native` is controlled by `VORK_ENABLE_NATIVE_OPT` (default `OFF` for portable artifacts; `KLIB_ENABLE_NATIVE_OPT` remains accepted with a deprecation notice).
* **Python 3.13** (`Interpreter` and `Development`) and **pybind11**: required to configure the project, even when only building the C++ binaries.
* **Threads** (POSIX) for the daemon, bridges and tests.
* **Eigen3 ≥ 3.4 (optional):** only enabled with `-DVORK_ENABLE_MATH=ON` (default `OFF`); `find_package(Eigen3 3.4 REQUIRED NO_MODULE)` and linking `Eigen3::Eigen` into `vork_headers` happen only in that mode. `-DVORK_ENABLE_VISUALIZERS=ON` automatically enables `VORK_ENABLE_MATH` for Raylib visualizer support. With `VORK_ENABLE_MATH=OFF`, `include/vork/math/analysis.hpp` is not compiled, the math analyzer bindings are omitted from `vork.so`, and `vorkd`, `vork-cli`, `vork-http`, `vork-redis`, `vork_tests` and `vork.so` build with zero external C++ dependencies.
* **Self-contained cryptography:** `vork::net` implements SHA-256, HMAC-SHA256, HKDF-SHA256, X25519 and ChaCha20-Poly1305 in C++23 with no OpenSSL/libsodium dependency. `VORK_CRYPTO_BACKEND=BUILTIN` is the default (and only) backend in v3.0.0-v3.2.1; the cache variable is the extension point for future compile-time backends.
* Layer 1/2 headers are *header-only* under `include/vork/`.

### Build and tests

```bash
# 1. Configure (generates compile_commands.json) and build the default zero-dependency core
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DCMAKE_EXPORT_COMPILE_COMMANDS=ON \
  -DVORK_ENABLE_NATIVE_OPT=OFF -DVORK_ENABLE_MATH=OFF
cmake --build build -j$(nproc)

# 2. Run the complete suite (17 suites: vor, vordb, wal, vault, config, inspector, ipc, routing, overlay, http, security, platform, net, cluster, ops, migrate, sdks)
ctest --test-dir build --output-on-failure

# 3. Verify the native module before installing
PYTHONPATH=build python3 -c "import vork"

# Optional: enable Eigen3 math analyzer/headers and verify all math headers compile
cmake -S . -B build-math -DCMAKE_BUILD_TYPE=Release \
  -DVORK_ENABLE_NATIVE_OPT=OFF -DVORK_ENABLE_MATH=ON
cmake --build build-math -j$(nproc) --target vorkd vork-cli vork-http vork-redis vork_tests vork_math_headers_check
cmake --build build-math -j$(nproc) --target vork
ctest --test-dir build-math --output-on-failure  # 18 suites (adds vork_math_headers)
PYTHONPATH=build-math python3 -c "import vork"
```

`compile_commands.json` is only generated with `-DCMAKE_EXPORT_COMPILE_COMMANDS=ON` (the repository contains a symlink to `build/compile_commands.json`).

### Installation and deployment

```bash
# Install binaries, native module vork.so and Python package vork_sdk
sudo cmake --install build
```

Installation uses absolute paths: binaries in `/usr/local/bin`, native module `vork.so` in `${Python3_SITEARCH}`, the Python SDK as package `vork_sdk` in `${Python3_SITELIB}/vork_sdk` (so it does not shadow `vork.so`, because on Debian `SITEARCH` and `SITELIB` are equal), the deprecated `klib_sdk` compatibility shim in `${Python3_SITELIB}/klib_sdk` and the portable TypeScript/JS, Go and Rust SDK sources under `${CMAKE_INSTALL_DATADIR}/vork/sdk` (for example `/usr/local/share/vork/sdk`) so they can be copied or imported into other projects. The installer also creates the BusyBox aliases (`k-get`, `k-put`, `k-del`, `k-scan`, `k-keys`, `k-tables`, `k-stats`, `k-ping`, `k-save`, `k-config`, `k-inspect`, `k-overlay`, `k-last`) plus the legacy `k-cli` symlink, all pointing at `vork-cli`. For packaging/testing under another prefix use `DESTDIR` (for example `DESTDIR=/tmp/stage cmake --install build`); `--prefix` does not relocate those absolute paths.

```bash
# Generate HTTP boundary token (256 bits)
sudo mkdir -p /etc/vorkd
echo "VORK_HTTP_TOKEN=$(openssl rand -hex 32)" | sudo tee /etc/vorkd/http.token > /dev/null
sudo chown kvrvkhvn:vork /etc/vorkd/http.token
sudo chmod 640 /etc/vorkd/http.token

# Enable systemd services
sudo cp systemd/vorkd.service systemd/vork-http.service /etc/systemd/system/
sudo systemctl daemon-reload
sudo systemctl enable --now vorkd.service vork-http.service
```

#### Container deployment (`deploy/`)

The deployment assets add zero bytes to the C++ binaries. The multi-stage image builds with `VORK_ENABLE_NATIVE_OPT=OFF` and `VORK_ENABLE_MATH=OFF` (no `libeigen3-dev` in the builder stage) so the same image runs on `linux/amd64` and `linux/arm64` with zero external C++ dependencies.

```bash
# Build the multi-binary OCI image (non-root UID/GID 10001)
docker build -f deploy/docker/Dockerfile -t vork:3.2.1 .

# Or run the full stack: vorkd + vork-http + vork-redis on an internal network
VORK_HTTP_TOKEN="$(openssl rand -hex 32)" \
VORK_REDIS_TOKEN="$(openssl rand -hex 32)" \
docker compose -f deploy/docker/docker-compose.yml up -d --build

# Optional sealed .x configs: drop acl.x, http.token.x, redis.token.x into
# deploy/docker/config/ (mounted read-only at /etc/vorkd inside the containers)
vork-cli config compile acl.conf --kind acl -o deploy/docker/config/acl.x
vork-cli config compile http.token --kind token -o deploy/docker/config/http.token.x
```

Persistent data lives in the `vork_data` volume (`/var/lib/vorkd`) and the shared socket in `vork_run` (`/run/vorkd`). Ports bind to `127.0.0.1` by default. `vorkd` runs with `memlock` unlimited; the image `HEALTHCHECK` calls authenticated `GET /v1/health` on `vork-http`.

For single-node/edge Kubernetes or k3s:

```bash
kubectl create secret generic vork-config \
  --from-file=acl.x=deploy/docker/config/acl.x \
  --from-file=http.token.x=deploy/docker/config/http.token.x \
  --from-file=redis.token.x=deploy/docker/config/redis.token.x
kubectl apply -f deploy/k8s/statefulset.yaml
```

The manifest creates a `PersistentVolumeClaim` (`vorkd-data`), headless `Service` (`vorkd`) and single-replica `StatefulSet` with `vorkd`, `vork-http` and `vork-redis` containers sharing an `emptyDir` socket, liveness/readiness probes and non-root/read-only-rootfs security contexts.

---

## 5. Security and Access Control

### Layer 2 — IPC and vaults

* The Unix socket `/run/vorkd/vortex.sock` is created with **`0660`** permissions (owner/group), and `systemd` reserves `/run/vorkd` with `RuntimeDirectoryMode=0770`. **There is no automatic per-UID isolation**: all processes with access to the socket (same group) share the vault namespace.
* Granular access control is **optional** and enabled with `vorkd --acl-file PATH`. The daemon obtains the client's real UID through `SO_PEERCRED` and applies per-line rules:
  * `<uid> = <vault>:rw|<vault>:ro[, ...]`
  * `<uid> = *` or `<uid> = * :rw|:ro` as a wildcard for all vaults.
  * Without `--acl-file`, any client with access to the socket can operate on any vault.
* ACL and token files may be plain text or sealed `VORCFG01` (`.x`) artifacts. Detection is by the `VORCFG01` magic; `vork-cli config compile` seals a file (`0600`) and `vork-cli config show` validates and displays it. Corrupted or malformed sealed files fail closed on startup (`vorkd`, `vork-http`, `vork-redis`) instead of falling back to plain text.
* On disk, vaults are stored as `<vault>.k` (`VORDB002`, or `VORDB003` when overlay tombstones/table modes are present) and `<vault>.w` (`VORWAL01`) **without UID prefixes**; `vorkd` ignores the UID when constructing the internal file name. Overlay `base` files are loaded read-only, never modified or saved, and never get a base `.w` created; only explicit controlled promotion (`MERGE_OVERLAY` targeting `base`) atomically replaces the base snapshot.
* RAM payloads and unkeyed `.k` files use XOR obfuscation with a session key plus FNV-1a integrity (obfuscation, not authenticated encryption). With a master key configured (`vorkd --master-key-file`, `VORK_MASTER_KEY`, `VORK_MASTER_KEY_FILE` or rekey), `.k` files are written as `VORDB004` envelopes: a random salt derives a key with HKDF-SHA256 and the inner `.k` payload is sealed with ChaCha20-Poly1305 over the authenticated header (wrong keys and tampering are rejected). The `KIPC0002` IPC protocol packs the 9-bit `RouteCode` (`[Domain|Verb|Mode]`, upper 7 bits reserved for protocol flags) in a 16-byte header and still accepts legacy `KIPC0001` frames through the constexpr 512-byte translation table (responses mirror the client version). It validates a maximum 32 MiB payload, 15 s timeouts and up to 128 concurrent clients.

### Encrypted Inter-Node Transport and Clustering (v3.0.0)

* **Phase 1 — `vork::net` encrypted transport (`include/vork/net/`, `src/net/`):** Nodes communicate over TCP using a mutually authenticated handshake with ephemeral `X25519` keys and a pre-shared `VORK_CLUSTER_KEY` (64 hex characters, or any 32+ character secret hashed with SHA-256). HKDF-SHA256 derives directional client-to-server/server-to-client keys and the authentication key; every post-handshake frame is encrypted and authenticated with `ChaCha20-Poly1305`, the complete 16-byte frame header is used as AAD, and a monotonically increasing sequence number plus replay window rejects gaps, duplicates and tampering. All socket operations go through the cross-platform `platform::SocketHandle` abstraction (no direct POSIX calls in `net/` or `cluster/`).
* **Phase 2/3 — `vork::cluster` (`include/vork/cluster/`, `src/cluster/`):** `vorkd` runs an encrypted membership listener (HELLO/GOSSIP SWIM-style heartbeats with `SUSPECT`/`DEAD` detection), LWW replication keyed by hybrid logical clock `(physical_ns, logical, node_id)`, and anti-entropy: peers exchange compact key/version digests on reconnect (`SUSPECT`/`DEAD` → `ALIVE`), periodically, or on demand, then synchronize missed PUT/UPDATE/DEL mutations while retaining recent deletion tombstones (cleanup TTL) so stale nodes cannot resurrect deleted keys. `VORK_CLUSTER_WRITE_QUORUM=majority` waits for encrypted ACK frames from a majority of known members up to the ACK timeout and returns a clear `cluster write quorum not reached` error otherwise.
* **Cluster configuration (`VORK_CLUSTER_*`):**
  * `VORK_CLUSTER_ENABLED` (`true`/`false`, default `false`); when enabled, `VORK_CLUSTER_KEY` is mandatory and `VORK_NODE_ID` is generated if omitted.
  * `VORK_NODE_ID` (alphanumeric, `_`, `-`, `.`, `:`, max 128 chars), `VORK_CLUSTER_BIND` (`host:port`, default `0.0.0.0:7946`), `VORK_CLUSTER_ADVERTISE` (`host:port`) and `VORK_CLUSTER_SEEDS` (comma-separated seed `host:port` list).
  * `VORK_CLUSTER_HEARTBEAT_MS` (200), `VORK_CLUSTER_SUSPECT_MS` (1000), `VORK_CLUSTER_DEAD_MS` (2500), `VORK_CLUSTER_QUEUE_MAX` (1024).
  * `VORK_CLUSTER_SYNC_INTERVAL_MS` (5000) controls periodic anti-entropy; `VORK_CLUSTER_TOMBSTONE_TTL_MS` (86400000) controls tombstone retention.
  * `VORK_CLUSTER_WRITE_QUORUM` = `async` (default), `majority` or `quorum`; `VORK_CLUSTER_ACK_TIMEOUT_MS` (2000) bounds the majority wait.
* **Diagnostics and control:** `CLUSTER_STATUS` / `vork-cli cluster status` / authenticated `GET /v1/cluster/status` report peers, queued/dropped messages and the metrics `mutations_sent`, `mutations_received`, `conflicts_resolved`, `anti_entropy_syncs`, `replication_lag_ms`, `tracked_keys` plus `write_mode` and `ack_timeout_ms`. `vork-cli cluster sync` and authenticated `POST /v1/cluster/sync` trigger an immediate anti-entropy round.
* **Production hardening (v3.2.x):** Store the 32-byte vault master key in a `0600` file owned by the `vorkd` user and reference it with `--master-key-file /etc/vorkd/master.key` or `VORK_MASTER_KEY_FILE=/etc/vorkd/master.key` so saves use the authenticated `VORDB004` envelope. Bind cluster and gateway listeners to specific interfaces (`VORK_CLUSTER_BIND=<node-ip>:7946`, `VORK_CLUSTER_ADVERTISE=<node-ip>:7946`, `vork-http --host <bind-ip>`, `vork-redis --host <bind-ip>`) and keep `VORK_CLUSTER_KEY`, HTTP tokens and ACL `.x` files out of world-readable paths. Rotate keys online with `vork-cli vault rekey` and keep a verified backup + `VORKBKP1` manifest before maintenance.

### Layer 3 — HTTP and Redis

* **`vork-http`** supports two authentication modes:
  * **Legacy single token (default):** a `Bearer` token of at least 32 characters from `VORK_HTTP_TOKEN` or `--token-file` (default `/etc/vorkd/http.token`, with format `VORK_HTTP_TOKEN=...` or plain-text token), compared in constant time. This mode grants access to every vault and is used unchanged when no ACL file is configured.
  * **Per-token/per-vault ACL (`--acl-file PATH` or `VORK_ACL_FILE`, legacy alias `KLIB_ACL_FILE`):** loads a sealed `VORCFG01` artifact of kind `acl` (typically `acl.x` produced by `vork-cli config compile acl.conf --kind acl -o acl.x`) or plain text through the shared `ConfigFile` parser/validator; corrupt sealed files fail closed at startup. Each line has the format `<bearer-token>:<vault-pattern>:<rw|r|ro>`, where `<vault-pattern>` is an exact vault name, `*`, or a `*` glob. The target vault is taken from `?vault=<name>` (default `default`, with legacy `x-vork-vault`/`x-klib-vault` fallbacks). Invalid tokens return `401 {"ok":false,"error":"unauthorized"}`, vaults outside the token's rule return `403 {"ok":false,"error":"forbidden_vault"}`, and write methods (`POST`, `PUT`, `PATCH`, `DELETE`, or mutating command parameters) with a read-only rule (`r`/`ro`) return `403 {"ok":false,"error":"read_only"}`; reads (`GET`, `HEAD`, health, tables, keys) work with both `r` and `rw`. ACL mode does not require `VORK_HTTP_TOKEN`; precedence is `--acl-file` > `VORK_ACL_FILE`/`KLIB_ACL_FILE` > `VORK_HTTP_TOKEN`/`--token-file`, and when an ACL file is active the legacy token is ignored. Rules reload in hot mode without restarting on `SIGHUP` or when the file's modification time changes before validating a request (failed reloads keep the last valid rules).
  `/v1/*` and `/ui/app.js` require `Authorization: Bearer` or the `vork_session` session cookie (`HttpOnly; SameSite=Strict`) issued by `POST /ui/login` (both the legacy shared token and any valid token from `acl.x` can log in; session requests are still checked against the ACL vault rule). **`/` and `/ui` publicly serve a minimal login shell without routes, endpoints or version**, and only return the full HTML panel when authenticated; the panel JS uses `sessionStorage` to remember the selected vault. All responses include hardening headers (`Content-Security-Policy` with `script-src 'self'`, `X-Frame-Options: DENY`, `X-Content-Type-Options: nosniff`, `Cache-Control: no-store`, `Referrer-Policy: no-referrer`, `Permissions-Policy`). Limits: 15 s deadline, 128 clients, 64 KiB headers, 64 headers and 1 MiB body; in queries, `limit` and `last` use **`100` by default and a maximum of `1000`** (out-of-range values are clamped; non-numeric values return `400`).
* **`vork-redis`** translates RESP2 to `dbN` tables (`SELECT` from `0` to `63`, TTL in the auxiliary key `__ttl__:<key>`). Supports optional authentication: token from `VORK_REDIS_TOKEN` or `--token-file` (format `VORK_REDIS_TOKEN=...` or plain text; if configured it must be ≥ 32 characters). With a token active, the client must send `AUTH <token>` before operating (constant-time comparison; `NOAUTH` / `WRONGPASS` responses); without a token, `AUTH` is not configured. Default limits: 1024 arguments per command, maximum 1 MiB bulk, maximum 8 KiB line, 15 s client timeout, 128 concurrent clients and `KEYS`/`DBSIZE` listings capped at 1000 elements.

---

## 6. Quick Usage Reference

### A. REST/JSON API (`vork-http` on `127.0.0.1:8085`)

`GET /` shows the login shell; after authenticating with the token, the observability panel is served. `GET /v1/health` returns the service version (`3.2.1`).

```bash
export VORK_HTTP_TOKEN=$(grep '^VORK_HTTP_TOKEN=' /etc/vorkd/http.token | cut -d= -f2)

# mlock memory telemetry (16 KiB pages) and RPi 5 hardware
curl -s -H "Authorization: Bearer $VORK_HTTP_TOKEN" http://127.0.0.1:8085/v1/stats
curl -s -H "Authorization: Bearer $VORK_HTTP_TOKEN" http://127.0.0.1:8085/v1/hardware

# List with limit (100 default, maximum 1000)
curl -s -H "Authorization: Bearer $VORK_HTTP_TOKEN" \
  "http://127.0.0.1:8085/v1/kv/sensors?limit=100"

# Store an R3 vector and a Moment snapshot
curl -s -X PUT -H "Authorization: Bearer $VORK_HTTP_TOKEN" \
  -d '{"type":"r3","value":[1.5,-2.0,9.81]}' \
  http://127.0.0.1:8085/v1/kv/sensors/accelerometer

curl -s -X PUT -H "Authorization: Bearer $VORK_HTTP_TOKEN" \
  -d '{"type":"moment","value":"checkpoint_rpi5"}' \
  http://127.0.0.1:8085/v1/kv/sensors/status
```

`/v1/stats` returns the English telemetry keys `page_size_bytes`, `mlock_locked_blocks`, `dump_excluded_blocks`, `mlock_degradations` and `active_vaults` (along with `vault` and `total_records`).

With a sealed per-token ACL (`vork-http --acl-file /etc/vorkd/acl.x` or `VORK_ACL_FILE=/etc/vorkd/acl.x`), create `acl.conf` lines such as `$ADMIN_TOKEN:prod:rw` and `$READONLY_TOKEN:staging:ro`, compile them with `vork-cli config compile acl.conf --kind acl -o /etc/vorkd/acl.x`, and pass `?vault=prod` (or `?vault=staging`) on requests. ACL mode starts without `VORK_HTTP_TOKEN`; send `SIGHUP` or replace `acl.x` to reload rules live. A read-only token can run `GET`/`HEAD` but receives `403 read_only` on writes, and a vault denied by the token's pattern receives `403 forbidden_vault`.

Overlay administration is available under `/v1/overlay/{view}` (`POST` with `{"upper":"...","base":"..."}` to mount, `GET` for status, `DELETE` to unmount) and `POST /v1/overlay/{view}/merge` (optional `{"target":"..."}`; empty target promotes into the upper vault and detaches, `base` performs controlled promotion, or a new name writes a standalone snapshot).

Verified backup, key rotation and metrics settings are exposed to authenticated administrators:

```bash
# Create a consistent backup + VORKBKP1 manifest without stopping vorkd
curl -s -X POST -H "Authorization: Bearer $VORK_HTTP_TOKEN" \
  -d '{"path":"/var/backups/vork/prod-2026.k"}' \
  http://127.0.0.1:8085/v1/admin/backup

# Verify a backup (online or via vork-cli backup verify <file.k>)
curl -s -X POST -H "Authorization: Bearer $VORK_HTTP_TOKEN" \
  -d '{"path":"/var/backups/vork/prod-2026.k"}' \
  http://127.0.0.1:8085/v1/admin/backup/verify

# Hot rotate the master key with an optional safety backup
curl -s -X POST -H "Authorization: Bearer $VORK_HTTP_TOKEN" \
  -d '{"new_key":"<64-hex or secret>","old_key":"<optional old key>","safety_backup":true}' \
  http://127.0.0.1:8085/v1/admin/rekey

# Per-operation and per-route latency metrics (JSON or Prometheus)
curl -s -H "Authorization: Bearer $VORK_HTTP_TOKEN" http://127.0.0.1:8085/v1/metrics
curl -s -H "Authorization: Bearer $VORK_HTTP_TOKEN" \
  "http://127.0.0.1:8085/v1/metrics?format=prometheus"
```


```bash
# Mount an overlay view, write through it, inspect it, then merge it
curl -s -X POST -H "Authorization: Bearer $VORK_HTTP_TOKEN" \
  -d '{"upper":"work","base":"prod"}' http://127.0.0.1:8085/v1/overlay/prod_view
curl -s -X PUT -H "Authorization: Bearer $VORK_HTTP_TOKEN" \
  -d '{"type":"string","value":"staged"}' \
  "http://127.0.0.1:8085/v1/kv/sensors/k1?vault=prod_view"
curl -s "http://127.0.0.1:8085/v1/overlay/prod_view" \
  -H "Authorization: Bearer $VORK_HTTP_TOKEN"
curl -s -X POST -H "Authorization: Bearer $VORK_HTTP_TOKEN" \
  -d '{"target":"prod"}' http://127.0.0.1:8085/v1/overlay/prod_view/merge
```

### B. RESP/Redis Bridge (`vork-redis` on `127.0.0.1:6379`)

```bash
VORK_REDIS_TOKEN="$(openssl rand -hex 32)" vork-redis --vault redis
# or: vork-redis --vault redis --token-file /etc/vorkd/redis.token

redis-cli -a "$VORK_REDIS_TOKEN" -p 6379 SET my_key value
redis-cli -a "$VORK_REDIS_TOKEN" -p 6379 GET my_key
```

### C. SDKs (`vork_sdk`: Python, TypeScript/JS, Go, Rust) and native module (`vork`)

After `cmake --install`, the SDK is imported as package `vork_sdk` (it is also available from the source tree under `sdk/python/`). `VorkClient` speaks HTTP to `vork-http`, not IPC or native bindings. The deprecated `klib_sdk` package is installed as a compatibility shim that re-exports the same API under the legacy `KlibClient` / `KlibStore` / `KlibError` names and emits a `DeprecationWarning`:

```python
from vork_sdk.vork_client import VorkClient

cli = VorkClient(vault="my_service")
cli.create_table("sessions")
cli.put("sessions", "node_pos", (10.5, -3.2, 42.0))
cli.capture_moment("sessions", "start_snap", label="startup")
cli.save()
```

The native module `vork.so` exposes the C++ utilities from `math`, `sys` and `core` via `pybind11` (`import vork` with `PYTHONPATH=build` before installing, or from *site-packages* after installing). The spatial math bindings (`R2`, `R3`, `Tau`, `SpacetimePoint`) are always available; the Eigen3-powered field analyzer bindings (`VectorField*`, `CriticalPoint*`, `FieldAnalyzer*`) are registered when built with `-DVORK_ENABLE_MATH=ON`.

#### Zero-dependency SDKs for TypeScript/JS, Go and Rust

The source tree also ships self-contained SDKs over the same `vork-http` REST/JSON API, installed under `${CMAKE_INSTALL_DATADIR}/vork/sdk` and usable directly from `sdk/`:

* **TypeScript/JavaScript (`sdk/typescript/`)** — Node.js 18+ ESM JavaScript with TypeScript declarations (`src/index.d.ts`), no build step or npm dependencies. Import `VorkClient` and `VorkStore` from `src/index.js`; configure via `VORK_HTTP_URL`, `VORK_HTTP_TOKEN` and `VORK_VAULT` (legacy `KLIB_*` fallbacks accepted); tokens resolve from options, environment, then the token file (default `/etc/vorkd/http.token`, `VORK_HTTP_TOKEN=...` format).
* **Go (`sdk/go/`)** — Go module `git.casa.kk/Cpp/klib/sdk/go` using only the standard library (`net/http`, `encoding/json`), with `NewClient`, `NewStore` and functional options (`WithToken`, `WithVault`, `WithPrefix`, `WithRange`, `WithLast`). Exported methods use PascalCase (`Put`, `Get`, `ClusterStatus`, `ClusterSync`, `MountOverlay`, `MergeOverlay`, ...).
* **Rust (`sdk/rust/`)** — Cargo crate `vork-sdk` using only `std` (custom HTTP/1.1 client over `std::net::TcpStream` and built-in JSON parser/serializer; plain `http://`, TLS out of scope). Exposes `VorkClient`, `VorkStore`, `CellValue` and `Value` with snake_case methods.

All three mirror the Python SDK surface: typed values (`i64`, `f64`, `bool`, `string`, `R3`, `Moment`, `bytes`), tables, prefix/range/last scans, purge, delete, save, row queries, TTL cache with in-RAM fallback, plus cluster diagnostics (`cluster_status`, `cluster_sync`), overlay administration (`overlay_status`, `mount_overlay`, `unmount_overlay`, `merge_overlay`), verified backups and rekey (`backup`, `backup_verify`, `rekey`) and latency metrics (`metrics`). See each SDK's `README.md` for examples and `tests/test_sdks.py` for integration coverage; the `vork_sdks` CTest runs Node, Go and Rust tests when those toolchains are on `PATH` (set `VORK_SDK_REQUIRE_ALL=1` in CI to fail when a toolchain is missing).

#### Portable snapshots and Redis migration (`vork_migrate`)

`sdk/python/vork_migrate.py` is a standalone zero-dependency tool (Python stdlib + `vork_sdk`) that talks to `vork-http`, so it can move data without stopping `vorkd`. JSON and NDJSON snapshots preserve typed values (`i64`, `f64`, `bool`, `string`, `r3`, `moment`, `bytes`) and exported timestamps; imported records receive fresh daemon timestamps. It also imports live Redis string keys over RESP2 (`SCAN`/`TYPE`/`GET`/`PTTL`), preserving TTLs in the `__ttl__:<key>` auxiliary keys used by `vork-redis`.

```bash
# Export a vault to portable JSON or streaming NDJSON
python3 sdk/python/vork_migrate.py export --vault prod -o prod.json
python3 sdk/python/vork_migrate.py export --vault prod -o prod.ndjson --format ndjson

# Import a snapshot into another vault/container
python3 sdk/python/vork_migrate.py import --vault prod_restored -i prod.json

# Import live string keys from an existing Redis server (optional AUTH/db/pattern)
python3 sdk/python/vork_migrate.py import-redis \
  --url http://127.0.0.1:8085 --vault redis_import --table imported \
  --host 127.0.0.1 --port 6379 --db 0 --match '*'
```

As installed package `vork_sdk`, the same helpers are available as `from vork_sdk import export_vault, import_snapshot, import_redis` and `python3 -m vork_sdk.vork_migrate ...`.

### D. CLI Tool (`vork-cli` / `k-*` aliases)

`vork-cli` is the primary CLI binary. BusyBox-style aliases (`k-ping`, `k-stats`, `k-put`, `k-get`, `k-del`, `k-scan`, `k-last`, `k-tables`, `k-keys`, `k-save`, `k-config`, `k-inspect`, `k-overlay`, `k-backup`, `k-vault`, `k-visualize`) and the legacy `k-cli` symlink all invoke it.

```bash
k-ping
k-stats
k-put api_key "secret_123" --vault prod --type str
k-get api_key --vault prod
k-save --vault prod

# Sealed configuration (.x) and cold read-only inspection
vork-cli config compile acl.conf --kind acl -o acl.x
vork-cli config show acl.x
vork-cli inspect /var/lib/vorkd/prod.k --table sessions --key node_pos --json

# Overlay vaults (base is loaded read-only; mutations go to upper)
vork-cli overlay mount prod_view work prod
vork-cli --vault prod_view put api_key "staged" --table sessions
vork-cli overlay status prod_view
vork-cli overlay merge prod_view prod   # controlled promotion into base (or omit target for upper)
vork-cli overlay unmount prod_view

# Cluster diagnostics and manual anti-entropy trigger
vork-cli cluster status
vork-cli cluster sync

# Verified backups, offline verification, hot key rotation and latency stats
k-backup create --vault prod --out /var/backups/prod.k
k-backup verify /var/backups/prod.k --master-key-file /etc/vorkd/master.key
vork-cli backup verify --online --vault prod
k-vault rekey --vault prod --new-key-file /etc/vorkd/new.key --safety-backup
k-stats --latency
k-stats --latency --json

# Remote viewer (Raylib GUI when built with VORK_ENABLE_MATH + raylib, ASCII fallback otherwise)
k-visualize --url http://127.0.0.1:8085 --token "$VORK_HTTP_TOKEN"
k-visualize --nodes http://node1:8085,http://node2:8085 --once
k-visualize --sock /run/vorkd/vortex.sock --once
```

`vorkd` can also mount overlays at startup with `--overlay <view>:<upper>:<base>` (or shorthand `--overlay <upper>:<base>`). Overlay key/table tombstones and table modes are stored in `VORDB003` upper snapshots and replayed from `VORWAL01` (`TOMBSTONE_KEY` `0x05`, `TOMBSTONE_TABLE` `0x06`, `CREATE_TABLE` `0x07`, `CLEAR_OVERLAY` `0x08`); merged snapshots are clean `VORDB002` vaults.

---

## 7. Roadmap

See `ROADMAP.md` for details.

* **Completed — `v2.6.0`:** cold read-only `k-inspect` for `.k`/`.w` files (FNV-1a verification, metrics, text/JSON) and `VORCFG01` sealed `.x` configuration with `vork-cli config` (`compile` / `show`).
* **Completed — `v2.7.0`:** overlay vaults (`base:ro` + `upper:rw`) with key/table tombstones, `VORDB003` overlay snapshots, `VORWAL01` tombstone operations, `vorkd --overlay`, IPC/CLI/HTTP overlay administration and atomic `MERGE_OVERLAY` promotion.
* **Completed — `v2.8.0`:** zero-copy `VorData::ingestBinary` spans, multi-stage non-root OCI image/Docker Compose/Kubernetes StatefulSet manifests under `deploy/`, and `vork_migrate.py` JSON/NDJSON snapshots plus RESP2 Redis import with TTL preservation. CTest now runs 12 suites (adding `vork_migrate`).
* **Completed — `v2.9.0`:** `KIPC0002` 3×3-bit `[Domain|Verb|Mode]` `RouteCode` routing, 512-byte constexpr `KIPC0001` compatibility table, $O(1)$ `8×8` dispatch matrix and bitmask ACL write checks; CTest now runs 13 suites (adding `vork_routing`).
* **Completed — `v2.10.0`:** Vork rebrand, MIT License (`Vork Contributors`), contributor/security policies, `klib_sdk` compatibility shim, `k-cli` compatibility symlink, cross-platform GitHub Actions CI and unified `v2.10.0` release metadata.
* **Completed — `v3.0.0`:** encrypted inter-node transport (`vork/net`: X25519 + PSK, HKDF-SHA256, ChaCha20-Poly1305 frames), encrypted membership/gossip and LWW replication (`vork/cluster`), anti-entropy digest convergence with tombstone retention, optional majority/quorum writes with ACK timeouts, extended cluster diagnostics and `vork-cli cluster sync` / `POST /v1/cluster/sync`. CTest now runs 15 suites (adding `vork_net` and `vork_cluster`).
* **Completed — `v3.1.0`:** zero-dependency TypeScript/JavaScript, Go and Rust SDKs over `vork-http` with Python SDK parity (`VorkClient`/`VorkStore`, typed values, queries, cache), cluster and overlay APIs, `vork_sdks` CTest integration and SDK source installation. CTest now runs 16 suites (adding `vork_sdks`).
* **Completed — `v3.2.0`:** verified `.k` backups with `VORKBKP1` SHA-256 manifests, online/offline verification, `VORDB004` ChaCha20-Poly1305 master-key envelope, atomic hot rekey with optional safety backup, per-IPC-operation and per-HTTP-route latency metrics exposed via CLI/JSON/Prometheus, `k-visualize` remote viewer with headless ASCII fallback, SDK parity and the `vork_ops_backups` CTest suite (17 suites total).
* **Completed — `v3.2.1`:** reduced hot-path copies in `SecureChannel` framing, replication message encoding and backup verification, moved vault snapshotting/encryption and cluster dispatch out of `op_mtx`, periodic pruning of expired replication tombstones with resurrection-guard regression tests, and warning-free GCC/Clang `-Wall -Wextra -Wpedantic` builds across v3.x sources.
* **`v3.3.0` (planned):** witness role without replicated data, `VORK_CLUSTER_SYNC_PREFIXES` prefix filters and encrypted WAL (`VORWAL02`).
* **`v3.2.1+` (future):** further distributed operations and observability extensions.

---

## Support & Donations

If you find **Vork** useful in your infrastructure or projects, consider supporting its development:

- **Bitcoin (BTC):** `bc1q62fn8dl0ww8fnhkyhvej7xd4gjk2kmxxc4eg3y`

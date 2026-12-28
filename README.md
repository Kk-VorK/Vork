# klib — Eukaryotic Cellular Architecture, VorDB Engine and `klibd` Daemon

**Version:** `v2.9.0` · **Platform:** Raspberry Pi 5 (ARM64) · **OS:** Debian 13 (Trixie) · **Standard:** C++23 / POSIX / Python 3.13

`klib` is an ecosystem for hardened in-memory storage, atomic persistence and inter-process communication (IPC / REST / RESP) written in **C++23** on POSIX. The service binaries require no external runtime dependencies; building the project does require **Eigen3**, **Python 3** and **pybind11** (see section 4).

---

## 1. Geometry and Three-Layer Cellular Model (100% Closed)

The architecture organizes the system into three concentric layers inspired by a **eukaryotic cell** and by the geometry of an inner bipyramid with an enclosing cube:

| Layer | Cellular Analogy | Modules and Binaries | Technical Responsibility | Status (`v2.9.0`) |
| :--- | :--- | :--- | :--- | :--- |
| **Layer 1** | **Cell Nucleus**<br>*(Center 0,0,0 and Bipyramid)* | `core/`, `math/`, `sys/`, `db/`, `fs/` | `VorCompatible` customs check, XOR obfuscation in RAM, `mlock` pages (16 KiB) + `MADV_DONTDUMP`, Big-Endian tables, `VORWAL01` WAL with overlay tombstone operations, `.k` vaults (`VORDB002`; `VORDB003` when overlay metadata is present), composable overlay views (`OverlayDB`), cold read-only inspector and sealed `VORCFG01` (`.x`) configuration. | **100% CLOSED** |
| **Layer 2** | **Nuclear Membrane**<br>*(Local IPC Boundary)* | `ipc/`, `klibd`, `VorClient`, `k-cli` (`k-*`) | Resident daemon over a *Unix Domain Socket* (`/run/klibd/vortex.sock`, `0660` permissions), `KIPC0002` 3×3-bit `[Domain|Verb|Mode]` binary routing protocol (`KIPC0001` translated at ingress via a 512-byte constexpr lookup table), $O(1)$ `8×8` dispatch matrix, namespace shared by the socket group + optional granular per-UID bitmask ACL (`SO_PEERCRED` + `--acl-file`, plain or sealed `.x`), startup/administrative overlay vaults (`--overlay`, `MOUNT_OVERLAY`, `UNMOUNT_OVERLAY`, `MERGE_OVERLAY`) and BusyBox-style CLI suite with `config`, `inspect` and `overlay` commands. | **100% CLOSED** |
| **Layer 3** | **Plasma Membrane**<br>*(External Boundary)* | `klib-redis` (`src/redis.cpp`), `klib-http` (`src/http.cpp`), `sdk/python/` (`klib_sdk`) | RESP2 gateway with optional AUTH and strict limits, typed REST/JSON API (`R3`, `Moment`, `bytes`) with a protected web panel and CSP headers, and a self-contained Python SDK. | **100% CLOSED** |

---

## 2. Consolidated Evolution (`v1.0.0` → `v2.9.0`)

* **`v1.0.0` – `v2.1.0` (Layers 1 and 2 Completed):** Multi-table `VorDB` engine with `std::shared_mutex`, binary `VORWAL01` journal with `fdatasync()`, atomic `VORDB002` format (`.k`), `klibd` daemon with `0660` socket and optional granular ACL (`--acl-file`), and `k-cli` suite.
* **`v2.2.0` (Layer 3 Opens — RESP Bridge):** `klib-redis` binary (`src/redis.cpp`) in pure C++23 with RESP2 protocol support for standard Redis ecosystem clients.
* **`v2.3.0` (REST/JSON Plasma Membrane):** `klib-http` binary (`src/http.cpp`) with no external dependencies, constant-time `Bearer` authentication and `systemd` hardening.
* **`v2.4.0` (Geometric/Hardware Types and Embedded UI):** Native JSON support for spatial vectors `klib::R3` (`[x,y,z]`), hardware snapshots `klib::Moment` (`GET /v1/hardware`), `bytes` blobs (`0x...`) and a self-contained web panel at `GET /`.
* **`v2.5.0` (Layer 3 Completed, Hardening and Tests):** `sdk/python/klib_client.py` and `sdk/python/klib_store.py` clients with zero external dependencies and exact binary serialization of raw date/time fields in `Moment`; native `pybind11` bindings (`klib.so`) and Python package `klib_sdk`; CTest suite with unit, integration and security tests; IPC, HTTP and Redis hardening (optional ACL, limits, timeouts, unfiltered login shell, CSP and optional AUTH). Unified version `2.5.0` across build, binaries and documentation.
* **`v2.5.1` (English API Migration):** Full migration of source code, comments, logs, identifiers, tests and documentation to English while preserving on-disk/network compatibility (`VORDB001`, `VORDB002`, `VORWAL01`, `KIPC0001`), protocol byte values and external interfaces. `/v1/stats` keys and the Python SDK now use English names (`page_size_bytes`, `mlock_locked_blocks`, `dump_excluded_blocks`, `mlock_degradations`, `active_vaults`), and the CTest suite includes the `platform` suite.
* **`v2.6.0` (Cold Inspection and Sealed `.x` Configuration):** `VORCFG01` sealed binary configuration (`include/klib/fs/config.hpp`) with `k-cli config compile|show` and `--kind generic|acl|token`, automatically loaded from sealed `.x` files by `klibd --acl-file`, `klib-http --token-file` and `klib-redis --token-file` (failing closed on corruption); read-only cold inspector (`include/klib/fs/inspector.hpp`) and `k-cli inspect` for `.k` (`VORDB001`/`VORDB002`) and `.w` (`VORWAL01`) with FNV-1a verification, per-table metrics, key lookup and text/JSON output. CTest now runs 10 suites (adding `config` and `inspector`).
* **`v2.7.0` (Overlay Vaults):** `OverlayDB` (`include/klib/db/overlay.hpp`) composes a read-only `base` vault with a writable `upper` vault; all mutations go to `upper`, and key/table tombstones hide base entries without touching base files. `VORDB003` extends the `.k` container with table modes and key tombstones (plain vaults remain `VORDB002`), and `VORWAL01` gains `TOMBSTONE_KEY`, `TOMBSTONE_TABLE`, `CREATE_TABLE` and `CLEAR_OVERLAY` operations. `klibd --overlay` (and dynamic `MOUNT_OVERLAY`/`UNMOUNT_OVERLAY`/`MERGE_OVERLAY`/`OVERLAY_STATUS`), `k-cli overlay` and `/v1/overlay/{view}` plus `/v1/overlay/{view}/merge` expose lifecycle and controlled promotion; `MERGE_OVERLAY` atomically materializes a clean merged snapshot (`VORDB002`). CTest now runs 11 suites (adding `overlay`).
* **`v2.8.0` (Containers, Zero-Copy Ingestion and Migration Tools):** `VorData::ingestBinary` accepts `std::span<const uint8_t>` and writes directly into the reusable encrypted payload buffer (no intermediate vector copy), eliminating GCC 14 `-Wfree-nonheap-object` warnings and avoiding per-record allocations in `VorDB` loading and Python bindings. Multi-stage non-root OCI image (`deploy/docker/Dockerfile`, amd64/arm64, `/var/lib/klibd` and `/run/klibd` volumes, authenticated `/v1/health` `HEALTHCHECK`), Docker Compose stack with optional sealed `.x` config mounts (`deploy/docker/docker-compose.yml`) and lightweight Kubernetes StatefulSet/PVC/Service manifest (`deploy/k8s/statefulset.yaml`). Zero-dependency `sdk/python/klib_migrate.py` exports/imports JSON/NDJSON vault snapshots and imports live Redis strings over RESP2 (`SCAN`/`TYPE`/`GET`/`PTTL`) with TTL preservation. CTest now runs 12 suites (adding `klib_migrate`).
* **`v2.9.0` (KIPC0002 3×3-Bit Binary Routing Protocol):** `RouteCode` packs a 9-bit `[Domain|Verb|Mode]` route (`uint16_t`, upper 7 bits reserved for protocol flags) with constexpr encode/decode helpers, `RouteCode::fromOpCode`/`toOpCode`, and a 256-entry (512-byte) constexpr `KIPC0001` opcode-to-route lookup table. The 16-byte `KIPC0002` header carries the 16-bit route directly while the daemon mirrors legacy `KIPC0001` responses for old clients. `klibd` replaces its monolithic opcode switch with an $O(1)$ `8×8` `[domain][verb]` handler matrix and bitmask `VaultAcl` write checks driven by `RouteCode::isWrite()` (`Write`/`Delete`/`Merge`). `VorClient` and `k-cli` resolve commands to `RouteCode` before socket I/O. CTest now runs 13 suites (adding `klib_routing`).

---

## 3. Repository Structure

```text
klib/
├── CMakeLists.txt                  # Unified C++23 build (klibd, k-cli, klib-redis, klib-http, klib.so, klib_tests)
├── README.md                       # Main documentation v2.9.0
├── ROADMAP.md                      # Roadmap and consolidated milestones
├── include/klib/
│   ├── core/                       # vor.hpp, memguard.hpp, platform.hpp, time.hpp, traits.hpp, viewers
│   ├── db/                         # vordb.hpp, overlay.hpp, wal.hpp, index.hpp
│   ├── fs/                         # vault.hpp (VORDB002/VORDB003), config.hpp (VORCFG01), inspector.hpp
│   ├── ipc/                        # protocol.hpp (KIPC0002/Routing), client.hpp (VorClient)
│   ├── math/                       # space.hpp (Real, R<N>, Tau, SpacetimePoint)
│   └── sys/                        # instant.hpp, hardware.hpp, moment.hpp
├── src/
│   ├── klibd.cpp                   # Resident system daemon (Layer 2)
│   ├── k_cli.cpp                   # BusyBox-style multifunction CLI suite
│   ├── redis.cpp                   # RESP2 Redis-compatible bridge (Layer 3)
│   └── http.cpp                    # REST/JSON bridge + embedded Web Panel (Layer 3)
├── py/                             # Native pybind11 bindings (klib.so)
├── sdk/python/
│   ├── klib_client.py              # Self-contained Python SDK (zero external dependencies)
│   ├── klib_store.py               # High-level layer (JSON tables, TTL cache)
│   └── klib_migrate.py             # JSON/NDJSON vault snapshots and RESP Redis import tool
├── deploy/
│   ├── docker/
│   │   ├── Dockerfile              # Multi-stage non-root OCI image (amd64/arm64)
│   │   ├── docker-compose.yml      # klibd + klib-http + klib-redis + volumes + .x configs
│   │   ├── klib-entrypoint.sh      # Role defaults and optional sealed config wiring
│   │   └── klib-healthcheck.sh     # Authenticated GET /v1/health probe
│   └── k8s/
│       └── statefulset.yaml        # StatefulSet + PVC + Service (single-node/edge)
├── tests/                          # CTest suite (13 suites: unit, config, inspector, routing, overlay, migration, integration, security and platform)
├── systemd/
│   ├── klibd.service               # systemd service for the IPC core
│   ├── klib-http.service           # systemd service for the HTTP Plasma Membrane
│   └── klib-redis.service          # systemd service for the RESP bridge
└── PDF/                            # Versioned technical architecture documentation
```

---

## 4. Dependencies, Build, Installation and Tests

### Actual dependencies

* **C++23 compiler** (GCC 14 on Debian 13) and **CMake ≥ 3.25**; compiled with `-O3 -march=native`.
* **Eigen3 ≥ 3.4** (`find_package(Eigen3 3.4 REQUIRED NO_MODULE)`): included by `include/klib/math/analysis.hpp` and `py/math.cpp` and propagated through `klib_headers`.
* **Python 3.13** (`Interpreter` and `Development`) and **pybind11**: required to configure the project, even when only building the C++ binaries.
* **Threads** (POSIX) for the daemon, bridges and tests.
* Layer 1/2 headers are *header-only* under `include/klib/`.

### Build and tests

```bash
# 1. Configure (generates compile_commands.json) and build
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
cmake --build build -j$(nproc)

# 2. Run the complete suite (13 suites: vor, vordb, wal, vault, config, inspector, routing, ipc, overlay, http, security, platform, migrate)
ctest --test-dir build --output-on-failure

# 3. Verify the native module before installing
PYTHONPATH=build python3 -c "import klib"
```

`compile_commands.json` is only generated with `-DCMAKE_EXPORT_COMPILE_COMMANDS=ON` (the repository contains a symlink to `build/compile_commands.json`).

### Installation and deployment

```bash
# Install binaries, native module klib.so and Python package klib_sdk
sudo cmake --install build
```

Installation uses absolute paths: binaries in `/usr/local/bin`, native module `klib.so` in `${Python3_SITEARCH}` and the Python SDK as package `klib_sdk` in `${Python3_SITELIB}/klib_sdk` (so it does not shadow `klib.so`, because on Debian `SITEARCH` and `SITELIB` are equal). For packaging/testing under another prefix use `DESTDIR` (for example `DESTDIR=/tmp/stage cmake --install build`); `--prefix` does not relocate those absolute paths.

```bash
# Generate HTTP boundary token (256 bits)
sudo mkdir -p /etc/klibd
echo "KLIB_HTTP_TOKEN=$(openssl rand -hex 32)" | sudo tee /etc/klibd/http.token > /dev/null
sudo chown kvrvkhvn:klibd /etc/klibd/http.token
sudo chmod 640 /etc/klibd/http.token

# Enable systemd services
sudo cp systemd/klibd.service systemd/klib-http.service /etc/systemd/system/
sudo systemctl daemon-reload
sudo systemctl enable --now klibd.service klib-http.service
```

#### Container deployment (`deploy/`)

The deployment assets add zero bytes to the C++ binaries. The multi-stage image builds with `KLIB_ENABLE_NATIVE_OPT=OFF` so the same image runs on `linux/amd64` and `linux/arm64`.

```bash
# Build the multi-binary OCI image (non-root UID/GID 10001)
docker build -f deploy/docker/Dockerfile -t klib:2.9.0 .

# Or run the full stack: klibd + klib-http + klib-redis on an internal network
KLIB_HTTP_TOKEN="$(openssl rand -hex 32)" \
KLIB_REDIS_TOKEN="$(openssl rand -hex 32)" \
docker compose -f deploy/docker/docker-compose.yml up -d --build

# Optional sealed .x configs: drop acl.x, http.token.x, redis.token.x into
# deploy/docker/config/ (mounted read-only at /etc/klibd inside the containers)
k-cli config compile acl.conf --kind acl -o deploy/docker/config/acl.x
k-cli config compile http.token --kind token -o deploy/docker/config/http.token.x
```

Persistent data lives in the `klib_data` volume (`/var/lib/klibd`) and the shared socket in `klib_run` (`/run/klibd`). Ports bind to `127.0.0.1` by default. `klibd` runs with `memlock` unlimited; the image `HEALTHCHECK` calls authenticated `GET /v1/health` on `klib-http`.

For single-node/edge Kubernetes or k3s:

```bash
kubectl create secret generic klib-config \
  --from-file=acl.x=deploy/docker/config/acl.x \
  --from-file=http.token.x=deploy/docker/config/http.token.x \
  --from-file=redis.token.x=deploy/docker/config/redis.token.x
kubectl apply -f deploy/k8s/statefulset.yaml
```

The manifest creates a `PersistentVolumeClaim` (`klibd-data`), headless `Service` (`klibd`) and single-replica `StatefulSet` with `klibd`, `klib-http` and `klib-redis` containers sharing an `emptyDir` socket, liveness/readiness probes and non-root/read-only-rootfs security contexts.

---

## 5. Security and Access Control

### Layer 2 — IPC and vaults

* The Unix socket `/run/klibd/vortex.sock` is created with **`0660`** permissions (owner/group), and `systemd` reserves `/run/klibd` with `RuntimeDirectoryMode=0770`. **There is no automatic per-UID isolation**: all processes with access to the socket (same group) share the vault namespace.
* Granular access control is **optional** and enabled with `klibd --acl-file PATH`. The daemon obtains the client's real UID through `SO_PEERCRED` and applies per-line rules:
  * `<uid> = <vault>:rw|<vault>:ro[, ...]`
  * `<uid> = *` or `<uid> = * :rw|:ro` as a wildcard for all vaults.
  * Without `--acl-file`, any client with access to the socket can operate on any vault.
* ACL and token files may be plain text or sealed `VORCFG01` (`.x`) artifacts. Detection is by the `VORCFG01` magic; `k-cli config compile` seals a file (`0600`) and `k-cli config show` validates and displays it. Corrupted or malformed sealed files fail closed on startup (`klibd`, `klib-http`, `klib-redis`) instead of falling back to plain text.
* On disk, vaults are stored as `<vault>.k` (`VORDB002`, or `VORDB003` when overlay tombstones/table modes are present) and `<vault>.w` (`VORWAL01`) **without UID prefixes**; `klibd` ignores the UID when constructing the internal file name. Overlay `base` files are loaded read-only, never modified or saved, and never get a base `.w` created; only explicit controlled promotion (`MERGE_OVERLAY` targeting `base`) atomically replaces the base snapshot.
* "Encryption" of RAM and `.k` files is XOR obfuscation with a session key plus FNV-1a integrity: it is not authenticated cryptographic encryption. The `KIPC0002` IPC protocol packs the 9-bit `RouteCode` (`[Domain|Verb|Mode]`, upper 7 bits reserved for protocol flags) in a 16-byte header and still accepts legacy `KIPC0001` frames through the constexpr 512-byte translation table (responses mirror the client version). It validates a maximum 32 MiB payload, 15 s timeouts and up to 128 concurrent clients.

### Layer 3 — HTTP and Redis

* **`klib-http`** requires a `Bearer` token of at least 32 characters from `KLIB_HTTP_TOKEN` or `--token-file` (default `/etc/klibd/http.token`, with format `KLIB_HTTP_TOKEN=...` or plain-text token) and compares it in constant time. `/v1/*` and `/ui/app.js` require `Authorization: Bearer` or the `klib_session` session cookie (`HttpOnly; SameSite=Strict`) issued by `POST /ui/login`. **`/` and `/ui` publicly serve a minimal login shell without routes, endpoints or version**, and only return the full HTML panel when authenticated; the panel JS uses `sessionStorage` to remember the selected vault. All responses include hardening headers (`Content-Security-Policy` with `script-src 'self'`, `X-Frame-Options: DENY`, `X-Content-Type-Options: nosniff`, `Cache-Control: no-store`, `Referrer-Policy: no-referrer`, `Permissions-Policy`). Limits: 15 s deadline, 128 clients, 64 KiB headers, 64 headers and 1 MiB body; in queries, `limit` and `last` use **`100` by default and a maximum of `1000`** (out-of-range values are clamped; non-numeric values return `400`).
* **`klib-redis`** translates RESP2 to `dbN` tables (`SELECT` from `0` to `63`, TTL in the auxiliary key `__ttl__:<key>`). Supports optional authentication: token from `KLIB_REDIS_TOKEN` or `--token-file` (format `KLIB_REDIS_TOKEN=...` or plain text; if configured it must be ≥ 32 characters). With a token active, the client must send `AUTH <token>` before operating (constant-time comparison; `NOAUTH` / `WRONGPASS` responses); without a token, `AUTH` is not configured. Default limits: 1024 arguments per command, maximum 1 MiB bulk, maximum 8 KiB line, 15 s client timeout, 128 concurrent clients and `KEYS`/`DBSIZE` listings capped at 1000 elements.

---

## 6. Quick Usage Reference

### A. REST/JSON API (`klib-http` on `127.0.0.1:8085`)

`GET /` shows the login shell; after authenticating with the token, the observability panel is served. `GET /v1/health` returns the service version (`2.9.0`).

```bash
export KLIB_HTTP_TOKEN=$(grep '^KLIB_HTTP_TOKEN=' /etc/klibd/http.token | cut -d= -f2)

# mlock memory telemetry (16 KiB pages) and RPi 5 hardware
curl -s -H "Authorization: Bearer $KLIB_HTTP_TOKEN" http://127.0.0.1:8085/v1/stats
curl -s -H "Authorization: Bearer $KLIB_HTTP_TOKEN" http://127.0.0.1:8085/v1/hardware

# List with limit (100 default, maximum 1000)
curl -s -H "Authorization: Bearer $KLIB_HTTP_TOKEN" \
  "http://127.0.0.1:8085/v1/kv/sensors?limit=100"

# Store an R3 vector and a Moment snapshot
curl -s -X PUT -H "Authorization: Bearer $KLIB_HTTP_TOKEN" \
  -d '{"type":"r3","value":[1.5,-2.0,9.81]}' \
  http://127.0.0.1:8085/v1/kv/sensors/accelerometer

curl -s -X PUT -H "Authorization: Bearer $KLIB_HTTP_TOKEN" \
  -d '{"type":"moment","value":"checkpoint_rpi5"}' \
  http://127.0.0.1:8085/v1/kv/sensors/status
```

`/v1/stats` returns the English telemetry keys `page_size_bytes`, `mlock_locked_blocks`, `dump_excluded_blocks`, `mlock_degradations` and `active_vaults` (along with `vault` and `total_records`).

Overlay administration is available under `/v1/overlay/{view}` (`POST` with `{"upper":"...","base":"..."}` to mount, `GET` for status, `DELETE` to unmount) and `POST /v1/overlay/{view}/merge` (optional `{"target":"..."}`; empty target promotes into the upper vault and detaches, `base` performs controlled promotion, or a new name writes a standalone snapshot).

```bash
# Mount an overlay view, write through it, inspect it, then merge it
curl -s -X POST -H "Authorization: Bearer $KLIB_HTTP_TOKEN" \
  -d '{"upper":"work","base":"prod"}' http://127.0.0.1:8085/v1/overlay/prod_view
curl -s -X PUT -H "Authorization: Bearer $KLIB_HTTP_TOKEN" \
  -d '{"type":"string","value":"staged"}' \
  "http://127.0.0.1:8085/v1/kv/sensors/k1?vault=prod_view"
curl -s "http://127.0.0.1:8085/v1/overlay/prod_view" \
  -H "Authorization: Bearer $KLIB_HTTP_TOKEN"
curl -s -X POST -H "Authorization: Bearer $KLIB_HTTP_TOKEN" \
  -d '{"target":"prod"}' http://127.0.0.1:8085/v1/overlay/prod_view/merge
```

### B. RESP/Redis Bridge (`klib-redis` on `127.0.0.1:6379`)

```bash
KLIB_REDIS_TOKEN="$(openssl rand -hex 32)" klib-redis --vault redis
# or: klib-redis --vault redis --token-file /etc/klibd/redis.token

redis-cli -a "$KLIB_REDIS_TOKEN" -p 6379 SET my_key value
redis-cli -a "$KLIB_REDIS_TOKEN" -p 6379 GET my_key
```

### C. Python SDK (`klib_sdk`) and native module (`klib`)

After `cmake --install`, the SDK is imported as package `klib_sdk` (it is also available from the source tree under `sdk/python/`). `KlibClient` speaks HTTP to `klib-http`, not IPC or native bindings:

```python
from klib_sdk.klib_client import KlibClient

cli = KlibClient(vault="my_service")
cli.create_table("sessions")
cli.put("sessions", "node_pos", (10.5, -3.2, 42.0))
cli.capture_moment("sessions", "start_snap", label="startup")
cli.save()
```

The native module `klib.so` exposes the C++ utilities from `math`, `sys` and `core` via `pybind11` (`import klib` with `PYTHONPATH=build` before installing, or from *site-packages* after installing).

#### Portable snapshots and Redis migration (`klib_migrate`)

`sdk/python/klib_migrate.py` is a standalone zero-dependency tool (Python stdlib + `klib_sdk`) that talks to `klib-http`, so it can move data without stopping `klibd`. JSON and NDJSON snapshots preserve typed values (`i64`, `f64`, `bool`, `string`, `r3`, `moment`, `bytes`) and exported timestamps; imported records receive fresh daemon timestamps. It also imports live Redis string keys over RESP2 (`SCAN`/`TYPE`/`GET`/`PTTL`), preserving TTLs in the `__ttl__:<key>` auxiliary keys used by `klib-redis`.

```bash
# Export a vault to portable JSON or streaming NDJSON
python3 sdk/python/klib_migrate.py export --vault prod -o prod.json
python3 sdk/python/klib_migrate.py export --vault prod -o prod.ndjson --format ndjson

# Import a snapshot into another vault/container
python3 sdk/python/klib_migrate.py import --vault prod_restored -i prod.json

# Import live string keys from an existing Redis server (optional AUTH/db/pattern)
python3 sdk/python/klib_migrate.py import-redis \
  --url http://127.0.0.1:8085 --vault redis_import --table imported \
  --host 127.0.0.1 --port 6379 --db 0 --match '*'
```

As installed package `klib_sdk`, the same helpers are available as `from klib_sdk import export_vault, import_snapshot, import_redis` and `python3 -m klib_sdk.klib_migrate ...`.

### D. CLI Tool (`k-cli` / `k-*` aliases)

```bash
k-ping
k-stats
k-put api_key "secret_123" --vault prod --type str
k-get api_key --vault prod
k-save --vault prod

# Sealed configuration (.x) and cold read-only inspection
k-cli config compile acl.conf --kind acl -o acl.x
k-cli config show acl.x
k-cli inspect /var/lib/klibd/prod.k --table sessions --key node_pos --json

# Overlay vaults (base is loaded read-only; mutations go to upper)
k-cli overlay mount prod_view work prod
k-cli --vault prod_view put api_key "staged" --table sessions
k-cli overlay status prod_view
k-cli overlay merge prod_view prod   # controlled promotion into base (or omit target for upper)
k-cli overlay unmount prod_view
```

`klibd` can also mount overlays at startup with `--overlay <view>:<upper>:<base>` (or shorthand `--overlay <upper>:<base>`). Overlay key/table tombstones and table modes are stored in `VORDB003` upper snapshots and replayed from `VORWAL01` (`TOMBSTONE_KEY` `0x05`, `TOMBSTONE_TABLE` `0x06`, `CREATE_TABLE` `0x07`, `CLEAR_OVERLAY` `0x08`); merged snapshots are clean `VORDB002` vaults.

---

## 7. Roadmap

See `ROADMAP.md` for details.

* **Completed — `v2.6.0`:** cold read-only `k-inspect` for `.k`/`.w` files (FNV-1a verification, metrics, text/JSON) and `VORCFG01` sealed `.x` configuration with `k-cli config` (`compile` / `show`).
* **Completed — `v2.7.0`:** overlay vaults (`base:ro` + `upper:rw`) with key/table tombstones, `VORDB003` overlay snapshots, `VORWAL01` tombstone operations, `klibd --overlay`, IPC/CLI/HTTP overlay administration and atomic `MERGE_OVERLAY` promotion.
* **Completed — `v2.8.0`:** zero-copy `VorData::ingestBinary` spans, multi-stage non-root OCI image/Docker Compose/Kubernetes StatefulSet manifests under `deploy/`, and `klib_migrate.py` JSON/NDJSON snapshots plus RESP2 Redis import with TTL preservation. CTest now runs 12 suites (adding `klib_migrate`).
* **Completed — `v2.9.0`:** `KIPC0002` 3×3-bit `[Domain|Verb|Mode]` `RouteCode` routing, 512-byte constexpr `KIPC0001` compatibility table, $O(1)$ `8×8` dispatch matrix and bitmask ACL write checks; CTest now runs 13 suites (adding `klib_routing`).
* **Next — `v2.10.0`:** Vorak rebrand and MIT License.
* **`v3.0.0+`:** encrypted inter-node transport (`klib/net`) and clustering, multi-language SDKs/translators, and advanced operations with verified backups.

#!/usr/bin/env python3
"""Generate the versioned technical architecture PDF for Vork v3.2.1.

The document covers the consolidated architecture and, in detail, the v3.0.0
to v3.2.1 additions: encrypted inter-node transport, cluster membership and
anti-entropy replication, zero-dependency SDKs, verified backups, VORDB004
master-key envelopes and hot rekey, latency metrics and k-visualize, plus the
v3.2.1 hot-path copy reduction, locked-scope cleanup and tombstone pruning.
"""

from __future__ import annotations

import html
import sys
from pathlib import Path

import weasyprint


def build_html() -> str:
    return """<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="UTF-8">
<style>
  @page {
    size: A4;
    margin: 16mm 15mm 17mm 15mm;
    @bottom-center { content: "Vork v3.2.1 · Technical Architecture"; font-size: 8pt; color: #64748b; }
  }
  body { font-family: sans-serif; color: #1e293b; line-height: 1.38; font-size: 9.4pt; }
  .header { border-bottom: 3px solid #0284c7; padding-bottom: 10px; margin-bottom: 14px; }
  h1 { color: #0f172a; font-size: 19pt; margin: 0 0 4px 0; }
  .sub { color: #64748b; font-size: 8.8pt; }
  h2 { color: #0369a1; font-size: 12.5pt; border-left: 4px solid #0284c7; padding-left: 8px; margin-top: 16px; margin-bottom: 7px; break-after: avoid; }
  h3 { color: #0f172a; font-size: 10.2pt; margin: 11px 0 4px 0; break-after: avoid; }
  p { margin: 4px 0 6px 0; text-align: justify; }
  ul { margin: 4px 0 7px 18px; padding: 0; }
  li { margin-bottom: 3px; }
  table { width: 100%; border-collapse: collapse; margin: 6px 0 10px 0; font-size: 8.5pt; }
  th { background: #0f172a; color: #fff; text-align: left; padding: 6px 7px; }
  td { border: 1px solid #cbd5e1; padding: 5px 7px; vertical-align: top; }
  tr { break-inside: avoid; }
  tr:nth-child(even) { background: #f8fafc; }
  .ok { color: #15803d; font-weight: bold; }
  .plan { color: #b45309; font-weight: bold; }
  .card { background: #f1f5f9; border-left: 3px solid #0284c7; padding: 7px 10px; margin-bottom: 7px; break-inside: avoid; }
  .card strong { color: #0f172a; }
  .two { display: flex; gap: 8px; }
  .two > div { flex: 1; }
  code { background: #e2e8f0; padding: 1px 3px; border-radius: 3px; font-family: monospace; font-size: 8.2pt; }
  pre { background: #0f172a; color: #e2e8f0; padding: 8px 10px; border-radius: 4px; font-family: monospace; font-size: 7.8pt; white-space: pre-wrap; break-inside: avoid; }
  .small { font-size: 8.2pt; color: #475569; }
</style>
</head>
<body>

<div class="header">
  <h1>Vork · Technical Architecture v3.2.1</h1>
  <div class="sub">C++23 · Zero external C++ crypto dependencies · Raspberry Pi 5 / Debian 13 (ARM64) · Python 3.13 · MIT License</div>
</div>

<h2>1. Executive Summary and Cellular Layers</h2>
<p><strong>Vork</strong> (formerly <code>klib</code>) is a hardened in-memory storage, verified persistence, encrypted inter-node clustering and local/remote gateway ecosystem. Since v3.0.0 it closes the distributed gap-junction layer while preserving the zero-dependency core and on-disk/wire compatibility.</p>
<table>
  <tr><th>Layer</th><th>Modules / Binaries</th><th>Responsibility (v3.2.1)</th><th>Status</th></tr>
  <tr><td><strong>Layer 1</strong><br>Cell Nucleus</td><td><code>core/</code>, <code>math/</code>, <code>sys/</code>, <code>db/</code>, <code>fs/</code>, <code>storage/</code></td><td><code>VorDB</code> multi-table engine, <code>mlock</code>/<code>MADV_DONTDUMP</code>, <code>VORWAL01</code>, <code>VORDB002</code>/<code>VORDB003</code>/<code>VORDB004</code> vaults, overlays, <code>VORCFG01</code> sealed configs, cold inspector, verified backups, hot rekey, latency metrics.</td><td class="ok">CLOSED</td></tr>
  <tr><td><strong>Layer 2</strong><br>Nuclear Membrane</td><td><code>ipc/</code>, <code>vorkd</code>, <code>VorClient</code>, <code>vork-cli</code></td><td>Unix socket IPC with <code>KIPC0002</code> 3×3-bit <code>[Domain|Verb|Mode]</code> routing, <code>KIPC0001</code> ingress translation, <code>8×8</code> O(1) dispatch, bitmask UID ACL, BusyBox <code>k-*</code> CLI.</td><td class="ok">CLOSED</td></tr>
  <tr><td><strong>Layer 1.5</strong><br>Gap Junction Network</td><td><code>net/</code>, <code>cluster/</code>, <code>vorkd</code> cluster service</td><td>Mutually authenticated X25519 + PSK encrypted TCP transport, ChaCha20-Poly1305 frames, SWIM-style membership over HLC/LWW replication, anti-entropy digest sync with tombstones, optional majority/quorum writes.</td><td class="ok">CLOSED</td></tr>
  <tr><td><strong>Layer 3</strong><br>Plasma Membrane</td><td><code>vork-http</code>, <code>vork-redis</code>, Python/TypeScript/Go/Rust SDKs, <code>vork.so</code></td><td>REST/JSON with CSP/ACL/session auth, RESP2 bridge with optional AUTH, Prometheus/JSON metrics, zero-dependency SDKs, <code>pybind11</code> module.</td><td class="ok">CLOSED</td></tr>
</table>

<h2>2. Evolution v3.0.0 → v3.2.1</h2>
<div class="card"><strong>v3.0.0 — Encrypted clustering and resilience.</strong> Added <code>vork::net</code> (self-contained crypto + secure channel + TCP transport) and <code>vork::cluster</code> (SWIM membership, HLC/LWW replication, anti-entropy, quorum writes). CTest: 15 suites.</div>
<div class="card"><strong>v3.1.0 — Multi-language SDKs.</strong> Added zero-dependency TypeScript/JS (Node 18+ ESM + <code>.d.ts</code>), Go (stdlib only) and Rust (<code>std</code> only) SDKs over <code>vork-http</code> with Python parity and cluster/overlay parity. CTest: 16 suites.</div>
<div class="card"><strong>v3.2.0 — Verified backups, key rotation, metrics, visualizer.</strong> Added <code>vork_storage</code> with <code>VORKBKP1</code> manifests and online/offline verification, the <code>VORDB004</code> ChaCha20-Poly1305 envelope with hot atomic rekey, p50/p95/p99 per-operation/per-route latency metrics (JSON + Prometheus) and <code>k-visualize</code>. CTest: 17 suites.</div>
<div class="card"><strong>v3.2.1 — Hot-path cleanup, tombstone pruning, warning audit.</strong> Reusable <code>SecureChannel</code> framing buffers, <code>std::span</code>/<code>std::string_view</code> replication and backup parsing paths, snapshotting/encryption and cluster quorum dispatch outside vault locks, periodic pruning of expired replication tombstones on anti-entropy cycles even without peers, and warning-free GCC/Clang <code>-Wall -Wextra -Wpedantic</code> builds. CTest: 17 suites (with new tombstone TTL regression cases).</div>

<h2>3. Encrypted Inter-Node Transport (v3.0.0)</h2>
<p>The transport lives in <code>include/vork/net/</code> and <code>src/net/</code> and is implemented in pure C++23 without OpenSSL or libsodium. Build option <code>VORK_CRYPTO_BACKEND=BUILTIN</code> (default) is the compile-time extension point for future backends.</p>
<table>
  <tr><th>Primitive</th><th>Standard</th><th>Implementation notes</th></tr>
  <tr><td>SHA-256 / HMAC / HKDF</td><td>FIPS 180-4, RFC 2104/4231, RFC 5869</td><td>Streaming SHA-256, constant-time MAC comparisons, HKDF-Extract/Expand with labels.</td></tr>
  <tr><td>X25519</td><td>RFC 7748</td><td>16×16-bit portable limb field arithmetic (MSVC-safe, no <code>__int128</code>), all-zero shared-secret rejection.</td></tr>
  <tr><td>ChaCha20-Poly1305</td><td>RFC 8439</td><td>AEAD with detached 16-byte tag, header as AAD, verify-before-decrypt.</td></tr>
  <tr><td>CSPRNG</td><td><code>vork::platform</code></td><td><code>getrandom</code>/<code>/dev/urandom</code>, <code>arc4random_buf</code>, <code>BCryptGenRandom</code>.</td></tr>
</table>
<h3>Mutual handshake and session keys</h3>
<pre>Client -> Server: "VKH1" || client_ephemeral_pub || client_nonce
Server -> Client: "VKH1" || server_ephemeral_pub || server_nonce || server_proof
Client -> Server: client_proof

shared = X25519(client_ephemeral_priv, server_ephemeral_pub)
ikm    = shared || cluster_key (32 bytes)
salt   = client_nonce || server_nonce
c2s_key, s2c_key, client_proof_key, server_proof_key = HKDF-SHA256(ikm, salt, labels)
server_proof = HMAC-SHA256(server_proof_key, transcript)
client_proof = HMAC-SHA256(client_proof_key, transcript || server_proof)</pre>
<ul>
  <li><strong>Forward secrecy:</strong> fresh ephemeral X25519 key pairs and 32-byte nonces per session; long-term <code>VORK_CLUSTER_KEY</code> is only mixed into HKDF.</li>
  <li><strong>Mutual authentication:</strong> proof verification is constant-time; wrong keys or MitM key substitution fail before traffic is accepted.</li>
  <li><strong>AEAD framing:</strong> 16-byte header <code>"VKF1" || sequence_be64 || length_be32</code> is authenticated as AAD; nonce is <code>0x00000000 || sequence_be64</code>; strict monotonic sequence numbers reject replay, gaps and reordering; frame size is configurable.</li>
  <li><strong>Transport:</strong> <code>TcpListener</code>/<code>TcpConnector</code> over <code>vork::platform</code> (<code>SocketHandle</code>, <code>wait_readable</code>, timeouts, <code>set_tcp_nodelay</code>) deliver authenticated <code>SecureChannel</code> connections.</li>
</ul>

<h2>4. Cluster Layer (v3.0.0)</h2>
<ul>
  <li><strong>Membership:</strong> HELLO/GOSSIP SWIM-style heartbeats with <code>ALIVE</code>/<code>SUSPECT</code>/<code>DEAD</code> transitions and configurable heartbeat/suspect/dead timers.</li>
  <li><strong>Replication:</strong> deterministic LWW ordering keyed by hybrid logical clock <code>(physical_ns, logical, node_id)</code>; peer reconnect and periodic anti-entropy exchanges compact key/version digests and synchronizes missed PUT/UPDATE/DEL mutations.</li>
  <li><strong>Tombstones:</strong> deletion tombstones are retained for <code>VORK_CLUSTER_TOMBSTONE_TTL_MS</code> (24 h default) so stale partitions cannot resurrect deleted keys; periodic anti-entropy cycles prune expired tombstones even when no peers are alive, while unexpired tombstones continue suppressing stale resurrections.</li>
  <li><strong>Quorum writes:</strong> <code>VORK_CLUSTER_WRITE_QUORUM=async|majority|quorum</code> with <code>VORK_CLUSTER_ACK_TIMEOUT_MS</code>; failures return <code>cluster write quorum not reached</code>.</li>
</ul>
<table>
  <tr><th>Setting</th><th>Default / format</th></tr>
  <tr><td><code>VORK_CLUSTER_ENABLED</code></td><td><code>false</code>; requires <code>VORK_CLUSTER_KEY</code> (64 hex or 32+ char secret hashed with SHA-256)</td></tr>
  <tr><td><code>VORK_NODE_ID</code>, <code>VORK_CLUSTER_BIND</code>, <code>VORK_CLUSTER_ADVERTISE</code>, <code>VORK_CLUSTER_SEEDS</code></td><td><code>[A-Za-z0-9_.:-]</code> ≤128; default bind <code>0.0.0.0:7946</code>; comma-separated seed list</td></tr>
  <tr><td><code>VORK_CLUSTER_HEARTBEAT_MS</code> / <code>SUSPECT_MS</code> / <code>DEAD_MS</code></td><td>200 / 1000 / 2500 ms</td></tr>
  <tr><td><code>VORK_CLUSTER_SYNC_INTERVAL_MS</code> / <code>TOMBSTONE_TTL_MS</code></td><td>5000 / 86400000 ms</td></tr>
  <tr><td><code>VORK_CLUSTER_WRITE_QUORUM</code> / <code>ACK_TIMEOUT_MS</code></td><td><code>async</code>, <code>majority</code>, <code>quorum</code> / 2000 ms</td></tr>
</table>
<p>Diagnostics: <code>CLUSTER_STATUS</code>, <code>vork-cli cluster status|sync</code>, <code>GET /v1/cluster/status</code> and <code>POST /v1/cluster/sync</code> expose peers, <code>mutations_sent</code>, <code>mutations_received</code>, <code>conflicts_resolved</code>, <code>anti_entropy_syncs</code>, <code>replication_lag_ms</code>, <code>tracked_keys</code>, <code>write_mode</code> and <code>ack_timeout_ms</code>.</p>

<h2>5. Zero-Dependency SDKs (v3.1.0)</h2>
<table>
  <tr><th>SDK</th><th>Location</th><th>Dependencies / Transport</th><th>API highlights</th></tr>
  <tr><td>Python</td><td><code>sdk/python/</code> (<code>vork_sdk</code>)</td><td>stdlib HTTP (<code>urllib</code>); installed package + <code>vork_migrate.py</code></td><td><code>VorkClient</code>/<code>VorkStore</code>, typed values, queries, TTL cache, cluster/overlay/admin operations.</td></tr>
  <tr><td>TypeScript/JavaScript</td><td><code>sdk/typescript/</code></td><td>Node 18+ ESM, <code>fetch</code>, no build step; <code>src/index.d.ts</code></td><td><code>VorkClient</code>/<code>VorkStore</code>, <code>node:test</code> suite, camelCase methods.</td></tr>
  <tr><td>Go</td><td><code>sdk/go/</code></td><td>stdlib only; module <code>git.casa.kk/Cpp/klib/sdk/go</code></td><td><code>NewClient</code>/<code>NewStore</code>, functional options, PascalCase methods.</td></tr>
  <tr><td>Rust</td><td><code>sdk/rust/</code></td><td><code>std</code> only (<code>TcpStream</code> + built-in JSON/HTTP/1.1)</td><td>Crate <code>vork-sdk</code>, <code>VorkClient</code>/<code>VorkStore</code>, snake_case methods.</td></tr>
</table>
<p>All SDKs normalise cache entries with server timestamps and mirror the HTTP surface: KV/r3/moment/bytes, tables, prefix/range/last scans, purge/delete, save, row queries, TTL cache with in-RAM fallback, cluster status/sync, overlay status/mount/unmount/merge, backup/backup-verify/rekey and metrics. <code>tests/test_sdks.py</code> launches cluster-enabled <code>vorkd</code> + <code>vork-http</code> and runs each available toolchain.</p>

<h2>6. Verified Backups, Master-Key Envelopes and Metrics (v3.2.0-v3.2.1)</h2>
<h3>Verified .k backups and VORKBKP1 manifests</h3>
<ul>
  <li>Atomic backup creation through <code>VAULT_BACKUP</code> / <code>vork-cli backup create</code> / authenticated <code>POST /v1/admin/backup</code>, writing an adjacent <code>&lt;file&gt;.k.manifest.json</code> (<code>VORKBKP1</code>).</li>
  <li>Manifest records SHA-256, size, container/inner format, encryption flag, UTC timestamp, table/key/tombstone counts and master-key fingerprint.</li>
  <li>Verification rejects magic/header/checksum/truncation/corruption and wrong-key decrypt failures without touching active vaults. Exposed via <code>VAULT_BACKUP_VERIFY</code>, <code>vork-cli backup verify</code>, <code>POST /v1/admin/backup/verify</code> and SDK <code>backup_verify</code>.</li>
</ul>
<h3>VORDB004 master-key envelope and hot rekey</h3>
<pre>VORDB004 layout:
  [ 0.. 7] magic "VORDB004"
  [ 8..23] 16-byte random salt
  [24..35] 12-byte ChaCha20-Poly1305 nonce
  [36..43] plaintext length (uint64 little-endian)
  [44..  ] ciphertext (inner standalone .k payload)
  [last16] Poly1305 tag
  key = HKDF-SHA256(master_key, salt, info="vork-vault-key-v1")
  AAD = 44-byte header</pre>
<ul>
  <li>Enabled with <code>vorkd --master-key-file</code>, <code>VORK_MASTER_KEY_FILE</code> or <code>VORK_MASTER_KEY</code> (64 hex with optional <code>hex:</code>/<code>0x</code>, or arbitrary non-empty secret hashed with SHA-256).</li>
  <li><code>VAULT_REKEY</code> / <code>vork-cli vault rekey</code> / <code>POST /v1/admin/rekey</code> serializes mutations, optionally creates a safety backup, writes and verifies a temporary sibling vault with the new key, atomically renames it, compacts the WAL and switches the active key. Old keys are rejected on reload.</li>
</ul>
<h3>Latency metrics and k-visualize</h3>
<ul>
  <li>Fixed atomic reservoirs per IPC operation and per HTTP route track requests, errors, mean, p50, p95, p99 and max in microseconds under <code>METRICS</code>, <code>vork-cli stats --latency [--json]</code>, <code>GET /v1/metrics</code> (JSON) and <code>GET /v1/metrics?format=prometheus</code>.</li>
  <li><code>include/vork/core/visualize.hpp</code> and <code>k-visualize</code>/<code>vork-cli visualize</code> poll HTTP nodes or IPC for telemetry, cluster topology and latency percentiles; Raylib GUI only with <code>VORK_ENABLE_MATH</code> + raylib, otherwise a dependency-free ASCII fallback.</li>
</ul>

<h2>7. On-Disk, Wire and Configuration Formats</h2>
<table>
  <tr><th>Format / magic</th><th>Purpose</th><th>Compatibility notes</th></tr>
  <tr><td><code>VORDB001</code>/<code>002</code>/<code>003</code>/<code>004</code></td><td>.k vaults: legacy, atomic multi-table, overlay metadata/tombstones, keyed envelope</td><td>Unkeyed saves stay <code>VORDB002</code>; plain vaults unchanged; <code>004</code> used only with master key.</td></tr>
  <tr><td><code>VORWAL01</code></td><td>Write-ahead log (.w) with FNV-1a + <code>fdatasync</code></td><td>Adds overlay ops <code>0x05</code>-<code>0x08</code>; existing opcodes preserved.</td></tr>
  <tr><td><code>KIPC0002</code> / <code>KIPC0001</code></td><td>IPC frames; 16-byte header, 32 MiB limit, 15 s timeout</td><td>9-bit route in header bytes 5..6; legacy frames translated via 512-byte constexpr table.</td></tr>
  <tr><td><code>VORCFG01</code> (.x)</td><td>Sealed ACL/token/generic config</td><td>XOR stream + FNV-1a + <code>0600</code>; corrupt files fail closed.</td></tr>
  <tr><td><code>VORKBKP1</code></td><td>Backup manifest JSON</td><td>SHA-256 + structural counts + key fingerprint.</td></tr>
  <tr><td><code>VKH1</code> / <code>VKF1</code></td><td>Secure-channel handshake and encrypted frame headers</td><td>X25519 + HKDF-SHA256 + ChaCha20-Poly1305, authenticated 16-byte frame header.</td></tr>
</table>

<h2>8. Deployment, Hardening and Security Boundaries</h2>
<ul>
  <li><strong>Systemd:</strong> <code>vorkd</code> runs as <code>kvrvkhvn:vork</code> with <code>RuntimeDirectory=vorkd</code> (<code>0770</code>), <code>StateDirectory=vorkd</code>, <code>LimitMEMLOCK=infinity</code>, <code>ProtectSystem=strict</code> and read-only home. <code>vork-http</code> adds <code>PrivateTmp</code>, <code>RestrictAddressFamilies</code> and <code>MemoryDenyWriteExecute</code>.</li>
  <li><strong>Containers/Kubernetes:</strong> multi-stage non-root OCI image (UID/GID 10001, amd64/arm64, <code>VORK_ENABLE_NATIVE_OPT=OFF</code>), Docker Compose stack with internal network and sealed <code>.x</code> mounts, single-replica StatefulSet with PVC/Service/health probes.</li>
  <li><strong>IPC/HTTP/Redis:</strong> optional per-UID bitmask ACL via <code>--acl-file</code>; HTTP Bearer/session auth with per-token vault ACL and CSP hardening; Redis optional AUTH with 32+ character tokens and strict RESP limits.</li>
  <li><strong>Crypto boundary:</strong> unkeyed RAM/.k and <code>.x</code> files remain XOR obfuscation + FNV-1a integrity, not AEAD. Use <code>VORDB004</code> master-key envelopes, encrypted <code>vork::net</code> transport and file permissions for cryptographic protection.</li>
  <li><strong>Hardening checklist:</strong> store <code>master.key</code> at <code>0600</code> and pass <code>--master-key-file</code> or <code>VORK_MASTER_KEY_FILE</code>; bind cluster/gateways to explicit interfaces (<code>VORK_CLUSTER_BIND</code>, <code>VORK_CLUSTER_ADVERTISE</code>, <code>--host</code>); rotate tokens and <code>VORK_CLUSTER_KEY</code>; keep verified backups + manifests before rekey.</li>
</ul>

<h2>9. Build, Verification and Test Matrix</h2>
<table>
  <tr><th>Suite</th><th>Coverage</th></tr>
  <tr><td><code>vor</code>, <code>vordb</code>, <code>wal</code>, <code>vault</code></td><td>Core geometry/traits, multi-table engine, WAL replay/durability, .k formats and overlays.</td></tr>
  <tr><td><code>config</code>, <code>inspector</code></td><td>Sealed <code>VORCFG01</code> and cold inspector for .k/.w.</td></tr>
  <tr><td><code>ipc</code>, <code>routing</code>, <code>overlay</code>, <code>http</code>, <code>security</code></td><td>KIPC v1/v2 route matrix and ACL, overlay lifecycle/merge, HTTP hardening, token/ACL fail-closed behavior.</td></tr>
  <tr><td><code>platform</code>, <code>net</code>, <code>cluster</code></td><td>Cross-platform primitives, RFC crypto vectors + secure channel tamper/replay, encrypted membership/replication/anti-entropy/quorum, tombstone TTL pruning and resurrection guards.</td></tr>
  <tr><td><code>ops</code> (<code>vork_ops_backups</code>)</td><td>Hot backup under concurrent writes, corrupt/truncated/wrong-key verification, rekey old-key rejection/new-key reload, metrics percentiles and CLI latency.</td></tr>
  <tr><td><code>vork_migrate</code>, <code>vork_sdks</code></td><td>JSON/NDJSON snapshots + RESP import; Python/Node/Go/Rust SDK integration against live daemon + HTTP bridge.</td></tr>
  <tr><td><code>vork_math_headers</code> (optional math mode)</td><td>Compiles every <code>include/vork/math/**/*.hpp</code> header with Eigen3.</td></tr>
</table>
<p class="small">Default build command: <code>cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DCMAKE_EXPORT_COMPILE_COMMANDS=ON -DVORK_ENABLE_NATIVE_OPT=OFF -DVORK_ENABLE_MATH=OFF</code>; verification: <code>ctest --test-dir build --output-on-failure</code> (17 default suites, 18 with <code>VORK_ENABLE_MATH=ON</code>).</p>

<h2>10. Roadmap After v3.2.1</h2>
<table>
  <tr><th>Release</th><th>Planned scope</th><th>Status</th></tr>
  <tr><td><code>v3.3.0</code></td><td>Witness node role without replicated data, <code>VORK_CLUSTER_SYNC_PREFIXES</code> replication filters, authenticated encrypted WAL (<code>VORWAL02</code>) with <code>VORDB004</code> key/HKDF and <code>VORWAL01</code> migration compatibility.</td><td class="plan">Planned</td></tr>
  <tr><td><code>v3.2.1+</code></td><td>Further distributed operations, observability extensions and backup retention policies.</td><td class="plan">Future</td></tr>
</table>

</body>
</html>
"""


def main() -> int:
    out_path = Path(sys.argv[1]) if len(sys.argv) > 1 else (
        Path(__file__).resolve().parent / "Vork_Arquitectura_v3.2.1.pdf"
    )
    out_path.parent.mkdir(parents=True, exist_ok=True)
    document = weasyprint.HTML(string=build_html())
    document.write_pdf(str(out_path))
    print(f"PDF generated successfully: {out_path}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

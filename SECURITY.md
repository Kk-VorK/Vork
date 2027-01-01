# Security Policy

## Supported versions

Security fixes are applied to the latest `v3.x` release line. The current
supported release is **Vork v3.2.1** (formerly `klib`).

## Reporting a vulnerability

Please do **not** open a public GitHub issue for suspected vulnerabilities.
Report them privately through GitHub Security Advisories for this repository
("Report a vulnerability" on the Security tab). Include:

- affected version and platform,
- a clear description of the issue and impact,
- reproduction steps or a proof of concept,
- any suggested mitigation.

We will acknowledge reports as soon as possible and coordinate disclosure.

## Security model and scope

### Memory locking and RAM protection

- Vork uses `mlock` and `MADV_DONTDUMP` where the platform supports them to
  keep vault pages resident and out of core dumps. On Linux, `vorkd` needs a
  sufficient `RLIMIT_MEMLOCK` (the provided systemd unit sets
  `LimitMEMLOCK=infinity`; containers request the `IPC_LOCK` capability).
- Locking can degrade on constrained hosts. `vorkd` reports
  `mlock_locked_blocks`, `dump_excluded_blocks` and `mlock_degradations` in
  telemetry (`/v1/stats`) so operators can detect reduced protection.
- Memory is wiped on cleanup paths (`Nuller`, secure zeroing) on a best-effort
  basis; the C++ runtime and kernel may still retain copies in swap or core
  dumps if the host is misconfigured.

### Encryption vs. obfuscation: `.x`, RAM and `.k`

- RAM payloads, unkeyed `.k` vault envelopes and sealed `.x` configuration
  files use XOR obfuscation with an FNV-1a integrity checksum. **This is not
  authenticated encryption (AEAD).** Keyed vaults (`VORDB004`, enabled with a
  master key or hot rekey) instead use HKDF-SHA256 and ChaCha20-Poly1305 with
  the header authenticated as AAD. XOR obfuscation provides obfuscation and accidental
  corruption detection, not confidentiality or authentication against an
  active attacker with file or memory access.
- `VORCFG01` (`.x`) files are sealed with a format-level XOR stream and FNV-1a
  checksum, written atomically with `0600` permissions, and corrupt `.x` files
  fail closed at startup. They must still be protected with filesystem
  permissions and secrets management.
- In v3.2.1, `VORDB004` master-key envelopes provide authenticated encryption
  for `.k` vaults when `--master-key-file` / `VORK_MASTER_KEY_FILE` /
  `VORK_MASTER_KEY` is configured (or after `vault rekey`), and the encrypted
  inter-node transport (`vork::net`) uses X25519 + HKDF-SHA256 +
  ChaCha20-Poly1305. Legacy `VORDB001`-`VORDB003` vaults and `.x` artifacts
  remain obfuscated rather than strongly encrypted; protect master-key files,
  `VORK_CLUSTER_KEY` and tokens with `0600` permissions and rotate them as
  described in the README.

### IPC, HTTP and Redis boundaries

- `vorkd` listens on a Unix domain socket with `0660` permissions. By default
  every process in the socket's group shares the vault namespace. Use
  `--acl-file` for per-UID read/write rules via `SO_PEERCRED`.
- The IPC frame parser enforces a 32 MiB limit, timeouts and a maximum of 128
  clients. Legacy `KIPC0001` frames are translated at ingress.
- `vork-http` requires a Bearer token from `VORK_HTTP_TOKEN` /
  `KLIB_HTTP_TOKEN` or `--token-file` (at least 32 characters, constant-time
  comparison) or a per-token/per-vault rule loaded from a sealed `VORCFG01`
  ACL (`--acl-file` / `VORK_ACL_FILE` / legacy `KLIB_ACL_FILE`). ACL rules
  enforce exact or wildcard vault access (`401 unauthorized`, `403
  forbidden_vault`) and read-only vs read/write methods (`403 read_only`), and
  reload on `SIGHUP` or file modification time changes. `/` and `/ui` expose
  only a minimal login shell without version or endpoint details. Responses
  include CSP and hardening headers.
- `vork-redis` supports optional `AUTH` with a token of at least 32 characters
  and enforces argument, line and bulk limits.
- Treat tokens, ACL files and sealed `.x` artifacts as secrets and never commit
  them to the repository.

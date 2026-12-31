/**
 * vork_client.js — Lightweight SDK for the REST/JSON Plasma Membrane
 * (vork-http v3.2.0). Zero external dependencies (Node.js 18+ standard
 * library only, using the built-in fetch API and node:fs for token files).
 */

import { readFileSync } from "node:fs";

export class VorkError extends Error {
  constructor(message, statusCode = 0) {
    super(message);
    this.name = "VorkError";
    this.statusCode = statusCode;
  }
}

export class VorkAuthError extends VorkError {
  constructor(message, statusCode = 401) {
    super(message, statusCode);
    this.name = "VorkAuthError";
  }
}

export class VorkNotFoundError extends VorkError {
  constructor(message, statusCode = 404) {
    super(message, statusCode);
    this.name = "VorkNotFoundError";
  }
}

function resolveTokenFile(tokenFile) {
  try {
    const text = readFileSync(tokenFile, "utf8");
    for (const raw of text.split(/\r?\n/)) {
      const line = raw.trim();
      if (!line || line.startsWith("#")) continue;
      if (line.startsWith("VORK_HTTP_TOKEN=")) {
        return line.slice("VORK_HTTP_TOKEN=".length).trim();
      }
      if (line.startsWith("KLIB_HTTP_TOKEN=")) {
        return line.slice("KLIB_HTTP_TOKEN=".length).trim();
      }
      return line;
    }
  } catch {
    // Missing/unreadable token files are reported by the constructor.
  }
  return "";
}

function resolveToken(token, tokenFile) {
  if (token) return token;
  const env = (process.env.VORK_HTTP_TOKEN || process.env.KLIB_HTTP_TOKEN || "").trim();
  if (env) return env;
  return resolveTokenFile(tokenFile);
}

function isByteArray(value) {
  return value instanceof Uint8Array || value instanceof ArrayBuffer;
}

function toUint8Array(value) {
  if (value instanceof Uint8Array) return value;
  return new Uint8Array(value);
}

function bytesToHex(value) {
  const bytes = toUint8Array(value);
  let out = "0x";
  for (const byte of bytes) {
    out += byte.toString(16).padStart(2, "0");
  }
  return out;
}

function hexToBytes(text) {
  const body = text.startsWith("0x") || text.startsWith("0X") ? text.slice(2) : text;
  if (body.length % 2 !== 0) {
    throw new VorkError("Invalid hex byte payload");
  }
  const out = new Uint8Array(body.length / 2);
  for (let i = 0; i < out.length; i += 1) {
    const byte = Number.parseInt(body.slice(i * 2, i * 2 + 2), 16);
    if (Number.isNaN(byte)) {
      throw new VorkError("Invalid hex byte payload");
    }
    out[i] = byte;
  }
  return out;
}

function decodeValue(type, value) {
  if (type === "bytes" && typeof value === "string") {
    return hexToBytes(value);
  }
  if (type === "r3" && Array.isArray(value) && value.length === 3) {
    return value.map((coord) => Number(coord));
  }
  return value;
}

function mapRecord(item) {
  return {
    key: String(item.key),
    type: String(item.type),
    value: item.value,
    timestamp_ns: Number(item.timestamp_ns ?? 0),
  };
}

export class VorkClient {
  /**
   * @param {object} [options]
   * @param {string} [options.baseUrl]
   * @param {string} [options.token]
   * @param {string} [options.vault]
   * @param {string} [options.tokenFile]
   * @param {number} [options.timeout]
   */
  constructor(options = {}) {
    const {
      baseUrl = "http://127.0.0.1:8085",
      token = null,
      vault = "default",
      tokenFile = "/etc/vorkd/http.token",
      timeout = 5.0,
    } = options;
    this.baseUrl = String(baseUrl).replace(/\/+$/, "");
    this.vault = vault;
    this.timeout = timeout;
    this._token = resolveToken(token, tokenFile);
    if (!this._token || this._token.length < 32) {
      throw new VorkAuthError("Bearer token not configured or too short (<32 chars).");
    }
  }

  static inferPayload(value, forceType = null) {
    if (forceType) {
      if (forceType === "bytes" && isByteArray(value)) {
        return { type: "bytes", value: bytesToHex(value) };
      }
      if (forceType === "r3" && Array.isArray(value)) {
        return { type: "r3", value: value.map((coord) => Number(coord)) };
      }
      if (typeof value === "bigint") {
        if (value > BigInt(Number.MAX_SAFE_INTEGER) || value < BigInt(Number.MIN_SAFE_INTEGER)) {
          throw new VorkError("BigInt value exceeds the safe JSON integer range");
        }
        return { type: forceType, value: Number(value) };
      }
      return { type: forceType, value };
    }

    if (typeof value === "boolean") return { type: "bool", value };
    if (typeof value === "bigint") {
      if (value > BigInt(Number.MAX_SAFE_INTEGER) || value < BigInt(Number.MIN_SAFE_INTEGER)) {
        throw new VorkError("BigInt value exceeds the safe JSON integer range");
      }
      return { type: "i64", value: Number(value) };
    }
    if (typeof value === "number") {
      if (!Number.isFinite(value)) {
        throw new VorkError("Non-finite numbers cannot be stored in VorDB");
      }
      return Number.isInteger(value)
        ? { type: "i64", value }
        : { type: "f64", value };
    }
    if (isByteArray(value)) return { type: "bytes", value: bytesToHex(value) };
    if (
      Array.isArray(value) &&
      value.length === 3 &&
      value.every((coord) => typeof coord === "number" && Number.isFinite(coord))
    ) {
      return { type: "r3", value: value.map((coord) => Number(coord)) };
    }
    if (typeof value === "string") return { type: "string", value };
    return { type: "string", value: String(value) };
  }

  async _request(method, path, query = null, body = null) {
    const params = new URLSearchParams();
    params.set("vault", this.vault);
    if (query) {
      for (const [key, value] of Object.entries(query)) {
        if (value !== null && value !== undefined) {
          params.set(key, String(value));
        }
      }
    }
    const url = `${this.baseUrl}${path}?${params.toString()}`;
    const controller = new AbortController();
    const timer = setTimeout(
      () => controller.abort(),
      Math.max(1, Math.round(this.timeout * 1000)),
    );
    let response;
    try {
      response = await fetch(url, {
        method,
        headers: {
          Authorization: `Bearer ${this._token}`,
          "Content-Type": "application/json",
          Accept: "application/json",
        },
        body: body === null || body === undefined ? undefined : JSON.stringify(body),
        signal: controller.signal,
      });
    } catch (exc) {
      clearTimeout(timer);
      if (exc && exc.name === "AbortError") {
        throw new VorkError(`Request to ${this.baseUrl} timed out`);
      }
      throw new VorkError(`Connection error to ${this.baseUrl}: ${exc?.message ?? exc}`);
    }

    let raw;
    try {
      raw = await response.text();
    } finally {
      clearTimeout(timer);
    }

    let parsed = null;
    if (raw) {
      try {
        parsed = JSON.parse(raw);
      } catch {
        parsed = null;
      }
    }

    if (!response.ok) {
      let errMsg = parsed?.error ?? raw ?? response.statusText;
      if (parsed?.detail) errMsg = `${errMsg}: ${parsed.detail}`;
      if (response.status === 401) {
        throw new VorkAuthError(`Unauthorized: ${errMsg}`, 401);
      }
      if (response.status === 404) {
        throw new VorkNotFoundError(`Not found: ${errMsg}`, 404);
      }
      throw new VorkError(`HTTP error ${response.status}: ${errMsg}`, response.status);
    }
    if (!raw) return { ok: true };
    if (parsed === null) {
      throw new VorkError("Invalid JSON response from vork-http");
    }
    return parsed;
  }

  // --- Health, Telemetry and Persistence ---
  async ping() {
    return Boolean((await this._request("GET", "/v1/health")).ok);
  }

  async stats() {
    return this._request("GET", "/v1/stats");
  }

  async hardware() {
    const res = await this._request("GET", "/v1/hardware");
    return res.moment;
  }

  async save() {
    return Boolean((await this._request("POST", "/v1/save")).saved);
  }

  // --- Table Management ---
  async tables() {
    return [...((await this._request("GET", "/v1/tables")).tables ?? [])];
  }

  async create_table(table) {
    const encoded = encodeURIComponent(table);
    try {
      return Boolean((await this._request("POST", `/v1/tables/${encoded}`)).ok);
    } catch (exc) {
      if (exc instanceof VorkError && exc.statusCode === 400) return false;
      throw exc;
    }
  }

  async drop_table(table) {
    const encoded = encodeURIComponent(table);
    return Boolean((await this._request("DELETE", `/v1/tables/${encoded}`)).ok);
  }

  // --- Typed Key-Value Operations ---
  async put(table, key, value, typeHint = null) {
    const t = encodeURIComponent(table);
    const k = encodeURIComponent(key);
    const payload = VorkClient.inferPayload(value, typeHint);
    return this._request("PUT", `/v1/kv/${t}/${k}`, null, payload);
  }

  async capture_moment(table, key, label = "sdk_snapshot") {
    return this.put(table, key, label, "moment");
  }

  async get(table, key) {
    const t = encodeURIComponent(table);
    const k = encodeURIComponent(key);
    const res = await this._request("GET", `/v1/kv/${t}/${k}`);
    return decodeValue(res.type, res.value);
  }

  async delete(table, key) {
    const t = encodeURIComponent(table);
    const k = encodeURIComponent(key);
    return Boolean((await this._request("DELETE", `/v1/kv/${t}/${k}`)).deleted);
  }

  // --- Chronological and Prefix Queries ---
  async scan_prefix(table, prefix = "", limit = null) {
    const t = encodeURIComponent(table);
    const res = await this._request("GET", `/v1/kv/${t}`, { prefix, limit });
    return (res.items ?? []).map(mapRecord);
  }

  async last_n(table, n = 10) {
    const t = encodeURIComponent(table);
    const res = await this._request("GET", `/v1/kv/${t}`, { last: n });
    return (res.items ?? []).map(mapRecord);
  }

  async purge_before(table, beforeNs) {
    const t = encodeURIComponent(table);
    const res = await this._request("POST", `/v1/kv/${t}/purge`, null, {
      before_ns: beforeNs,
    });
    return Number(res.purged ?? 0);
  }

  // --- Cluster Diagnostics and Anti-Entropy ---
  async cluster_status() {
    const res = await this._request("GET", "/v1/cluster/status");
    return {
      enabled: Boolean(res.enabled),
      node_id: String(res.node_id ?? ""),
      bind_address: String(res.bind_address ?? ""),
      advertise_address: String(res.advertise_address ?? ""),
      heartbeat_ms: Number(res.heartbeat_ms ?? 0),
      suspect_timeout_ms: Number(res.suspect_timeout_ms ?? 0),
      dead_timeout_ms: Number(res.dead_timeout_ms ?? 0),
      alive_peers: Number(res.alive_peers ?? 0),
      suspect_peers: Number(res.suspect_peers ?? 0),
      dead_peers: Number(res.dead_peers ?? 0),
      queued_messages: Number(res.queued_messages ?? 0),
      dropped_messages: Number(res.dropped_messages ?? 0),
      applied_mutations: Number(res.applied_mutations ?? 0),
      ignored_mutations: Number(res.ignored_mutations ?? 0),
      mutations_sent: Number(res.mutations_sent ?? 0),
      mutations_received: Number(res.mutations_received ?? 0),
      conflicts_resolved: Number(res.conflicts_resolved ?? 0),
      anti_entropy_syncs: Number(res.anti_entropy_syncs ?? 0),
      replication_lag_ms: Number(res.replication_lag_ms ?? 0),
      tracked_keys: Number(res.tracked_keys ?? 0),
      write_mode: String(res.write_mode ?? ""),
      ack_timeout_ms: Number(res.ack_timeout_ms ?? 0),
      peers: (res.peers ?? []).map((peer) => ({
        node_id: String(peer.node_id ?? ""),
        address: String(peer.address ?? ""),
        state: String(peer.state ?? ""),
        incarnation: Number(peer.incarnation ?? 0),
        last_seen_ms_ago: Number(peer.last_seen_ms_ago ?? 0),
      })),
    };
  }

  async cluster_sync() {
    const res = await this._request("POST", "/v1/cluster/sync");
    return Number(res.targeted_peers ?? 0);
  }

  // --- Overlay Administration ---
  async overlay_status(view) {
    const v = encodeURIComponent(view);
    const res = await this._request("GET", `/v1/overlay/${v}`);
    return {
      mounted: Boolean(res.mounted),
      view: String(res.view ?? ""),
      upper: String(res.upper ?? ""),
      base: String(res.base ?? ""),
    };
  }

  async mount_overlay(view, upper, base) {
    const v = encodeURIComponent(view);
    const res = await this._request("POST", `/v1/overlay/${v}`, null, { upper, base });
    return {
      mounted: Boolean(res.mounted),
      view: String(res.view ?? ""),
      upper: String(res.upper ?? ""),
      base: String(res.base ?? ""),
    };
  }

  async unmount_overlay(view) {
    const v = encodeURIComponent(view);
    try {
      return Boolean((await this._request("DELETE", `/v1/overlay/${v}`)).unmounted);
    } catch (exc) {
      if (exc instanceof VorkNotFoundError) return false;
      throw exc;
    }
  }

  // --- Verified backups, key rotation and latency metrics ---
  async backup(path = "") {
    return this._request("POST", "/v1/admin/backup", null, path ? { path } : {});
  }

  async backup_verify(path = "") {
    return this._request("POST", "/v1/admin/backup/verify", null, path ? { path } : {});
  }

  async rekey(newKey, oldKey = "", safetyBackup = "") {
    const body = { new_key: newKey };
    if (oldKey) body.old_key = oldKey;
    if (safetyBackup) body.safety_backup = safetyBackup;
    return this._request("POST", "/v1/admin/rekey", null, body);
  }

  async metrics() {
    return this._request("GET", "/v1/metrics");
  }

  async merge_overlay(view, target = "") {
    const v = encodeURIComponent(view);
    const res = await this._request(
      "POST",
      `/v1/overlay/${v}/merge`,
      null,
      target ? { target } : {},
    );
    return {
      merged: Boolean(res.merged),
      view: String(res.view ?? ""),
      target: String(res.target ?? ""),
      records: Number(res.records ?? 0),
    };
  }
}

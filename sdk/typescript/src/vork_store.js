/**
 * vork_store.js — High-level layer (JSON rows, prefix/range/last queries and
 * TTL cache) built on vork_client.js with zero external dependencies.
 */

import { VorkClient, VorkError, VorkNotFoundError } from "./vork_client.js";

function nowSeconds() {
  return Date.now() / 1000;
}

export class VorkStore {
  /**
   * @param {object} [options]
   * @param {string} [options.baseUrl]
   * @param {string} [options.token]
   * @param {string} [options.vault]
   * @param {number} [options.timeout]
   */
  constructor(options = {}) {
    const { baseUrl = null, token = null, vault = null, timeout = 5.0 } = options;
    const envUrl = process.env.VORK_HTTP_URL || process.env.KLIB_HTTP_URL || "";
    const envVault = process.env.VORK_VAULT || process.env.KLIB_VAULT || "";
    this.baseUrl = String(baseUrl || envUrl || "http://host.docker.internal:8085")
      .replace(/\/+$/, "");
    this.vault = vault || envVault || "default";
    this.timeout = timeout;
    this._explicitToken = token;
    this._client = null;
    this._knownTables = new Set();
    this._ramFallback = new Map();
  }

  get client() {
    if (this._client === null) {
      this._client = new VorkClient({
        baseUrl: this.baseUrl,
        token: this._explicitToken,
        vault: this.vault,
        timeout: this.timeout,
      });
    }
    return this._client;
  }

  async is_available() {
    try {
      return await this.client.ping();
    } catch {
      return false;
    }
  }

  async ensure_table(table) {
    if (this._knownTables.has(table)) return;
    await this.client.create_table(table);
    this._knownTables.add(table);
  }

  // --- SQL-like Table Operations (JSON Rows) ---

  async put_row(table, key, row) {
    await this.ensure_table(table);
    const serialized = JSON.stringify(row);
    return this.client.put(table, key, serialized, "string");
  }

  async get_row(table, key) {
    let raw;
    try {
      raw = await this.client.get(table, key);
    } catch (exc) {
      if (exc instanceof VorkNotFoundError) return null;
      throw exc;
    }
    if (raw !== null && typeof raw === "object" && !Array.isArray(raw) && !(raw instanceof Uint8Array)) {
      return raw;
    }
    if (typeof raw === "string") {
      try {
        const parsed = JSON.parse(raw);
        if (parsed !== null && typeof parsed === "object" && !Array.isArray(parsed)) {
          return parsed;
        }
        return { value: parsed };
      } catch {
        return { value: raw };
      }
    }
    return { value: raw };
  }

  async delete_row(table, key) {
    try {
      return await this.client.delete(table, key);
    } catch (exc) {
      if (exc instanceof VorkNotFoundError) return false;
      throw exc;
    }
  }

  async query_rows(table, options = {}) {
    const {
      prefix = "",
      start = null,
      end = null,
      last = null,
      limit = null,
    } = options;
    let records;
    try {
      if (start !== null || end !== null) {
        const t = encodeURIComponent(table);
        const query = { limit };
        if (start !== null) query.start = start;
        if (end !== null) query.end = end;
        const res = await this.client._request("GET", `/v1/kv/${t}`, query);
        records = (res.items ?? []).map((item) => ({
          key: String(item.key),
          type: String(item.type),
          value: item.value,
          timestamp_ns: Number(item.timestamp_ns ?? 0),
        }));
      } else if (last !== null) {
        records = await this.client.last_n(table, last);
      } else {
        records = await this.client.scan_prefix(table, prefix, limit);
      }
    } catch (exc) {
      if (exc instanceof VorkNotFoundError) return [];
      throw exc;
    }

    return records.map((record) => {
      const base = { _key: record.key, _ts_ns: record.timestamp_ns };
      if (typeof record.value === "string") {
        try {
          const parsed = JSON.parse(record.value);
          if (parsed !== null && typeof parsed === "object" && !Array.isArray(parsed)) {
            return { ...base, ...parsed };
          }
        } catch {
          // Not JSON; keep the raw value below.
        }
      }
      return { ...base, value: record.value };
    });
  }

  // --- Native Typed Operations ---
  async put_typed(table, key, value, typeHint = null) {
    await this.ensure_table(table);
    return this.client.put(table, key, value, typeHint);
  }

  async get_typed(table, key, defaultValue = null) {
    try {
      return await this.client.get(table, key);
    } catch (exc) {
      if (exc instanceof VorkNotFoundError) return defaultValue;
      throw exc;
    }
  }

  async save_now() {
    return this.client.save();
  }

  // --- TTL Cache with Automatic In-RAM Fallback ---
  async get_cache(key, ttlSeconds = 900, table = "cache") {
    const now = nowSeconds();
    const cacheKey = `${table}\u0000${key}`;
    const entry = this._ramFallback.get(cacheKey);
    if (entry && now - entry.ts < ttlSeconds) {
      return entry.data;
    }
    if (ttlSeconds <= 0) return null;
    try {
      const t = encodeURIComponent(table);
      const k = encodeURIComponent(key);
      const res = await this.client._request("GET", `/v1/kv/${t}/${k}`);
      const raw = typeof res.value === "string" ? JSON.parse(res.value) : res.value;
      let data = raw;
      if (
        raw !== null &&
        typeof raw === "object" &&
        !Array.isArray(raw) &&
        raw._vork_cache !== null &&
        typeof raw._vork_cache === "object"
      ) {
        const meta = raw._vork_cache;
        const tsNs = Number(meta.timestamp_ns ?? 0);
        if (tsNs && Date.now() * 1_000_000 - tsNs > ttlSeconds * 1_000_000_000) {
          return null;
        }
        data = meta.data ?? null;
      }
      this._ramFallback.set(cacheKey, { ts: now, data });
      return data;
    } catch {
      return null;
    }
  }

  async set_cache(key, data, table = "cache") {
    const cacheKey = `${table}\u0000${key}`;
    this._ramFallback.set(cacheKey, { ts: nowSeconds(), data });
    try {
      await this.ensure_table(table);
      const envelope = {
        _vork_cache: { timestamp_ns: Math.round(nowSeconds() * 1_000_000_000), data },
      };
      await this.client.put(table, key, JSON.stringify(envelope), "string");
    } catch {
      // RAM fallback intentionally swallows HTTP failures.
    }
  }
}

// Global instance ready to import in any container.
export const db = new VorkStore();

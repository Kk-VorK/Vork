//! High-level store: JSON rows, prefix/range/last queries and TTL cache.

use std::collections::{BTreeMap, HashMap, HashSet};
use std::sync::Mutex;
use std::time::{Duration, Instant, SystemTime, UNIX_EPOCH};

use crate::client::{env_nonempty, resolve_default_token, VorkClient};
use crate::error::VorkError;
use crate::json::Value;
use crate::types::{CellValue, PutResult};

/// Options for [`VorkStore::query_rows`].
#[derive(Debug, Clone, Default)]
pub struct RowQuery {
    pub prefix: Option<String>,
    pub start: Option<String>,
    pub end: Option<String>,
    pub last: Option<usize>,
    pub limit: Option<usize>,
}

impl RowQuery {
    pub fn prefix(prefix: &str) -> Self {
        Self {
            prefix: Some(prefix.to_string()),
            ..Self::default()
        }
    }

    pub fn last(n: usize) -> Self {
        Self {
            last: Some(n),
            ..Self::default()
        }
    }

    pub fn range(start: &str, end: &str) -> Self {
        Self {
            start: Some(start.to_string()),
            end: Some(end.to_string()),
            ..Self::default()
        }
    }
}

struct CacheEntry {
    timestamp: Instant,
    data: Value,
}

/// High-level store built on [`VorkClient`].
pub struct VorkStore {
    base_url: String,
    vault: String,
    token: Option<String>,
    timeout: Duration,
    client: Mutex<Option<VorkClient>>,
    known_tables: Mutex<HashSet<String>>,
    ram_fallback: Mutex<HashMap<(String, String), CacheEntry>>,
}

impl std::fmt::Debug for VorkStore {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.debug_struct("VorkStore")
            .field("base_url", &self.base_url)
            .field("vault", &self.vault)
            .field("timeout", &self.timeout)
            .finish()
    }
}

impl VorkStore {
    /// Creates a store. `None` base URL/vault fall back to `VORK_HTTP_URL` /
    /// `KLIB_HTTP_URL` (or `http://host.docker.internal:8085`) and
    /// `VORK_VAULT` / `KLIB_VAULT` (or `default`).
    pub fn new(
        base_url: Option<&str>,
        token: Option<&str>,
        vault: Option<&str>,
        timeout: Duration,
    ) -> Self {
        let resolved_url = base_url
            .filter(|value| !value.trim().is_empty())
            .map(str::to_string)
            .or_else(|| env_nonempty(&["VORK_HTTP_URL", "KLIB_HTTP_URL"]))
            .unwrap_or_else(|| "http://host.docker.internal:8085".to_string());
        let resolved_vault = vault
            .filter(|value| !value.trim().is_empty())
            .map(str::to_string)
            .or_else(|| env_nonempty(&["VORK_VAULT", "KLIB_VAULT"]))
            .unwrap_or_else(|| "default".to_string());
        let timeout = if timeout.is_zero() {
            Duration::from_secs(5)
        } else {
            timeout
        };
        Self {
            base_url: resolved_url.trim_end_matches('/').to_string(),
            vault: resolved_vault,
            token: token
                .filter(|value| !value.trim().is_empty())
                .map(str::to_string),
            timeout,
            client: Mutex::new(None),
            known_tables: Mutex::new(HashSet::new()),
            ram_fallback: Mutex::new(HashMap::new()),
        }
    }

    /// Creates a store from environment variables.
    pub fn from_env() -> Self {
        Self::new(None, None, None, Duration::from_secs(5))
    }

    fn client(&self) -> Result<VorkClient, VorkError> {
        {
            let guard = self
                .client
                .lock()
                .map_err(|_| VorkError::Protocol("store client lock poisoned".to_string()))?;
            if let Some(client) = guard.as_ref() {
                return Ok(client.clone());
            }
        }
        let token = self
            .token
            .clone()
            .unwrap_or_else(resolve_default_token);
        let client = VorkClient::new(&self.base_url, &token)?
            .with_vault(&self.vault)
            .with_timeout(self.timeout);
        let mut guard = self
            .client
            .lock()
            .map_err(|_| VorkError::Protocol("store client lock poisoned".to_string()))?;
        if guard.is_none() {
            *guard = Some(client.clone());
        }
        Ok(guard.as_ref().cloned().unwrap_or(client))
    }

    /// Reports whether vork-http is reachable and authenticated.
    pub fn is_available(&self) -> bool {
        match self.client() {
            Ok(client) => client.ping().unwrap_or(false),
            Err(_) => false,
        }
    }

    /// Creates the table if it has not been verified yet.
    pub fn ensure_table(&self, table: &str) -> Result<(), VorkError> {
        {
            let guard = self
                .known_tables
                .lock()
                .map_err(|_| VorkError::Protocol("store table lock poisoned".to_string()))?;
            if guard.contains(table) {
                return Ok(());
            }
        }
        let client = self.client()?;
        let _ = client.create_table(table)?;
        let mut guard = self
            .known_tables
            .lock()
            .map_err(|_| VorkError::Protocol("store table lock poisoned".to_string()))?;
        guard.insert(table.to_string());
        Ok(())
    }

    // --- SQL-like table operations (JSON rows) ---

    pub fn put_row(&self, table: &str, key: &str, row: &Value) -> Result<PutResult, VorkError> {
        self.ensure_table(table)?;
        let client = self.client()?;
        client.put(table, key, CellValue::String(row.to_json_string()))
    }

    pub fn get_row(&self, table: &str, key: &str) -> Result<Option<Value>, VorkError> {
        let client = self.client()?;
        let raw = match client.get(table, key) {
            Ok(value) => value,
            Err(VorkError::NotFound(_)) => return Ok(None),
            Err(err) => return Err(err),
        };
        match raw {
            CellValue::String(text) => match Value::parse(&text) {
                Ok(Value::Object(map)) => Ok(Some(Value::Object(map))),
                Ok(other) => {
                    let mut wrapped = BTreeMap::new();
                    wrapped.insert("value".to_string(), other);
                    Ok(Some(Value::Object(wrapped)))
                }
                Err(_) => {
                    let mut wrapped = BTreeMap::new();
                    wrapped.insert("value".to_string(), Value::String(text));
                    Ok(Some(Value::Object(wrapped)))
                }
            },
            CellValue::Json(value) => {
                if matches!(value, Value::Object(_)) {
                    Ok(Some(value))
                } else {
                    let mut wrapped = BTreeMap::new();
                    wrapped.insert("value".to_string(), value);
                    Ok(Some(Value::Object(wrapped)))
                }
            }
            other => {
                let mut wrapped = BTreeMap::new();
                wrapped.insert("value".to_string(), other.to_json_value());
                Ok(Some(Value::Object(wrapped)))
            }
        }
    }

    pub fn delete_row(&self, table: &str, key: &str) -> Result<bool, VorkError> {
        let client = self.client()?;
        match client.delete(table, key) {
            Ok(deleted) => Ok(deleted),
            Err(VorkError::NotFound(_)) => Ok(false),
            Err(err) => Err(err),
        }
    }

    pub fn query_rows(&self, table: &str, query: &RowQuery) -> Result<Vec<Value>, VorkError> {
        let client = self.client()?;
        let result = if query.start.is_some() || query.end.is_some() {
            let mut params: Vec<(&str, String)> = Vec::new();
            if let Some(start) = &query.start {
                params.push(("start", start.clone()));
            }
            if let Some(end) = &query.end {
                params.push(("end", end.clone()));
            }
            if let Some(limit) = query.limit {
                if limit > 0 {
                    params.push(("limit", limit.to_string()));
                }
            }
            client.query_records(table, &params)
        } else if let Some(last) = query.last {
            client.last_n(table, last)
        } else {
            client.scan_prefix(
                table,
                query.prefix.as_deref().unwrap_or(""),
                query.limit,
            )
        };
        let records = match result {
            Ok(records) => records,
            Err(VorkError::NotFound(_)) => return Ok(Vec::new()),
            Err(err) => return Err(err),
        };
        let mut rows = Vec::with_capacity(records.len());
        for record in records {
            let mut map = BTreeMap::new();
            map.insert("_key".to_string(), Value::String(record.key));
            map.insert("_ts_ns".to_string(), Value::Int(record.timestamp_ns));
            let mut merged = false;
            if let CellValue::String(text) = &record.value {
                if let Ok(Value::Object(parsed)) = Value::parse(text) {
                    for (key, value) in parsed {
                        map.insert(key, value);
                    }
                    merged = true;
                }
            }
            if !merged {
                map.insert("value".to_string(), record.value.to_json_value());
            }
            rows.push(Value::Object(map));
        }
        Ok(rows)
    }

    // --- Native typed operations ---

    pub fn put_typed(
        &self,
        table: &str,
        key: &str,
        value: impl Into<CellValue>,
    ) -> Result<PutResult, VorkError> {
        self.ensure_table(table)?;
        self.client()?.put(table, key, value.into())
    }

    pub fn get_typed(&self, table: &str, key: &str) -> Result<Option<CellValue>, VorkError> {
        let client = self.client()?;
        match client.get(table, key) {
            Ok(value) => Ok(Some(value)),
            Err(VorkError::NotFound(_)) => Ok(None),
            Err(err) => Err(err),
        }
    }

    pub fn save_now(&self) -> Result<bool, VorkError> {
        self.client()?.save()
    }

    // --- TTL cache with automatic in-RAM fallback ---

    pub fn get_cache(&self, key: &str, ttl: Duration, table: &str) -> Option<Value> {
        let cache_key = (table.to_string(), key.to_string());
        {
            let guard = self.ram_fallback.lock().ok()?;
            if let Some(entry) = guard.get(&cache_key) {
                if entry.timestamp.elapsed() < ttl {
                    return Some(entry.data.clone());
                }
            }
        }
        if ttl.is_zero() {
            return None;
        }
        let client = self.client().ok()?;
        let res = client
            .request("GET", &VorkClient::value_path(table, key), &[], None)
            .ok()?;
        let raw = match res.get("value")? {
            Value::String(text) => Value::parse(text).ok()?,
            other => other.clone(),
        };
        let data = match &raw {
            Value::Object(map) => {
                if let Some(Value::Object(meta)) = map.get("_vork_cache") {
                    if let Some(Value::Int(ts_ns)) = meta.get("timestamp_ns") {
                        let now_ns = SystemTime::now()
                            .duration_since(UNIX_EPOCH)
                            .ok()?
                            .as_nanos() as i128;
                        if *ts_ns > 0 && now_ns - *ts_ns as i128 > ttl.as_nanos() as i128 {
                            return None;
                        }
                    }
                    meta.get("data").cloned()?
                } else {
                    raw.clone()
                }
            }
            _ => raw,
        };
        if let Ok(mut guard) = self.ram_fallback.lock() {
            guard.insert(
                cache_key,
                CacheEntry {
                    timestamp: Instant::now(),
                    data: data.clone(),
                },
            );
        }
        Some(data)
    }

    pub fn set_cache(&self, key: &str, data: &Value, table: &str) -> Result<(), VorkError> {
        if let Ok(mut guard) = self.ram_fallback.lock() {
            guard.insert(
                (table.to_string(), key.to_string()),
                CacheEntry {
                    timestamp: Instant::now(),
                    data: data.clone(),
                },
            );
        }
        let now_ns = SystemTime::now()
            .duration_since(UNIX_EPOCH)
            .map_err(|_| VorkError::Protocol("system clock before UNIX epoch".to_string()))?
            .as_nanos() as i64;
        let envelope = Value::object_from(vec![(
            "_vork_cache",
            Value::object_from(vec![
                ("timestamp_ns", Value::Int(now_ns)),
                ("data", data.clone()),
            ]),
        )]);
        self.ensure_table(table)?;
        let client = self.client()?;
        let _ = client.put(
            table,
            key,
            CellValue::String(envelope.to_json_string()),
        )?;
        Ok(())
    }
}

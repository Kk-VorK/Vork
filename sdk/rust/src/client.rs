//! Zero-dependency HTTP client for the vork-http REST/JSON bridge.

use std::env;
use std::fs;
use std::io::{Read, Write};
use std::net::TcpStream;
use std::time::Duration;

use crate::error::VorkError;
use crate::json::Value;
use crate::types::{
    CellValue, ClusterPeer, ClusterStatus, HardwareSnapshot, LatencyMetric, MemoryTelemetry,
    MetricsSnapshot, OverlayMergeResult, OverlayStatus, PutResult, QueryRecord,
};
use crate::{DEFAULT_BASE_URL, DEFAULT_TOKEN_FILE, VERSION};

/// A typed client for vork-http (plain HTTP; TLS is not supported by the
/// zero-dependency Rust SDK).
#[derive(Debug, Clone)]
pub struct VorkClient {
    base_url: String,
    vault: String,
    token: String,
    timeout: Duration,
}

fn resolve_token_file(path: &str) -> Option<String> {
    let text = fs::read_to_string(path).ok()?;
    for raw in text.lines() {
        let line = raw.trim();
        if line.is_empty() || line.starts_with('#') {
            continue;
        }
        if let Some(value) = line.strip_prefix("VORK_HTTP_TOKEN=") {
            return Some(value.trim().to_string());
        }
        if let Some(value) = line.strip_prefix("KLIB_HTTP_TOKEN=") {
            return Some(value.trim().to_string());
        }
        return Some(line.to_string());
    }
    None
}

pub(crate) fn env_nonempty(keys: &[&str]) -> Option<String> {
    for key in keys {
        if let Ok(value) = env::var(key) {
            let trimmed = value.trim();
            if !trimmed.is_empty() {
                return Some(trimmed.to_string());
            }
        }
    }
    None
}

pub(crate) fn resolve_default_token() -> String {
    if let Some(token) = env_nonempty(&["VORK_HTTP_TOKEN", "KLIB_HTTP_TOKEN"]) {
        return token;
    }
    resolve_token_file(DEFAULT_TOKEN_FILE).unwrap_or_default()
}

fn encode_segment(text: &str) -> String {
    let mut out = String::with_capacity(text.len());
    for byte in text.as_bytes() {
        match *byte {
            b'A'..=b'Z' | b'a'..=b'z' | b'0'..=b'9' | b'-' | b'_' | b'.' | b'~' => {
                out.push(*byte as char);
            }
            other => out.push_str(&format!("%{other:02X}")),
        }
    }
    out
}

fn field_str(value: &Value, key: &str) -> Result<String, VorkError> {
    value
        .get(key)
        .and_then(Value::as_str)
        .map(str::to_string)
        .ok_or_else(|| VorkError::Protocol(format!("missing string field '{key}'")))
}

fn field_u64(value: &Value, key: &str) -> u64 {
    value.get(key).and_then(Value::as_u64).unwrap_or(0)
}

fn field_bool(value: &Value, key: &str) -> bool {
    value.get(key).and_then(Value::as_bool).unwrap_or(false)
}

fn optional_f64(value: &Value, key: &str) -> Option<f64> {
    value.get(key).and_then(Value::as_f64)
}

fn parse_overlay_status(res: &Value) -> Result<OverlayStatus, VorkError> {
    Ok(OverlayStatus {
        mounted: field_bool(res, "mounted"),
        view: field_str(res, "view")?,
        upper: field_str(res, "upper")?,
        base: field_str(res, "base")?,
    })
}

impl VorkClient {
    /// Creates a client with an explicit base URL and Bearer token.
    pub fn new(base_url: &str, token: &str) -> Result<Self, VorkError> {
        if base_url.trim().is_empty() {
            return Err(VorkError::InvalidArgument(
                "base_url must not be empty".to_string(),
            ));
        }
        let token = token.trim();
        if token.chars().count() < 32 {
            return Err(VorkError::Auth(
                "Bearer token not configured or too short (<32 chars).".to_string(),
            ));
        }
        Ok(Self {
            base_url: base_url.trim_end_matches('/').to_string(),
            vault: "default".to_string(),
            token: token.to_string(),
            timeout: Duration::from_secs(5),
        })
    }

    /// Creates a client from `VORK_HTTP_URL`/`KLIB_HTTP_URL`,
    /// `VORK_HTTP_TOKEN`/`KLIB_HTTP_TOKEN` (or `DEFAULT_TOKEN_FILE`) and
    /// `VORK_VAULT`/`KLIB_VAULT`.
    pub fn from_env() -> Result<Self, VorkError> {
        let base_url = env_nonempty(&["VORK_HTTP_URL", "KLIB_HTTP_URL"])
            .unwrap_or_else(|| DEFAULT_BASE_URL.to_string());
        let vault = env_nonempty(&["VORK_VAULT", "KLIB_VAULT"]).unwrap_or_default();
        let token = resolve_default_token();
        let client = Self::new(&base_url, &token)?;
        if vault.is_empty() {
            Ok(client)
        } else {
            Ok(client.with_vault(&vault))
        }
    }

    /// Creates a client loading the token from a token file.
    pub fn from_token_file(base_url: &str, token_file: &str) -> Result<Self, VorkError> {
        let token = resolve_token_file(token_file).unwrap_or_default();
        Self::new(base_url, &token)
    }

    pub fn with_vault(mut self, vault: &str) -> Self {
        self.vault = vault.to_string();
        self
    }

    pub fn with_timeout(mut self, timeout: Duration) -> Self {
        self.timeout = timeout;
        self
    }

    pub fn base_url(&self) -> &str {
        &self.base_url
    }

    pub fn vault(&self) -> &str {
        &self.vault
    }

    pub fn timeout(&self) -> Duration {
        self.timeout
    }

    pub(crate) fn value_path(table: &str, key: &str) -> String {
        format!(
            "/v1/kv/{}/{}",
            encode_segment(table),
            encode_segment(key)
        )
    }

    fn build_query(&self, extra: &[(&str, String)]) -> String {
        let mut parts: Vec<String> = Vec::with_capacity(extra.len() + 1);
        parts.push(format!("vault={}", encode_segment(&self.vault)));
        for (key, value) in extra {
            parts.push(format!("{}={}", encode_segment(key), encode_segment(value)));
        }
        format!("?{}", parts.join("&"))
    }

    fn http_exchange(
        &self,
        method: &str,
        path: &str,
        query: &[(&str, String)],
        body: Option<&Value>,
    ) -> Result<(u16, String), VorkError> {
        let rest = self
            .base_url
            .strip_prefix("http://")
            .ok_or_else(|| {
                VorkError::InvalidArgument(
                    "the zero-dependency Rust SDK supports only http:// URLs".to_string(),
                )
            })?;
        let (authority, base_path) = match rest.find('/') {
            Some(index) => (&rest[..index], &rest[index..]),
            None => (rest, ""),
        };
        if authority.is_empty() {
            return Err(VorkError::InvalidArgument(
                "base_url is missing a host".to_string(),
            ));
        }
        let (host, port) = if authority.starts_with('[') {
            let close = authority.find(']').ok_or_else(|| {
                VorkError::InvalidArgument("invalid IPv6 host in base_url".to_string())
            })?;
            let host = &authority[1..close];
            let remainder = &authority[close + 1..];
            let port = if let Some(raw) = remainder.strip_prefix(':') {
                raw.parse::<u16>().map_err(|_| {
                    VorkError::InvalidArgument(format!("invalid port in base_url: {raw}"))
                })?
            } else {
                80
            };
            (host, port)
        } else if let Some(index) = authority.rfind(':') {
            let host = &authority[..index];
            let raw = &authority[index + 1..];
            let port = raw.parse::<u16>().map_err(|_| {
                VorkError::InvalidArgument(format!("invalid port in base_url: {raw}"))
            })?;
            (host, port)
        } else {
            (authority, 80)
        };
        if host.is_empty() {
            return Err(VorkError::InvalidArgument(
                "base_url is missing a host".to_string(),
            ));
        }

        let target = format!(
            "{}{}{}",
            base_path,
            path,
            self.build_query(query)
        );
        let host_header = if authority.contains(':') || port == 80 {
            authority.to_string()
        } else {
            format!("{authority}:{port}")
        };
        let body_bytes = match body {
            Some(value) => value.to_json_string().into_bytes(),
            None => Vec::new(),
        };

        let mut stream = TcpStream::connect((host, port)).map_err(|err| {
            VorkError::Io(format!("connection error to {}: {}", self.base_url, err))
        })?;
        let _ = stream.set_read_timeout(Some(self.timeout));
        let _ = stream.set_write_timeout(Some(self.timeout));
        let _ = stream.set_nodelay(true);

        let mut request = format!(
            "{method} {target} HTTP/1.1\r\nHost: {host_header}\r\nAuthorization: Bearer {}\r\nContent-Type: application/json\r\nAccept: application/json\r\nConnection: close\r\nContent-Length: {}\r\n\r\n",
            self.token,
            body_bytes.len()
        )
        .into_bytes();
        request.extend_from_slice(&body_bytes);
        stream
            .write_all(&request)
            .map_err(|err| VorkError::Io(format!("failed to send request: {err}")))?;
        stream
            .flush()
            .map_err(|err| VorkError::Io(format!("failed to flush request: {err}")))?;

        let mut raw = Vec::new();
        stream
            .read_to_end(&mut raw)
            .map_err(|err| VorkError::Io(format!("failed to read response: {err}")))?;
        let header_end = raw
            .windows(4)
            .position(|window| window == b"\r\n\r\n")
            .ok_or_else(|| {
                VorkError::Protocol("malformed HTTP response from vork-http".to_string())
            })?;
        let header_text = String::from_utf8_lossy(&raw[..header_end]);
        let status_line = header_text.lines().next().unwrap_or("");
        let status = status_line
            .split_whitespace()
            .nth(1)
            .and_then(|text| text.parse::<u16>().ok())
            .ok_or_else(|| {
                VorkError::Protocol(format!("invalid HTTP status line: {status_line}"))
            })?;
        let body_text = String::from_utf8_lossy(&raw[header_end + 4..]).into_owned();
        Ok((status, body_text))
    }

    pub(crate) fn request(
        &self,
        method: &str,
        path: &str,
        query: &[(&str, String)],
        body: Option<&Value>,
    ) -> Result<Value, VorkError> {
        let (status, body_text) = self.http_exchange(method, path, query, body)?;
        if (200..300).contains(&status) {
            if body_text.is_empty() {
                return Ok(Value::object_from(Vec::new()));
            }
            return Value::parse(&body_text)
                .map_err(|err| VorkError::Protocol(format!("invalid JSON response: {err}")));
        }
        let parsed = Value::parse(&body_text).ok();
        let message = parsed
            .as_ref()
            .and_then(|value| value.get("error"))
            .and_then(Value::as_str)
            .map(str::to_string)
            .unwrap_or_else(|| {
                let trimmed = body_text.trim();
                if trimmed.is_empty() {
                    format!("HTTP {status}")
                } else {
                    trimmed.to_string()
                }
            });
        let detail = parsed
            .as_ref()
            .and_then(|value| value.get("detail"))
            .and_then(Value::as_str)
            .map(str::to_string);
        match status {
            401 => Err(VorkError::Auth(message)),
            404 => Err(VorkError::NotFound(message)),
            _ => Err(VorkError::Http {
                status,
                message,
                detail,
            }),
        }
    }

    // --- Health, telemetry and persistence ---

    pub fn ping(&self) -> Result<bool, VorkError> {
        let res = self.request("GET", "/v1/health", &[], None)?;
        Ok(field_bool(&res, "ok"))
    }

    pub fn stats(&self) -> Result<MemoryTelemetry, VorkError> {
        let res = self.request("GET", "/v1/stats", &[], None)?;
        Ok(MemoryTelemetry {
            vault: field_str(&res, "vault")?,
            page_size_bytes: field_u64(&res, "page_size_bytes"),
            mlock_locked_blocks: field_u64(&res, "mlock_locked_blocks"),
            dump_excluded_blocks: field_u64(&res, "dump_excluded_blocks"),
            mlock_degradations: field_u64(&res, "mlock_degradations"),
            active_vaults: field_u64(&res, "active_vaults"),
            total_records: field_u64(&res, "total_records"),
        })
    }

    pub fn hardware(&self) -> Result<HardwareSnapshot, VorkError> {
        let res = self.request("GET", "/v1/hardware", &[], None)?;
        let moment = res
            .get("moment")
            .ok_or_else(|| VorkError::Protocol("missing moment field".to_string()))?;
        Ok(HardwareSnapshot {
            label: field_str(moment, "label")?,
            timestamp: field_str(moment, "timestamp")?,
            cpu_temp_c: optional_f64(moment, "cpu_temp_c"),
            cpu_freq_mhz: optional_f64(moment, "cpu_freq_mhz"),
            load_1m: optional_f64(moment, "load_1m"),
            mem_used_mb: optional_f64(moment, "mem_used_mb"),
            mem_total_mb: optional_f64(moment, "mem_total_mb"),
            mem_percent: optional_f64(moment, "mem_percent"),
            disk_used_gb: optional_f64(moment, "disk_used_gb"),
            disk_total_gb: optional_f64(moment, "disk_total_gb"),
            disk_percent: optional_f64(moment, "disk_percent"),
            uptime: moment
                .get("uptime")
                .and_then(Value::as_str)
                .map(str::to_string),
        })
    }

    pub fn save(&self) -> Result<bool, VorkError> {
        let res = self.request("POST", "/v1/save", &[], None)?;
        Ok(field_bool(&res, "saved"))
    }

    // --- Table management ---

    pub fn tables(&self) -> Result<Vec<String>, VorkError> {
        let res = self.request("GET", "/v1/tables", &[], None)?;
        Ok(res
            .get("tables")
            .and_then(Value::as_array)
            .map(|items| {
                items
                    .iter()
                    .filter_map(|item| item.as_str().map(str::to_string))
                    .collect()
            })
            .unwrap_or_default())
    }

    pub fn create_table(&self, table: &str) -> Result<bool, VorkError> {
        let path = format!("/v1/tables/{}", encode_segment(table));
        match self.request("POST", &path, &[], None) {
            Ok(res) => Ok(field_bool(&res, "ok")),
            Err(VorkError::Http { status: 400, .. }) => Ok(false),
            Err(err) => Err(err),
        }
    }

    pub fn drop_table(&self, table: &str) -> Result<bool, VorkError> {
        let path = format!("/v1/tables/{}", encode_segment(table));
        let res = self.request("DELETE", &path, &[], None)?;
        Ok(field_bool(&res, "ok"))
    }

    // --- Typed key/value operations ---

    pub fn put(
        &self,
        table: &str,
        key: &str,
        value: impl Into<CellValue>,
    ) -> Result<PutResult, VorkError> {
        self.put_with_type(table, key, value.into(), None)
    }

    pub fn put_with_type(
        &self,
        table: &str,
        key: &str,
        value: CellValue,
        type_hint: Option<&str>,
    ) -> Result<PutResult, VorkError> {
        if let CellValue::F64(number) = &value {
            if !number.is_finite() {
                return Err(VorkError::InvalidArgument(
                    "non-finite float cannot be stored".to_string(),
                ));
            }
        }
        let (inferred_type, json_value) = value.to_payload();
        let cell_type = type_hint.unwrap_or(inferred_type);
        let body = Value::object_from(vec![
            ("type", Value::String(cell_type.to_string())),
            ("value", json_value),
        ]);
        let res = self.request(
            "PUT",
            &Self::value_path(table, key),
            &[],
            Some(&body),
        )?;
        let response_type = field_str(&res, "type")?;
        let raw_value = res.get("value").cloned().unwrap_or(Value::Null);
        let decoded = CellValue::from_json(&response_type, &raw_value)?;
        Ok(PutResult {
            ok: field_bool(&res, "ok"),
            table: res
                .get("table")
                .and_then(Value::as_str)
                .unwrap_or(table)
                .to_string(),
            key: res
                .get("key")
                .and_then(Value::as_str)
                .unwrap_or(key)
                .to_string(),
            cell_type: response_type,
            value: decoded,
        })
    }

    pub fn capture_moment(
        &self,
        table: &str,
        key: &str,
        label: &str,
    ) -> Result<PutResult, VorkError> {
        let label = if label.is_empty() { "sdk_snapshot" } else { label };
        self.put_with_type(
            table,
            key,
            CellValue::String(label.to_string()),
            Some("moment"),
        )
    }

    pub fn get(&self, table: &str, key: &str) -> Result<CellValue, VorkError> {
        let res = self.request("GET", &Self::value_path(table, key), &[], None)?;
        let response_type = field_str(&res, "type")?;
        let raw_value = res.get("value").cloned().unwrap_or(Value::Null);
        CellValue::from_json(&response_type, &raw_value)
    }

    pub fn delete(&self, table: &str, key: &str) -> Result<bool, VorkError> {
        let res = self.request("DELETE", &Self::value_path(table, key), &[], None)?;
        Ok(field_bool(&res, "deleted"))
    }

    // --- Queries ---

    pub(crate) fn query_records(
        &self,
        table: &str,
        query: &[(&str, String)],
    ) -> Result<Vec<QueryRecord>, VorkError> {
        let res = self.request(
            "GET",
            &format!("/v1/kv/{}", encode_segment(table)),
            query,
            None,
        )?;
        let items = res
            .get("items")
            .and_then(Value::as_array)
            .map(|items| items.to_vec())
            .unwrap_or_default();
        let mut records = Vec::with_capacity(items.len());
        for item in items {
            let item_type = field_str(&item, "type")?;
            let raw_value = item.get("value").cloned().unwrap_or(Value::Null);
            let value = CellValue::from_json(&item_type, &raw_value)?;
            records.push(QueryRecord {
                key: field_str(&item, "key")?,
                cell_type: item_type,
                value,
                timestamp_ns: item.get("timestamp_ns").and_then(Value::as_i64).unwrap_or(0),
            });
        }
        Ok(records)
    }

    pub fn scan_prefix(
        &self,
        table: &str,
        prefix: &str,
        limit: Option<usize>,
    ) -> Result<Vec<QueryRecord>, VorkError> {
        let mut query: Vec<(&str, String)> = Vec::new();
        if !prefix.is_empty() {
            query.push(("prefix", prefix.to_string()));
        }
        if let Some(limit) = limit {
            query.push(("limit", limit.to_string()));
        }
        self.query_records(table, &query)
    }

    pub fn last_n(&self, table: &str, n: usize) -> Result<Vec<QueryRecord>, VorkError> {
        let count = if n == 0 { 10 } else { n };
        self.query_records(table, &[("last", count.to_string())])
    }

    pub fn purge_before(&self, table: &str, before_ns: i64) -> Result<usize, VorkError> {
        let body = Value::object_from(vec![("before_ns", Value::Int(before_ns))]);
        let res = self.request(
            "POST",
            &format!("/v1/kv/{}/purge", encode_segment(table)),
            &[],
            Some(&body),
        )?;
        Ok(res.get("purged").and_then(Value::as_u64).unwrap_or(0) as usize)
    }

    // --- Cluster diagnostics and anti-entropy ---

    pub fn cluster_status(&self) -> Result<ClusterStatus, VorkError> {
        let res = self.request("GET", "/v1/cluster/status", &[], None)?;
        let mut peers = Vec::new();
        if let Some(items) = res.get("peers").and_then(Value::as_array) {
            for peer in items {
                peers.push(ClusterPeer {
                    node_id: peer
                        .get("node_id")
                        .and_then(Value::as_str)
                        .unwrap_or("")
                        .to_string(),
                    address: peer
                        .get("address")
                        .and_then(Value::as_str)
                        .unwrap_or("")
                        .to_string(),
                    state: peer
                        .get("state")
                        .and_then(Value::as_str)
                        .unwrap_or("")
                        .to_string(),
                    incarnation: peer.get("incarnation").and_then(Value::as_u64).unwrap_or(0),
                    last_seen_ms_ago: peer
                        .get("last_seen_ms_ago")
                        .and_then(Value::as_i64)
                        .unwrap_or(0),
                });
            }
        }
        Ok(ClusterStatus {
            enabled: field_bool(&res, "enabled"),
            node_id: field_str(&res, "node_id")?,
            bind_address: field_str(&res, "bind_address")?,
            advertise_address: field_str(&res, "advertise_address")?,
            heartbeat_ms: field_u64(&res, "heartbeat_ms"),
            suspect_timeout_ms: field_u64(&res, "suspect_timeout_ms"),
            dead_timeout_ms: field_u64(&res, "dead_timeout_ms"),
            alive_peers: field_u64(&res, "alive_peers"),
            suspect_peers: field_u64(&res, "suspect_peers"),
            dead_peers: field_u64(&res, "dead_peers"),
            queued_messages: field_u64(&res, "queued_messages"),
            dropped_messages: field_u64(&res, "dropped_messages"),
            applied_mutations: field_u64(&res, "applied_mutations"),
            ignored_mutations: field_u64(&res, "ignored_mutations"),
            mutations_sent: field_u64(&res, "mutations_sent"),
            mutations_received: field_u64(&res, "mutations_received"),
            conflicts_resolved: field_u64(&res, "conflicts_resolved"),
            anti_entropy_syncs: field_u64(&res, "anti_entropy_syncs"),
            replication_lag_ms: field_u64(&res, "replication_lag_ms"),
            tracked_keys: field_u64(&res, "tracked_keys"),
            write_mode: field_str(&res, "write_mode")?,
            ack_timeout_ms: field_u64(&res, "ack_timeout_ms"),
            peers,
        })
    }

    pub fn cluster_sync(&self) -> Result<u64, VorkError> {
        let res = self.request("POST", "/v1/cluster/sync", &[], None)?;
        Ok(res
            .get("targeted_peers")
            .and_then(Value::as_u64)
            .unwrap_or(0))
    }

    // --- Overlay administration ---

    pub fn overlay_status(&self, view: &str) -> Result<OverlayStatus, VorkError> {
        let res = self.request(
            "GET",
            &format!("/v1/overlay/{}", encode_segment(view)),
            &[],
            None,
        )?;
        parse_overlay_status(&res)
    }

    pub fn mount_overlay(
        &self,
        view: &str,
        upper: &str,
        base: &str,
    ) -> Result<OverlayStatus, VorkError> {
        let body = Value::object_from(vec![
            ("upper", Value::String(upper.to_string())),
            ("base", Value::String(base.to_string())),
        ]);
        let res = self.request(
            "POST",
            &format!("/v1/overlay/{}", encode_segment(view)),
            &[],
            Some(&body),
        )?;
        parse_overlay_status(&res)
    }

    pub fn unmount_overlay(&self, view: &str) -> Result<bool, VorkError> {
        let path = format!("/v1/overlay/{}", encode_segment(view));
        match self.request("DELETE", &path, &[], None) {
            Ok(res) => Ok(field_bool(&res, "unmounted")),
            Err(VorkError::NotFound(_)) => Ok(false),
            Err(err) => Err(err),
        }
    }

    // --- Verified backups, key rotation and latency metrics ---

    pub fn backup(&self, path: &str) -> Result<Value, VorkError> {
        let body = if path.is_empty() {
            Value::object_from(vec![])
        } else {
            Value::object_from(vec![("path", Value::String(path.to_string()))])
        };
        self.request("POST", "/v1/admin/backup", &[], Some(&body))
    }

    pub fn backup_verify(&self, path: &str) -> Result<Value, VorkError> {
        let body = if path.is_empty() {
            Value::object_from(vec![])
        } else {
            Value::object_from(vec![("path", Value::String(path.to_string()))])
        };
        self.request("POST", "/v1/admin/backup/verify", &[], Some(&body))
    }

    pub fn rekey(
        &self,
        new_key: &str,
        old_key: &str,
        safety_backup: &str,
    ) -> Result<Value, VorkError> {
        let mut fields: Vec<(&str, Value)> =
            vec![("new_key", Value::String(new_key.to_string()))];
        if !old_key.is_empty() {
            fields.push(("old_key", Value::String(old_key.to_string())));
        }
        if !safety_backup.is_empty() {
            fields.push(("safety_backup", Value::String(safety_backup.to_string())));
        }
        let body = Value::object_from(fields);
        self.request("POST", "/v1/admin/rekey", &[], Some(&body))
    }

    pub fn metrics(&self) -> Result<MetricsSnapshot, VorkError> {
        let res = self.request("GET", "/v1/metrics", &[], None)?;
        let parse_section = |key: &str| -> Vec<(String, LatencyMetric)> {
            let mut out = Vec::new();
            if let Some(Value::Object(map)) = res.get(key) {
                for (name, value) in map {
                    out.push((
                        name.clone(),
                        LatencyMetric {
                            requests: field_u64(value, "requests"),
                            errors: field_u64(value, "errors"),
                            mean_us: field_u64(value, "mean_us"),
                            p50_us: field_u64(value, "p50_us"),
                            p95_us: field_u64(value, "p95_us"),
                            p99_us: field_u64(value, "p99_us"),
                            max_us: field_u64(value, "max_us"),
                        },
                    ));
                }
            }
            out
        };
        Ok(MetricsSnapshot {
            ok: field_bool(&res, "ok"),
            format: field_str(&res, "format").unwrap_or_default(),
            ipc: parse_section("ipc"),
            http: parse_section("http"),
        })
    }

    pub fn merge_overlay(
        &self,
        view: &str,
        target: Option<&str>,
    ) -> Result<OverlayMergeResult, VorkError> {
        let mut fields: Vec<(&str, Value)> = Vec::new();
        if let Some(target) = target {
            if !target.is_empty() {
                fields.push(("target", Value::String(target.to_string())));
            }
        }
        let body = Value::object_from(fields);
        let res = self.request(
            "POST",
            &format!("/v1/overlay/{}/merge", encode_segment(view)),
            &[],
            Some(&body),
        )?;
        Ok(OverlayMergeResult {
            merged: field_bool(&res, "merged"),
            view: field_str(&res, "view")?,
            target: field_str(&res, "target")?,
            records: field_u64(&res, "records"),
        })
    }
}

/// Returns the SDK version string.
pub fn sdk_version() -> &'static str {
    VERSION
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn short_tokens_are_rejected() {
        let err = VorkClient::new("http://127.0.0.1:8085", "short").unwrap_err();
        assert!(matches!(err, VorkError::Auth(_)));
        assert!(err.is_auth());
        assert_eq!(err.status_code(), Some(401));
    }

    #[test]
    fn percent_encoding_escapes_path_segments() {
        assert_eq!(encode_segment("a b/c"), "a%20b%2Fc");
        assert_eq!(encode_segment("safe-._~"), "safe-._~");
    }
}

//! Public data types shared by the client and store.

use crate::error::VorkError;
use crate::json::Value;

/// A typed VorDB cell value understood by the HTTP bridge.
#[derive(Debug, Clone, PartialEq)]
pub enum CellValue {
    Bool(bool),
    I64(i64),
    F64(f64),
    String(String),
    R3([f64; 3]),
    Bytes(Vec<u8>),
    /// Raw JSON value (used for Moment snapshots and generic payloads).
    Json(Value),
}

impl CellValue {
    /// Infers the VorCell type name and JSON payload representation.
    pub fn to_payload(&self) -> (&'static str, Value) {
        match self {
            CellValue::Bool(value) => ("bool", Value::Bool(*value)),
            CellValue::I64(value) => ("i64", Value::Int(*value)),
            CellValue::F64(value) => ("f64", Value::Float(*value)),
            CellValue::String(value) => ("string", Value::String(value.clone())),
            CellValue::R3(coords) => (
                "r3",
                Value::Array(vec![
                    Value::Float(coords[0]),
                    Value::Float(coords[1]),
                    Value::Float(coords[2]),
                ]),
            ),
            CellValue::Bytes(bytes) => ("bytes", Value::String(bytes_to_hex(bytes))),
            CellValue::Json(value) => match value {
                Value::Bool(_) => ("bool", value.clone()),
                Value::Int(_) => ("i64", value.clone()),
                Value::Float(_) => ("f64", value.clone()),
                Value::String(_) => ("string", value.clone()),
                Value::Array(items)
                    if items.len() == 3
                        && items
                            .iter()
                            .all(|item| matches!(item, Value::Int(_) | Value::Float(_))) =>
                {
                    ("r3", Value::Array(items.clone()))
                }
                other => ("string", Value::String(other.to_json_string())),
            },
        }
    }

    /// Returns the JSON representation (without the type wrapper).
    pub fn to_json_value(&self) -> Value {
        self.to_payload().1
    }

    /// Decodes a value returned by vork-http based on its type name.
    pub fn from_json(type_name: &str, value: &Value) -> Result<CellValue, VorkError> {
        match type_name {
            "i64" => value
                .as_i64()
                .map(CellValue::I64)
                .ok_or_else(|| VorkError::Protocol("invalid i64 value".to_string())),
            "f64" => value
                .as_f64()
                .map(CellValue::F64)
                .ok_or_else(|| VorkError::Protocol("invalid f64 value".to_string())),
            "bool" => value
                .as_bool()
                .map(CellValue::Bool)
                .ok_or_else(|| VorkError::Protocol("invalid bool value".to_string())),
            "string" => value
                .as_str()
                .map(|text| CellValue::String(text.to_string()))
                .ok_or_else(|| VorkError::Protocol("invalid string value".to_string())),
            "r3" => {
                let items = value
                    .as_array()
                    .ok_or_else(|| VorkError::Protocol("r3 value is not an array".to_string()))?;
                if items.len() != 3 {
                    return Err(VorkError::Protocol(
                        "r3 value must contain three coordinates".to_string(),
                    ));
                }
                let x = items[0]
                    .as_f64()
                    .ok_or_else(|| VorkError::Protocol("invalid r3 coordinate".to_string()))?;
                let y = items[1]
                    .as_f64()
                    .ok_or_else(|| VorkError::Protocol("invalid r3 coordinate".to_string()))?;
                let z = items[2]
                    .as_f64()
                    .ok_or_else(|| VorkError::Protocol("invalid r3 coordinate".to_string()))?;
                Ok(CellValue::R3([x, y, z]))
            }
            "bytes" => {
                let text = value
                    .as_str()
                    .ok_or_else(|| VorkError::Protocol("bytes value is not a string".to_string()))?;
                Ok(CellValue::Bytes(hex_to_bytes(text)?))
            }
            "moment" => Ok(CellValue::Json(value.clone())),
            _ => Ok(CellValue::Json(value.clone())),
        }
    }
}

impl From<bool> for CellValue {
    fn from(value: bool) -> Self {
        CellValue::Bool(value)
    }
}

impl From<i32> for CellValue {
    fn from(value: i32) -> Self {
        CellValue::I64(value as i64)
    }
}

impl From<i64> for CellValue {
    fn from(value: i64) -> Self {
        CellValue::I64(value)
    }
}

impl From<f32> for CellValue {
    fn from(value: f32) -> Self {
        CellValue::F64(value as f64)
    }
}

impl From<f64> for CellValue {
    fn from(value: f64) -> Self {
        CellValue::F64(value)
    }
}

impl From<&str> for CellValue {
    fn from(value: &str) -> Self {
        CellValue::String(value.to_string())
    }
}

impl From<String> for CellValue {
    fn from(value: String) -> Self {
        CellValue::String(value)
    }
}

impl From<[f64; 3]> for CellValue {
    fn from(value: [f64; 3]) -> Self {
        CellValue::R3(value)
    }
}

impl From<Vec<u8>> for CellValue {
    fn from(value: Vec<u8>) -> Self {
        CellValue::Bytes(value)
    }
}

impl From<Value> for CellValue {
    fn from(value: Value) -> Self {
        CellValue::Json(value)
    }
}

/// Low-level hex helpers shared with the client.
pub(crate) fn bytes_to_hex(bytes: &[u8]) -> String {
    const HEX: &[u8; 16] = b"0123456789abcdef";
    let mut out = String::with_capacity(2 + bytes.len() * 2);
    out.push_str("0x");
    for byte in bytes {
        out.push(HEX[(byte >> 4) as usize] as char);
        out.push(HEX[(byte & 0x0f) as usize] as char);
    }
    out
}

pub(crate) fn hex_to_bytes(text: &str) -> Result<Vec<u8>, VorkError> {
    let body = text
        .strip_prefix("0x")
        .or_else(|| text.strip_prefix("0X"))
        .unwrap_or(text);
    if body.len() % 2 != 0 {
        return Err(VorkError::Protocol(
            "invalid hex byte payload (odd length)".to_string(),
        ));
    }
    let bytes = body.as_bytes();
    let mut out = Vec::with_capacity(bytes.len() / 2);
    for pair in bytes.chunks_exact(2) {
        let high = hex_nibble(pair[0])
            .ok_or_else(|| VorkError::Protocol("invalid hex byte payload".to_string()))?;
        let low = hex_nibble(pair[1])
            .ok_or_else(|| VorkError::Protocol("invalid hex byte payload".to_string()))?;
        out.push((high << 4) | low);
    }
    Ok(out)
}

fn hex_nibble(byte: u8) -> Option<u8> {
    match byte {
        b'0'..=b'9' => Some(byte - b'0'),
        b'a'..=b'f' => Some(byte - b'a' + 10),
        b'A'..=b'F' => Some(byte - b'A' + 10),
        _ => None,
    }
}

/// Result of PUT /v1/kv/{table}/{key}.
#[derive(Debug, Clone, PartialEq)]
pub struct PutResult {
    pub ok: bool,
    pub table: String,
    pub key: String,
    pub cell_type: String,
    pub value: CellValue,
}

/// A record returned by prefix/range/last queries.
#[derive(Debug, Clone, PartialEq)]
pub struct QueryRecord {
    pub key: String,
    pub cell_type: String,
    pub value: CellValue,
    pub timestamp_ns: i64,
}

/// Telemetry from GET /v1/stats.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct MemoryTelemetry {
    pub vault: String,
    pub page_size_bytes: u64,
    pub mlock_locked_blocks: u64,
    pub dump_excluded_blocks: u64,
    pub mlock_degradations: u64,
    pub active_vaults: u64,
    pub total_records: u64,
}

/// Live Moment snapshot from GET /v1/hardware.
#[derive(Debug, Clone, PartialEq)]
pub struct HardwareSnapshot {
    pub label: String,
    pub timestamp: String,
    pub cpu_temp_c: Option<f64>,
    pub cpu_freq_mhz: Option<f64>,
    pub load_1m: Option<f64>,
    pub mem_used_mb: Option<f64>,
    pub mem_total_mb: Option<f64>,
    pub mem_percent: Option<f64>,
    pub disk_used_gb: Option<f64>,
    pub disk_total_gb: Option<f64>,
    pub disk_percent: Option<f64>,
    pub uptime: Option<String>,
}

/// One cluster member from GET /v1/cluster/status.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct ClusterPeer {
    pub node_id: String,
    pub address: String,
    pub state: String,
    pub incarnation: u64,
    pub last_seen_ms_ago: i64,
}

/// Cluster diagnostics and replication metrics.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct ClusterStatus {
    pub enabled: bool,
    pub node_id: String,
    pub bind_address: String,
    pub advertise_address: String,
    pub heartbeat_ms: u64,
    pub suspect_timeout_ms: u64,
    pub dead_timeout_ms: u64,
    pub alive_peers: u64,
    pub suspect_peers: u64,
    pub dead_peers: u64,
    pub queued_messages: u64,
    pub dropped_messages: u64,
    pub applied_mutations: u64,
    pub ignored_mutations: u64,
    pub mutations_sent: u64,
    pub mutations_received: u64,
    pub conflicts_resolved: u64,
    pub anti_entropy_syncs: u64,
    pub replication_lag_ms: u64,
    pub tracked_keys: u64,
    pub write_mode: String,
    pub ack_timeout_ms: u64,
    pub peers: Vec<ClusterPeer>,
}

/// Overlay view state.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct OverlayStatus {
    pub mounted: bool,
    pub view: String,
    pub upper: String,
    pub base: String,
}

/// One metric entry from GET /v1/metrics.
#[derive(Debug, Clone, PartialEq, Eq, Default)]
pub struct LatencyMetric {
    pub requests: u64,
    pub errors: u64,
    pub mean_us: u64,
    pub p50_us: u64,
    pub p95_us: u64,
    pub p99_us: u64,
    pub max_us: u64,
}

/// Latency metrics snapshot from GET /v1/metrics.
#[derive(Debug, Clone, PartialEq, Eq, Default)]
pub struct MetricsSnapshot {
    pub ok: bool,
    pub format: String,
    pub ipc: Vec<(String, LatencyMetric)>,
    pub http: Vec<(String, LatencyMetric)>,
}

/// Result of POST /v1/overlay/{view}/merge.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct OverlayMergeResult {
    pub merged: bool,
    pub view: String,
    pub target: String,
    pub records: u64,
}

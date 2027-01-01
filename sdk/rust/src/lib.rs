//! Zero-dependency Rust SDK for the `vork-http` REST/JSON bridge (v3.2.1).
//!
//! The client speaks plain HTTP/1.1 over `std::net::TcpStream` (TLS is not
//! supported by this zero-dependency build) and uses a small built-in JSON
//! parser/serializer. It provides the same feature set as the Python,
//! TypeScript/JavaScript and Go SDKs: typed cells (`i64`, `f64`, `bool`,
//! `string`, `r3`, `bytes`, `moment`), prefix/last/purge queries, cluster
//! diagnostics/sync, overlay administration and a high-level store with a TTL
//! cache.

pub mod client;
pub mod error;
pub mod json;
pub mod store;
pub mod types;

/// The default address of vork-http.
pub const DEFAULT_BASE_URL: &str = "http://127.0.0.1:8085";
/// The default Bearer token file path.
pub const DEFAULT_TOKEN_FILE: &str = "/etc/vorkd/http.token";
/// The SDK version.
pub const VERSION: &str = "3.2.1";

pub use client::{sdk_version, VorkClient};
pub use error::VorkError;
pub use json::Value;
pub use store::{RowQuery, VorkStore};
pub use types::{
    CellValue, ClusterPeer, ClusterStatus, HardwareSnapshot, MemoryTelemetry, OverlayMergeResult,
    LatencyMetric, MetricsSnapshot, OverlayStatus, PutResult, QueryRecord,
};

/// Convenience alias for a three-dimensional spatial vector.
pub type R3 = [f64; 3];

# Vork Rust SDK (`vork-sdk` 3.1.0)

Zero-dependency Rust client and high-level store for the `vork-http` REST/JSON
bridge. Only `std` is used: the HTTP/1.1 exchange is performed over
`std::net::TcpStream` (plain `http://`; TLS is out of scope for the
zero-dependency build) and JSON is handled by the built-in parser/serializer.

```rust
use std::time::Duration;
use vork_sdk::{RowQuery, Value, VorkClient, VorkStore};

fn main() -> Result<(), vork_sdk::VorkError> {
    let client = VorkClient::from_env()?; // VORK_HTTP_URL/TOKEN/VAULT
    client.create_table("sessions")?;
    client.put("sessions", "node_pos", [10.5f64, -3.2, 42.0])?;
    client.put("sessions", "blob", vec![1u8, 2, 3, 4])?;
    client.capture_moment("sessions", "start_snap", "startup")?;
    println!("{:?}", client.get("sessions", "node_pos")?);
    client.save()?;

    // Cluster diagnostics and overlay administration.
    let status = client.cluster_status()?;
    let targeted = client.cluster_sync()?;
    println!("{} {}", status.write_mode, targeted);
    client.mount_overlay("prod_view", "work", "prod")?;
    client.merge_overlay("prod_view", None)?;

    let store = VorkStore::new(
        Some("http://127.0.0.1:8085"),
        Some(&std::env::var("VORK_HTTP_TOKEN").unwrap_or_default()),
        Some("my_service"),
        Duration::from_secs(5),
    );
    let row = Value::object_from(vec![
        ("name", Value::String("Alice".into())),
        ("active", Value::Bool(true)),
    ]);
    store.put_row("users", "alice", &row)?;
    let rows = store.query_rows("users", &RowQuery::prefix("a"))?;
    println!("{rows:?}");
    Ok(())
}
```

Authentication resolves `VORK_HTTP_TOKEN` / `KLIB_HTTP_TOKEN`, then the token
file (default `/etc/vorkd/http.token`). Tokens must contain at least 32
characters.

Run the tests against a live `vork-http` instance:

```bash
VORK_HTTP_URL=http://127.0.0.1:8085 VORK_HTTP_TOKEN=... cargo test
```

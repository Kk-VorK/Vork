use std::time::{Duration, SystemTime, UNIX_EPOCH};

use vork_sdk::{CellValue, RowQuery, Value, VorkClient, VorkError, VorkStore};

fn test_env() -> (String, String, String, bool) {
    let base_url = std::env::var("VORK_SDK_TEST_URL")
        .ok()
        .filter(|value| !value.is_empty())
        .or_else(|| std::env::var("VORK_HTTP_URL").ok().filter(|value| !value.is_empty()));
    let token = std::env::var("VORK_SDK_TEST_TOKEN")
        .ok()
        .filter(|value| !value.is_empty())
        .or_else(|| std::env::var("VORK_HTTP_TOKEN").ok().filter(|value| !value.is_empty()));
    let vault = std::env::var("VORK_SDK_TEST_VAULT")
        .ok()
        .filter(|value| !value.is_empty())
        .or_else(|| std::env::var("VORK_VAULT").ok().filter(|value| !value.is_empty()))
        .unwrap_or_else(|| "default".to_string());
    let cluster = std::env::var("VORK_SDK_TEST_CLUSTER").unwrap_or_default() == "1";
    (
        base_url.unwrap_or_default(),
        token.unwrap_or_default(),
        vault,
        cluster,
    )
}

#[test]
fn client_and_store_integration() {
    let (base_url, token, vault, cluster_enabled) = test_env();
    if base_url.is_empty() || token.is_empty() {
        eprintln!("skipping integration test: VORK_SDK_TEST_URL/VORK_HTTP_TOKEN not configured");
        return;
    }
    let client = VorkClient::new(&base_url, &token)
        .expect("client")
        .with_vault(&vault);
    assert!(client.ping().expect("ping"));

    let stats = client.stats().expect("stats");
    assert_eq!(stats.vault, vault);
    assert!(stats.page_size_bytes > 0);

    let hardware = client.hardware().expect("hardware");
    assert!(!hardware.label.is_empty());
    assert!(!hardware.timestamp.is_empty());

    let pid = std::process::id();
    let table = format!("sdk_rs_{pid}");
    let _ = client.drop_table(&table);
    assert!(client.create_table(&table).expect("create_table"));
    assert!(client.tables().expect("tables").contains(&table));

    client.put(&table, "str", "hello").expect("put str");
    client.put(&table, "int", 42i64).expect("put int");
    client.put(&table, "float", 3.25f64).expect("put float");
    client.put(&table, "bool", true).expect("put bool");
    client
        .put(&table, "vec", [1.0f64, -2.5, 9.75])
        .expect("put r3");
    client
        .put(&table, "blob", vec![0u8, 1, 2, 255])
        .expect("put bytes");
    client
        .capture_moment(&table, "mom", "sdk-label")
        .expect("capture moment");

    assert_eq!(
        client.get(&table, "str").expect("get str"),
        CellValue::String("hello".to_string())
    );
    assert_eq!(client.get(&table, "int").expect("get int"), CellValue::I64(42));
    assert_eq!(
        client.get(&table, "float").expect("get float"),
        CellValue::F64(3.25)
    );
    assert_eq!(client.get(&table, "bool").expect("get bool"), CellValue::Bool(true));
    assert_eq!(
        client.get(&table, "vec").expect("get vec"),
        CellValue::R3([1.0, -2.5, 9.75])
    );
    assert_eq!(
        client.get(&table, "blob").expect("get blob"),
        CellValue::Bytes(vec![0, 1, 2, 255])
    );
    match client.get(&table, "mom").expect("get mom") {
        CellValue::Json(value) => {
            assert_eq!(value.get("label").and_then(Value::as_str), Some("sdk-label"));
        }
        other => panic!("unexpected moment value: {other:?}"),
    }

    let records = client.scan_prefix(&table, "s", Some(10)).expect("scan");
    assert!(records.iter().any(|record| record.key == "str"));
    assert_eq!(client.last_n(&table, 2).expect("last_n").len(), 2);

    let future_ns = (SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .expect("clock")
        .as_nanos() as i64)
        + 3_600_000_000_000i64;
    assert!(client.purge_before(&table, future_ns).expect("purge") >= 1);
    let err = client.get(&table, "str").expect_err("purged key must be missing");
    assert!(err.is_not_found());

    client.put(&table, "gone", "bye").expect("put gone");
    assert!(client.delete(&table, "gone").expect("delete"));
    assert!(client
        .get(&table, "gone")
        .expect_err("deleted key must be missing")
        .is_not_found());
    assert!(client.drop_table(&table).expect("drop_table"));

    let store = VorkStore::new(Some(&base_url), Some(&token), Some(&vault), Duration::from_secs(5));
    assert!(store.is_available());
    let row_table = format!("sdk_rs_rows_{pid}");
    let row = Value::object_from(vec![
        ("name", Value::String("Alice".to_string())),
        ("active", Value::Bool(true)),
    ]);
    store.put_row(&row_table, "a1", &row).expect("put_row");
    store
        .put_row(
            &row_table,
            "a2",
            &Value::object_from(vec![
                ("name", Value::String("Ada".to_string())),
                ("active", Value::Bool(false)),
            ]),
        )
        .expect("put_row a2");
    let loaded = store
        .get_row(&row_table, "a1")
        .expect("get_row")
        .expect("row exists");
    assert_eq!(loaded.get("name").and_then(Value::as_str), Some("Alice"));
    assert_eq!(loaded.get("active").and_then(Value::as_bool), Some(true));
    let rows = store
        .query_rows(&row_table, &RowQuery::prefix("a"))
        .expect("query_rows");
    assert_eq!(rows.len(), 2);
    assert!(store.get_row(&row_table, "missing").expect("missing row").is_none());
    assert!(store.delete_row(&row_table, "a1").expect("delete_row"));
    assert!(!store.delete_row(&row_table, "a1").expect("delete_row twice"));

    let cache_table = format!("sdk_rs_cache_{pid}");
    let cached_value = Value::object_from(vec![(
        "nested",
        Value::Array(vec![Value::Int(1), Value::Int(2), Value::Int(3)]),
    )]);
    store
        .set_cache("k1", &cached_value, &cache_table)
        .expect("set_cache");
    assert_eq!(
        store.get_cache("k1", Duration::from_secs(60), &cache_table),
        Some(cached_value)
    );
    assert!(store.save_now().expect("save_now"));

    let view = format!("sdk_rs_view_{pid}");
    let upper = format!("sdk_rs_upper_{pid}");
    let base = "sdk_seedbase".to_string();
    let mounted = client.mount_overlay(&view, &upper, &base).expect("mount");
    assert!(mounted.mounted);
    assert_eq!(mounted.base, base);
    let status = client.overlay_status(&view).expect("overlay status");
    assert!(status.mounted);
    assert_eq!(status.upper, upper);
    let view_client = VorkClient::new(&base_url, &token)
        .expect("view client")
        .with_vault(&view);
    assert_eq!(
        view_client.get("items", "base_key").expect("view get base"),
        CellValue::String("base_value".to_string())
    );
    view_client
        .put("items", "staged", "value")
        .expect("view put");
    let merged = client.merge_overlay(&view, None).expect("merge");
    assert!(merged.merged);
    assert!(!client.unmount_overlay(&view).expect("unmount after merge"));

    let cluster = client.cluster_status().expect("cluster_status");
    assert_eq!(cluster.enabled, cluster_enabled);
    assert!(!cluster.write_mode.is_empty());
    if cluster_enabled {
        client.cluster_sync().expect("cluster_sync");
    }

    let missing = VorkClient::new(&base_url, &token)
        .expect("missing client")
        .get(&format!("sdk_rs_missing_{pid}"), "nope");
    assert!(matches!(missing, Err(VorkError::NotFound(_))));

    let backup_path = std::env::temp_dir()
        .join(format!("vork_sdk_rs_{pid}_{vault}.k"))
        .to_string_lossy()
        .to_string();
    let backup = client.backup(&backup_path).expect("backup");
    assert_eq!(backup.get("ok").and_then(Value::as_bool), Some(true));
    let verify = client.backup_verify(&backup_path).expect("backup_verify");
    assert_eq!(verify.get("ok").and_then(Value::as_bool), Some(true));
    assert_eq!(verify.get("manifest_ok").and_then(Value::as_bool), Some(true));
    let metrics = client.metrics().expect("metrics");
    assert!(metrics.ok);
    assert_eq!(metrics.format, "vork.metrics/v1");
    let safety_path = std::env::temp_dir()
        .join(format!("vork_sdk_rs_{pid}_{vault}_safety.k"))
        .to_string_lossy()
        .to_string();
    let rekey = client
        .rekey(&"1234567890abcdef".repeat(4), "", &safety_path)
        .expect("rekey");
    assert_eq!(rekey.get("ok").and_then(Value::as_bool), Some(true));
}

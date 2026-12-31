import test from "node:test";
import assert from "node:assert/strict";
import os from "node:os";
import path from "node:path";

import {
  VorkAuthError,
  VorkClient,
  VorkNotFoundError,
  VorkStore,
} from "../src/index.js";

const TEST_URL = process.env.VORK_SDK_TEST_URL || process.env.VORK_HTTP_URL || "";
const TEST_TOKEN = process.env.VORK_SDK_TEST_TOKEN || process.env.VORK_HTTP_TOKEN || "";
const TEST_VAULT = process.env.VORK_SDK_TEST_VAULT || process.env.VORK_VAULT || "default";
const TEST_CLUSTER = process.env.VORK_SDK_TEST_CLUSTER === "1";
const skip = TEST_URL && TEST_TOKEN ? false : "VORK_SDK_TEST_URL/VORK_HTTP_TOKEN not configured";

function makeClient(vault = TEST_VAULT) {
  return new VorkClient({
    baseUrl: TEST_URL,
    token: TEST_TOKEN,
    vault,
  });
}

test("inferPayload infers native Vork cell types", () => {
  assert.deepEqual(VorkClient.inferPayload(true), { type: "bool", value: true });
  assert.deepEqual(VorkClient.inferPayload(42), { type: "i64", value: 42 });
  assert.deepEqual(VorkClient.inferPayload(1.5), { type: "f64", value: 1.5 });
  assert.deepEqual(VorkClient.inferPayload("hello"), { type: "string", value: "hello" });
  assert.deepEqual(VorkClient.inferPayload([1, 2.5, 3]), { type: "r3", value: [1, 2.5, 3] });
  assert.deepEqual(VorkClient.inferPayload(new Uint8Array([0xde, 0xad])), {
    type: "bytes",
    value: "0xdead",
  });
});

test("rejects short tokens", () => {
  assert.throws(
    () => new VorkClient({ baseUrl: TEST_URL || "http://127.0.0.1:8085", token: "short" }),
    VorkAuthError,
  );
});

test("client and store roundtrip through vork-http", { skip }, async () => {
  const client = makeClient();
  assert.equal(await client.ping(), true);

  const stats = await client.stats();
  assert.equal(stats.ok, true);
  assert.equal(stats.vault, TEST_VAULT);
  assert.equal(typeof stats.page_size_bytes, "number");
  assert.equal(typeof stats.total_records, "number");

  const hardware = await client.hardware();
  assert.equal(typeof hardware.label, "string");
  assert.equal(typeof hardware.timestamp, "string");

  const table = `sdk_ts_${process.pid}`;
  await client.drop_table(table).catch(() => false);
  assert.equal(await client.create_table(table), true);
  assert.ok((await client.tables()).includes(table));

  await client.put(table, "str", "hello");
  await client.put(table, "int", 42);
  await client.put(table, "big", 9007199254740991);
  await client.put(table, "float", 3.25);
  await client.put(table, "bool", true);
  await client.put(table, "vec", [1.0, -2.5, 9.75]);
  await client.put(table, "blob", new Uint8Array([0, 1, 2, 255]));
  await client.capture_moment(table, "mom", "sdk-label");

  assert.equal(await client.get(table, "str"), "hello");
  assert.equal(await client.get(table, "int"), 42);
  assert.equal(await client.get(table, "big"), 9007199254740991);
  assert.equal(await client.get(table, "float"), 3.25);
  assert.equal(await client.get(table, "bool"), true);
  assert.deepEqual(await client.get(table, "vec"), [1, -2.5, 9.75]);
  assert.deepEqual([...(await client.get(table, "blob"))], [0, 1, 2, 255]);
  const moment = await client.get(table, "mom");
  assert.equal(moment.label, "sdk-label");

  const records = await client.scan_prefix(table, "s", 10);
  assert.ok(records.some((record) => record.key === "str"));
  const last = await client.last_n(table, 2);
  assert.equal(last.length, 2);

  const purged = await client.purge_before(table, Date.now() * 1_000_000 + 10_000_000_000);
  assert.ok(purged >= 1);
  await assert.rejects(() => client.get(table, "str"), VorkNotFoundError);

  await client.put(table, "gone", "bye");
  assert.equal(await client.delete(table, "gone"), true);
  await assert.rejects(() => client.get(table, "gone"), VorkNotFoundError);
  assert.equal(await client.drop_table(table), true);

  const store = new VorkStore({
    baseUrl: TEST_URL,
    token: TEST_TOKEN,
    vault: TEST_VAULT,
  });
  assert.equal(await store.is_available(), true);
  const rowTable = `sdk_ts_rows_${process.pid}`;
  await store.put_row(rowTable, "a1", { name: "Alice", active: true });
  await store.put_row(rowTable, "a2", { name: "Ada", active: false });
  const row = await store.get_row(rowTable, "a1");
  assert.equal(row.name, "Alice");
  assert.equal(row.active, true);
  const rows = await store.query_rows(rowTable, { prefix: "a" });
  assert.equal(rows.length, 2);
  assert.equal(await store.get_row(rowTable, "missing"), null);
  assert.equal(await store.delete_row(rowTable, "a1"), true);
  assert.equal(await store.delete_row(rowTable, "a1"), false);

  await store.set_cache("k1", { nested: [1, 2, 3] }, `sdk_ts_cache_${process.pid}`);
  assert.deepEqual(
    await store.get_cache("k1", 60, `sdk_ts_cache_${process.pid}`),
    { nested: [1, 2, 3] },
  );
  assert.equal(await store.save_now(), true);

  const overlayView = `sdk_ts_view_${process.pid}`;
  const upper = `sdk_ts_upper_${process.pid}`;
  const base = "sdk_seedbase";
  const mounted = await client.mount_overlay(overlayView, upper, base);
  assert.equal(mounted.mounted, true);
  const status = await client.overlay_status(overlayView);
  assert.equal(status.upper, upper);
  assert.equal(status.base, base);
  const viewClient = makeClient(overlayView);
  assert.equal(await viewClient.get("items", "base_key"), "base_value");
  await viewClient.put("items", "staged", "value");
  const merged = await client.merge_overlay(overlayView);
  assert.equal(merged.merged, true);
  const unmounted = await client.unmount_overlay(overlayView);
  assert.equal(unmounted, false);

  const cluster = await client.cluster_status();
  assert.equal(cluster.enabled, TEST_CLUSTER);
  assert.equal(typeof cluster.write_mode, "string");
  assert.ok(Array.isArray(cluster.peers));
  if (TEST_CLUSTER) {
    assert.equal(typeof (await client.cluster_sync()), "number");
  }

  const backupPath = path.join(os.tmpdir(), `vork_sdk_ts_${process.pid}_${TEST_VAULT}.k`);
  const backup = await client.backup(backupPath);
  assert.equal(backup.ok, true);
  const verify = await client.backup_verify(backupPath);
  assert.equal(verify.ok, true);
  assert.equal(verify.manifest_ok, true);
  const metrics = await client.metrics();
  assert.equal(metrics.ok, true);
  assert.equal(typeof metrics.ipc, "object");
  assert.equal(typeof metrics.http, "object");
  const safetyPath = path.join(os.tmpdir(), `vork_sdk_ts_${process.pid}_${TEST_VAULT}_safety.k`);
  const rekey = await client.rekey("cd".repeat(32), "", safetyPath);
  assert.equal(rekey.ok, true);
  assert.equal(rekey.new_fingerprint.length, 64);
});

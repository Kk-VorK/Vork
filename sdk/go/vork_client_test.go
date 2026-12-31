package vork

import (
	"fmt"
	"os"
	"reflect"
	"testing"
	"time"
)

func testEnv() (baseURL, token, vault string, cluster bool) {
	baseURL = os.Getenv("VORK_SDK_TEST_URL")
	if baseURL == "" {
		baseURL = os.Getenv("VORK_HTTP_URL")
	}
	token = os.Getenv("VORK_SDK_TEST_TOKEN")
	if token == "" {
		token = os.Getenv("VORK_HTTP_TOKEN")
	}
	vault = os.Getenv("VORK_SDK_TEST_VAULT")
	if vault == "" {
		vault = os.Getenv("VORK_VAULT")
	}
	if vault == "" {
		vault = "default"
	}
	cluster = os.Getenv("VORK_SDK_TEST_CLUSTER") == "1"
	return
}

func TestInferPayload(t *testing.T) {
	cases := []struct {
		name      string
		value     any
		forceType string
		wantType  string
		wantValue any
	}{
		{"bool", true, "", "bool", true},
		{"int", int64(42), "", "i64", int64(42)},
		{"float", 3.25, "", "f64", 3.25},
		{"string", "hi", "", "string", "hi"},
		{"bytes", []byte{0xde, 0xad}, "", "bytes", "0xdead"},
		{"r3", R3{1, 2.5, -3}, "", "r3", []float64{1, 2.5, -3}},
		{"forced moment", "snap", "moment", "moment", "snap"},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			payload, err := inferPayload(tc.value, tc.forceType)
			if err != nil {
				t.Fatalf("inferPayload returned error: %v", err)
			}
			if payload.Type != tc.wantType {
				t.Fatalf("type = %q, want %q", payload.Type, tc.wantType)
			}
			if !reflect.DeepEqual(payload.Value, tc.wantValue) {
				t.Fatalf("value = %#v, want %#v", payload.Value, tc.wantValue)
			}
		})
	}
}

func TestShortTokenRejected(t *testing.T) {
	_, err := NewClient("http://127.0.0.1:8085", WithToken("short"))
	if err == nil || !IsAuthError(err) {
		t.Fatalf("expected VorkAuthError, got %v", err)
	}
}

func TestClientIntegration(t *testing.T) {
	baseURL, token, vault, clusterEnabled := testEnv()
	if baseURL == "" || token == "" {
		t.Skip("VORK_SDK_TEST_URL/VORK_HTTP_TOKEN not configured")
	}
	client, err := NewClient(baseURL, WithToken(token), WithVault(vault))
	if err != nil {
		t.Fatalf("NewClient: %v", err)
	}
	ok, err := client.Ping()
	if err != nil || !ok {
		t.Fatalf("Ping = %v, %v", ok, err)
	}
	stats, err := client.Stats()
	if err != nil {
		t.Fatalf("Stats: %v", err)
	}
	if !stats.OK || stats.Vault != vault || stats.PageSizeBytes <= 0 {
		t.Fatalf("unexpected stats: %+v", stats)
	}
	hardware, err := client.Hardware()
	if err != nil {
		t.Fatalf("Hardware: %v", err)
	}
	if hardware.Label == "" || hardware.Timestamp == "" {
		t.Fatalf("unexpected hardware snapshot: %+v", hardware)
	}

	pid := os.Getpid()
	table := fmt.Sprintf("sdk_go_%d", pid)
	_, _ = client.DropTable(table)
	if created, err := client.CreateTable(table); err != nil || !created {
		t.Fatalf("CreateTable = %v, %v", created, err)
	}
	tables, err := client.Tables()
	if err != nil {
		t.Fatalf("Tables: %v", err)
	}
	found := false
	for _, name := range tables {
		if name == table {
			found = true
		}
	}
	if !found {
		t.Fatalf("table %q missing from %v", table, tables)
	}

	values := []struct {
		key   string
		value any
		want  any
	}{
		{"str", "hello", "hello"},
		{"int", int64(42), int64(42)},
		{"float", 3.25, 3.25},
		{"bool", true, true},
		{"vec", R3{1, -2.5, 9.75}, R3{1, -2.5, 9.75}},
		{"blob", []byte{0, 1, 2, 255}, []byte{0, 1, 2, 255}},
	}
	for _, item := range values {
		if _, err := client.Put(table, item.key, item.value); err != nil {
			t.Fatalf("Put(%s): %v", item.key, err)
		}
		got, err := client.Get(table, item.key)
		if err != nil {
			t.Fatalf("Get(%s): %v", item.key, err)
		}
		if !reflect.DeepEqual(got, item.want) {
			t.Fatalf("Get(%s) = %#v, want %#v", item.key, got, item.want)
		}
	}
	if _, err := client.CaptureMoment(table, "mom", "sdk-label"); err != nil {
		t.Fatalf("CaptureMoment: %v", err)
	}
	momentValue, err := client.Get(table, "mom")
	if err != nil {
		t.Fatalf("Get(mom): %v", err)
	}
	moment, ok := momentValue.(map[string]any)
	if !ok || moment["label"] != "sdk-label" {
		t.Fatalf("unexpected moment value: %#v", momentValue)
	}

	records, err := client.ScanPrefix(table, "s", 10)
	if err != nil {
		t.Fatalf("ScanPrefix: %v", err)
	}
	if len(records) == 0 || records[0].Key != "str" {
		t.Fatalf("unexpected scan records: %+v", records)
	}
	last, err := client.LastN(table, 2)
	if err != nil || len(last) != 2 {
		t.Fatalf("LastN = %d records, %v", len(last), err)
	}
	purged, err := client.PurgeBefore(table, time.Now().Add(time.Hour).UnixNano())
	if err != nil || purged < 1 {
		t.Fatalf("PurgeBefore = %d, %v", purged, err)
	}
	if _, err := client.Get(table, "str"); !IsNotFoundError(err) {
		t.Fatalf("expected VorkNotFoundError after purge, got %v", err)
	}
	if _, err := client.Put(table, "gone", "bye"); err != nil {
		t.Fatalf("Put(gone): %v", err)
	}
	if deleted, err := client.Delete(table, "gone"); err != nil || !deleted {
		t.Fatalf("Delete = %v, %v", deleted, err)
	}
	if _, err := client.Get(table, "gone"); !IsNotFoundError(err) {
		t.Fatalf("expected VorkNotFoundError after delete, got %v", err)
	}
	if dropped, err := client.DropTable(table); err != nil || !dropped {
		t.Fatalf("DropTable = %v, %v", dropped, err)
	}

	store := NewStore(baseURL, WithToken(token), WithVault(vault))
	if !store.IsAvailable() {
		t.Fatal("store reports unavailable")
	}
	rowTable := fmt.Sprintf("sdk_go_rows_%d", pid)
	if _, err := store.PutRow(rowTable, "a1", map[string]any{"name": "Alice", "active": true}); err != nil {
		t.Fatalf("PutRow: %v", err)
	}
	if _, err := store.PutRow(rowTable, "a2", map[string]any{"name": "Ada", "active": false}); err != nil {
		t.Fatalf("PutRow a2: %v", err)
	}
	row, err := store.GetRow(rowTable, "a1")
	if err != nil || row["name"] != "Alice" || row["active"] != true {
		t.Fatalf("GetRow = %#v, %v", row, err)
	}
	rows, err := store.QueryRows(rowTable, WithPrefix("a"))
	if err != nil || len(rows) != 2 {
		t.Fatalf("QueryRows = %d rows, %v", len(rows), err)
	}
	if missing, err := store.GetRow(rowTable, "missing"); err != nil || missing != nil {
		t.Fatalf("GetRow(missing) = %#v, %v", missing, err)
	}
	if deleted, err := store.DeleteRow(rowTable, "a1"); err != nil || !deleted {
		t.Fatalf("DeleteRow = %v, %v", deleted, err)
	}
	if deleted, err := store.DeleteRow(rowTable, "a1"); err != nil || deleted {
		t.Fatalf("DeleteRow twice = %v, %v", deleted, err)
	}
	cacheTable := fmt.Sprintf("sdk_go_cache_%d", pid)
	if err := store.SetCache("k1", map[string]any{"nested": []any{1, 2, 3}}, cacheTable); err != nil {
		t.Fatalf("SetCache: %v", err)
	}
	cached, ok := store.GetCache("k1", time.Minute, cacheTable)
	if !ok || !reflect.DeepEqual(cached, map[string]any{"nested": []any{int64(1), int64(2), int64(3)}}) {
		t.Fatalf("GetCache = %#v, %v", cached, ok)
	}
	if saved, err := store.SaveNow(); err != nil || !saved {
		t.Fatalf("SaveNow = %v, %v", saved, err)
	}

	view := fmt.Sprintf("sdk_go_view_%d", pid)
	upper := fmt.Sprintf("sdk_go_upper_%d", pid)
	base := "sdk_seedbase"
	mounted, err := client.MountOverlay(view, upper, base)
	if err != nil || !mounted.Mounted || mounted.Base != base {
		t.Fatalf("MountOverlay = %+v, %v", mounted, err)
	}
	status, err := client.OverlayStatus(view)
	if err != nil || !status.Mounted || status.Upper != upper {
		t.Fatalf("OverlayStatus = %+v, %v", status, err)
	}
	viewClient, err := NewClient(baseURL, WithToken(token), WithVault(view))
	if err != nil {
		t.Fatalf("view client: %v", err)
	}
	if baseValue, err := viewClient.Get("items", "base_key"); err != nil || baseValue != "base_value" {
		t.Fatalf("view Get(base_key) = %#v, %v", baseValue, err)
	}
	if _, err := viewClient.Put("items", "staged", "value"); err != nil {
		t.Fatalf("view Put: %v", err)
	}
	merged, err := client.MergeOverlay(view, "")
	if err != nil || !merged.Merged {
		t.Fatalf("MergeOverlay = %+v, %v", merged, err)
	}
	if unmounted, err := client.UnmountOverlay(view); err != nil || unmounted {
		t.Fatalf("UnmountOverlay after merge = %v, %v", unmounted, err)
	}

	cluster, err := client.ClusterStatus()
	if err != nil {
		t.Fatalf("ClusterStatus: %v", err)
	}
	if cluster.Enabled != clusterEnabled || cluster.WriteMode == "" {
		t.Fatalf("unexpected cluster status: %+v", cluster)
	}
	if clusterEnabled {
		if _, err := client.ClusterSync(); err != nil {
			t.Fatalf("ClusterSync: %v", err)
		}
	}

	backupPath := fmt.Sprintf("%s/vork_sdk_go_%d_%s.k", os.TempDir(), pid, vault)
	backup, err := client.Backup(backupPath)
	if err != nil || !backup.OK || backup.Path == "" || backup.ManifestPath == "" {
		t.Fatalf("Backup = %+v, %v", backup, err)
	}
	verify, err := client.BackupVerify(backupPath)
	if err != nil || !verify.OK || !verify.ManifestOK {
		t.Fatalf("BackupVerify = %+v, %v", verify, err)
	}
	metrics, err := client.Metrics()
	if err != nil || !metrics.OK || metrics.IPC == nil || metrics.HTTP == nil {
		t.Fatalf("Metrics = %+v, %v", metrics, err)
	}
	safetyPath := fmt.Sprintf("%s/vork_sdk_go_%d_%s_safety.k", os.TempDir(), pid, vault)
	rekey, err := client.Rekey("efefefefefefefefefefefefefefefefefefefefefefefefefefefefefefefef", "", safetyPath)
	if err != nil || !rekey.OK || len(rekey.NewFingerprint) != 64 {
		t.Fatalf("Rekey = %+v, %v", rekey, err)
	}
}

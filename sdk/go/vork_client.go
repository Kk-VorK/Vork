// Package vork is a zero-dependency Go SDK for the vork-http REST/JSON bridge.
package vork

import (
	"bytes"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"math"
	"net/http"
	"net/url"
	"os"
	"strconv"
	"strings"
	"time"
)

const (
	// DefaultBaseURL is the default address of vork-http.
	DefaultBaseURL = "http://127.0.0.1:8085"
	// DefaultTokenFile is the default Bearer token file.
	DefaultTokenFile = "/etc/vorkd/http.token"
	// Version is the SDK version.
	Version = "3.2.0"
)

// VorkError is the base error returned by the SDK.
type VorkError struct {
	Message    string
	StatusCode int
}

func (e *VorkError) Error() string { return e.Message }

// VorkAuthError reports missing or invalid Bearer authentication (HTTP 401).
type VorkAuthError struct {
	*VorkError
}

func (e *VorkAuthError) Unwrap() error { return e.VorkError }

// VorkNotFoundError reports a missing table or key (HTTP 404).
type VorkNotFoundError struct {
	*VorkError
}

func (e *VorkNotFoundError) Unwrap() error { return e.VorkError }

// IsAuthError reports whether err is a VorkAuthError.
func IsAuthError(err error) bool {
	var target *VorkAuthError
	return errors.As(err, &target)
}

// IsNotFoundError reports whether err is a VorkNotFoundError.
func IsNotFoundError(err error) bool {
	var target *VorkNotFoundError
	return errors.As(err, &target)
}

// StatusCode returns the HTTP status code attached to err, or 0.
func StatusCode(err error) int {
	if err == nil {
		return 0
	}
	var verr *VorkError
	if errors.As(err, &verr) {
		return verr.StatusCode
	}
	return 0
}

func newHTTPError(status int, message, detail string) error {
	if detail != "" {
		message = message + ": " + detail
	}
	base := &VorkError{Message: message, StatusCode: status}
	switch status {
	case http.StatusUnauthorized:
		return &VorkAuthError{base}
	case http.StatusNotFound:
		return &VorkNotFoundError{base}
	default:
		return base
	}
}

// Option configures a Client.
type Option func(*Client)

// WithToken sets an explicit Bearer token.
func WithToken(token string) Option {
	return func(c *Client) { c.Token = token }
}

// WithTokenFile sets the token file path.
func WithTokenFile(path string) Option {
	return func(c *Client) { c.tokenFile = path }
}

// WithVault sets the default vault name.
func WithVault(vault string) Option {
	return func(c *Client) { c.Vault = vault }
}

// WithTimeout sets the HTTP request timeout.
func WithTimeout(timeout time.Duration) Option {
	return func(c *Client) { c.Timeout = timeout }
}

// WithHTTPClient sets a custom net/http client.
func WithHTTPClient(hc *http.Client) Option {
	return func(c *Client) { c.HTTPClient = hc }
}

// Client is a typed HTTP client for vork-http.
type Client struct {
	BaseURL    string
	Vault      string
	Token      string
	Timeout    time.Duration
	HTTPClient *http.Client

	tokenFile string
}

func resolveTokenFile(path string) string {
	data, err := os.ReadFile(path)
	if err != nil {
		return ""
	}
	for _, raw := range strings.Split(string(data), "\n") {
		line := strings.TrimSpace(raw)
		if line == "" || strings.HasPrefix(line, "#") {
			continue
		}
		if strings.HasPrefix(line, "VORK_HTTP_TOKEN=") {
			return strings.TrimSpace(strings.TrimPrefix(line, "VORK_HTTP_TOKEN="))
		}
		if strings.HasPrefix(line, "KLIB_HTTP_TOKEN=") {
			return strings.TrimSpace(strings.TrimPrefix(line, "KLIB_HTTP_TOKEN="))
		}
		return line
	}
	return ""
}

func resolveToken(tokenFile string) string {
	for _, env := range []string{"VORK_HTTP_TOKEN", "KLIB_HTTP_TOKEN"} {
		if v := strings.TrimSpace(os.Getenv(env)); v != "" {
			return v
		}
	}
	return resolveTokenFile(tokenFile)
}

// NewClient creates an authenticated vork-http client.
func NewClient(baseURL string, opts ...Option) (*Client, error) {
	if baseURL == "" {
		baseURL = firstNonEmpty(os.Getenv("VORK_HTTP_URL"), os.Getenv("KLIB_HTTP_URL"), DefaultBaseURL)
	}
	c := &Client{
		BaseURL:   strings.TrimRight(baseURL, "/"),
		Vault:     "default",
		Timeout:   5 * time.Second,
		tokenFile: DefaultTokenFile,
	}
	for _, opt := range opts {
		opt(c)
	}
	if c.Token == "" {
		c.Token = resolveToken(c.tokenFile)
	}
	if len(c.Token) < 32 {
		return nil, &VorkAuthError{&VorkError{
			Message: "Bearer token not configured or too short (<32 chars).",
		}}
	}
	if c.Timeout <= 0 {
		c.Timeout = 5 * time.Second
	}
	if c.HTTPClient == nil {
		c.HTTPClient = &http.Client{Timeout: c.Timeout}
	}
	return c, nil
}

func firstNonEmpty(values ...string) string {
	for _, v := range values {
		if v != "" {
			return v
		}
	}
	return ""
}

func (c *Client) do(method, path string, query url.Values, body any, out any) (int, error) {
	params := url.Values{}
	params.Set("vault", c.Vault)
	for key, values := range query {
		if len(values) > 0 {
			params.Set(key, values[0])
		}
	}
	fullURL := c.BaseURL + path
	if encoded := params.Encode(); encoded != "" {
		fullURL += "?" + encoded
	}

	var reader io.Reader
	if body != nil {
		payload, err := json.Marshal(body)
		if err != nil {
			return 0, &VorkError{Message: fmt.Sprintf("encode request: %v", err)}
		}
		reader = bytes.NewReader(payload)
	}

	req, err := http.NewRequest(method, fullURL, reader)
	if err != nil {
		return 0, &VorkError{Message: fmt.Sprintf("build request: %v", err)}
	}
	req.Header.Set("Authorization", "Bearer "+c.Token)
	req.Header.Set("Content-Type", "application/json")
	req.Header.Set("Accept", "application/json")

	resp, err := c.HTTPClient.Do(req)
	if err != nil {
		return 0, &VorkError{Message: fmt.Sprintf("connection error to %s: %v", c.BaseURL, err)}
	}
	defer resp.Body.Close()
	raw, err := io.ReadAll(resp.Body)
	if err != nil {
		return 0, &VorkError{Message: fmt.Sprintf("read response: %v", err)}
	}
	if resp.StatusCode < 200 || resp.StatusCode >= 300 {
		var bodyErr struct {
			Error  string `json:"error"`
			Detail string `json:"detail"`
		}
		_ = json.Unmarshal(raw, &bodyErr)
		message := bodyErr.Error
		if message == "" {
			message = strings.TrimSpace(string(raw))
		}
		if message == "" {
			message = resp.Status
		}
		return resp.StatusCode, newHTTPError(resp.StatusCode, message, bodyErr.Detail)
	}
	if out != nil && len(raw) > 0 {
		if err := json.Unmarshal(raw, out); err != nil {
			return resp.StatusCode, &VorkError{Message: fmt.Sprintf("decode response: %v", err)}
		}
	}
	return resp.StatusCode, nil
}

// --- Public response types ---

// R3 is a three-dimensional spatial vector.
type R3 [3]float64

// MemoryTelemetry mirrors GET /v1/stats.
type MemoryTelemetry struct {
	OK                 bool   `json:"ok"`
	Vault              string `json:"vault"`
	PageSizeBytes      int64  `json:"page_size_bytes"`
	MlockLockedBlocks  int64  `json:"mlock_locked_blocks"`
	DumpExcludedBlocks int64  `json:"dump_excluded_blocks"`
	MlockDegradations  int64  `json:"mlock_degradations"`
	ActiveVaults       int64  `json:"active_vaults"`
	TotalRecords       int64  `json:"total_records"`
}

// HardwareSnapshot mirrors Moment telemetry from GET /v1/hardware.
type HardwareSnapshot struct {
	Label       string  `json:"label"`
	Timestamp   string  `json:"timestamp"`
	CPUTempC    float64 `json:"cpu_temp_c"`
	CPUFreqMHz  float64 `json:"cpu_freq_mhz"`
	Load1m      float64 `json:"load_1m"`
	MemUsedMB   float64 `json:"mem_used_mb"`
	MemTotalMB  float64 `json:"mem_total_mb"`
	MemPercent  float64 `json:"mem_percent"`
	DiskUsedGB  float64 `json:"disk_used_gb"`
	DiskTotalGB float64 `json:"disk_total_gb"`
	DiskPercent float64 `json:"disk_percent"`
	Uptime      string  `json:"uptime"`
}

// QueryRecord is a single table record returned by scan/last queries.
type QueryRecord struct {
	Key         string `json:"key"`
	Type        string `json:"type"`
	Value       any    `json:"-"`
	TimestampNS int64  `json:"timestamp_ns"`
}

// PutResult mirrors the response of PUT /v1/kv/{table}/{key}.
type PutResult struct {
	OK    bool   `json:"ok"`
	Table string `json:"table"`
	Key   string `json:"key"`
	Type  string `json:"type"`
	Value any    `json:"-"`
}

// ClusterPeer describes one cluster member.
type ClusterPeer struct {
	NodeID        string `json:"node_id"`
	Address       string `json:"address"`
	State         string `json:"state"`
	Incarnation   uint64 `json:"incarnation"`
	LastSeenMsAgo int64  `json:"last_seen_ms_ago"`
}

// ClusterStatus mirrors GET /v1/cluster/status.
type ClusterStatus struct {
	Enabled           bool          `json:"enabled"`
	NodeID            string        `json:"node_id"`
	BindAddress       string        `json:"bind_address"`
	AdvertiseAddress  string        `json:"advertise_address"`
	HeartbeatMs       uint64        `json:"heartbeat_ms"`
	SuspectTimeoutMs  uint64        `json:"suspect_timeout_ms"`
	DeadTimeoutMs     uint64        `json:"dead_timeout_ms"`
	AlivePeers        int           `json:"alive_peers"`
	SuspectPeers      int           `json:"suspect_peers"`
	DeadPeers         int           `json:"dead_peers"`
	QueuedMessages    uint64        `json:"queued_messages"`
	DroppedMessages   uint64        `json:"dropped_messages"`
	AppliedMutations  uint64        `json:"applied_mutations"`
	IgnoredMutations  uint64        `json:"ignored_mutations"`
	MutationsSent     uint64        `json:"mutations_sent"`
	MutationsReceived uint64        `json:"mutations_received"`
	ConflictsResolved uint64        `json:"conflicts_resolved"`
	AntiEntropySyncs  uint64        `json:"anti_entropy_syncs"`
	ReplicationLagMs  uint64        `json:"replication_lag_ms"`
	TrackedKeys       uint64        `json:"tracked_keys"`
	WriteMode         string        `json:"write_mode"`
	AckTimeoutMs      uint64        `json:"ack_timeout_ms"`
	Peers             []ClusterPeer `json:"peers"`
}

// OverlayStatus mirrors GET/POST /v1/overlay/{view}.
type OverlayStatus struct {
	Mounted bool   `json:"mounted"`
	View    string `json:"view"`
	Upper   string `json:"upper"`
	Base    string `json:"base"`
}

// OverlayMergeResult mirrors POST /v1/overlay/{view}/merge.
type OverlayMergeResult struct {
	Merged  bool   `json:"merged"`
	View    string `json:"view"`
	Target  string `json:"target"`
	Records uint64 `json:"records"`
}

type cellPayload struct {
	Type  string `json:"type"`
	Value any    `json:"value"`
}

func hexBytes(value []byte) string {
	return "0x" + hex.EncodeToString(value)
}

func decodeHexBytes(text string) ([]byte, error) {
	body := strings.TrimPrefix(strings.TrimPrefix(text, "0x"), "0X")
	if len(body)%2 != 0 {
		return nil, &VorkError{Message: "invalid hex byte payload"}
	}
	out, err := hex.DecodeString(body)
	if err != nil {
		return nil, &VorkError{Message: "invalid hex byte payload"}
	}
	if out == nil {
		out = []byte{}
	}
	return out, nil
}

func normalizeForcedValue(value any, forceType string) (any, error) {
	switch forceType {
	case "bytes":
		if b, ok := value.([]byte); ok {
			return hexBytes(b), nil
		}
	case "r3":
		switch v := value.(type) {
		case R3:
			return []float64{v[0], v[1], v[2]}, nil
		case [3]float64:
			return []float64{v[0], v[1], v[2]}, nil
		case []float64:
			if len(v) == 3 {
				return []float64{v[0], v[1], v[2]}, nil
			}
		}
	}
	return value, nil
}

func inferPayload(value any, forceType string) (cellPayload, error) {
	if forceType != "" {
		normalized, err := normalizeForcedValue(value, forceType)
		if err != nil {
			return cellPayload{}, err
		}
		return cellPayload{Type: forceType, Value: normalized}, nil
	}
	switch v := value.(type) {
	case bool:
		return cellPayload{Type: "bool", Value: v}, nil
	case int:
		return cellPayload{Type: "i64", Value: int64(v)}, nil
	case int8:
		return cellPayload{Type: "i64", Value: int64(v)}, nil
	case int16:
		return cellPayload{Type: "i64", Value: int64(v)}, nil
	case int32:
		return cellPayload{Type: "i64", Value: int64(v)}, nil
	case int64:
		return cellPayload{Type: "i64", Value: v}, nil
	case uint:
		if uint64(v) > math.MaxInt64 {
			return cellPayload{}, &VorkError{Message: "unsigned integer exceeds int64 range"}
		}
		return cellPayload{Type: "i64", Value: int64(v)}, nil
	case uint8:
		return cellPayload{Type: "i64", Value: int64(v)}, nil
	case uint16:
		return cellPayload{Type: "i64", Value: int64(v)}, nil
	case uint32:
		return cellPayload{Type: "i64", Value: int64(v)}, nil
	case uint64:
		if v > math.MaxInt64 {
			return cellPayload{}, &VorkError{Message: "unsigned integer exceeds int64 range"}
		}
		return cellPayload{Type: "i64", Value: int64(v)}, nil
	case float32:
		f := float64(v)
		if math.IsNaN(f) || math.IsInf(f, 0) {
			return cellPayload{}, &VorkError{Message: "non-finite float cannot be stored"}
		}
		return cellPayload{Type: "f64", Value: f}, nil
	case float64:
		if math.IsNaN(v) || math.IsInf(v, 0) {
			return cellPayload{}, &VorkError{Message: "non-finite float cannot be stored"}
		}
		return cellPayload{Type: "f64", Value: v}, nil
	case string:
		return cellPayload{Type: "string", Value: v}, nil
	case []byte:
		return cellPayload{Type: "bytes", Value: hexBytes(v)}, nil
	case R3:
		return cellPayload{Type: "r3", Value: []float64{v[0], v[1], v[2]}}, nil
	case [3]float64:
		return cellPayload{Type: "r3", Value: []float64{v[0], v[1], v[2]}}, nil
	case []float64:
		if len(v) == 3 {
			return cellPayload{Type: "r3", Value: []float64{v[0], v[1], v[2]}}, nil
		}
		return cellPayload{Type: "string", Value: fmt.Sprint(v)}, nil
	default:
		return cellPayload{Type: "string", Value: fmt.Sprint(v)}, nil
	}
}

func decodeGenericJSON(raw []byte) (any, error) {
	dec := json.NewDecoder(bytes.NewReader(raw))
	dec.UseNumber()
	var value any
	if err := dec.Decode(&value); err != nil {
		return nil, err
	}
	return normalizeJSON(value), nil
}

func normalizeJSON(value any) any {
	switch v := value.(type) {
	case json.Number:
		text := v.String()
		if !strings.ContainsAny(text, ".eE") {
			if parsed, err := strconv.ParseInt(text, 10, 64); err == nil {
				return parsed
			}
		}
		if parsed, err := v.Float64(); err == nil {
			return parsed
		}
		return text
	case []any:
		for i := range v {
			v[i] = normalizeJSON(v[i])
		}
		return v
	case map[string]any:
		for key, item := range v {
			v[key] = normalizeJSON(item)
		}
		return v
	default:
		return v
	}
}

func decodeCellValue(typeName string, raw json.RawMessage) (any, error) {
	if len(raw) == 0 || string(raw) == "null" {
		return nil, nil
	}
	var err error
	switch typeName {
	case "i64":
		var value int64
		if err = json.Unmarshal(raw, &value); err != nil {
			return nil, &VorkError{Message: fmt.Sprintf("decode i64: %v", err)}
		}
		return value, nil
	case "f64":
		var value float64
		if err = json.Unmarshal(raw, &value); err != nil {
			return nil, &VorkError{Message: fmt.Sprintf("decode f64: %v", err)}
		}
		return value, nil
	case "bool":
		var value bool
		if err = json.Unmarshal(raw, &value); err != nil {
			return nil, &VorkError{Message: fmt.Sprintf("decode bool: %v", err)}
		}
		return value, nil
	case "string":
		var value string
		if err = json.Unmarshal(raw, &value); err != nil {
			return nil, &VorkError{Message: fmt.Sprintf("decode string: %v", err)}
		}
		return value, nil
	case "r3":
		var coords []float64
		if err = json.Unmarshal(raw, &coords); err != nil || len(coords) != 3 {
			return nil, &VorkError{Message: "decode r3: expected three coordinates"}
		}
		return R3{coords[0], coords[1], coords[2]}, nil
	case "bytes":
		var text string
		if err = json.Unmarshal(raw, &text); err != nil {
			return nil, &VorkError{Message: fmt.Sprintf("decode bytes: %v", err)}
		}
		return decodeHexBytes(text)
	case "moment":
		value, decodeErr := decodeGenericJSON(raw)
		if decodeErr != nil {
			return nil, &VorkError{Message: fmt.Sprintf("decode moment: %v", decodeErr)}
		}
		return value, nil
	default:
		value, decodeErr := decodeGenericJSON(raw)
		if decodeErr != nil {
			return nil, &VorkError{Message: fmt.Sprintf("decode value: %v", decodeErr)}
		}
		return value, nil
	}
}

func (c *Client) valuePath(table, key string) string {
	return "/v1/kv/" + url.PathEscape(table) + "/" + url.PathEscape(key)
}

// --- Health, telemetry and persistence ---

// Ping checks GET /v1/health.
func (c *Client) Ping() (bool, error) {
	var res struct {
		OK bool `json:"ok"`
	}
	if _, err := c.do(http.MethodGet, "/v1/health", nil, nil, &res); err != nil {
		return false, err
	}
	return res.OK, nil
}

// Stats returns memory and record telemetry from GET /v1/stats.
func (c *Client) Stats() (MemoryTelemetry, error) {
	var out MemoryTelemetry
	_, err := c.do(http.MethodGet, "/v1/stats", nil, nil, &out)
	return out, err
}

// Hardware returns a live Moment snapshot from GET /v1/hardware.
func (c *Client) Hardware() (HardwareSnapshot, error) {
	var res struct {
		OK     bool             `json:"ok"`
		Moment HardwareSnapshot `json:"moment"`
	}
	if _, err := c.do(http.MethodGet, "/v1/hardware", nil, nil, &res); err != nil {
		return HardwareSnapshot{}, err
	}
	return res.Moment, nil
}

// Save forces an atomic vault flush and WAL compaction.
func (c *Client) Save() (bool, error) {
	var res struct {
		Saved bool `json:"saved"`
	}
	if _, err := c.do(http.MethodPost, "/v1/save", nil, nil, &res); err != nil {
		return false, err
	}
	return res.Saved, nil
}

// --- Table management ---

// Tables lists tables in the active vault.
func (c *Client) Tables() ([]string, error) {
	var res struct {
		Tables []string `json:"tables"`
	}
	if _, err := c.do(http.MethodGet, "/v1/tables", nil, nil, &res); err != nil {
		return nil, err
	}
	if res.Tables == nil {
		res.Tables = []string{}
	}
	return res.Tables, nil
}

// CreateTable creates a table; an existing table returns false without error.
func (c *Client) CreateTable(table string) (bool, error) {
	var res struct {
		OK bool `json:"ok"`
	}
	_, err := c.do(http.MethodPost, "/v1/tables/"+url.PathEscape(table), nil, nil, &res)
	if err != nil {
		if StatusCode(err) == http.StatusBadRequest {
			return false, nil
		}
		return false, err
	}
	return res.OK, nil
}

// DropTable deletes a table.
func (c *Client) DropTable(table string) (bool, error) {
	var res struct {
		OK bool `json:"ok"`
	}
	_, err := c.do(http.MethodDelete, "/v1/tables/"+url.PathEscape(table), nil, nil, &res)
	if err != nil {
		return false, err
	}
	return res.OK, nil
}

// --- Typed key/value operations ---

// Put stores a typed value; optional typeHint forces a VorCell type.
func (c *Client) Put(table, key string, value any, typeHint ...string) (PutResult, error) {
	hint := ""
	if len(typeHint) > 0 {
		hint = typeHint[0]
	}
	payload, err := inferPayload(value, hint)
	if err != nil {
		return PutResult{}, err
	}
	var raw struct {
		OK    bool            `json:"ok"`
		Table string          `json:"table"`
		Key   string          `json:"key"`
		Type  string          `json:"type"`
		Value json.RawMessage `json:"value"`
	}
	if _, err := c.do(http.MethodPut, c.valuePath(table, key), nil, payload, &raw); err != nil {
		return PutResult{}, err
	}
	decoded, err := decodeCellValue(raw.Type, raw.Value)
	if err != nil {
		return PutResult{}, err
	}
	return PutResult{OK: raw.OK, Table: raw.Table, Key: raw.Key, Type: raw.Type, Value: decoded}, nil
}

// CaptureMoment stores a live hardware Moment snapshot under label.
func (c *Client) CaptureMoment(table, key, label string) (PutResult, error) {
	if label == "" {
		label = "sdk_snapshot"
	}
	return c.Put(table, key, label, "moment")
}

// Get retrieves a typed value; missing keys return VorkNotFoundError.
func (c *Client) Get(table, key string) (any, error) {
	var raw struct {
		OK    bool            `json:"ok"`
		Type  string          `json:"type"`
		Value json.RawMessage `json:"value"`
	}
	if _, err := c.do(http.MethodGet, c.valuePath(table, key), nil, nil, &raw); err != nil {
		return nil, err
	}
	return decodeCellValue(raw.Type, raw.Value)
}

// Delete removes a key.
func (c *Client) Delete(table, key string) (bool, error) {
	var res struct {
		Deleted bool `json:"deleted"`
	}
	if _, err := c.do(http.MethodDelete, c.valuePath(table, key), nil, nil, &res); err != nil {
		return false, err
	}
	return res.Deleted, nil
}

// --- Queries ---

type rawItem struct {
	Key         string          `json:"key"`
	Type        string          `json:"type"`
	Value       json.RawMessage `json:"value"`
	TimestampNS int64           `json:"timestamp_ns"`
}

func (c *Client) queryRecords(table string, query url.Values) ([]QueryRecord, error) {
	var res struct {
		OK    bool      `json:"ok"`
		Items []rawItem `json:"items"`
	}
	if _, err := c.do(http.MethodGet, "/v1/kv/"+url.PathEscape(table), query, nil, &res); err != nil {
		return nil, err
	}
	records := make([]QueryRecord, 0, len(res.Items))
	for _, item := range res.Items {
		value, err := decodeCellValue(item.Type, item.Value)
		if err != nil {
			return nil, err
		}
		records = append(records, QueryRecord{
			Key:         item.Key,
			Type:        item.Type,
			Value:       value,
			TimestampNS: item.TimestampNS,
		})
	}
	return records, nil
}

// ScanPrefix lists records with the given key prefix.
func (c *Client) ScanPrefix(table, prefix string, limit int) ([]QueryRecord, error) {
	query := url.Values{}
	if prefix != "" {
		query.Set("prefix", prefix)
	}
	if limit > 0 {
		query.Set("limit", strconv.Itoa(limit))
	}
	return c.queryRecords(table, query)
}

// LastN returns the latest n records in the table.
func (c *Client) LastN(table string, n int) ([]QueryRecord, error) {
	if n <= 0 {
		n = 10
	}
	query := url.Values{}
	query.Set("last", strconv.Itoa(n))
	return c.queryRecords(table, query)
}

// PurgeBefore removes records older than beforeNS and returns the count.
func (c *Client) PurgeBefore(table string, beforeNS int64) (int, error) {
	body := map[string]int64{"before_ns": beforeNS}
	var res struct {
		Purged int `json:"purged"`
	}
	if _, err := c.do(http.MethodPost, "/v1/kv/"+url.PathEscape(table)+"/purge", nil, body, &res); err != nil {
		return 0, err
	}
	return res.Purged, nil
}

// --- Cluster diagnostics and anti-entropy ---

// ClusterStatus returns membership and replication diagnostics.
func (c *Client) ClusterStatus() (ClusterStatus, error) {
	var out ClusterStatus
	_, err := c.do(http.MethodGet, "/v1/cluster/status", nil, nil, &out)
	if err != nil {
		return ClusterStatus{}, err
	}
	if out.Peers == nil {
		out.Peers = []ClusterPeer{}
	}
	return out, nil
}

// ClusterSync triggers an immediate anti-entropy round and returns the
// number of targeted peers.
func (c *Client) ClusterSync() (int, error) {
	var res struct {
		TargetedPeers int `json:"targeted_peers"`
	}
	if _, err := c.do(http.MethodPost, "/v1/cluster/sync", nil, nil, &res); err != nil {
		return 0, err
	}
	return res.TargetedPeers, nil
}

// --- Verified backups, key rotation and latency metrics ---

// LatencyMetric holds request counters and latency quantiles in microseconds.
type LatencyMetric struct {
	Requests uint64 `json:"requests"`
	Errors   uint64 `json:"errors"`
	MeanUS   uint64 `json:"mean_us"`
	P50US    uint64 `json:"p50_us"`
	P95US    uint64 `json:"p95_us"`
	P99US    uint64 `json:"p99_us"`
	MaxUS    uint64 `json:"max_us"`
}

// MetricsSnapshot mirrors GET /v1/metrics.
type MetricsSnapshot struct {
	OK     bool                     `json:"ok"`
	Format string                   `json:"format"`
	IPC    map[string]LatencyMetric `json:"ipc"`
	HTTP   map[string]LatencyMetric `json:"http"`
}

// BackupResult mirrors POST /v1/admin/backup.
type BackupResult struct {
	OK                bool   `json:"ok"`
	Vault             string `json:"vault"`
	Path              string `json:"path"`
	ManifestPath      string `json:"manifest_path"`
	ManifestSHA256    string `json:"manifest_sha256"`
	SHA256            string `json:"sha256"`
	Format            string `json:"format"`
	InnerFormat       string `json:"inner_format"`
	Encrypted         bool   `json:"encrypted"`
	CreatedAt         string `json:"created_at"`
	CreatedAtNS       int64  `json:"created_at_ns"`
	SizeBytes         uint64 `json:"size_bytes"`
	TableCount        uint64 `json:"table_count"`
	KeyCount          uint64 `json:"key_count"`
	TombstoneCount    uint64 `json:"tombstone_count"`
	Error             string `json:"error,omitempty"`
}

// VerifyResult mirrors POST /v1/admin/backup/verify.
type VerifyResult struct {
	OK             bool   `json:"ok"`
	Path           string `json:"path"`
	ManifestOK     bool   `json:"manifest_ok"`
	ManifestPath   string `json:"manifest_path"`
	ManifestSHA256 string `json:"manifest_sha256"`
	Format         string `json:"format"`
	InnerFormat    string `json:"inner_format"`
	Encrypted      bool   `json:"encrypted"`
	SHA256         string `json:"sha256"`
	SizeBytes      uint64 `json:"size_bytes"`
	TableCount     uint64 `json:"table_count"`
	KeyCount       uint64 `json:"key_count"`
	TombstoneCount uint64 `json:"tombstone_count"`
	Error          string `json:"error,omitempty"`
}

// RekeyResult mirrors POST /v1/admin/rekey.
type RekeyResult struct {
	OK                  bool   `json:"ok"`
	Vault               string `json:"vault"`
	Path                string `json:"path"`
	NewFingerprint      string `json:"new_fingerprint"`
	SafetyBackup        string `json:"safety_backup"`
	SafetyBackupCreated bool   `json:"safety_backup_created"`
	SizeBytes           uint64 `json:"size_bytes"`
	TableCount          uint64 `json:"table_count"`
	KeyCount            uint64 `json:"key_count"`
	TombstoneCount      uint64 `json:"tombstone_count"`
	CreatedAt           string `json:"created_at"`
	CreatedAtNS         int64  `json:"created_at_ns"`
	Error               string `json:"error,omitempty"`
}

// Backup writes a verified .k backup (and manifest) of the active vault.
func (c *Client) Backup(path string) (BackupResult, error) {
	body := map[string]string{}
	if path != "" {
		body["path"] = path
	}
	var out BackupResult
	_, err := c.do(http.MethodPost, "/v1/admin/backup", nil, body, &out)
	return out, err
}

// BackupVerify verifies a backup file online or offline.
func (c *Client) BackupVerify(path string) (VerifyResult, error) {
	body := map[string]string{}
	if path != "" {
		body["path"] = path
	}
	var out VerifyResult
	_, err := c.do(http.MethodPost, "/v1/admin/backup/verify", nil, body, &out)
	return out, err
}

// Rekey rotates the master key of the active vault.
func (c *Client) Rekey(newKey, oldKey, safetyBackup string) (RekeyResult, error) {
	body := map[string]string{"new_key": newKey}
	if oldKey != "" {
		body["old_key"] = oldKey
	}
	if safetyBackup != "" {
		body["safety_backup"] = safetyBackup
	}
	var out RekeyResult
	_, err := c.do(http.MethodPost, "/v1/admin/rekey", nil, body, &out)
	return out, err
}

// Metrics fetches per-operation and per-endpoint latency metrics.
func (c *Client) Metrics() (MetricsSnapshot, error) {
	var out MetricsSnapshot
	_, err := c.do(http.MethodGet, "/v1/metrics", nil, nil, &out)
	return out, err
}

// --- Overlay administration ---

// OverlayStatus fetches the status of an overlay view.
func (c *Client) OverlayStatus(view string) (OverlayStatus, error) {
	var out OverlayStatus
	_, err := c.do(http.MethodGet, "/v1/overlay/"+url.PathEscape(view), nil, nil, &out)
	return out, err
}

// MountOverlay mounts view over upper/base.
func (c *Client) MountOverlay(view, upper, base string) (OverlayStatus, error) {
	var out OverlayStatus
	body := map[string]string{"upper": upper, "base": base}
	_, err := c.do(http.MethodPost, "/v1/overlay/"+url.PathEscape(view), nil, body, &out)
	return out, err
}

// UnmountOverlay detaches an overlay view; already-unmounted views return false.
func (c *Client) UnmountOverlay(view string) (bool, error) {
	var res struct {
		Unmounted bool `json:"unmounted"`
	}
	_, err := c.do(http.MethodDelete, "/v1/overlay/"+url.PathEscape(view), nil, nil, &res)
	if err != nil {
		if IsNotFoundError(err) {
			return false, nil
		}
		return false, err
	}
	return res.Unmounted, nil
}

// MergeOverlay materializes an overlay view into upper (empty target), base or
// a new standalone vault name.
func (c *Client) MergeOverlay(view, target string) (OverlayMergeResult, error) {
	body := map[string]string{}
	if target != "" {
		body["target"] = target
	}
	var out OverlayMergeResult
	_, err := c.do(http.MethodPost, "/v1/overlay/"+url.PathEscape(view)+"/merge", nil, body, &out)
	return out, err
}

package vork

import (
	"encoding/json"
	"fmt"
	"net/url"
	"os"
	"strings"
	"sync"
	"time"
)

// Store is the high-level layer over Client: JSON rows, prefix/range/last
// queries and a TTL cache with an in-RAM fallback.
type Store struct {
	BaseURL string
	Vault   string
	Timeout time.Duration

	template *Client

	mu          sync.Mutex
	client      *Client
	knownTables map[string]bool
	ramCache    map[string]cacheEntry
}

type cacheEntry struct {
	ts   time.Time
	data any
}

// NewStore creates a high-level store. Defaults mirror the Python VorkStore:
// VORK_HTTP_URL/KLIB_HTTP_URL or http://host.docker.internal:8085 and
// VORK_VAULT/KLIB_VAULT or "default". Authentication is resolved lazily.
func NewStore(baseURL string, opts ...Option) *Store {
	if baseURL == "" {
		baseURL = firstNonEmpty(
			os.Getenv("VORK_HTTP_URL"),
			os.Getenv("KLIB_HTTP_URL"),
			"http://host.docker.internal:8085",
		)
	}
	defaultVault := firstNonEmpty(
		os.Getenv("VORK_VAULT"),
		os.Getenv("KLIB_VAULT"),
		"default",
	)
	template := &Client{
		BaseURL:   strings.TrimRight(baseURL, "/"),
		Vault:     defaultVault,
		Timeout:   5 * time.Second,
		tokenFile: DefaultTokenFile,
	}
	for _, opt := range opts {
		opt(template)
	}
	return &Store{
		BaseURL:     template.BaseURL,
		Vault:       template.Vault,
		Timeout:     template.Timeout,
		template:    template,
		knownTables: make(map[string]bool),
		ramCache:    make(map[string]cacheEntry),
	}
}

// Client lazily constructs the underlying authenticated client.
func (s *Store) Client() (*Client, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.client != nil {
		return s.client, nil
	}
	opts := []Option{
		WithVault(s.template.Vault),
		WithTimeout(s.template.Timeout),
		WithTokenFile(s.template.tokenFile),
	}
	if s.template.Token != "" {
		opts = append(opts, WithToken(s.template.Token))
	}
	if s.template.HTTPClient != nil {
		opts = append(opts, WithHTTPClient(s.template.HTTPClient))
	}
	client, err := NewClient(s.template.BaseURL, opts...)
	if err != nil {
		return nil, err
	}
	s.client = client
	return s.client, nil
}

func (s *Store) requireClient() (*Client, error) {
	return s.Client()
}

// IsAvailable reports whether vork-http is reachable and authenticated.
func (s *Store) IsAvailable() bool {
	client, err := s.Client()
	if err != nil {
		return false
	}
	ok, err := client.Ping()
	return err == nil && ok
}

// EnsureTable creates the table if it has not already been verified.
func (s *Store) EnsureTable(table string) error {
	s.mu.Lock()
	known := s.knownTables[table]
	s.mu.Unlock()
	if known {
		return nil
	}
	client, err := s.requireClient()
	if err != nil {
		return err
	}
	if _, err := client.CreateTable(table); err != nil {
		return err
	}
	s.mu.Lock()
	s.knownTables[table] = true
	s.mu.Unlock()
	return nil
}

// --- SQL-like table operations (JSON rows) ---

// PutRow serializes row as JSON and stores it under table/key.
func (s *Store) PutRow(table, key string, row any) (PutResult, error) {
	if err := s.EnsureTable(table); err != nil {
		return PutResult{}, err
	}
	serialized, err := json.Marshal(row)
	if err != nil {
		return PutResult{}, &VorkError{Message: fmt.Sprintf("encode row: %v", err)}
	}
	client, err := s.requireClient()
	if err != nil {
		return PutResult{}, err
	}
	return client.Put(table, key, string(serialized), "string")
}

// GetRow retrieves a JSON row; missing keys return nil, nil.
func (s *Store) GetRow(table, key string) (map[string]any, error) {
	client, err := s.requireClient()
	if err != nil {
		return nil, err
	}
	raw, err := client.Get(table, key)
	if err != nil {
		if IsNotFoundError(err) {
			return nil, nil
		}
		return nil, err
	}
	switch value := raw.(type) {
	case map[string]any:
		return value, nil
	case string:
		parsed, decodeErr := decodeGenericJSON([]byte(value))
		if decodeErr == nil {
			if obj, ok := parsed.(map[string]any); ok {
				return obj, nil
			}
			return map[string]any{"value": parsed}, nil
		}
		return map[string]any{"value": value}, nil
	default:
		return map[string]any{"value": raw}, nil
	}
}

// DeleteRow deletes a row; missing keys return false, nil.
func (s *Store) DeleteRow(table, key string) (bool, error) {
	client, err := s.requireClient()
	if err != nil {
		return false, err
	}
	deleted, err := client.Delete(table, key)
	if err != nil {
		if IsNotFoundError(err) {
			return false, nil
		}
		return false, err
	}
	return deleted, nil
}

type rowQueryConfig struct {
	prefix   string
	start    string
	end      string
	hasStart bool
	hasEnd   bool
	last     int
	hasLast  bool
	limit    int
	hasLimit bool
}

// RowOption configures QueryRows.
type RowOption func(*rowQueryConfig)

// WithPrefix filters rows by key prefix.
func WithPrefix(prefix string) RowOption {
	return func(c *rowQueryConfig) { c.prefix = prefix }
}

// WithLimit caps the number of returned rows.
func WithLimit(limit int) RowOption {
	return func(c *rowQueryConfig) { c.limit = limit; c.hasLimit = true }
}

// WithLast returns the latest n rows.
func WithLast(last int) RowOption {
	return func(c *rowQueryConfig) { c.last = last; c.hasLast = true }
}

// WithRange filters rows between start and end keys.
func WithRange(start, end string) RowOption {
	return func(c *rowQueryConfig) {
		c.start = start
		c.end = end
		c.hasStart = true
		c.hasEnd = true
	}
}

// QueryRows queries rows ordered by prefix, range or last N records.
func (s *Store) QueryRows(table string, opts ...RowOption) ([]map[string]any, error) {
	cfg := rowQueryConfig{}
	for _, opt := range opts {
		opt(&cfg)
	}
	client, err := s.requireClient()
	if err != nil {
		return nil, err
	}
	var records []QueryRecord
	switch {
	case cfg.hasStart || cfg.hasEnd:
		query := url.Values{}
		if cfg.hasStart {
			query.Set("start", cfg.start)
		}
		if cfg.hasEnd {
			query.Set("end", cfg.end)
		}
		if cfg.hasLimit && cfg.limit > 0 {
			query.Set("limit", fmt.Sprintf("%d", cfg.limit))
		}
		records, err = client.queryRecords(table, query)
	case cfg.hasLast:
		records, err = client.LastN(table, cfg.last)
	default:
		limit := 0
		if cfg.hasLimit {
			limit = cfg.limit
		}
		records, err = client.ScanPrefix(table, cfg.prefix, limit)
	}
	if err != nil {
		if IsNotFoundError(err) {
			return []map[string]any{}, nil
		}
		return nil, err
	}

	rows := make([]map[string]any, 0, len(records))
	for _, record := range records {
		base := map[string]any{
			"_key":   record.Key,
			"_ts_ns": record.TimestampNS,
		}
		if text, ok := record.Value.(string); ok {
			if parsed, decodeErr := decodeGenericJSON([]byte(text)); decodeErr == nil {
				if obj, ok := parsed.(map[string]any); ok {
					for key, value := range obj {
						base[key] = value
					}
					rows = append(rows, base)
					continue
				}
			}
		}
		if obj, ok := record.Value.(map[string]any); ok {
			for key, value := range obj {
				base[key] = value
			}
		} else {
			base["value"] = record.Value
		}
		rows = append(rows, base)
	}
	return rows, nil
}

// --- Native typed operations ---

// PutTyped stores a typed value using inference or a native VorCell type.
func (s *Store) PutTyped(table, key string, value any, typeHint ...string) (PutResult, error) {
	if err := s.EnsureTable(table); err != nil {
		return PutResult{}, err
	}
	client, err := s.requireClient()
	if err != nil {
		return PutResult{}, err
	}
	return client.Put(table, key, value, typeHint...)
}

// GetTyped retrieves a native value; missing keys return defaultValue.
func (s *Store) GetTyped(table, key string, defaultValue any) (any, error) {
	client, err := s.requireClient()
	if err != nil {
		return nil, err
	}
	value, err := client.Get(table, key)
	if err != nil {
		if IsNotFoundError(err) {
			return defaultValue, nil
		}
		return nil, err
	}
	return value, nil
}

// SaveNow forces an atomic .k flush and WAL compaction.
func (s *Store) SaveNow() (bool, error) {
	client, err := s.requireClient()
	if err != nil {
		return false, err
	}
	return client.Save()
}

// --- TTL cache with automatic in-RAM fallback ---

func cacheKey(table, key string) string {
	return table + "\x00" + key
}

// GetCache reads a cached JSON value while checking its age.
func (s *Store) GetCache(key string, ttl time.Duration, table ...string) (any, bool) {
	tableName := "cache"
	if len(table) > 0 && table[0] != "" {
		tableName = table[0]
	}
	now := time.Now()
	s.mu.Lock()
	entry, ok := s.ramCache[cacheKey(tableName, key)]
	s.mu.Unlock()
	if ok && now.Sub(entry.ts) < ttl {
		return entry.data, true
	}
	if ttl <= 0 {
		return nil, false
	}
	client, err := s.requireClient()
	if err != nil {
		return nil, false
	}
	value, err := client.Get(tableName, key)
	if err != nil {
		return nil, false
	}
	raw := value
	if text, ok := value.(string); ok {
		parsed, err := decodeGenericJSON([]byte(text))
		if err != nil {
			return nil, false
		}
		raw = parsed
	}
	data := raw
	if obj, ok := raw.(map[string]any); ok {
		if metaValue, ok := obj["_vork_cache"]; ok {
			if meta, ok := metaValue.(map[string]any); ok {
				if ts, ok := meta["timestamp_ns"].(int64); ok {
					if ts > 0 && now.UnixNano()-ts > int64(ttl) {
						return nil, false
					}
				}
				data = meta["data"]
			}
		}
	}
	s.mu.Lock()
	s.ramCache[cacheKey(tableName, key)] = cacheEntry{ts: now, data: data}
	s.mu.Unlock()
	return data, true
}

// SetCache stores any JSON structure in the persistent cache and updates the
// in-RAM backup before writing to vork-http.
func (s *Store) SetCache(key string, data any, table ...string) error {
	tableName := "cache"
	if len(table) > 0 && table[0] != "" {
		tableName = table[0]
	}
	serializedData, err := json.Marshal(data)
	if err != nil {
		return &VorkError{Message: fmt.Sprintf("encode cache value: %v", err)}
	}
	normalized, err := decodeGenericJSON(serializedData)
	if err != nil {
		return &VorkError{Message: fmt.Sprintf("encode cache value: %v", err)}
	}
	s.mu.Lock()
	s.ramCache[cacheKey(tableName, key)] = cacheEntry{ts: time.Now(), data: normalized}
	s.mu.Unlock()
	if err := s.EnsureTable(tableName); err != nil {
		return err
	}
	envelope := map[string]any{
		"_vork_cache": map[string]any{
			"timestamp_ns": time.Now().UnixNano(),
			"data":         normalized,
		},
	}
	serialized, err := json.Marshal(envelope)
	if err != nil {
		return &VorkError{Message: fmt.Sprintf("encode cache value: %v", err)}
	}
	client, err := s.requireClient()
	if err != nil {
		return err
	}
	_, err = client.Put(tableName, key, string(serialized), "string")
	return err
}

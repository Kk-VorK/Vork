export interface ClientOptions {
  baseUrl?: string;
  token?: string | null;
  vault?: string;
  tokenFile?: string;
  timeout?: number;
}

export interface StoreOptions {
  baseUrl?: string | null;
  token?: string | null;
  vault?: string | null;
  timeout?: number;
}

export interface QueryOptions {
  prefix?: string;
  start?: string | null;
  end?: string | null;
  last?: number | null;
  limit?: number | null;
}

export interface QueryRecord {
  key: string;
  type: string;
  value: unknown;
  timestamp_ns: number;
}

export interface MemoryTelemetry {
  ok: boolean;
  vault: string;
  page_size_bytes: number;
  mlock_locked_blocks: number;
  dump_excluded_blocks: number;
  mlock_degradations: number;
  active_vaults: number;
  total_records: number;
}

export interface HardwareSnapshot {
  label: string;
  timestamp: string;
  cpu_temp_c: number | null;
  cpu_freq_mhz: number | null;
  load_1m: number | null;
  mem_used_mb: number | null;
  mem_total_mb: number | null;
  mem_percent: number | null;
  disk_used_gb: number | null;
  disk_total_gb: number | null;
  disk_percent: number | null;
  uptime: string | null;
}

export interface ClusterPeer {
  node_id: string;
  address: string;
  state: string;
  incarnation: number;
  last_seen_ms_ago: number;
}

export interface ClusterStatus {
  enabled: boolean;
  node_id: string;
  bind_address: string;
  advertise_address: string;
  heartbeat_ms: number;
  suspect_timeout_ms: number;
  dead_timeout_ms: number;
  alive_peers: number;
  suspect_peers: number;
  dead_peers: number;
  queued_messages: number;
  dropped_messages: number;
  applied_mutations: number;
  ignored_mutations: number;
  mutations_sent: number;
  mutations_received: number;
  conflicts_resolved: number;
  anti_entropy_syncs: number;
  replication_lag_ms: number;
  tracked_keys: number;
  write_mode: string;
  ack_timeout_ms: number;
  peers: ClusterPeer[];
}

export interface LatencyMetric {
  requests: number;
  errors: number;
  mean_us: number;
  p50_us: number;
  p95_us: number;
  p99_us: number;
  max_us: number;
}
export interface MetricsSnapshot {
  ok: boolean;
  format: string;
  ipc: Record<string, LatencyMetric>;
  http: Record<string, LatencyMetric>;
}
export interface OverlayStatus {
  mounted: boolean;
  view: string;
  upper: string;
  base: string;
}

export interface OverlayMergeResult {
  merged: boolean;
  view: string;
  target: string;
  records: number;
}

export type CellValue =
  | boolean
  | number
  | bigint
  | string
  | Uint8Array
  | ArrayBuffer
  | [number, number, number]
  | unknown;

export class VorkError extends Error {
  statusCode: number;
  constructor(message: string, statusCode?: number);
}

export class VorkAuthError extends VorkError {
  constructor(message: string, statusCode?: number);
}

export class VorkNotFoundError extends VorkError {
  constructor(message: string, statusCode?: number);
}

export class VorkClient {
  baseUrl: string;
  vault: string;
  timeout: number;
  constructor(options?: ClientOptions);
  static inferPayload(
    value: unknown,
    forceType?: string | null,
  ): { type: string; value: unknown };
  ping(): Promise<boolean>;
  stats(): Promise<MemoryTelemetry>;
  hardware(): Promise<HardwareSnapshot>;
  save(): Promise<boolean>;
  tables(): Promise<string[]>;
  create_table(table: string): Promise<boolean>;
  drop_table(table: string): Promise<boolean>;
  put(
    table: string,
    key: string,
    value: CellValue,
    typeHint?: string | null,
  ): Promise<Record<string, unknown>>;
  capture_moment(
    table: string,
    key: string,
    label?: string,
  ): Promise<Record<string, unknown>>;
  get(table: string, key: string): Promise<unknown>;
  delete(table: string, key: string): Promise<boolean>;
  scan_prefix(table: string, prefix?: string, limit?: number | null): Promise<QueryRecord[]>;
  last_n(table: string, n?: number): Promise<QueryRecord[]>;
  purge_before(table: string, beforeNs: number): Promise<number>;
  cluster_status(): Promise<ClusterStatus>;
  cluster_sync(): Promise<number>;
  overlay_status(view: string): Promise<OverlayStatus>;
  mount_overlay(view: string, upper: string, base: string): Promise<OverlayStatus>;
  unmount_overlay(view: string): Promise<boolean>;
  merge_overlay(view: string, target?: string): Promise<OverlayMergeResult>;
  backup(path?: string): Promise<Record<string, unknown>>;
  backup_verify(path?: string): Promise<Record<string, unknown>>;
  rekey(
    newKey: string,
    oldKey?: string,
    safetyBackup?: string,
  ): Promise<Record<string, unknown>>;
  metrics(): Promise<MetricsSnapshot>;
}

export class VorkStore {
  baseUrl: string;
  vault: string;
  timeout: number;
  readonly client: VorkClient;
  constructor(options?: StoreOptions);
  is_available(): Promise<boolean>;
  ensure_table(table: string): Promise<void>;
  put_row(table: string, key: string, row: Record<string, unknown>): Promise<Record<string, unknown>>;
  get_row(table: string, key: string): Promise<Record<string, unknown> | null>;
  delete_row(table: string, key: string): Promise<boolean>;
  query_rows(table: string, options?: QueryOptions): Promise<Array<Record<string, unknown>>>;
  put_typed(
    table: string,
    key: string,
    value: CellValue,
    typeHint?: string | null,
  ): Promise<Record<string, unknown>>;
  get_typed(table: string, key: string, defaultValue?: unknown): Promise<unknown>;
  save_now(): Promise<boolean>;
  get_cache(key: string, ttlSeconds?: number, table?: string): Promise<unknown>;
  set_cache(key: string, data: unknown, table?: string): Promise<void>;
}

export const db: VorkStore;

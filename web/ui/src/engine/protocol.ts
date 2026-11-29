// Messages between the page and the engine worker.

export type Mode = "replay" | "compare" | "optimize";

export interface RunRequest {
  // Absolute URL of tickforge-research.mjs, resolved by the page against its own base.
  engineUrl: string;
  mode: Mode;
  recording: Blob;
  recordingName: string;
  config: string;
  researchConfig: string;
  holdout?: Blob;
  holdoutName?: string;
}

export interface ErrorReply {
  error: string;
}

export interface Balance {
  asset: string;
  atoms: string;
  amount: string;
}

export interface OrderRow {
  event: string;
  id: string;
  symbol: string;
  side: string;
  signal: string;
  status: string;
  reason: string;
  quantity: string;
  remaining: string;
  // Present in reports with series (session nanoseconds).
  type?: "market" | "limit";
  limit_price?: string;
  submitted_ns?: string;
  reported_ns: string;
}

export interface FillRow {
  id: string;
  order: string;
  symbol: string;
  side: string;
  price: string;
  quantity: string;
  fee: string;
  fee_asset: string;
  price_atoms: string;
  quantity_atoms: string;
  fee_atoms: string;
  liquidity: string;
  executed_ns?: string;
}

// Chart series of a replay, in whole seconds of session time `t`. A row exists only for
// seconds with a value; `gaps` are stretches without a trusted book (`to` absent: until
// the end). A second with neither was quiet and keeps the previous value.
export interface Gap {
  from: number;
  to?: number;
}

export interface PriceSeries {
  symbol: string;
  t: number[];
  open: string[];
  high: string[];
  low: string[];
  close: string[];
  bid: string[];
  gaps: Gap[];
}

export interface EquitySeries {
  t: number[];
  equity: string[];
  pnl: string[];
  unrealized: string[];
  gaps: Gap[];
}

export interface Series {
  start_unix_ns?: string;
  initial_equity?: string;
  prices: PriceSeries[];
  equity: EquitySeries;
}

// Report format v1: every report names its format, version, kind, and engine. The
// worker adds `inputs`, the SHA-256 of everything the run read, so a report can be
// traced to its inputs and reproduced.
export interface InputFile {
  name: string;
  bytes: number;
  sha256: string;
}

export interface Inputs {
  recording: InputFile;
  config: InputFile;
  research?: InputFile;
  holdout?: InputFile;
}

interface Envelope<Kind extends Mode> {
  format: "tickforge-report";
  version: 1;
  kind: Kind;
  engine: { version: string };
  inputs?: Inputs;
}

export interface ReplayReport extends Envelope<"replay"> {
  events: string;
  requests: string;
  symbols: string;
  home_asset: string;
  // Absent when no trusted bid valued the position.
  equity?: string;
  pnl?: string;
  balances: Balance[];
  orders: OrderRow[];
  fills: FillRow[];
  // Absent in reports made before charts.
  series?: Series;
}

export interface Metrics {
  pnl: string;
  fees: string;
  drawdown: string;
  round_trips: string;
}

export interface CompareRow extends Metrics {
  name: string;
  baseline: boolean;
  delta: string;
  config: string;
  // The scenario's equity, as in a replay's series (absent in older reports).
  series?: Omit<Series, "prices">;
}

export interface CompareReport extends Envelope<"compare"> {
  home_asset: string;
  rows: CompareRow[];
}

export interface OptimizeRow {
  rank: string;
  eligible: boolean;
  score: string;
  train: string;
  test: Metrics;
  round_trips: string;
  parameters: string[];
  config?: string;
}

// One candidate of the whole grid, with its training result only.
export interface GridRow {
  rank: string;
  eligible: boolean;
  score: string;
  train: string;
  round_trips: string;
  parameters: string[];
}

export interface OptimizeReport extends Envelope<"optimize"> {
  home_asset: string;
  candidate_count: string;
  rows: OptimizeRow[];
  // Every candidate (absent in older reports).
  grid?: GridRow[];
}

export type Report = ReplayReport | CompareReport | OptimizeReport;
// What the engine returns from one call: a report or an error.
export type RunReply = Report | ErrorReply;

// Phases the engine reports while it runs: the share of the recording replayed, or
// scenarios, training candidates, and test candidates done.
export type ProgressPhase = "replay" | "scenarios" | "train" | "test";

// Messages from the worker to the page while a run goes on, then its outcome.
export type WorkerMessage =
  | { type: "progress"; phase: ProgressPhase; done: number; total: number }
  | { type: "result"; report: Report }
  | { type: "error"; error: string };

// Accepts only reports this page can read: format tickforge-report, version 1.
export function parseReport(text: string): Report {
  const data = JSON.parse(text) as Partial<Envelope<Mode>> & Record<string, unknown>;
  if (data.format !== "tickforge-report")
    throw new Error("Choose a Tickforge report JSON file.");
  if (data.version !== 1)
    throw new Error(`This page reads report format version 1, not ${String(data.version)}.`);
  const rows = data.rows;
  if (data.kind === "replay" && Array.isArray(data.balances) && Array.isArray(data.orders) && Array.isArray(data.fills))
    return data as unknown as ReplayReport;
  if (data.kind === "compare" && Array.isArray(rows)) return data as unknown as CompareReport;
  if (data.kind === "optimize" && Array.isArray(rows) &&
      rows.every((row) => Array.isArray((row as OptimizeRow).parameters) && (row as OptimizeRow).test))
    return data as unknown as OptimizeReport;
  throw new Error("The report is incomplete or of an unknown kind.");
}


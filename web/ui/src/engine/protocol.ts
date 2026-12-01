// Messages between the page and the engine worker.

export type Mode = "replay" | "compare" | "optimize";
// Report kinds: the research modes, and a live paper-trading run (a replay report's body).
export type Kind = Mode | "live";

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
  // A step of a search split over workers (engine/search-pool.ts); absent: the whole call.
  step?: SearchStep;
}

export type SearchStep =
  | { kind: "check" }                                   // recordings apart; replies candidate_count
  | { kind: "train"; shard: number; shards: number }    // candidates i with i % shards == shard
  | { kind: "finish"; trained: string };                // JSON array of every train step's result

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
  recording?: InputFile; // absent for a live run without a recording
  config: InputFile;
  research?: InputFile;
  holdout?: InputFile;
}

interface Envelope<K extends Kind> {
  format: "tickforge-report";
  version: 1;
  kind: K;
  engine: { version: string };
  inputs?: Inputs;
}

export interface ReplayReport extends Envelope<"replay" | "live"> {
  // A live run in the browser: how the browser treated it (absent elsewhere).
  browser?: BrowserHealth;
  config?: string;     // a live run's exact settings, to replay its recording again
  recording?: string;  // a live run's recording in the recordings library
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
  live?: boolean;           // variants run side by side live (the Live section)
  skipped_controls?: number; // the recording's manual commands, not replayed here
  events?: string;
  browser?: BrowserHealth;  // a live comparison in the browser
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
  | { type: "step"; result: Record<string, unknown> }
  | { type: "error"; error: string };

// Accepts only reports this page can read: format tickforge-report, version 1.
export function parseReport(text: string): Report {
  const data = JSON.parse(text) as Partial<Envelope<Kind>> & Record<string, unknown>;
  if (data.format !== "tickforge-report")
    throw new Error("Choose a Tickforge report JSON file.");
  if (data.version !== 1)
    throw new Error(`This page reads report format version 1, not ${String(data.version)}.`);
  const rows = data.rows;
  if ((data.kind === "replay" || data.kind === "live") && Array.isArray(data.balances) && Array.isArray(data.orders) && Array.isArray(data.fills))
    return data as unknown as ReplayReport;
  if (data.kind === "compare" && Array.isArray(rows)) return data as unknown as CompareReport;
  if (data.kind === "optimize" && Array.isArray(rows) &&
      rows.every((row) => Array.isArray((row as OptimizeRow).parameters) && (row as OptimizeRow).test))
    return data as unknown as OptimizeReport;
  throw new Error("The report is incomplete or of an unknown kind.");
}


export const isReplay = (report: Report | undefined): report is ReplayReport =>
  report?.kind === "replay" || report?.kind === "live";

// Live paper trading: the page and the live worker (engine/live-worker.ts).

// A local stand-in for Binance's public hosts, for tests: http://127.0.0.1:PORT and
// ws://127.0.0.1:PORT. Without it the worker connects to Binance.
export interface Endpoints { rest: string; stream: string }

// `?feed=http://127.0.0.1:PORT` on the page selects a local fake exchange; any other
// host is refused, so the page cannot be pointed at a third party.
export function localEndpoints(search: string): Endpoints | undefined {
  const feed = new URLSearchParams(search).get("feed");
  if (!feed) return undefined;
  const url = new URL(feed);
  if (url.protocol !== "http:" || !["127.0.0.1", "localhost"].includes(url.hostname))
    throw new Error("?feed= accepts only a local http://127.0.0.1:PORT test exchange.");
  return { rest: url.origin, stream: `ws://${url.host}` };
}
export type LiveRequest =
  | { type: "start"; engineUrl: string; config: string; symbols: string[]; seconds: number; record: boolean;
      hidden: boolean; deadlineUnixMs: number; endpoints?: Endpoints;
      variants?: string;   // a comparison file: run its scenarios side by side
      // Continue the run recorded in this OPFS recording, after its page went away.
      continueFrom?: { recording: string; health?: BrowserHealth } }
  | { type: "stop" }
  | { type: "visibility"; hidden: boolean }
  | { type: "control"; id: number; control: ControlRequest }
  | { type: "show"; index: number };                 // the variant the page shows

// How the browser treated a live run (engine/live-worker.ts): when the tab was in the
// background (session time, ns) and how late the worker's timers fired.
export interface BrowserHealth {
  hidden: boolean;                                   // in the background now
  background: { from_ns: string; to_ns?: string }[];
  away?: { from_ns: string; to_ns: string }[];       // the page was closed or reloaded
  late_max_ms: number;                               // the latest a timer fired
  stalls: number;                                    // timers a second or more late
  stalled_ms: number;                                // their lateness in total
}

export interface LiveBook {
  symbol: string;
  synchronized: boolean;
  bid?: string;
  ask?: string;
}

// The panels of a live run, built by the engine's shared LiveView (the terminal
// dashboard draws the same): plain phrases with a tone the page turns into a color.
export type Tone = "plain" | "good" | "bad" | "warn" | "accent" | "muted";
export interface ToneLine { tone: Tone; text: string }
export interface SignedText { text: string; sign: number }

export interface LivePanels {
  available: boolean;
  stopped: boolean;
  result: {
    asset: string; total: SignedText; percent: string; closed: SignedText; open: SignedText;
    equity: string; start: string; fees: string; fees_percent: string; round_trips: number;
  };
  bot: {
    banner?: ToneLine;
    lines: ToneLine[];
    strategies: { id: string; pnl: SignedText; cash: string; action: ToneLine }[];
  };
  markets: {
    symbol: string; base_asset: string; quote_asset: string; live: boolean; spread?: string;
    asks: LiveLevel[]; bids: LiveLevel[]; outside: ToneLine[]; // best first
  }[];
  wallet: { rows: { asset: string; total: string; free: string; locked: string; extra: string }[]; notes: ToneLine[] };
  activity: { clock: string; tone: Tone; text: string }[];
}

export interface LiveLevel { price: string; size: string; size_atoms: number; ours?: { quantity: string; tags: string } }

export interface LiveVariant {
  name: string;
  baseline: boolean;
  pnl: string;
  delta: string;            // against the baseline
  round_trips: number;
  fills: number;
  state?: ToneLine;         // paused, stopped, risk limit
  curve: EquitySeries;      // the equity rows the page does not have yet (from the last one it has)
}

export interface OpenLimit {
  id: string; symbol: string; side: "buy" | "sell"; price: string; remaining: string;
  cancel_refused?: string; // why the engine would not cancel it now
}

// A person's command to a live run; the engine decides whether it applies.
export type ControlAction = "pause" | "resume" | "cancel" | "close" | "kill";
export interface ControlRequest { action: ControlAction; argument?: string } // cancel: order ID; close: instrument

// What the engine reports while a live run goes on (web/engine/live.cpp, state()).
// Chart data comes as what is new since the previous state: series rows from the last
// one already sent (it may have changed), and new order reports and fills.
export interface LiveState {
  events: number;
  trades: number;
  reconnects: number;
  notes: string[]; // feed notes since the previous state
  books: LiveBook[];
  home_asset?: string;
  orders?: number;
  fills?: number;
  equity?: string; // absent without a trusted bid on every book
  pnl?: string;
  // Present once the instruments are known and the session exists.
  view?: LivePanels;
  series?: Series;
  new_orders?: OrderRow[];
  new_fills?: FillRow[];
  open_orders?: OpenLimit[];
  // A comparison of variants: one row each, and which one the panels and charts show.
  variants?: LiveVariant[];
  shown?: number;
  // Commands the engine would refuse now, with the reason; absent ones would apply.
  controls_refused?: Partial<Record<Exclude<ControlAction, "cancel">, string>>;
}

export type LiveMessage =
  | { type: "state"; state: LiveState; elapsed: number; seconds: number; browser: BrowserHealth }
  | { type: "started"; recording?: string }   // the run is on; its recording, if kept
  | { type: "control"; id: number; refused?: string } // a command's outcome: applied, or why not
  | { type: "result"; report: ReplayReport | CompareReport; recording?: string }
  | { type: "error"; error: string; recording?: string };

// The recordings library (engine/recordings-worker.ts): recordings kept in this browser.
// The summary comes from the engine (web/engine/recordings.cpp).
export interface RecordingSummary {
  error?: string;            // not a readable session at all
  version?: number;
  symbols?: string[];
  events?: string;
  trades?: string;
  interruptions?: number;    // gaps: a trusted book stopped being trusted while running
  gaps?: { symbol: string; reason: string; from_ns: string; to_ns?: string }[]; // the first 50
  resets?: Record<string, number>;
  start_unix_ns?: string;
  duration_ns?: string;
  complete?: boolean;        // false: no footer (the tab closed during the run)
  problem?: string;
}

export interface RecordingEntry {
  name: string;
  bytes: number;
  modified: number;          // ms since 1970
  busy?: boolean;            // a live run is writing it
  summary?: RecordingSummary;
}

export type RecordingsRequest =
  | { id: number; type: "list"; engineUrl: string }
  | { id: number; type: "delete"; engineUrl: string; name: string }
  | { id: number; type: "upload"; engineUrl: string; name: string; file: Blob };

export interface RecordingsReply {
  id: number;
  entries?: RecordingEntry[];
  stored?: string;
  error?: string;
}

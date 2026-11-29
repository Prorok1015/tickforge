// Messages between the page and the engine worker.

export type Mode = "replay" | "compare" | "optimize";

export interface RunRequest {
  // Absolute URL of tickforge-research.mjs, resolved by the page against its own base.
  engineUrl: string;
  mode: Mode;
  recording: Blob;
  config: string;
  researchConfig: string;
  holdout?: Blob;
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
}

export interface ReplayReport {
  mode?: "replay";
  events: string;
  requests: string;
  symbols: string;
  home_asset: string;
  equity: string;
  pnl: string;
  balances: Balance[];
  orders: OrderRow[];
  fills: FillRow[];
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
}

export interface CompareReport {
  mode: "compare";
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

export interface OptimizeReport {
  mode: "optimize";
  home_asset: string;
  candidate_count: string;
  rows: OptimizeRow[];
}

export type Report = ReplayReport | CompareReport | OptimizeReport;
export type RunReply = Report | ErrorReply;

export function modeOf(report: Report): Mode {
  return report.mode ?? "replay";
}

export function isError(reply: RunReply): reply is ErrorReply {
  return "error" in reply;
}

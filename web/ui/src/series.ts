// Turns the per-second series of a replay report into chart rows.
//
// The engine samples once per second of session time. A long recording has more
// seconds than a chart has pixels, so seconds are grouped into a coarser interval
// first (candles keep open/high/low/close, equity keeps the last value and the worst
// drawdown). Every chart of one report uses the same buckets, so their time axes line
// up. A bucket without a value is quiet (the last value carries over) unless a gap
// without a trusted book lies between it and the last value: then it stays empty and
// the line breaks instead of drawing a value nobody saw.
import type { EquitySeries, FillRow, Gap, OrderRow, PriceSeries, ReplayReport, Series } from "./engine/protocol";

const intervals = [1, 5, 15, 30, 60, 300, 900, 1800, 3600, 14400, 86400];
export const maxBuckets = 20000;
const second = 1_000_000_000n;

export interface Timeline {
  start: number;    // Unix seconds of the first event, labels the axis
  interval: number; // seconds per bucket
  count: number;    // buckets, the same for every chart of the report
}

export interface Candle { time: number; open: number; high: number; low: number; close: number }
export interface Point { time: number; value: number }
export type Empty = { time: number };

const nsToSeconds = (ns: string | undefined) => ns === undefined ? 0 : Number(BigInt(ns) / second);

// `want`: seconds per bucket chosen by the reader, or undefined to fit about `limit`
// buckets (the chart's width). Never more than maxBuckets, however small the choice.
export function makeTimeline(startNs: string | undefined, end: number, limit = maxBuckets, want?: number): Timeline {
  const seconds = end + 1;
  const fits = (size: number, most: number) => Math.ceil(seconds / size) <= most;
  const interval = want !== undefined && fits(want, maxBuckets) ? want
    : intervals.find((size) => size >= (want ?? 1) && fits(size, want === undefined ? limit : maxBuckets)) ?? intervals.at(-1)!;
  return { start: nsToSeconds(startNs), interval, count: Math.ceil(seconds / interval) };
}

const lastOf = (rows: EquitySeries) => Math.max(rows.t.at(-1) ?? 0, ...rows.gaps.map((gap) => gap.to ?? gap.from));

export function timeline(report: ReplayReport, series: Series, limit = maxBuckets, want?: number): Timeline {
  let end = lastOf(series.equity);
  const seen = (t: number | undefined) => { if (t !== undefined && t > end) end = t; };
  for (const price of series.prices) {
    seen(price.t.at(-1));
    for (const gap of price.gaps) { seen(gap.from); seen(gap.to); }
  }
  for (const fill of report.fills) seen(nsToSeconds(fill.executed_ns));
  for (const order of report.orders) seen(nsToSeconds(order.reported_ns));
  return makeTimeline(series.start_unix_ns, end, limit, want);
}

// One axis for several equity curves of the same recording (scenario comparison).
export function curvesTimeline(curves: Omit<Series, "prices">[], limit: number): Timeline {
  return makeTimeline(curves[0]?.start_unix_ns, Math.max(0, ...curves.map((curve) => lastOf(curve.equity))), limit);
}

export const bucketTime = (line: Timeline, t: number) => line.start + Math.floor(t / line.interval) * line.interval;

// A gap that starts in [from, to) breaks a carried value. A gap that began and ended in
// the same second is shorter than a bucket and breaks nothing.
function breaks(gaps: Gap[], from: number, to: number): boolean {
  return gaps.some((gap) => gap.to !== gap.from && gap.from >= from && gap.from < to);
}

// Buckets of one series: rows are grouped by bucket, `fold` builds a value from the rows
// of a bucket and the previous value, and quiet buckets carry the previous value.
function buckets<Value>(line: Timeline, t: number[], gaps: Gap[],
                        fold: (first: number, last: number, previous: Value | undefined) => Value,
                        carry: (previous: Value) => Value): (Value | undefined)[] {
  const out: (Value | undefined)[] = [];
  let row = 0;
  let previous: Value | undefined;
  let lastT = -1;
  for (let k = 0; k < line.count; ++k) {
    const end = (k + 1) * line.interval;
    const first = row;
    while (row < t.length && t[row]! < end) ++row;
    if (row > first) {
      previous = fold(first, row - 1, previous);
      lastT = t[row - 1]!;
    } else if (previous !== undefined && !breaks(gaps, lastT, end)) {
      previous = carry(previous);
    } else {
      previous = undefined;
    }
    out.push(previous);
  }
  return out;
}

export interface PriceRows {
  candles: (Candle | Empty)[];
  bid: (Point | Empty)[];
  gapStarts: number[]; // bucket times where the book stopped being trusted
}

export function priceRows(line: Timeline, price: PriceSeries): PriceRows {
  const n = (values: string[], i: number) => Number(values[i]);
  type Value = { open: number; high: number; low: number; close: number; bid: number };
  const values = buckets<Value>(line, price.t, price.gaps, (first, last) => {
    let high = -Infinity;
    let low = Infinity;
    for (let i = first; i <= last; ++i) {
      high = Math.max(high, n(price.high, i));
      low = Math.min(low, n(price.low, i));
    }
    return { open: n(price.open, first), high, low, close: n(price.close, last), bid: n(price.bid, last) };
  }, (previous) => ({ open: previous.close, high: previous.close, low: previous.close, close: previous.close,
    bid: previous.bid }));
  const time = (k: number) => line.start + k * line.interval;
  return {
    candles: values.map((v, k) => v ? { time: time(k), open: v.open, high: v.high, low: v.low, close: v.close }
      : { time: time(k) }),
    bid: values.map((v, k) => v ? { time: time(k), value: v.bid } : { time: time(k) }),
    // Only gaps between two values are marked: before the first book and after the end
    // of the recording nothing was interrupted.
    gapStarts: price.gaps.filter((gap) => gap.to !== undefined && gap.to !== gap.from && gap.from >= (price.t[0] ?? Infinity))
      .map((gap) => bucketTime(line, gap.from)),
  };
}

// Exact decimal strings as scaled integers, so the reported drawdown is exact.
function toScaled(text: string, scale: number): bigint {
  const negative = text.startsWith("-");
  const [whole = "0", fraction = ""] = text.replace(/^[+-]/, "").split(".");
  const value = BigInt(whole + fraction.padEnd(scale, "0").slice(0, scale));
  return negative ? -value : value;
}

function fromScaled(value: bigint, scale: number): string {
  const negative = value < 0n;
  const digits = (negative ? -value : value).toString().padStart(scale + 1, "0");
  const text = scale ? `${digits.slice(0, -scale)}.${digits.slice(-scale)}` : digits;
  return negative ? `-${text}` : text;
}

export interface EquityRows {
  equity: (Point | Empty)[];
  realized: (Point | Empty)[];
  unrealized: (Point | Empty)[];
  drawdown: (Point | Empty)[];
  // The deepest fall from a running peak that includes the starting equity, exact.
  maxDrawdown?: { amount: string; percent: number };
}

export function equityRows(line: Timeline, series: Omit<Series, "prices">): EquityRows {
  const rows: EquitySeries = series.equity;
  const scale = Math.max(0, ...[series.initial_equity, ...rows.equity]
    .map((text) => text?.split(".")[1]?.length ?? 0));
  // Drawdown at each second: from the peak up to that second, never a later one.
  let peak = series.initial_equity === undefined ? undefined : toScaled(series.initial_equity, scale);
  const drawdown: bigint[] = [];
  let worst: { amount: bigint; peak: bigint } | undefined;
  for (const text of rows.equity) {
    const value = toScaled(text, scale);
    peak = peak === undefined || value > peak ? value : peak;
    const fall = value - peak;
    drawdown.push(fall);
    if (!worst || fall < worst.amount) worst = { amount: fall, peak };
  }
  const n = (values: string[], i: number) => Number(values[i]);
  type Value = { equity: number; realized: number; unrealized: number; drawdown: number };
  const unit = 10 ** scale;
  const values = buckets<Value>(line, rows.t, rows.gaps, (first, last) => {
    let deepest = 0n;
    for (let i = first; i <= last; ++i) if (drawdown[i]! < deepest) deepest = drawdown[i]!;
    return { equity: n(rows.equity, last), realized: n(rows.pnl, last) - n(rows.unrealized, last),
      unrealized: n(rows.unrealized, last), drawdown: Number(deepest) / unit };
  }, (previous) => previous);
  const time = (k: number) => line.start + k * line.interval;
  const pick = (key: keyof Value) => values.map((v, k) => v ? { time: time(k), value: v[key] } : { time: time(k) });
  return {
    equity: pick("equity"), realized: pick("realized"), unrealized: pick("unrealized"), drawdown: pick("drawdown"),
    maxDrawdown: worst && worst.amount < 0n ? {
      amount: fromScaled(-worst.amount, scale),
      percent: worst.peak > 0n ? Number(-worst.amount * 1_000_000n / worst.peak) / 10_000 : 0,
    } : undefined,
  };
}

export interface FillMark { time: number; price: number; side: string; liquidity: string; text: string }

export function fillMarks(line: Timeline, fills: FillRow[], symbol: string): FillMark[] {
  return fills.filter((fill) => fill.symbol === symbol && fill.executed_ns !== undefined).map((fill) => ({
    time: bucketTime(line, nsToSeconds(fill.executed_ns)), price: Number(fill.price), side: fill.side,
    liquidity: fill.liquidity, text: `${fill.side} ${fill.quantity} @ ${fill.price} (${fill.liquidity})`,
  })).sort((a, b) => a.time - b.time);
}

export interface RestingLine { id: string; side: string; price: number; from: number; to: number }

// Limit orders from their submission to their last report, one line each.
export function restingLines(line: Timeline, orders: OrderRow[], symbol: string): RestingLine[] {
  const byId = new Map<string, RestingLine>();
  for (const order of orders) {
    if (order.symbol !== symbol || order.type !== "limit" || order.limit_price === undefined) continue;
    const to = bucketTime(line, nsToSeconds(order.reported_ns));
    const known = byId.get(order.id);
    if (known) known.to = Math.max(known.to, to);
    else byId.set(order.id, { id: order.id, side: order.side, price: Number(order.limit_price),
      from: bucketTime(line, nsToSeconds(order.submitted_ns)), to });
  }
  return [...byId.values()];
}

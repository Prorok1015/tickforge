// Price and equity charts of a live run, updated in place as the run goes on. The rows
// come from the same per-second series and the same bucketing as a finished report
// (series.ts), so a live chart and the chart of its report look the same.
import {
  AreaSeries,
  CandlestickSeries,
  LineSeries,
  LineStyle,
  createSeriesMarkers,
  type IChartApi,
  type IPriceLine,
  type ISeriesApi,
  type ISeriesMarkersPluginApi,
  type AutoscaleInfo,
  type SeriesMarker,
  type Time,
} from "lightweight-charts";
import type { EquitySeries, FillRow, OpenLimit, OrderRow, ReplayReport, Series } from "./engine/protocol";
import { at, base, colors, label, link, palette, timed } from "./charts";
import { curvesTimeline, equityRows, fillMarks, priceRows, timeline } from "./series";

// Everything the run has produced so far, merged from the deltas of each state.
export interface LiveData {
  series?: Series;
  orders: OrderRow[];
  fills: FillRow[];
}

type Columns = Record<string, unknown[]> & { t: number[] };

// Appends a delta of rows: its first row repeats the last one already kept when that
// second went on, so it replaces it.
function append(kept: Columns, delta: Columns, keys: string[]): void {
  if (!delta.t.length) return;
  if (kept.t.length && kept.t.at(-1) === delta.t[0]) for (const key of keys) kept[key]!.pop();
  for (const key of keys) kept[key]!.push(...delta[key]!);
}

export function merge(data: LiveData, series: Series | undefined, orders: OrderRow[] = [], fills: FillRow[] = []): void {
  data.orders.push(...orders);
  data.fills.push(...fills);
  if (!series) return;
  if (!data.series) {
    data.series = structuredClone(series);
    return;
  }
  const kept = data.series;
  for (const price of series.prices) {
    const known = kept.prices.find((entry) => entry.symbol === price.symbol);
    if (!known) {
      kept.prices.push(structuredClone(price));
      continue;
    }
    append(known as unknown as Columns, price as unknown as Columns, ["t", "open", "high", "low", "close", "bid"]);
    known.gaps = price.gaps;
  }
  mergeEquity(kept.equity, series.equity);
}

// Appends new equity rows the same way (a comparison's curve per variant).
export function mergeEquity(kept: EquitySeries, delta: EquitySeries): void {
  append(kept as unknown as Columns, delta as unknown as Columns, ["t", "equity", "pnl", "unrealized"]);
  kept.gaps = delta.gaps;
}

export interface Curve { name: string; baseline: boolean; series: Omit<Series, "prices"> }

// Equity of every variant on one chart while the run goes on, as in Research's
// comparison: where the lines part shows when the setting starts to matter.
export class LiveComparison {
  private chart: IChartApi;
  private lines = new Map<string, ISeriesApi<"Line">>();

  constructor(private box: HTMLElement) {
    this.chart = base(box);
  }

  update(curves: Curve[]): void {
    if (!curves.length) return;
    const line = curvesTimeline(curves.map((curve) => curve.series), Math.max(100, Math.floor(this.box.clientWidth / 3)));
    curves.forEach((curve, i) => {
      let series = this.lines.get(curve.name);
      if (!series) {
        series = this.chart.addSeries(LineSeries, { color: palette[i % palette.length], lineWidth: curve.baseline ? 3 : 1,
          title: `${curve.name}${curve.baseline ? " (baseline)" : ""}`, priceLineVisible: false });
        this.lines.set(curve.name, series);
      }
      series.setData(timed(equityRows(line, curve.series).equity));
    });
    this.chart.timeScale().fitContent();
  }

  remove(): void {
    this.chart.remove();
  }
}

export class LiveCharts {
  private price: IChartApi;
  private equity: IChartApi;
  private candles: ISeriesApi<"Candlestick">;
  private bid: ISeriesApi<"Line">;
  private markers: ISeriesMarkersPluginApi<Time>;
  private equityLine: ISeriesApi<"Line">;
  private realized: ISeriesApi<"Line">;
  private unrealized: ISeriesApi<"Line">;
  private drawdown: ISeriesApi<"Area">;
  private resting: IPriceLine[] = [];
  private restingPrices: number[] = [];
  // While true, every update shows the whole run; scrolling or zooming a chart stops it.
  following = true;

  constructor(private priceBox: HTMLElement, equityBox: HTMLElement, private onFollowChange: (following: boolean) => void) {
    this.price = base(priceBox);
    this.candles = this.price.addSeries(CandlestickSeries, {
      upColor: colors.up, downColor: colors.down, borderVisible: false, wickUpColor: colors.up, wickDownColor: colors.down,
      // Our resting orders stay in view even when the price is far from them.
      autoscaleInfoProvider: (original: () => AutoscaleInfo | null) => {
        const info = original();
        if (!info?.priceRange || !this.restingPrices.length) return info;
        const range = info.priceRange;
        return { ...info, priceRange: { minValue: Math.min(range.minValue, ...this.restingPrices),
          maxValue: Math.max(range.maxValue, ...this.restingPrices) } };
      },
    });
    this.bid = this.price.addSeries(LineSeries, { color: colors.bid, lineWidth: 1, title: "bid", priceLineVisible: false,
      lastValueVisible: false, crosshairMarkerVisible: false });
    this.markers = createSeriesMarkers(this.candles, []);
    this.equity = base(equityBox);
    this.equityLine = this.equity.addSeries(LineSeries, { color: colors.equity, lineWidth: 2 });
    this.realized = this.equity.addSeries(LineSeries, { color: colors.realized, lineWidth: 1, title: "closed P&L" }, 1);
    this.unrealized = this.equity.addSeries(LineSeries, { color: colors.unrealized, lineWidth: 1, title: "open P&L" }, 1);
    this.drawdown = this.equity.addSeries(AreaSeries, { lineColor: colors.drawdown, topColor: "rgba(240,138,126,.05)",
      bottomColor: "rgba(240,138,126,.35)", lineWidth: 1, title: "drawdown", invertFilledArea: true }, 2);
    const panes = this.equity.panes();
    panes[0]?.setStretchFactor(2);
    panes[1]?.setStretchFactor(1);
    panes[2]?.setStretchFactor(1);
    link(this.price, this.equity);
    // Only the reader's own scrolling or zooming stops following; range changes the
    // updates cause are not interaction.
    const stop = () => {
      if (!this.following) return;
      this.following = false;
      this.onFollowChange(false);
    };
    for (const box of [priceBox, equityBox]) {
      box.addEventListener("wheel", stop, { passive: true });
      box.addEventListener("pointerdown", stop);
    }
  }

  follow(): void {
    this.following = true;
    this.onFollowChange(true);
    this.fit();
  }

  private fit(): void {
    this.price.timeScale().fitContent();
    this.equity.timeScale().fitContent();
  }

  // Returns a note for under the price chart.
  update(data: LiveData, symbol: string, home: string, open: OpenLimit[]): string {
    const series = data.series;
    if (!series) return "";
    const report = { fills: data.fills, orders: data.orders } as ReplayReport;
    const line = timeline(report, series, Math.max(100, Math.floor(this.priceBox.clientWidth / 3)));
    const price = series.prices.find((entry) => entry.symbol === symbol) ?? series.prices[0];
    if (price) {
      const rows = priceRows(line, price);
      this.candles.applyOptions({ title: `${price.symbol} mid` });
      this.candles.setData(timed(rows.candles));
      this.bid.setData(timed(rows.bid));
      const marks: SeriesMarker<Time>[] = fillMarks(line, data.fills, price.symbol).map((fill) => ({
        time: at(fill.time), position: fill.side === "buy" ? "atPriceBottom" : "atPriceTop", price: fill.price,
        shape: fill.liquidity === "maker" ? "circle" : fill.side === "buy" ? "arrowUp" : "arrowDown",
        color: fill.side === "buy" ? colors.up : colors.down, text: fill.liquidity === "maker" ? "M" : "T",
      }));
      for (const time of rows.gapStarts)
        marks.push({ time: at(time), position: "aboveBar", shape: "square", color: colors.text, text: "no book" });
      marks.sort((a, b) => Number(a.time) - Number(b.time));
      this.markers.setMarkers(marks);
    }
    // Our resting limit orders as they are now, one horizontal line each.
    for (const priceLine of this.resting) this.candles.removePriceLine(priceLine);
    const mine = open.filter((order) => order.symbol === price?.symbol);
    this.restingPrices = mine.map((order) => Number(order.price));
    this.resting = mine.map((order) => this.candles.createPriceLine({
      price: Number(order.price), color: order.side === "buy" ? colors.up : colors.down, lineWidth: 1,
      lineStyle: LineStyle.Dashed, axisLabelVisible: true, title: `our ${order.side === "buy" ? "bid" : "ask"} ${order.remaining}`,
    }));
    const rows = equityRows(line, series);
    this.equityLine.applyOptions({ title: `equity ${home}` });
    this.equityLine.setData(timed(rows.equity));
    this.realized.setData(timed(rows.realized));
    this.unrealized.setData(timed(rows.unrealized));
    this.drawdown.setData(timed(rows.drawdown));
    if (this.following) this.fit();
    return `${label(line.interval)} candles of the mid price${open.length ? ` · ${open.length} resting limit order(s)` : ""}`;
  }

  remove(): void {
    this.price.remove();
    this.equity.remove();
  }
}

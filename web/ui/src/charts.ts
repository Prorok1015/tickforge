// Price and equity charts of a replay report, drawn with TradingView Lightweight Charts.
import {
  AreaSeries,
  CandlestickSeries,
  ColorType,
  LineSeries,
  LineStyle,
  createChart,
  createSeriesMarkers,
  type IChartApi,
  type SeriesMarker,
  type Time,
  type UTCTimestamp,
} from "lightweight-charts";
import type { CompareRow, ReplayReport, Series } from "./engine/protocol";
import { curvesTimeline, equityRows, fillMarks, priceRows, restingLines, timeline, type Timeline } from "./series";

export const colors = {
  text: "#a9b9b3",
  grid: "#223031",
  up: "#7fd98b",
  down: "#f08a7e",
  bid: "#e6c370",
  equity: "#b7ed91",
  realized: "#8fc7ff",
  unrealized: "#e6c370",
  drawdown: "#f08a7e",
};
// Drawing one line per limit order stays readable up to this many.
const maxRestingLines = 150;

let charts: IChartApi[] = [];

export function label(seconds: number): string {
  if (seconds % 3600 === 0) return `${seconds / 3600}-hour`;
  if (seconds % 60 === 0) return `${seconds / 60}-minute`;
  return `${seconds}-second`;
}

export function base(container: HTMLElement): IChartApi {
  return createChart(container, {
    autoSize: true,
    layout: { background: { type: ColorType.Solid, color: "transparent" }, textColor: colors.text,
      attributionLogo: true },
    grid: { vertLines: { color: colors.grid }, horzLines: { color: colors.grid } },
    timeScale: { timeVisible: true, secondsVisible: true, borderColor: colors.grid },
    rightPriceScale: { borderColor: colors.grid },
  });
}

export const at = (seconds: number) => seconds as UTCTimestamp;
export const timed = <Row extends { time: number }>(rows: Row[]) => rows.map((row) => ({ ...row, time: at(row.time) }));

function drawPrice(container: HTMLElement, report: ReplayReport, series: Series, line: Timeline,
                   symbol: string): { chart: IChartApi; note: string } {
  const price = series.prices.find((entry) => entry.symbol === symbol) ?? series.prices[0]!;
  const rows = priceRows(line, price);
  const chart = base(container);
  const candles = chart.addSeries(CandlestickSeries, {
    upColor: colors.up, downColor: colors.down, borderVisible: false, wickUpColor: colors.up,
    wickDownColor: colors.down, title: `${price.symbol} mid`,
  });
  candles.setData(timed(rows.candles));
  chart.addSeries(LineSeries, { color: colors.bid, lineWidth: 1, title: "bid", priceLineVisible: false,
    lastValueVisible: false, crosshairMarkerVisible: false }).setData(timed(rows.bid));

  // Fills at their price: buys under it, sells over it; arrows for taker, circles for maker.
  const markers: SeriesMarker<Time>[] = fillMarks(line, report.fills, price.symbol).map((fill) => ({
    time: at(fill.time), position: fill.side === "buy" ? "atPriceBottom" : "atPriceTop", price: fill.price,
    shape: fill.liquidity === "maker" ? "circle" : fill.side === "buy" ? "arrowUp" : "arrowDown",
    color: fill.side === "buy" ? colors.up : colors.down,
    text: fill.liquidity === "maker" ? "M" : "T",
  }));
  for (const time of rows.gapStarts)
    markers.push({ time: at(time), position: "aboveBar", shape: "square", color: colors.text, text: "no book" });
  markers.sort((a, b) => Number(a.time) - Number(b.time));
  createSeriesMarkers(candles, markers);

  const resting = restingLines(line, report.orders, price.symbol);
  for (const order of resting.slice(0, maxRestingLines)) {
    chart.addSeries(LineSeries, {
      color: order.side === "buy" ? colors.up : colors.down, lineWidth: 1, lineStyle: LineStyle.Dashed,
      priceLineVisible: false, lastValueVisible: false, crosshairMarkerVisible: false,
    }).setData(order.from === order.to ? [{ time: at(order.from), value: order.price }]
      : [{ time: at(order.from), value: order.price }, { time: at(order.to), value: order.price }]);
  }
  const notes = [`${label(line.interval)} candles of the mid price`];
  if (resting.length > maxRestingLines) notes.push(`limit orders: first ${maxRestingLines} of ${resting.length} drawn`);
  if (rows.gapStarts.length) notes.push(`${rows.gapStarts.length} stretch(es) without a trusted book, left blank`);
  return { chart, note: notes.join(" · ") };
}

function drawEquity(container: HTMLElement, series: Series, line: Timeline, home: string) {
  const rows = equityRows(line, series);
  const chart = base(container);
  chart.addSeries(LineSeries, { color: colors.equity, lineWidth: 2, title: `equity ${home}` })
    .setData(timed(rows.equity));
  chart.addSeries(LineSeries, { color: colors.realized, lineWidth: 1, title: "closed P&L" }, 1)
    .setData(timed(rows.realized));
  chart.addSeries(LineSeries, { color: colors.unrealized, lineWidth: 1, title: "open P&L" }, 1)
    .setData(timed(rows.unrealized));
  chart.addSeries(AreaSeries, { lineColor: colors.drawdown, topColor: "rgba(240,138,126,.05)",
    bottomColor: "rgba(240,138,126,.35)", lineWidth: 1, title: "drawdown", invertFilledArea: true }, 2)
    .setData(timed(rows.drawdown));
  const panes = chart.panes();
  panes[0]?.setStretchFactor(2);
  panes[1]?.setStretchFactor(1);
  panes[2]?.setStretchFactor(1);
  return { chart, maxDrawdown: rows.maxDrawdown };
}

// Scrolling or zooming one chart moves the other: both have the same buckets.
export function link(first: IChartApi, second: IChartApi): void {
  let busy = false;
  const follow = (from: IChartApi, to: IChartApi) => from.timeScale().subscribeVisibleLogicalRangeChange((range) => {
    if (busy || !range) return;
    busy = true;
    to.timeScale().setVisibleLogicalRange(range);
    busy = false;
  });
  follow(first, second);
  follow(second, first);
}

export function clearCharts(): void {
  for (const chart of charts) chart.remove();
  charts = [];
}

export interface DrawnCharts {
  priceNote: string;
  maxDrawdown?: { amount: string; percent: number };
}

// interval: seconds per candle, or undefined to fit the chart's width (about 3 px each).
export function drawCharts(report: ReplayReport, series: Series, symbol: string, interval: number | undefined,
                           priceBox: HTMLElement, equityBox: HTMLElement): DrawnCharts {
  clearCharts();
  const line = timeline(report, series, Math.max(100, Math.floor(priceBox.clientWidth / 3)), interval);
  const price = drawPrice(priceBox, report, series, line, symbol);
  const equity = drawEquity(equityBox, series, line, report.home_asset);
  link(price.chart, equity.chart);
  price.chart.timeScale().fitContent();
  equity.chart.timeScale().fitContent();
  charts = [price.chart, equity.chart];
  return { priceNote: price.note, maxDrawdown: equity.maxDrawdown };
}

// Distinct, readable on the dark panel; the baseline is drawn thicker.
export const palette = ["#b7ed91", "#8fc7ff", "#e6c370", "#f08a7e", "#c9a6ff", "#7fe0d4", "#ffb3d9", "#d4d4d4"];

// Equity of every scenario on one chart: where they part shows when the assumption
// (fees, latency, queue) starts to matter, not only how much it costs at the end.
export function drawComparison(box: HTMLElement, rows: CompareRow[]): boolean {
  clearCharts();
  const curves = rows.filter((row) => row.series).map((row) => row.series!);
  if (!curves.length) return false;
  const line = curvesTimeline(curves, Math.max(100, Math.floor(box.clientWidth / 3)));
  const chart = base(box);
  rows.forEach((row, i) => {
    if (!row.series) return;
    chart.addSeries(LineSeries, {
      color: palette[i % palette.length], lineWidth: row.baseline ? 3 : 1,
      title: `${row.name}${row.baseline ? " (baseline)" : ""}`, priceLineVisible: false,
    }).setData(timed(equityRows(line, row.series).equity));
  });
  chart.timeScale().fitContent();
  charts = [chart];
  return true;
}

// Parameter search views: a heat map of the training score over two parameters, and
// training against held-out P&L for the leaders.
import type { GridRow, OptimizeRow } from "./engine/protocol";

const svgNs = "http://www.w3.org/2000/svg";

export interface Axis { key: string; values: string[] }

const split = (parameter: string) => {
  const at = parameter.indexOf("=");
  return [parameter.slice(0, at), parameter.slice(at + 1)] as const;
};

// "0.3%", "10min", "100.00": the leading number orders them; otherwise text order.
function byValue(a: string, b: string): number {
  const x = Number.parseFloat(a);
  const y = Number.parseFloat(b);
  return Number.isNaN(x) || Number.isNaN(y) || x === y ? a.localeCompare(b) : x - y;
}

// Parameters that take more than one value in the grid, each with its sorted values.
export function axes(grid: GridRow[]): Axis[] {
  const values = new Map<string, Set<string>>();
  for (const row of grid)
    for (const parameter of row.parameters) {
      const [key, value] = split(parameter);
      if (!values.has(key)) values.set(key, new Set());
      values.get(key)!.add(value);
    }
  return [...values].filter(([, set]) => set.size > 1)
    .map(([key, set]) => ({ key, values: [...set].sort(byValue) }));
}

export interface Cell {
  row: GridRow;     // the best candidate of the cell
  others: number;   // further candidates that differ only in the other parameters
}

// Each cell holds the best candidate with that x and y; with more than two
// parameters, the others are folded away (best eligible score first).
export function cells(grid: GridRow[], x: Axis, y?: Axis): Map<string, Cell> {
  const out = new Map<string, Cell>();
  for (const row of grid) {
    const values = new Map(row.parameters.map(split));
    const key = `${values.get(x.key)}|${y ? values.get(y.key) : ""}`;
    const known = out.get(key);
    // Grid rows come ranked: the first one seen is the best of its cell.
    if (known) known.others += 1;
    else out.set(key, { row, others: 0 });
  }
  return out;
}

const shade = (score: number, scale: number, weight: number) => {
  const strength = scale ? Math.min(1, Math.abs(score) / scale) : 0;
  const alpha = ((0.12 + 0.68 * strength) * weight).toFixed(2);
  return score >= 0 ? `rgba(127, 217, 139, ${alpha})` : `rgba(240, 138, 126, ${alpha})`;
};

export function renderHeatmap(table: HTMLTableElement, grid: GridRow[], x: Axis, y: Axis | undefined,
                              home: string): void {
  const map = cells(grid, x, y);
  const scale = Math.max(0, ...[...map.values()].map((cell) => Math.abs(Number(cell.row.score))));
  const head = document.createElement("tr");
  const corner = document.createElement("th");
  corner.textContent = y ? `${y.key} \\ ${x.key}` : x.key;
  head.append(corner, ...x.values.map((value) => {
    const th = document.createElement("th");
    th.scope = "col";
    th.textContent = value;
    return th;
  }));
  const thead = document.createElement("thead");
  thead.append(head);
  const tbody = document.createElement("tbody");
  for (const yValue of y ? y.values : [""]) {
    const tr = document.createElement("tr");
    const th = document.createElement("th");
    th.scope = "row";
    th.textContent = y ? yValue : "score";
    tr.append(th);
    for (const xValue of x.values) {
      const td = document.createElement("td");
      const cell = map.get(`${xValue}|${yValue}`);
      if (!cell) {
        td.className = "heat-empty";
        td.textContent = "–";
      } else {
        const { row } = cell;
        td.textContent = row.score;
        td.className = row.eligible ? (row.rank === "1" ? "heat-best" : "") : "heat-ineligible";
        // Ineligible cells keep a faint colour under the stripes, so the shape of the
        // whole grid (plateaus, lone spikes) stays visible.
        td.style.backgroundColor = shade(Number(row.score), scale, row.eligible ? 1 : 0.35);
        td.title = [`rank ${row.rank}${row.eligible ? "" : " (ineligible: too few round trips)"}`,
          `score ${row.score} ${home}`, `train P&L ${row.train} ${home}`, `round trips ${row.round_trips}`,
          ...row.parameters, ...(cell.others ? [`best of ${cell.others + 1} candidates in this cell`] : [])].join("\n");
      }
      tr.append(td);
    }
    tbody.append(tr);
  }
  table.replaceChildren(thead, tbody);
}

// Train P&L against held-out P&L for the shown candidates. Points far under the
// diagonal did well on train only: the signature of overfitting.
export function renderScatter(svg: SVGSVGElement, rows: OptimizeRow[], home: string): void {
  const width = 640, height = 320, pad = 48;
  const points = rows.map((row) => ({ x: Number(row.train), y: Number(row.test.pnl), row }));
  const all = points.flatMap((p) => [p.x, p.y]).concat(0);
  let low = Math.min(...all), high = Math.max(...all);
  if (low === high) { low -= 1; high += 1; }
  const margin = (high - low) * 0.08;
  low -= margin;
  high += margin;
  const sx = (v: number) => pad + (v - low) / (high - low) * (width - 2 * pad);
  const sy = (v: number) => height - pad - (v - low) / (high - low) * (height - 2 * pad);
  const node = (tag: string, attributes: Record<string, string | number>, text?: string) => {
    const element = document.createElementNS(svgNs, tag);
    for (const [name, value] of Object.entries(attributes)) element.setAttribute(name, String(value));
    if (text !== undefined) element.textContent = text;
    return element;
  };
  svg.setAttribute("viewBox", `0 0 ${width} ${height}`);
  const parts: Element[] = [
    node("line", { x1: sx(low), y1: sy(0), x2: sx(high), y2: sy(0), class: "axis" }),
    node("line", { x1: sx(0), y1: sy(low), x2: sx(0), y2: sy(high), class: "axis" }),
    node("line", { x1: sx(low), y1: sy(low), x2: sx(high), y2: sy(high), class: "diagonal" }),
    node("text", { x: width - pad, y: height - 12, "text-anchor": "end", class: "label" }, `train P&L, ${home}`),
    node("text", { x: 12, y: pad - 16, class: "label" }, `held-out P&L, ${home}`),
    node("text", { x: sx(high) - 4, y: sy(high) + 14, "text-anchor": "end", class: "label" }, "test = train"),
  ];
  // Value labels at both ends and at zero of each axis.
  const tick = (v: number) => v.toFixed(Math.max(2, 2 - Math.floor(Math.log10(Math.max(1e-9, high - low)))));
  for (const v of [low, 0, high]) {
    parts.push(node("text", { x: sx(v), y: height - pad + 18, "text-anchor": "middle", class: "label" }, tick(v)));
    parts.push(node("text", { x: pad - 6, y: sy(v) + 4, "text-anchor": "end", class: "label" }, tick(v)));
  }
  // Candidates with the same results share one point and one label ("1–4").
  const groups = new Map<string, typeof points>();
  for (const point of points) {
    const key = `${point.row.train}|${point.row.test.pnl}`;
    groups.set(key, [...(groups.get(key) ?? []), point]);
  }
  for (const group of groups.values()) {
    const { x, y } = group[0]!;
    const ranks = group.map((p) => Number(p.row.rank));
    const consecutive = ranks.every((rank, i) => i === 0 || rank === ranks[i - 1]! + 1);
    const label = ranks.length > 1 && consecutive ? `${ranks[0]}–${ranks.at(-1)}` : ranks.join(", ");
    const eligible = group.some((p) => p.row.eligible);
    const element = node("g", { class: eligible ? "point" : "point ineligible" });
    element.append(node("circle", { cx: sx(x), cy: sy(y), r: 6 }), node("text", { x: sx(x) + 9, y: sy(y) - 8 }, label));
    element.append(node("title", {}, group.map((p) => `rank ${p.row.rank}: ${p.row.parameters.join(", ")}`).join("\n")
      + `\ntrain ${group[0]!.row.train}, held-out ${group[0]!.row.test.pnl} ${home}`));
    parts.push(element);
  }
  svg.replaceChildren(...parts);
}

#!/usr/bin/env python3
# Time through the pipeline, from a reading being taken to it showing on the dashboard: one bar
# per connection mode, one segment per stage, medians. Draws docs/figures/pipeline-latency-
# {light,dark}.svg and prints the table that goes with them in BENCHMARK.md.
#
#   python3 bench/pipeline_figure.py
#
# Sources (all in the repo):
#   - POST round trip as the board measured it: bench/raw/B (60 s, keep-alive) and A (60 s, fresh).
#   - Ingest function time: the platform's invocation records for the boards' POSTs (region
#     us-east-2), bench/raw/pipeline/ingest_invocations.json.
#   - Store-to-send on the board, the dashboard's refresh time and its poll interval:
#     bench/raw/pipeline/measured.json.
# The network time each way is half of (round trip - function time) with keep-alive; with a fresh
# connection, the reply leg is taken to be the same and the rest is connect, handshake and send.
# Standard library only.

import json
import os

HERE = os.path.dirname(os.path.abspath(__file__))
RAW = os.path.join(HERE, "raw")
OUT = os.path.join(HERE, "..", "docs", "figures")

# categorical slots 1-4 of the dataviz reference palette, validated for both modes
STAGES = [
    ("Board to Edge: Wi-Fi, LTE, internet", "#257de0", "#338ced"),
    ("Ingest function: KV, HMAC, actor", "#f47230", "#e76624"),
    ("Dashboard: wait for its next refresh (average)", "#00b894", "#00a888"),
    ("Dashboard: fetch from the query API", "#f2a600", "#d28e05"),
]
THEMES = {
    "light": {"surface": "#ffffff", "ink": "#191919", "ink2": "#666666", "grid": "#e7e7e7",
              "axis": "#c2c2c2", "on_fill": ["#ffffff", "#ffffff", "#ffffff", "#0b0b0b"]},
    "dark": {"surface": "#191919", "ink": "#efefef", "ink2": "#9c9c9c", "grid": "#303030",
             "axis": "#474747", "on_fill": ["#ffffff"] * 4},
}
FONT = "system-ui, -apple-system, 'Segoe UI', Helvetica, Arial, sans-serif"


def median(values: list) -> float:
    v = sorted(values)
    n = len(v)
    return v[n // 2] if n % 2 else (v[n // 2 - 1] + v[n // 2]) / 2


def load() -> dict:
    with open(os.path.join(RAW, "pipeline", "measured.json")) as f:
        measured = json.load(f)
    with open(os.path.join(RAW, "pipeline", "ingest_invocations.json")) as f:
        invocations = json.load(f)["data"]
    function_ms = median([i["duration_ms"] for i in invocations
                          if i["path"] == "/ingest" and i["region"] == "us-east-2"])
    rtt = {}
    for run in ("A", "B"):
        with open(os.path.join(RAW, run, "results.json")) as f:
            rtt[run] = json.load(f)["rtt_ms"]["p50"]

    one_way = (rtt["B"] - function_ms) / 2
    wait = measured["dashboard_poll_interval_s"] / 2
    fetch = measured["dashboard_refresh_s"]["p50"]
    queue = measured["board_store_to_send_ms"]["p50"] / 1000
    return {
        "queue_s": queue,
        "rows": [
            ("Keep-alive", [one_way / 1000, function_ms / 1000, wait, fetch]),
            ("Fresh connection", [(rtt["A"] - function_ms - one_way) / 1000, function_ms / 1000,
                                  wait, fetch]),
        ],
        "sources": {"rtt_keepalive_ms": rtt["B"], "rtt_fresh_ms": rtt["A"],
                    "function_ms": round(function_ms)},
    }


def text(x, y, s, fill, size=12, anchor="start", weight=400) -> str:
    return (f'<text x="{x:.1f}" y="{y:.1f}" fill="{fill}" font-size="{size}" '
            f'font-weight="{weight}" text-anchor="{anchor}">{s}</text>')


def block(x, y, w, h, fill) -> str:
    r = min(4, w / 2)
    return f'<rect x="{x:.1f}" y="{y}" width="{w:.1f}" height="{h}" rx="{r:.1f}" fill="{fill}"/>'


def svg(data: dict, mode: str) -> str:
    t = THEMES[mode]
    width, left, right = 760, 132, 52
    bar_h, row_gap = 28, 22
    legend_y, rows_y = 18, 76
    plot_w = width - left - right
    max_s = 12
    x = lambda s: left + s / max_s * plot_w
    rows = data["rows"]
    axis_y = rows_y + len(rows) * (bar_h + row_gap) - row_gap + 12
    height = axis_y + 26

    opening = (f'<svg xmlns="http://www.w3.org/2000/svg" width="{width}" height="{height}" '
               f'viewBox="0 0 {width} {height}" font-family="{FONT}" role="img" '
               f'aria-label="Median time from a reading being taken to it showing on the '
               f'dashboard, by stage, keep-alive and fresh connection">')
    out = [opening, f'<rect width="{width}" height="{height}" fill="{t["surface"]}"/>']

    # legend: two columns of swatch + name, in stage order
    for i, (name, light, dark) in enumerate(STAGES):
        lx = 0 + (i % 2) * 380 + 8
        ly = legend_y + (i // 2) * 22
        out.append(block(lx, ly - 9, 10, 10, light if mode == "light" else dark))
        out.append(text(lx + 16, ly, name, t["ink2"]))

    for s in range(0, max_s + 1, 2):
        out.append(f'<line x1="{x(s):.1f}" x2="{x(s):.1f}" y1="{rows_y - 8}" y2="{axis_y - 12}" '
                   f'stroke="{t["grid"]}" stroke-width="1"/>')
        out.append(text(x(s), axis_y + 4, f"{s} s", t["ink2"], 11, "middle"))
    out.append(f'<line x1="{left}" x2="{left + plot_w}" y1="{axis_y - 12}" y2="{axis_y - 12}" '
               f'stroke="{t["axis"]}" stroke-width="1"/>')

    for r, (label, parts) in enumerate(rows):
        y = rows_y + r * (bar_h + row_gap)
        out.append(text(left - 12, y + bar_h / 2 + 4, label, t["ink"], 12, "end", 600))
        start = 0.0
        for i, seconds in enumerate(parts):
            x0, x1 = x(start), x(start + seconds)
            w = x1 - x0 - 2  # 2px surface gap after each block
            fill = STAGES[i][1] if mode == "light" else STAGES[i][2]
            out.append(block(x0, y, max(w, 1), bar_h, fill))
            value = f"{seconds:.1f} s"
            if w >= len(value) * 7 + 12:
                ink = t["on_fill"][i]
                out.append(text(x0 + 6, y + bar_h / 2 + 4, value, ink, 12, "start", 600))
            start += seconds
        total = data["queue_s"] + start  # the queue is too short to draw but counts
        out.append(text(x(start) + 6, y + bar_h / 2 + 4, f"{total:.1f} s", t["ink"], 12, "start",
                        600))
    out.append("</svg>")
    return "\n".join(out) + "\n"


def main():
    data = load()
    os.makedirs(OUT, exist_ok=True)
    for mode in THEMES:
        path = os.path.join(OUT, f"pipeline-latency-{mode}.svg")
        with open(path, "w") as f:
            f.write(svg(data, mode))
        print(f"wrote {os.path.relpath(path)}")
    print(f"sources: {data['sources']}, board store-to-send {data['queue_s'] * 1000:.0f} ms")
    print("| Stage | Keep-alive | Fresh connection |")
    print("|---|---|---|")
    queue = f"{data['queue_s']:.2f}s"
    print(f"| Board: reading stored to POST started | {queue} | {queue} |")
    for i, (name, _, _) in enumerate(STAGES):
        a, b = data["rows"][0][1][i], data["rows"][1][1][i]
        print(f"| {name} | {a:.2f}s | {b:.2f}s |")
    totals = [data["queue_s"] + sum(parts) for _, parts in data["rows"]]
    print(f"| **Total, to the dashboard** | **{totals[0]:.1f}s** | **{totals[1]:.1f}s** |")


if __name__ == "__main__":
    main()

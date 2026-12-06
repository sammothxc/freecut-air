#!/usr/bin/env python3
"""Convert an SVG into a Freecut Job (.fcj) file.

Every shape's outline is cut, whatever its fill or stroke. Curves are
flattened to straight segments, holes are cut before the outlines around
them, and paths are ordered to keep blade-up travel short.

The format is specified in docs/fcj-format.md.

    fcj-export.py design.svg -s 4 -p 6 --preview preview.svg
"""

from __future__ import annotations

import argparse
import hashlib
import json
import math
import re
import sys
from datetime import datetime, timezone
from pathlib import Path as FilePath

from svgelements import (SVG, Close, Image, Line, Move, Path, Shape, Text,
                         Point)

GENERATOR = "fcj-export 0.1"
STEPS_PER_INCH = 400
SVG_PX_PER_INCH = 96
MAX_X = 32000  # media feed, 80"
MAX_Y = 4800   # carriage, 12"
UNITS = {"in": 1.0, "mm": 1 / 25.4, "cm": 1 / 2.54}

Poly = list[tuple[int, int]]  # machine (X, Y) in steps


def length_to_steps(text: str) -> float:
    m = re.fullmatch(r"\s*(-?[\d.]+)\s*(in|mm|cm)?\s*", text)
    if not m:
        raise argparse.ArgumentTypeError(f"not a length: {text!r} (try 0.5in or 10mm)")
    return float(m.group(1)) * UNITS[m.group(2) or "in"] * STEPS_PER_INCH


# ---------------------------------------------------------------- SVG input

def flatten_segment(seg, tol_px: float) -> list[Point]:
    """Points after seg.start along seg, within tol_px of the true curve."""
    if isinstance(seg, (Line, Close)):
        return [seg.end]
    out: list[Point] = []

    def recurse(t0, p0, t1, p1, depth):
        tm = (t0 + t1) / 2
        pm = seg.point(tm)
        chord = math.hypot(p1.x - p0.x, p1.y - p0.y)
        if chord > 1e-12:
            dev = abs((p1.x - p0.x) * (p0.y - pm.y) - (p0.x - pm.x) * (p1.y - p0.y)) / chord
        else:
            dev = math.hypot(pm.x - p0.x, pm.y - p0.y)
        # A minimum depth stops S-curves whose midpoint lands on the chord from
        # being treated as straight.
        if depth < 18 and (depth < 3 or dev > tol_px):
            recurse(t0, p0, tm, pm, depth + 1)
            recurse(tm, pm, t1, p1, depth + 1)
        else:
            out.append(p1)

    recurse(0.0, seg.point(0.0), 1.0, seg.point(1.0), 0)
    return out


def read_svg(path: str, tol_px: float) -> tuple[list[list[Point]], list[str]]:
    """Return every subpath as a list of points in SVG px, plus warnings."""
    svg = SVG.parse(path, ppi=SVG_PX_PER_INCH, reify=True)
    polys: list[list[Point]] = []
    warnings: list[str] = []
    for el in svg.elements():
        if isinstance(el, Text):
            warnings.append("skipped text: convert text to paths first (Inkscape: Path > Object to Path)")
            continue
        if isinstance(el, Image):
            warnings.append("skipped an embedded image: only vector shapes can be cut")
            continue
        if not isinstance(el, Shape):
            continue
        if el.values.get("visibility") == "hidden":
            continue
        for sub in Path(el).as_subpaths():
            pts: list[Point] = []
            for seg in sub:
                if isinstance(seg, Move):
                    pts = [seg.end]
                elif pts:
                    pts.extend(flatten_segment(seg, tol_px))
            if len(pts) >= 2:
                polys.append(pts)
    return polys, sorted(set(warnings))


# ------------------------------------------------------------ path planning

def is_closed(p: Poly) -> bool:
    return len(p) > 2 and p[0] == p[-1]


def bbox(p: Poly) -> tuple[int, int, int, int]:
    xs, ys = [q[0] for q in p], [q[1] for q in p]
    return min(xs), min(ys), max(xs), max(ys)


def contains(outer: Poly, inner: Poly) -> bool:
    """Rough test: outer is closed and its bbox strictly surrounds inner's."""
    if not is_closed(outer):
        return False
    a, b = bbox(outer), bbox(inner)
    return a[0] <= b[0] and a[1] <= b[1] and a[2] >= b[2] and a[3] >= b[3] and a != b


def order_paths(polys: list[Poly]) -> list[Poly]:
    """Greedy nearest-neighbour, never cutting a shape before the holes in it.

    Closed paths may start at any vertex and open paths run either way, so
    each is entered at whichever end is nearest the blade.
    """
    remaining = list(range(len(polys)))
    blocked = {i: {j for j in remaining if j != i and contains(polys[i], polys[j])}
               for i in remaining}
    pos = (0, 0)
    out: list[Poly] = []
    while remaining:
        ready = [i for i in remaining if not (blocked[i] & set(remaining))]
        best = None
        for i in ready:
            p = polys[i]
            if is_closed(p):
                k = min(range(len(p) - 1), key=lambda k: math.dist(pos, p[k]))
                cand = p[k:-1] + p[:k + 1]
            else:
                cand = p if math.dist(pos, p[0]) <= math.dist(pos, p[-1]) else p[::-1]
            d = math.dist(pos, cand[0])
            if best is None or d < best[0]:
                best = (d, i, cand)
        _, i, cand = best
        out.append(cand)
        remaining.remove(i)
        pos = cand[-1]
    return out


def add_overcut(p: Poly, steps: float) -> Poly:
    """Carry on past the start of a closed path so the cut fully joins."""
    if steps <= 0 or not is_closed(p):
        return p
    out, left = list(p), steps
    for a, b in zip(p, p[1:]):
        d = math.dist(a, b)
        if d >= left:
            f = left / d
            out.append((round(a[0] + (b[0] - a[0]) * f), round(a[1] + (b[1] - a[1]) * f)))
            break
        out.append(b)
        left -= d
    return out


# ------------------------------------------------------------------ output

def build_body(polys: list[Poly], speed: int, pressure: int) -> str:
    lines = ["IN;", f"VS{speed};", f"FS{pressure};"]
    for p in polys:
        lines.append(f"PU{p[0][0]},{p[0][1]};")
        lines.extend(f"PD{x},{y};" for x, y in p[1:])
    lines.append("PU0,0;")
    return "\n".join(lines) + "\n"


def write_preview(path: str, polys: list[Poly], name: str) -> None:
    """Draw the job on the mat as you hold it to load it: leading edge at the top."""
    s = 1 / STEPS_PER_INCH  # steps -> inches

    def pt(q):  # machine (X, Y) -> preview (across from the mat's left edge, down the mat)
        return f"{(MAX_Y - q[1]) * s:.4f},{q[0] * s:.4f}"

    mat_h = max(12.0, max((x for p in polys for x, _ in p), default=0) * s + 0.5)
    cuts, travel, pos = [], [], (0, 0)
    for p in polys:
        travel.append(f"M{pt(pos)}L{pt(p[0])}")
        cuts.append("M" + "L".join(pt(q) for q in p))
        pos = p[-1]
    travel.append(f"M{pt(pos)}L{pt((0, 0))}")
    # 1 inch grid from the mat's left and leading edges, labelled in the margin
    rows = range(1, int(mat_h - 1e-9) + 1)
    grid = "".join(f"M{i},0V{mat_h:.3f}" for i in range(1, 12)) + "".join(f"M0,{i}H12" for i in rows)
    labels = "".join(f'<text x="{i}" y="-0.08">{i}</text>' for i in range(1, 12))
    labels += "".join(f'<text x="-0.13" y="{i + 0.05}">{i}</text>' for i in rows)
    FilePath(path).write_text(
        f'<svg xmlns="http://www.w3.org/2000/svg" width="{12*40}" height="{mat_h*40:.0f}" '
        f'viewBox="-0.25 -0.25 12.5 {mat_h+0.5:.3f}">\n'
        f'<title>{name}: leading edge at top, blue dot = carriage home</title>\n'
        f'<rect x="0" y="0" width="12" height="{mat_h:.3f}" fill="#f4f6f8" stroke="#99a" stroke-width="0.02"/>\n'
        f'<path d="{grid}" fill="none" stroke="#dde1e8" stroke-width="0.01"/>\n'
        f'<g font-family="sans-serif" font-size="0.14" fill="#889" text-anchor="middle">{labels}</g>\n'
        f'<path d="{"".join(travel)}" fill="none" stroke="#c8ccd4" stroke-width="0.015" stroke-dasharray="0.08 0.06"/>\n'
        f'<path d="{"".join(cuts)}" fill="none" stroke="#d0342c" stroke-width="0.025" stroke-linejoin="round"/>\n'
        f'<circle cx="{pt((0, 0)).split(",")[0]}" cy="0" r="0.08" fill="#2a6fdb"/>\n</svg>\n')


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("svg")
    ap.add_argument("-o", "--output", help="output .fcj (default: next to the SVG)")
    ap.add_argument("-s", "--speed", type=int, default=4, choices=range(1, 10), metavar="1-9",
                    help="cutting speed level, 1 = slowest (default 4)")
    ap.add_argument("-p", "--pressure", type=int, default=5, choices=range(1, 11), metavar="1-10",
                    help="blade pressure level, 1 = lightest (default 5)")
    ap.add_argument("--name", help="job name shown in the web UI (default: file name)")
    ap.add_argument("--scale", type=float, default=1.0, help="multiply the design size (default 1)")
    ap.add_argument("--offset", type=length_to_steps, default=length_to_steps("0.5in"),
                    help="gap from the origin to the design, on both axes (default 0.5in)")
    ap.add_argument("--keep-position", action="store_true",
                    help="place the design where it sits on the SVG page instead of at --offset")
    ap.add_argument("--overcut", type=length_to_steps, default=0.0,
                    help="extra cut past the start of closed shapes, e.g. 0.5mm (default 0)")
    ap.add_argument("--tolerance", type=float, default=0.5,
                    help="max curve flattening error in steps (default 0.5, about 0.03mm)")
    ap.add_argument("--preview", help="also write an SVG showing the job on a 12in mat")
    args = ap.parse_args()

    px_to_steps = STEPS_PER_INCH / SVG_PX_PER_INCH * args.scale
    raw, warnings = read_svg(args.svg, args.tolerance / px_to_steps)
    for w in warnings:
        print(f"warning: {w}", file=sys.stderr)
    if not raw:
        print("error: no cuttable shapes found", file=sys.stderr)
        return 1

    # SVG y feeds into the machine (machine X). SVG x runs across the carriage, but
    # machine Y is 0 at the carriage's home on the right (seen from the front) and
    # grows to the left, so it's flipped: Y = MAX_Y - (x from the mat's left edge).
    if args.keep_position:
        dx = dy = 0.0
    else:
        dx = args.offset - min(p.y for poly in raw for p in poly) * px_to_steps
        dy = args.offset - min(p.x for poly in raw for p in poly) * px_to_steps
    polys: list[Poly] = []
    for poly in raw:
        pts: Poly = []
        for p in poly:
            q = (round(p.y * px_to_steps + dx), MAX_Y - round(p.x * px_to_steps + dy))
            if not pts or pts[-1] != q:
                pts.append(q)
        if len(pts) >= 2:
            polys.append(pts)

    polys = [add_overcut(p, args.overcut) for p in order_paths(polys)]
    xs = [x for p in polys for x, _ in p]
    ys = [y for p in polys for _, y in p]
    bounds = [min(xs), min(ys), max(xs), max(ys)]
    if bounds[0] < 0 or bounds[1] < 0 or bounds[2] > MAX_X or bounds[3] > MAX_Y:
        print(f"error: design runs outside the cutting area: steps {bounds}, limits "
              f"X 0-{MAX_X} (feed), Y 0-{MAX_Y} (carriage, 12in). "
              f"Try --scale or a smaller --offset.", file=sys.stderr)
        return 1

    body = build_body(polys, args.speed, args.pressure)
    body_bytes = body.encode()
    cut_steps = sum(math.dist(a, b) for p in polys for a, b in zip(p, p[1:]))
    name = args.name or FilePath(args.svg).stem
    header = {
        "name": name,
        "speed": args.speed,
        "pressure": args.pressure,
        "bounds": bounds,
        "cut_steps": round(cut_steps),
        "body_bytes": len(body_bytes),
        "body_sha256": hashlib.sha256(body_bytes).hexdigest(),
        "created": datetime.now(timezone.utc).isoformat(timespec="seconds"),
        "generator": GENERATOR,
        "source": FilePath(args.svg).name,
    }
    # ';' only ever appears inside JSON strings, so escaping it everywhere is safe.
    header_line = "FCJ1 " + json.dumps(header, ensure_ascii=False, separators=(",", ":")).replace(";", "\\u003b") + ";\n"

    out = args.output or str(FilePath(args.svg).with_suffix(".fcj"))
    with open(out, "wb") as f:
        f.write(header_line.encode() + body_bytes)
    if args.preview:
        write_preview(args.preview, polys, name)

    w_in = (bounds[3] - bounds[1]) / STEPS_PER_INCH
    h_in = (bounds[2] - bounds[0]) / STEPS_PER_INCH
    print(f"wrote {out}")
    print(f"  size      {w_in:.2f} x {h_in:.2f} in ({w_in*25.4:.0f} x {h_in*25.4:.0f} mm), across x along the mat")
    print(f"  position  {(MAX_Y - bounds[3])/STEPS_PER_INCH:.2f} in from the left edge, "
          f"{bounds[0]/STEPS_PER_INCH:.2f} in from the leading edge")
    print(f"  paths     {len(polys)}, cut length {cut_steps/STEPS_PER_INCH:.1f} in")
    print(f"  speed {args.speed}, pressure {args.pressure}; body {len(body_bytes)} bytes "
          f"(~{len(body_bytes)*10/9600:.0f} s at 9600 baud)")
    if args.preview:
        print(f"  preview   {args.preview}")
    return 0


if __name__ == "__main__":
    sys.exit(main())

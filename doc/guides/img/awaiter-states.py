#!/usr/bin/env python3
"""Generates awaiter-states.svg, the awaiter state machine diagram used in
../custom-awaitables.md.  Run it from this directory:

    python3 awaiter-states.py > awaiter-states.svg

Nodes sit on a fixed grid (columns A-D, rows 0-5) that mirrors the original
ASCII drawing; edges are explicit orthogonal polylines, with a small "hop"
wherever two unrelated edges cross.  An edge with arrow=False ends on
another edge's line (a visual merge) rather than on a node.
"""

# --- grid ------------------------------------------------------------------
COL = {"A": 110, "B": 300, "C": 560, "D": 840}
ROW = {0: 50, 1: 140, 2: 240, 3: 340, 4: 440, 5: 540}
H = 36  # node height

# name: (column, row, width, kind)
NODES = {
    "Initial":          ("B", 1,  72, "normal"),
    "NotReady":         ("B", 2,  92, "normal"),
    "Running":          ("B", 3,  80, "normal"),
    "Ready":            ("B", 4,  70, "normal"),
    "Done":             ("B", 5,  70, "done"),
    "Cancelled":        ("A", 2, 100, "cancelled"),
    "InitialCxlPend":   ("C", 1, 132, "normal"),
    "CancelPending":    ("C", 2, 126, "normal"),
    "Cancelling":       ("C", 3,  96, "normal"),
    "ReadyAfterCancel": ("C", 4, 146, "normal"),
    "ReadyImmediately": ("D", 0, 150, "normal"),
}


def c(n):
    col, row, w, _ = NODES[n]
    return COL[col], ROW[row], w


def L(n, dy=0):
    x, y, w = c(n); return (x - w / 2, y + dy)


def R(n, dy=0):
    x, y, w = c(n); return (x + w / 2, y + dy)


def T(n, dx=0):
    x, y, _ = c(n); return (x + dx, y - H / 2)


def B(n, dx=0):
    x, y, _ = c(n); return (x + dx, y + H / 2)


BUS_L, BUS_T = 30, 12                        # bus lines feeding Cancelled
LANE_C, LANE_RI1, LANE_RI2 = 660, 872, 904   # vertical lanes on the right
R_LINE = 42                                  # y of the "R" line into ReadyImmediately


def edge(pts, label, at, anchor="middle", hops=(), arrow=True):
    return dict(pts=pts, label=label, at=at, anchor=anchor, hops=list(hops), arrow=arrow)


# --- edges -----------------------------------------------------------------
EDGES = [
    # Initial
    edge([L("Initial"), (125, ROW[1]), T("Cancelled", 15)], "EC", (195, ROW[1] - 6)),
    edge([R("Initial"), L("InitialCxlPend")], "!EC", (445, ROW[1] - 6)),
    edge([T("Initial", 15), (315, R_LINE), L("ReadyImmediately", R_LINE - ROW[0])],
         "R", (322, 92), "start"),
    edge([B("Initial"), T("NotReady")], "!R", (292, 196), "end"),
    # NotReady
    edge([L("NotReady"), R("Cancelled")], "EC", (210, ROW[2] - 6)),
    edge([R("NotReady"), L("CancelPending")], "!EC", (420, ROW[2] - 6)),
    edge([T("NotReady", 30), (330, 190), (400, 190), (400, R_LINE)],
         "R", (407, 100), "start", hops=[(400, ROW[1])], arrow=False),
    edge([B("NotReady"), T("Running")], "suspend", (308, 296), "start"),
    # ReadyImmediately
    edge([T("ReadyImmediately"), (840, BUS_T), (95, BUS_T), T("Cancelled", -15)],
         "EC", (470, BUS_T - 3)),
    edge([B("ReadyImmediately", 32), (LANE_RI1, ROW[4] + 8), R("ReadyAfterCancel", 8)],
         "!EC", (LANE_RI1 - 6, 250), "end"),
    edge([B("ReadyImmediately", 64), (LANE_RI2, ROW[5]), R("Done")],
         "await_resume()", (740, ROW[5] - 6)),
    # InitialCxlPend
    edge([R("InitialCxlPend"), (LANE_C, ROW[1]), (LANE_C, ROW[4] - 8), R("ReadyAfterCancel", -8)],
         "R", (LANE_C + 6, 190), "start"),
    edge([B("InitialCxlPend"), T("CancelPending")], "!R", (552, 196), "end"),
    # CancelPending
    edge([R("CancelPending"), (LANE_C, ROW[2])], "R", (LANE_C + 6, ROW[2] + 16), "start",
         arrow=False),
    edge([B("CancelPending"), T("Cancelling")], "suspend", (568, 296), "start"),
    # Running
    edge([L("Running"), (BUS_L, ROW[3]), (BUS_L, ROW[2]), L("Cancelled")], "C", (140, ROW[3] - 6)),
    edge([R("Running"), L("Cancelling")], "!C", (425, ROW[3] - 6)),
    edge([B("Running"), T("Ready")], "resume", (308, 396), "start"),
    # Cancelling
    edge([B("Cancelling"), T("ReadyAfterCancel")], "resume", (568, 396), "start"),
    # ReadyAfterCancel
    edge([L("ReadyAfterCancel"), R("Ready")], "MR", (410, ROW[4] - 6)),
    edge([B("ReadyAfterCancel"), (560, 500), (BUS_L, 500), (BUS_L, ROW[2])],
         "!MR", (450, 500 - 6), hops=[(300, 500)], arrow=False),
    # Ready
    edge([B("Ready"), T("Done")], "await_resume()", (308, 482), "start"),
]

FILL = {"normal": "#f2f2f2", "done": "#d8ecd8", "cancelled": "#f3d9d9"}
HOP = 6


def path_d(pts, hops):
    """Orthogonal polyline through pts; semicircular hops at the given points."""
    out = ["M%g %g" % pts[0]]
    for (x0, y0), (x1, y1) in zip(pts, pts[1:]):
        seg_hops = [h for h in hops
                    if (y0 == y1 == h[1] and min(x0, x1) < h[0] < max(x0, x1))
                    or (x0 == x1 == h[0] and min(y0, y1) < h[1] < max(y0, y1))]
        if y0 == y1:  # horizontal
            d = 1 if x1 > x0 else -1
            for hx, hy in sorted(seg_hops, key=lambda h: d * h[0]):
                out.append("L%g %g" % (hx - d * HOP, hy))
                out.append("A%d %d 0 0 %d %g %g" % (HOP, HOP, 1 if d > 0 else 0, hx + d * HOP, hy))
        else:        # vertical
            d = 1 if y1 > y0 else -1
            for hx, hy in sorted(seg_hops, key=lambda h: d * h[1]):
                out.append("L%g %g" % (hx, hy - d * HOP))
                out.append("A%d %d 0 0 %d %g %g" % (HOP, HOP, 0 if d > 0 else 1, hx, hy + d * HOP))
        out.append("L%g %g" % (x1, y1))
    return " ".join(out)


def main():
    W, Hh = 940, 580
    o = []
    o.append('<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 %d %d" width="%d" height="%d" '
             'font-family="Helvetica Neue, Helvetica, Arial, sans-serif">' % (W, Hh, W, Hh))
    o.append('<defs><marker id="arrow" viewBox="0 0 10 10" refX="9" refY="5" markerWidth="8" '
             'markerHeight="8" orient="auto-start-reverse">'
             '<path d="M0 0 L10 5 L0 10 z" fill="#8a8a8a"/></marker></defs>')
    o.append('<g transform="translate(0,6)">')
    # edges first so nodes paint over their ends
    o.append('<g fill="none" stroke="#8a8a8a" stroke-width="1.4">')
    for e in EDGES:
        marker = ' marker-end="url(#arrow)"' if e["arrow"] else ''
        o.append('<path d="%s"%s/>' % (path_d(e["pts"], e["hops"]), marker))
    o.append('</g>')
    # labels
    o.append('<g font-size="11" fill="#00897b">')
    for e in EDGES:
        lx, ly = e["at"]
        o.append('<text x="%g" y="%g" text-anchor="%s">%s</text>' % (lx, ly, e["anchor"], e["label"]))
    o.append('</g>')
    # nodes
    o.append('<g font-size="13" fill="#202020" text-anchor="middle" stroke-width="1.2">')
    for n, (col, row, w, kind) in NODES.items():
        x, y = COL[col], ROW[row]
        o.append('<rect x="%g" y="%g" width="%g" height="%g" rx="6" fill="%s" stroke="#606060"/>'
                 % (x - w / 2, y - H / 2, w, H, FILL[kind]))
        if kind != "normal":   # terminal state: double border
            o.append('<rect x="%g" y="%g" width="%g" height="%g" rx="4" fill="none" stroke="#606060"/>'
                     % (x - w / 2 + 3, y - H / 2 + 3, w - 6, H - 6))
        o.append('<text x="%g" y="%g" stroke="none">%s</text>' % (x, y + 4.5, n))
    o.append('</g></g></svg>')
    print("\n".join(o))


if __name__ == "__main__":
    main()

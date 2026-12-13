#!/usr/bin/env python3
"""Summarize the VRSTAT lines from `uvmc2.py log`.

The player writes one line a second while a cutoff is playing:

    VRSTAT cut=16 scene=25 strokes=301 ms_avg=28 ms_max=31 frames=36

Feed it the log (other lines are ignored):

    python3 third_party/uvmc2-sdk/tools/uvmc2.py log | python3 tools/replay/log_stats.py

It prints one row per cutoff (seconds, mean ms_avg, worst ms_max, refresh Hz)
and the five slowest scenes for each cutoff by mean ms_avg.  A scene can recur
over several race loops; its seconds are averaged.
"""
import re
import sys

LINE_RE = re.compile(
    r"^\s*VRSTAT\s+cut=(\d+)\s+scene=(\d+)\s+strokes=(\d+)\s+"
    r"ms_avg=(\d+)\s+ms_max=(\d+)\s+frames=(\d+)\s*$"
)


def parse(lines):
    """Return {cutoff: [(scene, ms_avg, ms_max), ...]} in input order."""
    rows = {}
    for line in lines:
        m = LINE_RE.match(line.rstrip("\r\n"))
        if not m:
            continue
        cut, scene, _strokes, ms_avg, ms_max, _frames = (int(g) for g in m.groups())
        rows.setdefault(cut, []).append((scene, ms_avg, ms_max))
    return rows


def table(rows):
    """Render the per-cutoff table and the slowest-scene lists."""
    out = ["cutoff  seconds  ms_avg  ms_max  refresh_hz"]
    for cut in sorted(rows):
        r = rows[cut]
        n = len(r)
        mean = sum(ms_avg for _, ms_avg, _ in r) / n
        worst = max(ms_max for _, _, ms_max in r)
        hz = 1000.0 / mean if mean else 0.0
        out.append(f"{cut:<7} {n:<8} {mean:<7.2f} {worst:<7} {hz:.1f}")

    out.append("")
    out.append("slowest scenes by mean ms_avg")
    for cut in sorted(rows):
        per_scene = {}
        for scene, ms_avg, _ in rows[cut]:
            per_scene.setdefault(scene, []).append(ms_avg)
        slowest = sorted(
            per_scene.items(),
            key=lambda kv: (-sum(kv[1]) / len(kv[1]), kv[0]),
        )[:5]
        out.append(f"cutoff {cut}:")
        for scene, values in slowest:
            out.append(f"  scene {scene:<3} {sum(values) / len(values):.2f} ms ({len(values)} s)")
    return "\n".join(out)


SAMPLE = [
    "VRSTAT cut=16 scene=25 strokes=301 ms_avg=28 ms_max=31 frames=36",
    "uvmc2: the game's text (Ctrl-C to stop)",
    "VRSTAT cut=16 scene=26 strokes=298 ms_avg=30 ms_max=35 frames=33",
    "VRSTAT cut=16 scene=25 strokes=301 ms_avg=26 ms_max=29 frames=38",
    "VRSTAT cut=64 scene=40 strokes=150 ms_avg=12 ms_max=15 frames=83",
    "VRSTAT cut=64 scene=41 strokes=160 ms_avg=14 ms_max=20 frames=71",
    "VRSTAT cut=16 scene=27 strokes=310 ms_avg=32 ms_max=40 frames=31",
    "VRSTAT cut=4 scene=25 strokes=600 ms_avg=40 ms_max=45 frames=25",
]


def selftest():
    """Check the parser and the rendered table on SAMPLE, then print selftest ok."""
    rows = parse(SAMPLE)
    assert sorted(rows) == [4, 16, 64]
    assert rows[16] == [(25, 28, 31), (26, 30, 35), (25, 26, 29), (27, 32, 40)]
    assert rows[64] == [(40, 12, 15), (41, 14, 20)]
    assert rows[4] == [(25, 40, 45)]

    text = table(rows)
    assert "cutoff  seconds  ms_avg  ms_max  refresh_hz" in text
    assert "16      4        29.00   40      34.5" in text
    assert "64      2        13.00   20      76.9" in text
    assert "4       1        40.00   45      25.0" in text

    start16, start64 = text.index("cutoff 16:"), text.index("cutoff 64:")
    sixteen = text[start16:start64]
    assert "scene 27  32.00 ms" in sixteen
    assert "scene 26  30.00 ms" in sixteen
    assert "scene 25  27.00 ms" in sixteen
    assert sixteen.index("scene 27") < sixteen.index("scene 26") < sixteen.index("scene 25")
    assert "scene 41  14.00 ms" in text[start64:]
    assert "scene 40  12.00 ms" in text[start64:]

    # Leading spaces and CRLF are accepted; a non-VRSTAT line is ignored.
    assert parse(["  VRSTAT cut=16 scene=25 strokes=301 ms_avg=28 ms_max=31 frames=36\r"]) == {
        16: [(25, 28, 31)]
    }
    print(text)
    print("selftest ok")


def main(argv):
    if "--selftest" in argv[1:]:
        selftest()
        return 0
    rows = parse(sys.stdin)
    if not rows:
        print("no VRSTAT lines")
        return 0
    print(table(rows))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))

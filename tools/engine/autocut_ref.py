#!/usr/bin/env python3
"""Reference model of the task-107 auto-cut rule (integer only).

Prints one line per scenario, `NAME: c c c ...` (the cut after every step),
then a summary line per scenario.  tools/engine/autocut_test.c must print the
same scenario lines; the gate compares them with this file's output.
"""
LADDER = [0, 2, 4, 6, 8, 12, 16, 24, 32, 48, 64]
HI, LO, TARGET, FAR = 21000, 19000, 20000, 16000
BEAT = 66667


def old_up(c, cost):
    step = c // 4
    if cost > TARGET:
        p = (c * (cost - TARGET) * 5) // (2 * TARGET)
        q = (16 * (cost - TARGET) * 5) // (2 * TARGET)
        step = max(step, p, q)
    step = max(step, 2)
    return min(64, c + step)


class Rule:
    def __init__(self, cut=16):
        self.cut, self.low, self.need, self.since_down = cut, 0, 8, 255

    def _up(self, cost):
        c = old_up(self.cut, cost)
        self.cut = next(r for r in LADDER if r >= c)
        if self.since_down <= 4:
            self.need = min(64, self.need * 2)
        self.low = 0
        self.since_down = 255

    def picture(self, cost, on_beat, conv_us, beat_us):
        if self.since_down < 255:
            self.since_down += 1
        if self.since_down == 16:
            self.need = 8
        if cost > HI:
            self._up(cost)
        elif cost < LO and (on_beat or conv_us <= (3 * beat_us) // 4):
            self.low += 3 if cost < FAR else 1
            if self.low >= self.need and self.cut > 0:
                self.cut = max(r for r in LADDER if r < self.cut)
                self.low = 0
                self.since_down = 0
        else:
            self.low = 0
        return self.cut

    def missed(self, elapsed_us, beat_us):
        if elapsed_us >= beat_us:
            self._up(0)
        return self.cut


# Cost model: mean strokes per scene at cuts 0/4/16/64 (docs/research/
# engine-vector.md), times 4, scaled so that cut 8 costs `at8`.
PTS = [(0, 1848), (4, 1604), (16, 1240), (64, 704)]


def strokes4(c):
    for (a, sa), (b, sb) in zip(PTS, PTS[1:]):
        if a <= c <= b:
            return sa + ((sb - sa) * (c - a)) // (b - a)
    raise ValueError(c)


def cost_at(c, at8):
    return (at8 * strokes4(c)) // strokes4(8)


def tri(i, period, amp):
    """Integer triangle wave, -amp..amp."""
    h = period // 2
    k = i % period
    return (amp * (2 * k - h)) // h if k < h else (amp * (3 * h - 2 * k)) // h


def noise(i, span):
    return (i * 7919) % (2 * span + 1) - span


SCEN = [
    # name, start cut, steps, cost(i, cut), on_beat(i), conv_us(i)
    ("A", 16, 100, lambda i, c: 18500 if i % 2 == 0 else 21500, lambda i: 1, lambda i: 0),
    ("B", 64, 100, lambda i, c: 15000, lambda i: 1, lambda i: 0),
    ("C", 4, 4, lambda i, c: 30000, lambda i: 1, lambda i: 0),
    ("D", 16, 200, lambda i, c: cost_at(c, 20000), lambda i: 1, lambda i: 0),
    ("E", 16, 300, lambda i, c: cost_at(c, 19500) + noise(i, 400), lambda i: 1, lambda i: 0),
    ("F", 16, 40, lambda i, c: 18000, lambda i: 1, lambda i: 0),
    ("G", 16, 600, lambda i, c: cost_at(c, 19000 + tri(i, 144, 3500) + noise(i, 1500)), lambda i: 1, lambda i: 0),
    # late pictures: cheap conversion lowers, slow conversion does not
    ("H", 64, 60, lambda i, c: 15000, lambda i: 0, lambda i: 15000 if i < 12 else 60000),
]


def main():
    out = []
    for name, start, n, costf, beatf, convf in SCEN:
        r = Rule(start)
        seq = [r.picture(costf(i, r.cut), beatf(i), convf(i), BEAT) for i in range(n)]
        print(name + ": " + " ".join(map(str, seq)))
        ch = sum(1 for a, b in zip([start] + seq, seq) if a != b)
        out.append(f"summary {name}: changes {ch} final {seq[-1]} min {min(seq)} max {max(seq)}")
    # I: missed beats.  20 with a conversion a whole beat old, then 20 young.
    r = Rule(16)
    seq = [r.missed(70000 if i < 20 else 20000, BEAT) for i in range(40)]
    print("I: " + " ".join(map(str, seq)))
    out.append(f"summary I: final {seq[-1]} at20 {seq[19]}")
    print("\n".join(out))


if __name__ == "__main__":
    main()

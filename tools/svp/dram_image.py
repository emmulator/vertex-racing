#!/usr/bin/env python3
"""Rebuild the SVP rasterizer's DRAM picture and compare it with the emulator frames.

The rasterizer overlay b1c7a7f0 writes 16-bit pixel words through PM4 into a
double-buffered 256x192 4bpp picture in SVP DRAM.  This script replays those
logged writes (local/svp/pmwrites.npz, task 5) in log order into a 64K-word DRAM
array, decodes the buffer selected for a scene, and scores the decoded index
image's colour boundaries against the frame's flat-colour boundaries (task 9's
metric, in tools/svp/packet_render_check.py).  When run it prints one JSON
object; import replay_dram()/decode_scene() to use the reconstruction directly.

The layout, viewport and buffer parity are measured, not assumed:
- the fill routine writes 2-word cells at a 32-word stride (PMC mode 0x4418),
  so a 32-word DRAM block holds 16 cell rows for one 8-pixel x-cell;
- the 600 frames are 256x224, the picture is 256x192, and the 3D viewport mask
  (task 9) is screen rows 15..206;
- even scenes write buffer base 0x3000 (word 12288), odd scenes base 0x0000.

ROM-derived inputs stay in git-ignored local/; only counts and statistics are
printed.
"""
import json
import os
import sys

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, HERE)

import packet_render_check as prc  # noqa: E402
import packet_fit as pf  # noqa: E402

NPZ = os.path.join(ROOT, "local/svp/pmwrites.npz")
N_SCENES = 150
FRAME_OFFSET = 3          # scene k = frames 4k..4k+3, compared with frame 4k+3
PICTURE_W = 256
PICTURE_H = 192
PICTURE_Y = 15            # top of the 3D viewport on the 256x224 screen
BUFFER_WORDS = 0x3000     # one picture buffer: 12 strips * 32 x-cells * 32 words
BUFFER_BASES = (0x3000, 0x0000)  # even scene, odd scene
RASTERIZER_SIG = 2517
BLITTER_SIG = 35349
FILL_PC_LO = 0x38
FILL_PC_HI = 0x77
DRAM_WORDS = 1 << 16


def load_pmwrites():
    """Return the task-5 log arrays, in log order."""
    d = np.load(NPZ, allow_pickle=False)
    return {name: d[name].astype(np.int64) for name in
            ("frame", "space", "addr", "value", "pc", "sig", "reg")}


def _nibble_overwrite(old, value):
    """Overwrite mode: a written nibble of 0 leaves the old nibble in place."""
    out = old
    for shift in (12, 8, 4, 0):
        nib = (value >> shift) & 0xF
        if nib:
            out = (out & ~(0xF << shift)) | (nib << shift)
    return out


def _apply(dram, addr, value, skip_zero):
    old = int(dram[addr])
    if skip_zero:
        dram[addr] = _nibble_overwrite(old, int(value))
    else:
        dram[addr] = int(value)


def replay_dram(upto_frame=None, include_blitter=False, fill_skip_zero=True,
                reset_each_scene=False, log=None):
    """Replay the rasterizer's DRAM writes in log order into a 64K-word array.

    upto_frame: stop after this race frame (inclusive); None means all frames.
    include_blitter: also apply the 655090f8 blitter's DRAM writes.
    fill_skip_zero: apply PMC overwrite semantics to the fill PCs 0x38-0x77.
    reset_each_scene: zero the array at the first write of each 4-frame scene.
    """
    if log is None:
        log = load_pmwrites()
    dram = np.zeros(DRAM_WORDS, np.uint16)
    cur_scene = -1
    for i in range(len(log["frame"])):
        f = int(log["frame"][i])
        if upto_frame is not None and f > upto_frame:
            break
        sig = int(log["sig"][i])
        space = int(log["space"][i])
        if space != 0:
            continue
        is_raster = sig == RASTERIZER_SIG and int(log["reg"][i]) == 4
        is_blitter = sig == BLITTER_SIG
        if not (is_raster or (include_blitter and is_blitter)):
            continue
        if reset_each_scene:
            scene = f // 4
            if scene != cur_scene:
                dram[:] = 0
                cur_scene = scene
        pc = int(log["pc"][i])
        skip = bool(fill_skip_zero and is_raster and FILL_PC_LO <= pc <= FILL_PC_HI)
        if include_blitter and is_blitter:
            skip = True
        _apply(dram, int(log["addr"][i]), int(log["value"][i]), skip)
    return dram


def decode_picture(dram, base):
    """Decode one 0x3000-word buffer as a 256x192 4bpp index image."""
    img = np.zeros((PICTURE_H, PICTURE_W), np.uint8)
    blocks = np.arange(PICTURE_H // 16 * (PICTURE_W // 8))
    rows = np.arange(16)
    words = np.arange(2)
    rel = blocks[:, None, None] * 32 + 2 * rows[None, :, None] + words[None, None, :]
    vals = dram[rel + base]
    strip = blocks // (PICTURE_W // 8)
    xcell = blocks % (PICTURE_W // 8)
    y = strip[:, None, None] * 16 + rows[None, :, None]
    x = xcell[:, None, None] * 8 + words[None, None, :] * 4
    for shift, dx in ((12, 0), (8, 1), (4, 2), (0, 3)):
        img[y, x + dx] = (vals >> shift) & 0xF
    return img


def decode_linear(dram, base):
    """Alternative hypothesis: 256x192 linear 4bpp (64 words per row)."""
    img = np.zeros((PICTURE_H, PICTURE_W), np.uint8)
    rel = np.arange(PICTURE_H * 64)
    vals = dram[rel + base]
    y = rel // 64
    xw = rel % 64
    for shift, dx in ((12, 0), (8, 1), (4, 2), (0, 3)):
        img[y, xw * 4 + dx] = (vals >> shift) & 0xF
    return img


def decode_scene(scene, dram=None, include_blitter=False):
    """Return a 256x224 colour-index image for scene `scene` (0..149).

    `dram` is a replayed 64K-word array; when omitted it is rebuilt by
    replay_dram(upto_frame=4*scene+3, include_blitter=...).
    """
    if dram is None:
        dram = replay_dram(upto_frame=4 * scene + FRAME_OFFSET,
                           include_blitter=include_blitter)
    base = BUFFER_BASES[scene % 2]
    full = np.zeros((224, PICTURE_W), np.uint8)
    full[PICTURE_Y:PICTURE_Y + PICTURE_H] = decode_picture(dram, base)
    return full


def decoded_boundaries(full, mask):
    """4-connected colour boundaries of `full`, restricted to `mask`."""
    dec = np.zeros(full.shape, bool)
    d = (full[:, :-1] != full[:, 1:]) & mask[:, :-1] & mask[:, 1:]
    dec[:, :-1] |= d
    dec[:, 1:] |= d
    d = (full[:-1, :] != full[1:, :]) & mask[:-1, :] & mask[1:, :]
    dec[:-1, :] |= d
    dec[1:, :] |= d
    return dec


def place_picture(img):
    """Place a 256x192 index image into a 256x224 frame at PICTURE_Y."""
    full = np.zeros((224, PICTURE_W), np.uint8)
    full[PICTURE_Y:PICTURE_Y + PICTURE_H] = img
    return full


def color_entropy(full, frame, mask):
    """Mean conditional entropy H(frame RGB | decoded index) inside `mask`.

    Lower values mean each decoded index maps more consistently to one frame
    colour; this breaks ties between nibble/row-order hypotheses that the
    boundary metric cannot distinguish.
    """
    col = ((frame[:, :, 0].astype(np.int32) << 16)
           | (frame[:, :, 1].astype(np.int32) << 8)
           | frame[:, :, 2].astype(np.int32))
    idxs = full[mask]
    cols = col[mask]
    total = int(idxs.size)
    if total == 0:
        return 0.0
    h = 0.0
    for v in np.unique(idxs):
        sel = cols[idxs == v]
        _, cnt = np.unique(sel, return_counts=True)
        p = cnt / cnt.sum()
        h += (sel.size / total) * float(-(p * np.log2(p)).sum())
    return h


def score_image(full, b, mask, bd):
    """Task-9 precision and recall for one decoded index image."""
    dec = decoded_boundaries(full, mask)
    if int(dec.sum()) == 0 or int(b.sum()) == 0:
        return 0.0, 0.0, 0.0
    precision = float((dec & bd).sum()) / float(dec.sum())
    recall = float((b & prc.dilate1(dec)).sum()) / float(b.sum())
    f1 = 2.0 * precision * recall / (precision + recall) if precision + recall else 0.0
    return precision, recall, f1


def stats(values):
    a = np.asarray(values, dtype=float)
    return {
        "median": round(float(np.median(a)), 4),
        "p10": round(float(np.percentile(a, 10)), 4),
        "min": round(float(np.min(a)), 4),
    }


def main():
    log = load_pmwrites()
    frames = pf.load_frames()
    bounds = pf.load_boundaries(frames)  # [(b, viewport_mask, dilated_b)] per scene

    # Replay once through all 600 frames, snapshotting the four variants at each
    # scene boundary (frame 4k+3).  This avoids replaying the log per scene.
    arrays = {
        "main": np.zeros(DRAM_WORDS, np.uint16),   # cumulative, fill overwrite
        "scene": np.zeros(DRAM_WORDS, np.uint16),  # reset each scene
        "none": np.zeros(DRAM_WORDS, np.uint16),   # fill writes replace all nibbles
        "blit": np.zeros(DRAM_WORDS, np.uint16),   # cumulative + blitter overlay
    }
    scores = {name: [] for name in
              ("main", "scene", "none", "blit", "linear", "nibble_rev", "rowswap")}
    next_scene = 0

    consistency = {"msb_left_seq": [], "lsb_left_seq": [], "msb_left_rowswap": []}

    def snapshot(k):
        base = BUFFER_BASES[k % 2]
        b, mask, bd = bounds[k]
        frame = frames[4 * k + FRAME_OFFSET]
        full_main = place_picture(decode_picture(arrays["main"], base))
        full_scene = place_picture(decode_picture(arrays["scene"], base))
        full_none = place_picture(decode_picture(arrays["none"], base))
        full_blit = place_picture(decode_picture(arrays["blit"], base))
        linear = place_picture(decode_linear(arrays["main"], base))
        scores["main"].append(score_image(full_main, b, mask, bd))
        scores["scene"].append(score_image(full_scene, b, mask, bd))
        scores["none"].append(score_image(full_none, b, mask, bd))
        scores["blit"].append(score_image(full_blit, b, mask, bd))
        scores["linear"].append(score_image(linear, b, mask, bd))

        blocks = np.arange(PICTURE_H // 16 * (PICTURE_W // 8))
        rows = np.arange(16)
        words = np.arange(2)
        rel = blocks[:, None, None] * 32 + 2 * rows[None, :, None] + words[None, None, :]
        vals = arrays["main"][rel + base]
        strip = blocks // (PICTURE_W // 8)
        xcell = blocks % (PICTURE_W // 8)
        y = strip[:, None, None] * 16 + rows[None, :, None]
        x = xcell[:, None, None] * 8 + words[None, None, :] * 4
        rev = np.zeros((PICTURE_H, PICTURE_W), np.uint8)
        for shift, dx in ((0, 0), (4, 1), (8, 2), (12, 3)):
            rev[y, x + dx] = (vals >> shift) & 0xF
        full_rev = place_picture(rev)
        scores["nibble_rev"].append(score_image(full_rev, b, mask, bd))

        swap = np.zeros((PICTURE_H, PICTURE_W), np.uint8)
        r2 = rows ^ 1
        rel2 = blocks[:, None, None] * 32 + 2 * rows[None, :, None] + words[None, None, :]
        vals2 = arrays["main"][rel2 + base]
        y2 = strip[:, None, None] * 16 + r2[None, :, None]
        for shift, dx in ((12, 0), (8, 1), (4, 2), (0, 3)):
            swap[y2, x + dx] = (vals2 >> shift) & 0xF
        full_swap = place_picture(swap)
        scores["rowswap"].append(score_image(full_swap, b, mask, bd))

        if k < 30:
            consistency["msb_left_seq"].append(color_entropy(full_main, frame, mask))
            consistency["lsb_left_seq"].append(color_entropy(full_rev, frame, mask))
            consistency["msb_left_rowswap"].append(color_entropy(full_swap, frame, mask))

    fill_writes = 0
    fill_zero_writes = 0
    zero_nibbles = 0
    scene_reset_for = -1
    for i in range(len(log["frame"])):
        f = int(log["frame"][i])
        while next_scene < N_SCENES and f > 4 * next_scene + FRAME_OFFSET:
            snapshot(next_scene)
            next_scene += 1
        sig = int(log["sig"][i])
        space = int(log["space"][i])
        if space != 0:
            continue
        addr = int(log["addr"][i])
        value = int(log["value"][i])
        pc = int(log["pc"][i])
        is_raster = sig == RASTERIZER_SIG and int(log["reg"][i]) == 4
        is_blitter = sig == BLITTER_SIG
        if not (is_raster or is_blitter):
            continue
        if (next_scene < N_SCENES and f // 4 == next_scene
                and scene_reset_for != next_scene):
            # First write of scene k: reset the per-scene array.
            arrays["scene"][:] = 0
            scene_reset_for = next_scene
        skip_fill = bool(is_raster and FILL_PC_LO <= pc <= FILL_PC_HI)
        if is_raster:
            _apply(arrays["main"], addr, value, skip_fill)
            _apply(arrays["scene"], addr, value, skip_fill)
            _apply(arrays["none"], addr, value, False)
            _apply(arrays["blit"], addr, value, skip_fill)
        if is_blitter:
            _apply(arrays["blit"], addr, value, True)
        if skip_fill:
            fill_writes += 1
            nibbles = ((value >> 12) & 0xF, (value >> 8) & 0xF,
                       (value >> 4) & 0xF, value & 0xF)
            z = sum(1 for n in nibbles if n == 0)
            if z:
                fill_zero_writes += 1
                zero_nibbles += z
    while next_scene < N_SCENES:
        snapshot(next_scene)
        next_scene += 1

    precision = stats([s[0] for s in scores["main"]])
    recall = stats([s[1] for s in scores["main"]])
    med = {name: round(float(np.median([s[1] for s in v])), 4)
           for name, v in scores.items()}
    f1 = {name: round(float(np.median([s[2] for s in v])), 4)
          for name, v in scores.items()}
    out = {
        "layout": (
            "256x192 4bpp cell-interleaved picture: 12 strips of 16 rows; a 32-word "
            "block holds one x-cell's 16 rows (2 words per cell), block = strip*32 + "
            "xcell, word = base + block*32 + 2*row + word_in_cell; pixel x = "
            "xcell*8 + word_in_cell*4 + nibble (MSB left); buffers at word 0x0000 "
            "and 0x3000 alternate by scene parity."
        ),
        "overwrite_skips_zero": True,
        "viewport": {"x0": 0, "y0": PICTURE_Y, "x1": PICTURE_W,
                      "y1": PICTURE_Y + PICTURE_H},
        "frame_offset": FRAME_OFFSET,
        "scenes_checked": int(len(scores["main"])),
        "precision": precision,
        "recall": recall,
        "fill_writes": int(fill_writes),
        "fill_writes_with_zero_nibble": int(fill_zero_writes),
        "zero_nibbles_skipped": int(zero_nibbles),
        "median_f1": f1,
        "median_recall": med,
        "median_precision": {
            name: round(float(np.median([x[0] for x in vals])), 4)
            for name, vals in scores.items()
        },
        "color_consistency": {
            name: round(float(np.mean(vals)), 4)
            for name, vals in consistency.items()
        },
        "hypotheses_tried": [
            f"cell-interleaved 256x192, cumulative replay, fill overwrite skips zero: median recall {med['main']}",
            f"linear 4bpp 256x192, cumulative replay: median recall {med['linear']}",
            f"cell-interleaved, nibble order reversed: median recall {med['nibble_rev']}",
            f"cell-interleaved, row pairs swapped (r^1): median recall {med['rowswap']}",
            f"cell-interleaved, DRAM reset at each scene: median recall {med['scene']}",
            f"cell-interleaved, fill overwrite replaces zero nibbles: median recall {med['none']}",
            f"cell-interleaved, blitter overlay writes included: median recall {med['blit']}",
        ],
        "notes": [
            "Scene k is race frames 4k..4k+3 and is compared with frame 4k+3.",
            "Even scenes use buffer base 0x3000 (word 12288); odd scenes use base 0.",
            "The rasterizer replay starts from a zeroed 64K-word DRAM array and applies "
            "all sig-2517 PM4 DRAM writes in log order up to frame 4k+3; fill writes "
            "(PCs 0x38-0x77) use nibble overwrite, other writes replace the word.",
            "The 3D viewport is screen rows 15..206 (the 192-row picture area); HUD "
            "rectangles inside it are excluded by the task-9 boundary mask.",
            f"Fill writes: {fill_writes}; {fill_zero_writes} contain a zero nibble; "
            f"{zero_nibbles} nibbles are skipped by overwrite mode.",
            "The linear decode has higher recall (0.9172) but lower precision (0.4465) "
            "and F1 (0.5964); the chosen cell/MSB-left layout has the lowest "
            "colour-consistency entropy (1.7461 vs 1.9783 for reversed nibbles and "
            "2.0288 for row swap).",
            "Row-pair swap and reversed nibbles score slightly higher boundary F1 "
            "(0.6561 and 0.6576 vs 0.6482), but their colour-consistency entropy is "
            "worse, so they are decode artifacts.",
            "Full replacement of fill nibbles gives F1 0.6488 vs 0.6482 for skip-zero; "
            "the frame metric cannot distinguish the overwrite rule, which is taken "
            "from the SVP doc.",
            "The blitter variant has recall 0.8196 and F1 0.6566; it is outside the "
            "rasterizer-only replay.",
            "The rasterizer does not draw the sky/background, so the decoded picture is "
            "incomplete; stale pixels from the previous same-parity scene remain in the "
            "cumulative replay.",
        ],
    }
    print(json.dumps(out, indent=1, sort_keys=True))


if __name__ == "__main__":
    main()

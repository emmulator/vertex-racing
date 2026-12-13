#!/usr/bin/env python3
"""Play Virtua Racing from the user's ROM on the PC, as vectors.

The emulation lives in engine/build/host/libvrengine.so (build it with
`make -C engine host`).  This file is the front end: it opens a pygame-ce
window drawn at 3x the 256x224 picture and maps the keyboard or a gamepad to
the Vectrex controls.  Run it with `.venv/bin/python tools/engine/vr_play.py`
after `tools/engine/setup_play.sh`.

Headless tests replay a script of "frame BUTTONS" lines from the race start and
write the last frame as a PNG; see --headless below.
"""
import argparse
import ctypes
import json
import os
import sys

# The first four stick directions are the stick's gas, brake and steering; the
# button names B1..B4 are the Vectrex buttons 1..4 (see docs/engine-play.md).
MD_UP = 1
MD_DOWN = 2
MD_LEFT = 4
MD_RIGHT = 8
MD_B = 16
MD_C = 32
MD_A = 64
MD_START = 128

CUTOFFS = (0, 4, 16, 64)
START_CUTOFF = 2  # 16 px^2

# Gamepad left-stick thresholds (digital, build-time constants).  The game's
# controls are digital; the stick only chooses a direction.
STICK_THRESHOLD = 0.5
STICK_UP_AXIS = 1
STICK_X_AXIS = 0

WIDTH, HEIGHT = 256, 224
WINDOW = (WIDTH * 3, HEIGHT * 3)
STROKE_COLOR = (160, 255, 160)
HUD_COLOR = (235, 255, 235)
LABEL_COLOR = (110, 190, 110)
BANNER_COLOR = (200, 255, 200)

# 7-segment digits: a top, b upper right, c lower right, d bottom,
# e lower left, f upper left, g middle.  A digit box is 1 x 2 units.
SEGMENTS = {
    "a": ((0.0, 0.0), (1.0, 0.0)),
    "b": ((1.0, 0.0), (1.0, 1.0)),
    "c": ((1.0, 1.0), (1.0, 2.0)),
    "d": ((0.0, 2.0), (1.0, 2.0)),
    "e": ((0.0, 1.0), (0.0, 2.0)),
    "f": ((0.0, 0.0), (0.0, 1.0)),
    "g": ((0.0, 1.0), (1.0, 1.0)),
}
DIGIT_SEGMENTS = {
    "0": "abcdef", "1": "bc", "2": "abged", "3": "abgcd",
    "4": "fgbc", "5": "afgcd", "6": "afgecd", "7": "abc",
    "8": "abcdefg", "9": "abcdfg",
}


def repository_root():
    return os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))


def default_rom():
    return os.environ.get("ROM") or os.path.expanduser(
        "~/ROMs/genesis/Virtua Racing (USA).md")


def load_engine(path):
    lib = ctypes.CDLL(path)
    lib.vr_open.argtypes = [ctypes.c_char_p, ctypes.c_int]
    lib.vr_open.restype = ctypes.c_int
    lib.vr_autostart_step.restype = ctypes.c_int
    lib.vr_frame.argtypes = [ctypes.c_ubyte]
    lib.vr_strokes.argtypes = [ctypes.c_ubyte, ctypes.c_void_p, ctypes.c_uint32]
    lib.vr_strokes.restype = ctypes.c_uint32
    lib.vr_scene_count.restype = ctypes.c_uint32
    lib.vr_hud.argtypes = [ctypes.POINTER(ctypes.c_uint16),
                           ctypes.POINTER(ctypes.c_uint8),
                           ctypes.POINTER(ctypes.c_uint8),
                           ctypes.POINTER(ctypes.c_uint8)]
    lib.vr_set_skip.argtypes = [ctypes.c_int]
    lib.vr_save_state.argtypes = [ctypes.c_char_p]
    lib.vr_save_state.restype = ctypes.c_int
    lib.vr_load_state.argtypes = [ctypes.c_char_p]
    lib.vr_load_state.restype = ctypes.c_int
    lib.vr_close.restype = None
    return lib


class Engine:
    def __init__(self, path, rom, manual, skip, state=None):
        self.lib = load_engine(path)
        self.block = ctypes.create_string_buffer(65536)
        if self.lib.vr_open(rom.encode(), 1 if manual else 0) != 0:
            raise SystemExit("vr_play: cannot open ROM %s" % rom)
        self.state = state
        self.loaded = False
        self.boot_frames = 0
        self.manual = manual
        self.race_started = False
        if state and os.path.exists(state):
            self.loaded = self.lib.vr_load_state(state.encode()) == 0
        self.lib.vr_set_skip(1 if skip else 0)
        if self.loaded:
            self.race_started = True

    def autostart_step(self):
        if self.loaded:
            self.race_started = True
            return False
        running = self.lib.vr_autostart_step()
        if running:
            self.boot_frames += 1
        elif not self.race_started:
            self.race_started = True
            if self.state and self.lib.vr_save_state(self.state.encode()) != 0:
                print("vr_play: cannot write state %s" % self.state,
                      file=sys.stderr)
        return bool(running)

    def frame(self, pad):
        self.lib.vr_frame(pad)

    def strokes(self, cutoff):
        n = self.lib.vr_strokes(cutoff, self.block, len(self.block))
        return self.block.raw[:n]

    def scene_count(self):
        return int(self.lib.vr_scene_count())

    def hud(self):
        speed = ctypes.c_uint16()
        position = ctypes.c_uint8()
        time = ctypes.c_uint8()
        gear = ctypes.c_uint8()
        self.lib.vr_hud(ctypes.byref(speed), ctypes.byref(position),
                        ctypes.byref(time), ctypes.byref(gear))
        return (int(speed.value), int(position.value), int(time.value),
                int(gear.value))

    def close(self):
        self.lib.vr_close()


def stroke_count(block):
    if len(block) < 2:
        return 0
    return block[0] | (block[1] << 8)


def stroke_polylines(block):
    if len(block) < 2:
        return
    count = block[0] | (block[1] << 8)
    off = 2
    for _ in range(count):
        if off >= len(block):
            return
        n = block[off]
        off += 1
        pts = []
        for _ in range(n):
            if off + 1 >= len(block):
                return
            pts.append((block[off], block[off + 1]))
            off += 2
        if len(pts) >= 2:
            yield pts


def parse_script(path):
    """Return {frame: [tokens...]} from a "frame BUTTONS" script."""
    frames = {}
    if not path:
        return frames
    with open(path, "r", encoding="utf-8") as f:
        for line in f:
            line = line.split("#", 1)[0].strip()
            if not line:
                continue
            parts = line.split()
            try:
                frame = int(parts[0], 0)
            except ValueError:
                raise SystemExit("vr_play: bad script line: %r" % line)
            frames[frame] = parts[1:]
    return frames


def pad_from_tokens(tokens):
    pad = 0
    for token in tokens:
        t = token.upper()
        if t in ("UP", "GAS"):
            pad |= MD_B
        elif t in ("DOWN", "BRAKE"):
            pad |= MD_A
        elif t == "LEFT":
            pad |= MD_LEFT
        elif t == "RIGHT":
            pad |= MD_RIGHT
        elif t in ("B1", "BUTTON1"):
            pad |= MD_UP
        elif t in ("B2", "BUTTON2"):
            pad |= MD_DOWN
        elif t in ("B3", "BUTTON3", "VIEW"):
            pad |= MD_C
        elif t in ("B4", "BUTTON4"):
            pad |= MD_START
        elif t == "START":
            pad |= MD_START
        elif t == "A":
            pad |= MD_A
        elif t == "B":
            pad |= MD_B
        elif t == "C":
            pad |= MD_C
        else:
            raise SystemExit("vr_play: unknown script button %r" % token)
    return pad


def script_pulses(frames):
    """Assert each script line's buttons on its frame and the next one.

    The game's shift latch needs two consecutive controller reads, so a
    one-emulated-frame script pulse would be lost; a real thumb press lasts
    many frames.  Gas/steering tokens that repeat every line are unaffected.
    """
    pulse = {}
    for frame, tokens in frames.items():
        for f in (frame, frame + 1):
            pulse.setdefault(f, []).extend(tokens)
    return pulse


def segment_digit(surface, d, x, y, h, color, width):
    """Draw one 7-segment digit with its top-left at (x, y), height h."""
    w = h * 0.55
    for name in DIGIT_SEGMENTS[d]:
        (ax, ay), (bx, by) = SEGMENTS[name]
        pygame.draw.line(surface, color,
                         (x + ax * w, y + ay * h * 0.5),
                         (x + bx * w, y + by * h * 0.5), width)


_FONT_CACHE = {}


def get_font(size):
    if size not in _FONT_CACHE:
        _FONT_CACHE[size] = pygame.font.Font(None, size)
    return _FONT_CACHE[size]


def draw_hud(surface, font, hud, cutoff, manual, scale, margin):
    speed, position, time, gear = hud
    h = max(14, int(round(18 * scale)))
    line = max(2, int(round(scale)))
    small = max(12, int(round(8 * scale)))
    label = get_font(small)

    def digits(value, x, y, color=HUD_COLOR):
        s = "%d" % value
        adv = h * 0.85
        for i, ch in enumerate(s):
            segment_digit(surface, ch, x + i * adv, y, h, color, line)
        return x + len(s) * adv

    # position out of 16, top left
    digits(position, margin, margin)
    pos_label = label.render("/16 POS", True, LABEL_COLOR)
    surface.blit(pos_label, (margin + len("%d" % position) * h * 0.85 + 4,
                             margin + h // 3))
    # time, top right
    time_w = len("%d" % time) * h * 0.85
    label_text = label.render("TIME", True, LABEL_COLOR)
    right = surface.get_width() - margin
    digits(time, right - time_w, margin)
    surface.blit(label_text, (right - time_w - label_text.get_width() - 6,
                              margin + h // 3))
    # speed, bottom left
    digits(speed, margin, surface.get_height() - margin - h)
    speed_label = label.render("KM/H  SPEED", True, LABEL_COLOR)
    surface.blit(speed_label, (margin, surface.get_height() - margin - h
                               - speed_label.get_height() - 2))
    # gear (manual) or automatic, bottom right
    if manual and gear > 0:
        gear_w = 1 * h * 0.85
        digits(gear, right - gear_w, surface.get_height() - margin - h)
        gl = label.render("GEAR", True, LABEL_COLOR)
    else:
        gl = label.render("AUTOMATIC", True, LABEL_COLOR)
    surface.blit(gl, (right - gl.get_width(),
                      surface.get_height() - margin - h - gl.get_height() - 2))
    # cutoff, top center
    cut = label.render("CUTOFF %d" % cutoff, True, LABEL_COLOR)
    surface.blit(cut, ((surface.get_width() - cut.get_width()) // 2, margin))


def draw_scene(surface, block):
    w, h = surface.get_width(), surface.get_height()
    scale = min(w / WIDTH, h / HEIGHT)
    ox = (w - WIDTH * scale) / 2.0
    oy = (h - HEIGHT * scale) / 2.0
    for pts in stroke_polylines(block):
        pygame.draw.lines(surface, STROKE_COLOR, False,
                          [(ox + x * scale, oy + y * scale) for x, y in pts],
                          max(1, int(round(scale * 0.7))))


def draw_banner(surface, font, manual):
    w, h = surface.get_width(), surface.get_height()
    mode = "MANUAL" if manual else "AUTOMATIC"
    text = font.render("STARTING RACE  " + mode, True, BANNER_COLOR)
    surface.blit(text, ((w - text.get_width()) // 2,
                        (h - text.get_height()) // 2))


def run_headless(engine, args, surface, font):
    frames = args.frames if args.frames is not None else 600
    while engine.autostart_step():
        pass
    pulse = script_pulses(args.script_frames)
    speed_max = 0
    gears = set()
    last_block = b""
    last_hud = (0, 0, 0, 0)
    for k in range(frames):
        pad = pad_from_tokens(pulse.get(k, []))
        engine.frame(pad)
        block = engine.strokes(args.cutoff)
        hud = engine.hud()
        speed_max = max(speed_max, hud[0])
        gears.add(hud[3])
        last_block = block
        last_hud = hud
    surface.fill((0, 0, 0))
    draw_scene(surface, last_block)
    draw_hud(surface, font, last_hud, args.cutoff, engine.manual,
             min(surface.get_width() / WIDTH, surface.get_height() / HEIGHT),
             12)
    if args.shot:
        pygame.image.save(surface, args.shot)
    print(json.dumps({
        "race_started": engine.race_started,
        "boot_frames": engine.boot_frames,
        "scenes": engine.scene_count(),
        "strokes_last": stroke_count(last_block),
        "speed_max": speed_max,
        "gears_seen": sorted(gears),
    }, sort_keys=True))


def joystick_pad(joy, pad):
    if joy is None:
        return pad
    try:
        ax = joy.get_axis(STICK_X_AXIS)
        ay = joy.get_axis(STICK_UP_AXIS)
        if ax <= -STICK_THRESHOLD:
            pad |= MD_LEFT
        elif ax >= STICK_THRESHOLD:
            pad |= MD_RIGHT
        if ay <= -STICK_THRESHOLD:
            pad |= MD_B
        elif ay >= STICK_THRESHOLD:
            pad |= MD_A
        if joy.get_numhats() > 0:
            hx, hy = joy.get_hat(0)
            if hx < 0:
                pad |= MD_LEFT
            elif hx > 0:
                pad |= MD_RIGHT
            if hy > 0:
                pad |= MD_B
            elif hy < 0:
                pad |= MD_A
    except pygame.error:
        pass
    return pad


def read_input(joy, engine, cutoff_index):
    keys = pygame.key.get_pressed()
    pad = 0
    if keys[pygame.K_LEFT]:
        pad |= MD_LEFT
    if keys[pygame.K_RIGHT]:
        pad |= MD_RIGHT
    if keys[pygame.K_UP]:
        pad |= MD_B
    if keys[pygame.K_DOWN]:
        pad |= MD_A
    b1 = keys[pygame.K_z]
    b2 = keys[pygame.K_x]
    b3 = keys[pygame.K_c]
    b4 = keys[pygame.K_RETURN]
    pad = joystick_pad(joy, pad)
    if joy is not None:
        b1 = b1 or joy.get_button(0)
        b2 = b2 or joy.get_button(1)
        b3 = b3 or joy.get_button(2)
        b4 = b4 or joy.get_button(3)
    combo = b3 and b4
    if combo and not engine.cutoff_combo:
        cutoff_index = (cutoff_index + 1) % len(CUTOFFS)
    engine.cutoff_combo = combo
    if combo:
        b3 = b4 = False
    if b1:
        pad |= MD_UP
    if b2:
        pad |= MD_DOWN
    if b3:
        pad |= MD_C
    if b4:
        pad |= MD_START
    return pad, cutoff_index


def run_window(engine, args, surface, font, joy):
    screen = pygame.display.set_mode(WINDOW, pygame.RESIZABLE)
    pygame.display.set_caption("Virtua Racing - vectors")
    clock = pygame.time.Clock()
    cutoff_index = START_CUTOFF
    engine.cutoff_combo = False
    running = True
    while running:
        for event in pygame.event.get():
            if event.type == pygame.QUIT:
                running = False
            elif event.type == pygame.VIDEORESIZE:
                screen = pygame.display.set_mode(
                    (max(320, event.w), max(280, event.h)), pygame.RESIZABLE)
        if not engine.race_started:
            engine.autostart_step()
            screen.fill((0, 0, 0))
            draw_banner(screen, font, engine.manual)
        else:
            pad, cutoff_index = read_input(joy, engine, cutoff_index)
            engine.frame(pad)
            block = engine.strokes(CUTOFFS[cutoff_index])
            screen.fill((0, 0, 0))
            draw_scene(screen, block)
            draw_hud(screen, font, engine.hud(), CUTOFFS[cutoff_index],
                     engine.manual,
                     min(screen.get_width() / WIDTH,
                         screen.get_height() / HEIGHT), 12)
        pygame.display.flip()
        clock.tick(60)
    if args.shot:
        pygame.image.save(screen, args.shot)


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--manual", action="store_true",
                        help="select the manual gearbox at the course select")
    parser.add_argument("--skip", action="store_true",
                        help="skip the rasterizer and blitter from the race start")
    parser.add_argument("--state", default=None,
                        help="race-start state file: load it if it exists, "
                             "otherwise write it at the race start")
    parser.add_argument("--rom", default=default_rom(),
                        help="ROM file (default: $ROM or ~/ROMs/genesis/Virtua Racing (USA).md)")
    parser.add_argument("--headless", action="store_true",
                        help="no window; run a script and print JSON")
    parser.add_argument("--frames", type=int, default=None,
                        help="race frames in headless mode (default 600)")
    parser.add_argument("--script", default=None,
                        help='headless script of "frame BUTTONS" lines')
    parser.add_argument("--shot", default=None, help="write the last frame as a PNG")
    parser.add_argument("--cutoff", type=int, default=CUTOFFS[START_CUTOFF],
                        choices=CUTOFFS, help="initial polygon cutoff in px^2")
    args = parser.parse_args()

    if args.headless:
        os.environ.setdefault("SDL_VIDEODRIVER", "dummy")
        os.environ.setdefault("SDL_AUDIODRIVER", "dummy")
    os.environ.setdefault("PYGAME_HIDE_SUPPORT_PROMPT", "1")

    global pygame
    import pygame  # noqa: E402

    pygame.init()
    pygame.joystick.init()
    joy = pygame.joystick.Joystick(0) if pygame.joystick.get_count() else None
    if joy is not None:
        joy.init()
    font = pygame.font.Font(None, 28)

    lib = os.path.join(repository_root(), "engine/build/host/libvrengine.so")
    if not os.path.exists(lib):
        raise SystemExit("vr_play: %s is missing; run `make -C engine host`" % lib)
    engine = Engine(lib, args.rom, args.manual, args.skip, args.state)
    args.script_frames = parse_script(args.script)
    try:
        if args.headless:
            surface = pygame.Surface(WINDOW)
            run_headless(engine, args, surface, font)
        else:
            surface = pygame.Surface(WINDOW)
            run_window(engine, args, surface, font, joy)
    finally:
        engine.close()
        pygame.quit()


if __name__ == "__main__":
    main()

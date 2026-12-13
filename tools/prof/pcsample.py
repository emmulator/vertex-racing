#!/usr/bin/env python3
"""pcsample.py ELF [-n SAMPLES] [-i SECONDS] [-o FILE] [--port DEV]

A sampling profile of core 0 on the console, over the cartridge's USB.

The game must be a build with the SDK's debug monitor (UVM2_USB_MONITOR=1, the
default here) and be running.  The monitor's second serial port speaks gdb's
remote protocol; this pauses the game (Ctrl-C), reads pc and lr, and lets it
run again, SAMPLES times, SECONDS apart.  The pause request is taken in the
USB interrupt, so the samples fall at random places in core 0's work.  Each
sample stops the game for a few milliseconds: the race stutters but goes on.

Prints the share of samples per function and per group; -o also writes the
raw "pc lr" pairs (hex), one sample a line.  Core 1 is not visible here.
"""
import argparse, bisect, collections, glob, os, subprocess, sys, termios, time

def csum(s): return '%02x' % (sum(s.encode()) & 255)

class Gdb:
    def __init__(self, dev):
        self.fd = os.open(dev, os.O_RDWR | os.O_NOCTTY)
        a = termios.tcgetattr(self.fd)
        a[0] = 0; a[1] = 0; a[3] = 0; a[2] |= termios.CLOCAL | termios.CREAD
        a[6][termios.VMIN] = 0; a[6][termios.VTIME] = 1
        termios.tcsetattr(self.fd, termios.TCSANOW, a)
        self.buf = b''
    def send(self, p): os.write(self.fd, ('$%s#%s' % (p, csum(p))).encode())
    def recv(self, timeout=3.0):
        end = time.time() + timeout
        while time.time() < end:
            i = self.buf.find(b'$'); j = self.buf.find(b'#', i + 1) if i >= 0 else -1
            if i >= 0 and j >= 0 and len(self.buf) >= j + 3:
                p = self.buf[i + 1:j].decode('latin1'); self.buf = self.buf[j + 3:]
                os.write(self.fd, b'+')
                return p
            self.buf += os.read(self.fd, 4096)
        return None
    def cmd(self, p, timeout=3.0):
        self.send(p); return self.recv(timeout)

def monitor_gdb_port():
    """The second serial port of the monitor (USB 2e8a:10db), or None."""
    found = []
    for d in sorted(glob.glob('/dev/ttyACM*')):
        p = subprocess.run(['udevadm', 'info', '-q', 'property', '-n', d],
                           capture_output=True, text=True).stdout
        kv = dict(l.split('=', 1) for l in p.splitlines() if '=' in l)
        if kv.get('ID_VENDOR_ID', '').lower() == '2e8a' and kv.get('ID_MODEL_ID', '').lower() == '10db':
            found.append((kv.get('ID_USB_INTERFACE_NUM', '00'), d))
    found.sort()
    return found[-1][1] if len(found) >= 2 else None

def symbols(elf):
    nm = None
    for d in glob.glob(os.path.expanduser('~/.local/opt/*arm-none-eabi*/bin')):
        if os.path.exists(d + '/arm-none-eabi-nm'): nm = d + '/arm-none-eabi-nm'
    out = subprocess.run([nm or 'arm-none-eabi-nm', '-n', '--defined-only', elf],
                         capture_output=True, text=True, check=True).stdout
    tab = []
    for l in out.splitlines():
        t = l.split()
        if len(t) == 3 and t[1] in 'tTwW' and not t[2].startswith('$'):
            tab.append((int(t[0], 16) & ~1, t[2]))
    tab.sort()
    return tab

def lookup(tab, addrs, a):
    i = bisect.bisect_right(addrs, a & ~1) - 1
    return tab[i][1] if i >= 0 else '?'

GROUPS = (('68000', ('m68k', 'm68ki', 'read16', 'write16', 'read8', 'write8', 'md_instr', 'md_svp_', 'md_read', 'md_write', 'vr_m68k')),
          ('SVP', ('svp_', 'xlat', 'xb_', 'pm_', 'ssp', 'get_src', 'set_dst', 'alu_op', 'refresh_decode')),
          ('Z80', ('z80', 'zsnd', 'Z80')),
          ('FM', ('fm_', 'op_calc', 'chan_', 'eg_', 'lfo')),
          ('machine', ('md_', 'run_line')),
          ('SDK/USB/jack', ('uvm2_', 'tud_', 'dcd_', 'usbd', 'jack', 'pio', 'mon_', 'dbg_', 'time_us', 'timer_')))

def group(name):
    for g, pre in GROUPS:
        if any(name.startswith(p) for p in pre): return g
    return 'other'

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('elf'); ap.add_argument('-n', type=int, default=300)
    ap.add_argument('-i', type=float, default=0.05); ap.add_argument('-o'); ap.add_argument('--port')
    a = ap.parse_args()
    dev = a.port or monitor_gdb_port()
    if not dev:
        sys.exit('pcsample: no game with the monitor on USB (2e8a:10db); start the game first')
    tab = symbols(a.elf); addrs = [t[0] for t in tab]
    g = Gdb(dev)
    r = g.cmd('?')                      # attaching pauses the game
    if r is None: sys.exit('pcsample: no answer on %s' % dev)
    out = open(a.o, 'w') if a.o else None
    fn = collections.Counter(); gr = collections.Counter(); got = 0
    try:
        for k in range(a.n):
            regs = g.cmd('g')
            if regs and len(regs) >= 8 * 16:
                w = lambda n: int.from_bytes(bytes.fromhex(regs[8 * n:8 * n + 8]), 'little')
                pc, lr = w(15), w(14)
                name = lookup(tab, addrs, pc)
                if not (0x20000000 <= pc < 0x20082000 or 0x11000000 <= pc < 0x11800000):
                    name = 'outside the image (%08x)' % (pc & 0xfff00000)
                fn[name] += 1; gr[group(name)] += 1; got += 1
                if out: out.write('%08x %08x\n' % (pc, lr))
            g.send('c')
            time.sleep(a.i)
            os.write(g.fd, b'\x03')
            if g.recv(3.0) is None:
                print('pcsample: no stop reply at sample %d' % k, file=sys.stderr); break
    finally:
        g.cmd('D', 2.0)                 # detach: the game runs on
        os.close(g.fd)
    print('%d samples from %s' % (got, dev))
    for name, n in gr.most_common(): print('  %-14s %5.1f%%' % (name, 100.0 * n / max(got, 1)))
    print('functions:')
    for name, n in fn.most_common(40): print('  %5.1f%%  %-12s %s' % (100.0 * n / got, group(name), name))

if __name__ == '__main__':
    main()

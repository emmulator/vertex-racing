# The jack's queue (2026-12-07)

The sound was unevenly scratchy on the console: in a phone recording of the recorded demo,
seconds 7-8, 22-27 and 40-49. The samples themselves were not at fault: a PC render of the same
demo with the cart's code has no such defect.

Aligning the phone recording with that render (band 1-4 kHz, half-second pieces):

- the waveform correlation is 0.8 where the sound is good and 0.25-0.6 in the scratchy
  stretches;
- each scratchy stretch ends with the recording jumping 22-23 ms ahead of the render (lags 387
  -> 409 ms at 7 s, 412 -> 435 at 27.5 s, 437 -> 460 at 46 s); between jumps the lag is constant.

Cause: `sound_frame_end` wrote every frame's 534.04 samples whatever the jack's queue held. 60
frames a second make 32,042 samples and the DAC plays 32,000, so the queue grew 42 samples a
second. The ring is 1,024 samples (`UVM2_JACK_RING_LOG2=10`): after about 14 s a frame's write
passed the read pointer and overwrote samples not yet played, every frame, until the queue
reached `uvm2_jack_space()`'s re-sync limit (ring - 256) and 700 samples were dropped at once.
A 19.5 s cycle with 5 s of damage, as recorded.

Fix: after each frame the queue is read (`SND_AHEAD - uvm2_jack_space()`) and the next frame is
made up to 3 samples shorter or 2 longer to hold it near 220 samples before the write (under
0.6%, 10 cents). The `under=` figure in the log now counts frames that found the queue over the
top or empty. A game running under 60 frames/s still runs the queue dry; that is not handled.

Also measured on the PC render, for later: writes placed on scanline slots instead of exact
Z80 T-states change no band by more than 0.1 dB; the half-rate FM adds about 2 dB at 4-12 kHz.

## After the fix (second phone recording, 2026-12-07)

The lag against a render at 533.33 samples a frame is constant over 42 s (-28 to -31 ms); the
22 ms jumps are gone. The high notes were still reported scratchy. Listening builds, all with
the recorded demo: `VR_SND_LPF=1` (one pole at 3.39 kHz), `VR_FM_HALF=0` (the FM chip at its
full rate), and both.

## The FM chip on core 1 (2026-12-08)

Listening on the console: the full-rate FM (`VR_FM_HALF=0`) sounds best; the filter was not
needed. A Beginner race with it on core 0 (`local/vrfull-race.log`, 186 s): 172 seconds at
59-60 frames/s, 13 below 59 (mostly 54-58, in the first 40 s), FM 236 ms a second typical and up
to 318 (half rate: 149), the queue empty or over the top in 9 seconds.

So the FM moved (`VR_SND_C1`, default in two-core builds): core 0 logs each frame's YM writes
into one of four PSRAM slots (0x604000, 4 KB each; head and tail at 0x603000) and core 1's
worker renders and writes to the jack first thing every display pass, one or two frames. The
jack's ring is 2,048 samples now (`UVM2_JACK_RING_LOG2=11`): a pass with two frames writes
1,068. The queue is held near 450 samples before a pass's write, from a smoothed reading.
`snd_c1_drain()` waits for core 1 before the FM state is reset, saved or loaded. `fm_ms` in the
log is now core 1's time. Emulator: boots, the demo plays, FM time is logged. Not yet run on
the console.

First console runs (2026-12-08, `local/vrfull-c1.log`, `local/vracer-c1.5.log`): both builds
hardfaulted (solid red LED, a few stray lines left on the screen) three to four seconds into a
race. The four slots were at 0x604000, which is the course map (`VR_MAP_OFF`) and, a slot
later, the ROM and code hashes (0x605000): the first frame's sample and write counts landed in
the map's segment count, and core 1 drew a map of garbage. The slots are at 0x606000 now. The
emulator had not faulted on it.

Second console run with the slots moved (`local/vrfull-12-8.log`, full-rate FM, a 153 s race
to TIME UP): no fault. 23 seconds under 59 frames/s (53.6-58.2), FM 238 ms a second typical,
337 at most, core 1's stack 1,632 of 2,048 bytes deep, the queue between the cores never over
3 frames. But the jack ran dry in 29 seconds (85 times): when core 0 is under 60 frames/s a
pass gets no frame. So core 1 now keeps 700 samples queued after every pass and, when the
frames do not reach, lets the chip play on without writes (`fill=` in the log): the music
stretches by the missing few percent instead of breaking.

## 12-10: the slow seconds were the wait for the screen

A profiled race (`VR_C0PROF=1`, 178 s) had the same emulation time per frame in slow seconds
and fast ones (68000 4.7-5.3 ms, SVP 4.7-5.1 ms) and 7 ms of waiting in both: core 0 was held
by `vr_wait_for_room()`, not short of time. With `VR_ROOM_LIMIT_US=5000` (a frame runs 5 ms
after the last one's time whether core 1 has room or not, and a scene with no room is dropped)
a 174 s race had one second under 59 frames/s (50 of 189 before), 16 dropped scenes in 11 of
those seconds, the same 14.7 scenes/s median, and the jack's fill fell from about 75,000
samples a race to 17,000. It is the default now.

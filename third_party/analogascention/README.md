# AnalogAscention's engine

The analog 5.8 GHz receiver's engine from [AnalogAscention](https://github.com/abdukir/AnalogAscention)
(GPL-3.0-or-later, `LICENSE`), at commit 98f4807 (2026-12-20, release v0.1.0-beta10, its `main`): `engine/aa_engine.{c,h}`,
`engine/ardsp.{c,h}` as committed (its `frame_v3.inc` is not taken: `ardsp.c` has it spliced in, and at this commit
`ardsp.c` is the newer of the two - the colour gate's strong-signal thresholds are only in `ardsp.c`), the DMA stream's
stage 1 (`engine/frame_dma.inc`, `dma_wide.inc`, `dma_audio.inc`, `dma_l45.inc`, which `ardsp.c` includes, and
`engine/dma_tl.{c,h}`, `dma_tl4.{c,h}`, `dma_l5.h`), the fast decoder (`engine/aa_fast.{c,h}`, `engine/aaf.{c,h}` and
the table `aaf.c` includes, `engine/aaf_pairs.inc`), the two-antenna pair stream (`engine/aa_fusion.{c,h}`),
`engine/aa_latdbg.{c,h}`, `engine/aa_rxlog.{c,h}` and `engine/arlink_uapi.h` (ar_libre's driver interface, unchanged).
They are built as its Makefile builds them: `-O3 -ffast-math`, `aaf.c` without `-ffast-math` (its reference arithmetic
models the CPU's half-precision floats exactly), but without `AA_FUSION` (see below).

Since v0.1.0-beta9 (the copy before, at bcb07a7), as its `CHANGELOG.md` has it - in the fast decoder (`aaf.{c,h}`,
`aa_fast.{c,h}`), `aa_engine.{c,h}`, `ardsp.h`, and three new files (`aa_fusion.{c,h}`, `aaf_pairs.inc`):
- the level colour fix in the fast decoder, PAL and NTSC (`aa_picture_t.levelfix`, already in the API; the engine's
  own default stays 0, OFF): bright colours come out as the camera sends them instead of pale or turned. It fades out
  by itself on a weak signal (at pit-mode level the same picture as OFF) and costs the decoder 15 - 20 us a frame at a
  strong signal, nothing at a weak one; no display delay. AnalogAscention's own receiver turns it ON by default from
  this release on. The classic decoder does not take it;
- no picture jump after a deep dip: the weak-signal stage below about 10 dB no longer moves the whole picture two rows
  down while it is on (`AAF_WKC` in the environment, default 1; 0 the old stage), and the weak-signal level rule
  follows a transmitter whose carrier moves with the picture's brightness;
- the two-antenna pair stream (AnalogAscention's SIGNAL > RECEPTION > Antennas FUSION, experimental), which needs its
  own radio image (`analogascention-dmafuse.img`). kestrel-gnd builds `aa_fusion.c` (the engine calls a few of its
  functions) but not with `AA_FUSION`: the engine then has the do-nothing versions of the pair stream's radio side
  and never starts it, whatever the environment says;
- carrier placement that follows the picture's brightness, opt-in (`AA_PLACE=1`; off by default).
`aa_engine.h` only gained `aa_fusion_active()` (0 here, always): nothing kestrel-gnd calls changed.

Not taken: its copy of ar_libre's client library (`engine/arlink.c`). The engine runs on the client kestrel-gnd
already links (ar_libre's `libar8030_client`), which has the three calls AnalogAscention added to its copy
(`arlink_post`, `arlink_set_heartbeat`, `arlink_devfd`) from ar_libre's `analog-native` branch on. `arlink.h` here is
that library's header. The engine calls no other function of it than before. (Its copy's change since beta4 - its
timed waits on the monotonic clock instead of the wall clock - is that library's business, not the engine's.)

Not changed for kestrel-gnd: the files are AnalogAscention's as they are. What kestrel-gnd needs (HD and analog in
one process) is AnalogAscention's own now: each `aa_start()` starts from scratch (queue, sequence counters, threads,
counters, gain, search, the receive filter, the AFC and the narrow filter's AUTO), `aa_stop()` closes the sample
socket (without that, arlink.ko stays in use and the radio cannot be reloaded for HD), frees the demodulator, joins
each thread once and may be called again, and a start that fails after connecting lets the radio go (see
`aa_engine.h`). AnalogAscention tests it with `engine/tests/restart_test.c` (`make apptest`).

kestrel-gnd's side is `analog/` (the receiver: the radio switch, the engine, its fields to the renderer) and
`system/gnd/analog.hpp` (the part the HUD sees).

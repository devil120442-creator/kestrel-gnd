# Receiver parity

Where the VRX Pro and the AR9311 receivers (Ascent VRX, SteadyDigital, the P1
ground units) differ: the code still written twice, and the features one
receiver has and another doesn't. Update it as each gap closes.

Engines: the VRX Pro draws with GLES (`hud/` + `render/`), the AR9311
receivers with LVGL (`ui_lvgl/`). What they share is in `ui/`, which has no
drawing code.

Last updated 2026-12-08 on `arena-ar9311`, after 45fa19f9.

## Shared so far

| Area | Commits |
|---|---|
| Menu model, controller, rows, keys | d8f8ac2d … 9d725f84, 0bf295f0 |
| Front buttons (NativePanel) | 294bf280 |
| Engines kept apart: `ui/` has no drawing code | bc5bbd22 |
| Battery tracks, CELL/SAG, LOW BATT / LAND NOW | 9cead884 |
| Receiver supply warning and its rows | 63e439a2 |
| Keyboard and terminal keys, link edge warning, alert colours | aa8a06bb, 1ac774bc, 2b167aa5 |
| Channel page, Channel Hop row | 05fd813a, 2d4ec35d |
| Trick Score | cf050514 |
| Right panel VTX and rate lines | 90d331d5 |
| Low-battery beep (new on the VRX Pro) | 0d949554 |
| VRX Pro preferences held in the shared form | fe56f7ed |
| Idle screen: when and what it says; no lock screen on either receiver | 463a44f3, dfce07a0, e46c5d62 |
| The idle screen giving way to the picture: when the zoom starts (5 Mbit/s, or 5 s after the first clean picture), its 450 ms curves, the idle screen's return after 1.5 s without a picture (`ui/video_reveal.hpp`) | 5ec11fc0 |
| Betaflight OSD offered on the VRX Pro (was ASSETS MISSING) | 231fbfc3 |
| SoC temperature: one reader (`platform/temperature.hpp`), each board naming its sensor | 6d98cb37 |
| Picking a side: names fade in, the picked blade lifts and the other sinks (numbers in `ui/canopy.hpp`) | 3d307676 |
| FPS counter (`ui/frame_rate.hpp`), now on the VRX Pro too | 693892ce |
| Betaflight OSD cells: one rule for an icon or a letter, its width and advance (`BetaflightGlyphs::measure_cell` / `draw_cell`); the VRX Pro draws them at its cell size on screen, the AR9311 bakes them at its screens' (KBF2 atlas) and spaces letters by their own widths; both draw a soft shadow 1.5 px down and right at 55%, then the glyph in the theme's text colour at 92% | c8b508e3, f0befea3 |
| ARENA and ARENA FULL: their rows, words, colours, bar fills and segment counts (`ui/arena.hpp`); the VRX Pro draws them with GLES, the AR9311 with LVGL from hex panels baked once | 23ac4a9b, 9316c3b5, 45fa19f9 |
| Peer search after the air unit restarts: the last-linked unit every other window | 4e819ed1 |
| Region channel limits checked at 20 MHz | cb596b5a |
| The receiver's own TX power on the ground panel ("VRX 50C • 25mW") | 1e31c844 |

## Still written twice

| Piece | VRX Pro | AR9311 | What sharing it would take |
|---|---|---|---|
| Drawing the HUD, menu and pages | GLES | LVGL | Nothing: two engines by design. Only layout numbers could be shared. |
| Gallery | Strip with a stats tile, on its own side of the menu | Grid with export and delete, from a DVR row | A design decision first |
| HUD styles | Canopy, Arena, Arena Full | Canopy, Arena, Arena Full; Vector only with `--vector`, never in the menu | Arena's words, colours and bar fills are shared (`ui/arena`); only the drawing is twice. Vector: drawn in LVGL, or dropped |
| Radio firmware switch | ✓ in the menu | Read-only row | AR9311 code to do the switch; the row is shared |

## Features by receiver

✓ = has it · ✗ = doesn't · *italics* = has it, but it works differently.

| Feature | VRX Pro | Ascent VRX | SteadyDigital | P1 ground units | Why |
|---|---|---|---|---|---|
| Low receiver battery beep | ✓ | ✓ | ✗ | ✓ | SteadyDigital: no supply sensor or beeper (hardware) |
| Receiver battery rows | ✓ | ✓ | *shown, no reading* | ✓ | Same as above |
| Right panel VTX power text | ✓ | ✓ | ✓ | ✓ | Shared |
| Idle clock | ✓ | ✓ | ✓ | ✓ | Shared |
| Betaflight OSD | ✓ | ✓ | ✓ | ✓ | Same cells, shadow and colour; the VRX Pro draws at any Picture Size, the AR9311 from an atlas baked for 720p and 1080p |
| Receiver's own TX power on the ground panel | ✓ | ✓ | ✓ | ✓ | Shared radio reading; on the AR9311 it takes the supply warning's colour, on the VRX Pro it stays plain |
| SoC temperature on the HUD | ✓ | ✓ | ✓ | ✓ | Shared reader |
| SYSTEM > Debug's figures, top left (was FPS Counter; one toggle with the card logs) | ✓ | ✓ | ✓ | ✓ | Shared reader and words (`ui/resources.hpp`); decoder and recording-encoder figures only on the AR9311s, which count them |
| HUD styles | ✓ Canopy, Arena, Arena Full | *Canopy, Arena, Arena Full* | same | same | Shared rows and bars. The AR9311 has no latency MAX, splits the bar as air + ground instead of air, decode and display, and leaves out the Full rows without a link |
| Radio firmware switch from the menu | ✓ | ✗ | ✗ | ✗ | Software |
| Gallery | *strip* | *grid, export/delete* | same | same | Design |
| Video decode | *slice by slice, early tops* | *whole frame* | same | same | Not checked whether the AR9311 could do slices |
| Refresh Sync | ✓ | ✗ | ✗ | ✗ | Not checked whether the AR9311 display controller can |
| Picture Size | ✓ | ✓ | ✓ | ✓ | AR9311: the Wave521C decoder's own scaler writes the picture smaller, centred in a black buffer (fpvOS kernel patch 0048, on next), and the UI is drawn at its size over it; a change restarts the session. Needs an fpvOS image with 0048 (an older one shows full-size video under the smaller UI). No measurable CPU cost; seen on the SteadyDigital at 80% |
| Aspect Ratio (4:3 from the air unit) | ✓ | ✓ | ✓ | ✓ | Listed only with an air unit whose info lists 4:3 modes (`4x3=`): each kestrel-air camera's, 1408x1056, 1152x864 or 960x720. VRX Pro: the video plane in a 4:3 rectangle, the full height. AR9311: the decoder's scaler writes the picture in the middle of its buffer (patch 0048 again; without it the picture is stretched over the screen), 97% of the height for 1408x1056, 89% for 1152x864, 98% for 960x720 (93% for a 1056-row one on a 720p100/120 screen): its columns start at multiples of 64 |
| Idle-to-video transition (450 ms) | ✓ | *≈30 fps animation* | same | same | Shared rules; no lock screen before it on any receiver (e46c5d62). The AR9311 zooms its idle artwork in software (about 32 ms frames on the SteadyDigital, the first two 50–60 ms). Only the transition: live video runs at its full rate on every receiver |
| Background video | ✓ | ✗ | ✗ | ✗ | Probably hardware: no GPU, memory bandwidth limits |
| Screen recording | ✓ | ✗ | ✗ | ✗ | Not checked whether the AR9311 has an encoder |
| WiFi phone view | ✓ | ✗ | ✗ | ✗ | Not checked whether the AR9311 boards have WiFi |
| Screen modes | *many, VRR, Auto* | *1080p50/60, 720p50–120* | same | *fixed panel (Nano VRX: HDMI)* | Fixed panel is hardware; more modes is driver work |
| Back held 8 s: 720p60 and 1080p60 in turn | ✓ | ✓ | ✓ | *refused on the fixed panel (Nano VRX: ✓)* | Shared hold (`platform/panel_logic.hpp`) and modes (`display/screen_rescue.hpp`). Both holds seen on a VRX Pro and a P1 Nano VRX; the others not yet tried |
| Analog receiver | ✓ | ✗ | ✗ | ✗ | Hardware |
| Beeper, supply reading | ✓ | ✓ | ✗ | ✓ | Hardware |

## Checked on hardware

- Menu walks on 463a44f3: the VRX Pro, every tab, 630 checks, none failed; the
  SteadyDigital, 303 checks to RADIO, one failed (no video within 15 s of
  taking the air unit out of standby), SERIAL and INFO not reached.
- Betaflight OSD offered as ON/OFF on the VRX Pro (231fbfc3).
- VRX temperature on the SteadyDigital's HUD (6d98cb37).
- Picking a side on the SteadyDigital (3d307676): the blades lift and sink as on the
  VRX Pro. The VRX Pro's light dimming of the picture on wake is left out on
  purpose (a full-screen repaint every frame).
- Switching sides on the SteadyDigital over live video (3d307676): 43 fps, from 19.
- No dimmer behind the menu on the SteadyDigital (fa3b6771): opening the
  picker takes 31–35 ms frames instead of one of 46–58 ms, and the full-screen
  frames at the end of an unfold and the start of a fold (40–60 ms) are gone.
  Unfolding or folding a blade is still about 25 fps (30–48 ms frames, most of
  it drawing the menu).
- The SteadyDigital has no supply sensor: all 16 SAR ADC channels read 0, on
  USB and on battery, also with GPIO 105 (which stock's shared app sets before
  reading channel 0) high or low; the only I2C chip is the HDMI bridge.
- UI Scaling resizing the whole UI on the SteadyDigital (28242aa2).
- The zoom into the picture on the SteadyDigital (5ec11fc0): the artwork stays over
  the first pictures, the zoom starts 0.9 to 1.8 s later once the video passes
  5 Mbit/s. Since d6ef3893 and 6a8fc05c its frames are about 32 ms (the
  first two, near no zoom, 50 to 60 ms), of which the HUD over it takes 10
  to 14 ms; it was 32 to 82 ms with 17 to 24 ms of HUD. Memory bound: two
  cores or streaming stores gain nothing in a bench on the unit. No ACQUIRING
  VIDEO before it since dfce07a0.
- Relinking after the air unit restarts, on the SteadyDigital with the Ascent
  Lite+ (4e819ed1): link 9 s and picture 13 s after a power cycle, from 33 and
  36 s.
- Betaflight OSD on the SteadyDigital with a flight controller (f0befea3):
  letters spaced by their widths, the VRX Pro's shadow and colour.
- Betaflight OSD on the VRX Pro through the shared cell rule (c8b508e3): looks
  as before.
- The receiver's own TX power on the SteadyDigital's ground panel (1e31c844).
- SteadyDigital load at 1e31c844, linked, video and OSD on: 36% of its two
  cores; kestrel-gnd about 38% of one (radio 13%, main loop 9.5%, screen 6%);
  no late flips, no dropped pictures.

## Not checked on hardware yet

- The Ascent VRX and the P1 ground units haven't run this branch.
- VRX Pro:
  - low and critical beeps;
  - every HUD setting surviving a restart;
  - the VRX temperature on the HUD after the shared reader (6d98cb37);
  - the FPS counter (693892ce).
- AR9311:
  - the Betaflight OSD at 720p (1 px shadow);
  - a theme change recolouring the OSD;
  - BOUND and ALREADY LINKED while linked.
  - Aspect Ratio 4:3, on every receiver, with Picture Size, Calibrate Screen, recordings and the gallery;
  - Picture Size other than 80%, at 720p, and with ARENA (its panels bake at the smaller size, as the canopy's wings do);
  - ARENA FULL's CPU (video stopped during its measurement).

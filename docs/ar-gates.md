# AR race gates (prototype)

HUD > AR Gates draws race gates into the picture, anchored to the world by the
flight controller's GPS, and times laps through them. It is a prototype and OFF
by default. The core is `ar/` (no HUD in it); the VRX Pro draws it in its OpenGL
HUD (`hud/osd_ar.cpp`, `hud/ar_vision.cpp`).

## What it needs

### Goggles

- **A VRX Pro.** AR Gates and AR Courses are in the HUD tab only where the
  receiver offers them (`HudCaps::ar_gates`); the AR9311 receivers do not.
- `ar_fov_deg`: the camera lens's horizontal field of view (default 128; the
  test quad's lens is 134).
- `imu_cam_tilt_deg`: the camera's uptilt, learned at each arming (the camera
  against gravity as the quad sits) and kept for the next flight. Arm on level
  ground: the gates and Betaflight's accelerometer are turned by it.

### Air unit

- **An air unit with a camera IMU: the Ascent Lite** (ICM-40609-D, kestrel-air
  `--imu`). The camera's gyro, 1000 samples a second on the same clock as each
  picture's capture stamp, is what holds the gates on the picture. On an air unit
  without one (the Lite+, the P1 Air) the gates are not drawn: see "Betaflight's
  IMU instead of the camera's" below.
- **kestrel-air with KA_CMD_AR** (protocol/kestrel_air.h, sky 0x47) for the best
  of it: while the gates are raced it polls the flight controller's attitude,
  height and GPS 20 times a second each and its IMU 50, and sends every answer in
  the video's SEI with the time it came on the air unit's clock. The goggles tell
  it whenever AR Gates changes; one that has not been told polls fast only where
  the flight controller has a GPS. An older kestrel-air works too, with GPS and
  attitude less often (5 a second).

### Flight controller

- **Betaflight**, linked to the air unit over MSP.
- **A GPS.** A 10 Hz M10 is best; its fixes are taken as 80 ms old. The HUD shows
  the satellites beside the speed: red under 8 (not enough to take off), amber
  under 14 (enough to fly, not for the gates), plain from 14.
- **A barometer**, for height. The GPS's altitude is only recorded: it drifted
  23 m over a flight on an older receiver.
- **A compass is optional.** Without one, north comes from the course flown, from
  how the quad leans against its velocity's change, and from the direction of
  travel seen in the picture; until then the gates are not drawn (NO HEADING YET:
  FLY FORWARD A FEW SECONDS). A compass that is wrong is worse than none: check
  its alignment and calibration in Betaflight (one test quad's read 180 degrees off
  at take-off).
- **A button on Betaflight's USER1 mode**, to record courses: see "USER1: the
  course button" below.

## USER1: the course button

A button on the radio records courses: while AR Courses is recording, each press
drops a gate where the quad is, and holding it 2 s finishes the course.

1. **On the radio:** put a spring-loaded switch (a Radiomaster's SH, say) on a free
   channel in Mixes.
2. **In Betaflight's CLI**, make USER1 available (it is hidden until then):

   ```
   set pinio_box = 255,255,255,40
   save
   ```

   If the board already uses PINIO4 (`resource` lists it), put the 40 in another
   free slot: some boards switch the VTX or camera power with one.
3. **In the Modes tab:** add USER1 on that channel, over the pressed position.

Hold each press a moment (about 0.2 s) so it is not missed.

## Racing

- **A course:** AR Courses > RECORD NEW COURSE, then fly it. Each USER1 press drops
  a gate where the aircraft is; held 2 s, the course is finished, its gates turned
  to face along it. Courses are kept by place (`ar_courses_dir`), each with its
  best lap; the page lists the courses near you.
- **The race:** a pass is the gate's plane crossed within a margin, with streaks
  across the picture. Laps from gate 1, the delta to the best, the lap counter top
  right, and the flight's summary (best, average, last) for 15 s after landing.
  Menu closed, Down sends you back to gate 1.
- **The recording:** every input goes to a `.kar` file beside the DVR (`ar_record`,
  on by default), for `tools/ar_replay` and `tools/ar_overlay`, which draws a
  flight's gates onto its DVR.

## How the gates are placed

- **The camera's gyro** turns the gates with the picture, read at each picture's
  capture time on the air unit's clock; its bias is learned at rest.
- **A Kalman filter** (`ar/pose_ekf.cpp`) holds place, velocity, level and north,
  from the GPS fixes (timed on the receiver's own period), Betaflight's
  accelerometer (its velocity between fixes), the barometer and Betaflight's
  attitude.
- **North:** the compass or the course at first; then the lean against the
  velocity's change, and the picture's direction of travel (`ar/flow`, a few
  pictures a second, `ar_vision`).
- **At rest** on the ground, place and height hold still, so the gates do not
  wander with the GPS.
- **The VRX Pro's screen** drops HUD pixels of zero alpha over the video (the
  screen DVR keeps them): glows carry some (`ar_glow_alpha`, 50%).

## What it was tested with

- An Ascent Lite on kestrel-air, Betaflight 2026.6, a VRX Pro.
- GPS: an M10, with a compass.
- Measured against a reference built from the DVR (a structure-from-motion model
  of the field, aligned to the real white goal frame on it): about 0.8-1.0 m
  horizontally, 1.2-1.4 m in height; gates 10 m or more away within about 50 px
  (median), with 4-13 px of wobble.
- Not tried: other flight controllers or firmware (INAV), other GPS modules, other
  Betaflight versions, other air units, other goggles.

## Tuned on one quad

The values below come from one 5" quad's flights (the Ascent Lite, the M10
GPS above). On another quad the gates may drift, lag or sit off until they are
fitted to it; replaying its `.kar` against its DVR (`tools/ar_overlay`) shows how
far off they are.

| | Value | Where | What it does when wrong |
|---|---|---|---|
| The GPS's delay | 80 ms (an M10) | `PoseConfig::gps_delay_s` | the gates run ahead of or behind the quad |
| The flight controller's delay | 30 ms | `fc_delay_s` | level and north a little late |
| Drag | 0.43 /s (four flights, 0.41-0.45) | `thrust_drag` | north from the lean a few degrees off |
| Betaflight's accelerometer | 2048 a g (`MSP_RAW_IMU`) | `Session::fc_answer` | the filter's velocity scaled wrong |
| How much the filter trusts each sensor | | `ekf_*` | more wobble, or slower to follow |
| The camera's accelerometer | not used: its z axis read badly in flight on this unit | `ekf_fc_accel` | (Betaflight's is used instead) |

The camera's tilt against the flight controller is not among them: it is the
camera tilt learned at each arming (`imu_cam_tilt_deg`, 13-18 degrees on the test
quad, where the gyro fitted 18), so arm on level ground.

## Betaflight's IMU instead of the camera's

Not yet. Betaflight's gyro already reaches the goggles (kestrel-air polls
`MSP_RAW_IMU` and times each answer on its own clock in the SEI), and feeding it
into the same orientation stream would draw the gates on the Lite+ and the P1
Air. But it comes 50 times a second against the camera IMU's 1000: in a fast turn
the quad turns 10-20 degrees between two samples, so the gates would lag and
swim; and the flight controller and the camera are mounted apart, so its board
alignment and the camera's uptilt have to be right.

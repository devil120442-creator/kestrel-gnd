# Screen calibration: LEAD on every screen

The stutter on fast yaw is the camera and the screen out of step: pictures
land on the refresh edge for minutes and are skipped in bursts. Refresh Sync
LEAD fixes it by holding the air unit's camera to the screen - but only where
the screen's refresh is a whole multiple of the camera's rate, and no faster
than the camera can catch up (the cv2004's 1080p100 mode reaches 100.27 fps,
its 60 fps mode about 60.6). So the goal of calibration is not "a 100 Hz mode"
but a refresh, shown natively, that the camera can be held to.

## What calibration finds

For each rate - the camera's, then 100, 120 and 60 Hz - a timing the screen
shows natively at the video's size, tried best first:

1. the mode the screen lists at that rate;
2. FAST: a faster listed mode's own pixel clock and lines, the frame made
   longer with blank lines (the front porch). The screen sees a line rate it
   already knows and only a longer vertical blank - the likeliest way to get
   100 Hz out of a 120 Hz screen. Built from every faster listed mode, not only
   the fastest (a 240 Hz-based one may be refused where the 120 Hz-based one
   is taken), each saved as `WxH@100F` (from the fastest) or `WxH@100F120`
   (from the listed 120 Hz);
3. the standard CEA timing (1080p100 at 297 MHz), where not listed exactly.

Every generated timing lands on the rate or just under it - never over: the
camera slows down freely but speeds up only by its sensor mode's headroom.

The EDID rules out what it says the screen cannot take.

## How it runs

In the menu, on DISPLAY > Calibrate Screen itself - no restart, and the same
on every engine that draws the menu. Each mode goes on the screen in turn
with a beep, and the row asks about it: seeing the question is seeing the
mode. Enter: seen. Back: not. No answer in 15 s: not (a black screen cannot
be answered from). An arrow stops it, nothing saved; so does arming.
The modes the EDID lists come first, then the others. Once a FAST timing
is seen at a rate, the rest at that rate are skipped.
Then Refresh Sync FOLLOW, in the fastest listed mode: to the pictures, or
with none coming (no air unit) to made-up ones at the camera's rate (100 fps
if not known), a little uneven as a link's are (DisplayLock's
g_display_lock_sim_mhz). "Preparing...": its mode held 5 s on its own timing
for the screen to lock on, then FOLLOW on and Enter if the picture
stayed steady. One panel in the middle of the screen throughout, listing
every step and how it went (PASS, FAIL), the list again at the end.

### A screen that gets stuck

Some screens, given a mode they do not take, stop showing anything until
they are turned off and on - every later mode black too, the EDID sometimes
gone. So after every no the screen goes back to the mode it was in before
calibration and is asked again: "Is the picture back?". Yes: on to the next
mode, that one a no. No, or no answer: the screen is stuck - the run ends,
nothing saved (not even the answers so far, which a stuck screen may have
made wrong), the mode put back as it was, and a SCREEN STUCK panel says
which mode did it and to turn the screen off and on. That mode goes on the
screen's skip list (`screen_cal_skip_<ID>`; never the mode it was in before)
and later runs pass over it, the intro saying so; RIGHT on the intro tries
the skipped modes too, and a run through saves the list anew.

The screen's ID is read again as the run goes. On the AR9311s, at every
step's session: another screen there, or none, ends the run, nothing
saved; none is a stuck screen, but one read is not enough to skip a mode.
On the VRX Pro another screen restarts the receiver (its hot-plug check),
which ends the run the same way; an EDID that goes with the screen still
plugged is left to the question after the no.

The steps are plain logic (`display/calibration.hpp`, host-tested), the
answers one per-screen record (`display/screen_profile.hpp`), and the display
only sets the mode it is asked for (`Display::calibrate_show`).

Not tested: whether a mode seen is shown natively. Many TVs and XR glasses
convert a 100 Hz input to their panel's 120 Hz, a frame shown twice now and
then, which LEAD cannot help. A motion test for it (a bar stepping each
refresh) was tried and dropped: inside the HUD the overlay changes only with
the video's frames, not each refresh, and a grey patch swapped each refresh
flickered on native modes too.

## On the AR9311 receivers

The same panel and steps (display/ascent_calibration.hpp, run from
app/ascent_main.cpp) over the six HDMI modes the firmware drives -
1920x1080 at 60 and 50 Hz, 1280x720 at 120, 100, 60 and 50 Hz - every one
the firmware takes, whether or not the screen's EDID lists it, where the UI
assets for its size are installed. A mode change starts the display session
again (a few seconds of black), so the run is kept across sessions and each
step's 15 s start with the session that shows it; a mode the display cannot
start at all is a no. The LT9611 bridge loses lock over frames of changing
length, so FOLLOW here trims the pixel clock instead, and its step - last, in
the mode the screen was in - moves the clock as FOLLOW does (its slew, a
ramp over each second, up and down around where it was), with no camera
needed. Not every screen takes that, so as on the VRX Pro FOLLOW is offered
only once this step saw it steady.

What it found is the screen's profile, by EDID ID as on the VRX Pro. Screen
Mode then offers every mode seen, the unlisted ones included (the screen is
allowed them at start), and hides listed ones that were not seen; Screen Mode
itself stays as it was. Arming stops it, nothing saved.

### Goggles with a built-in panel

The Ascent Goggles CX10 and the VR04 HD and HD Pro have one fixed panel,
1920x1080 at 60 Hz, that sends no EDID ID. The board gives it a fixed one
(bsp/ascent_board.hpp), so its calibration and Refresh Sync choice are kept
like any screen's; the one mode it takes is the one step. FOLLOW is tried on
the VR04 HD, whose panel is on the DSI itself. On the CX10 and the HD Pro the
panel is behind a bridge: the CX10's loses lock when the pixel clock moves,
the HD Pro's is not tested, so there FOLLOW is not offered and AUTO is LEAD.

## Back held 8 s: a screen that shows nothing

On every receiver with an HDMI output, Back held 8 s on the front panel sends
720p60, and held again 1080p60, in turn (display/screen_rescue.hpp). One beep
says 720p60, two say 1080p60, whatever ALERTS has off; the failure tone, that
it was refused. On the SteadyDigital, which has one OK/Back key and no beeper,
it is that key.

- The standard HDMI timing goes out whether the screen lists it or not: what
  the screen lists, or was picked from it, is what left it black.
- Kept at once as that screen's Screen Mode ("1280x720@60!"), with no trial:
  nobody can answer a prompt on a black screen. Screen Mode > Auto undoes it.
- Refused while armed, while Calibrate Screen runs, while the card is being
  formatted, and on a built-in panel, which takes one mode only.
- From the front panel only: a radio's keys send presses, not holds.

## Finding a mode on a new screen

Screen Mode Auto starts from what the screen's EDID lists
(display/kms/mode_follow.h; display/mode_trial.hpp on the AR9311s). Where that
is not enough:

- A mode past the EDID's own limits (pixel clock, line rate, refresh) comes
  last, on every receiver.
- AR9311s: a size and rate listed only by other timings (59.94 Hz, reduced
  blanking, a detailed timing) counts after the exact ones, 60 Hz first. An
  EDID that lists none of the receiver's modes gets 1080p60, or 720p60 where
  its limits rule 1080p60 out.
- AR9311s: another screen plugged in, or an EDID that was not there at the
  start, is noticed (display/screen_watch.hpp) and the display set up again
  for it, not while armed, recording or playing. The VRX Pro did this already.
- VRX Pro: an HDMI screen with no readable EDID gets 1080p60 where the kernel's
  made-up list has no 1080p or 720p.

## Refresh Sync

- NUDGE is removed: LEAD does the same job by moving the camera instead of the
  screen, and screens hate frame-length changes. A saved NUDGE becomes AUTO.
- New: AUTO, the default - FOLLOW where calibration saw the screen take it,
  else LEAD (which holds wherever a mode is in step, and does nothing
  elsewhere). Calibration leaves the screen on AUTO.
- FOLLOW is still tested in calibration (in the fastest listed mode).
- LEAD also holds a camera at half the screen's rate or less: a Lite's 1080p50
  or 720p50 on a 100 Hz screen, each picture shown exactly twice (60 fps there
  is shown unevenly). Calibration with such a camera leaves the fastest mode in
  step with it, 100 Hz and not 120.
- Where LEAD cannot hold, its help names the camera rates it could hold at on
  this screen ("in step at 60 or 120 fps: VIDEO > Video Mode").

The row is the same on every receiver (screen/refresh_sync_menu.hpp), and so
is LEAD (display/lead_runner.hpp, run by the VRX Pro's display lock and the
AR9311 screen). FOLLOW is offered on both only where Calibrate Screen saw the screen take
it; how it moves the screen differs:

- VRX Pro: the screen's frame length moved, offered once calibration saw the
  screen take it.
- AR9311s: the pixel clock trimmed (display/clock_lock.hpp). AUTO, where
  calibration saw it, runs it, and LEAD where the trim is pinned at its
  limit (a camera more than ~0.25% off the refresh) and LEAD can hold - a
  100 fps camera on 720p100, say - or where the screen shows each picture
  several times, which the trim does not hold: 50 fps on 100 Hz. Out of FOLLOW the trim is never moved:
  held where it is, and none at all at start where FOLLOW will not run. No
  trial on picking it: calibration already saw it steady.

## Required on a new screen

A screen with an EDID ID and no calibration on record is offered calibration
once a run, 5 s into the pictures, whatever its listed modes - Back skips it
for this run, and it is offered again next time. Until then Screen Mode Auto
uses what the screen lists and Refresh Sync AUTO is LEAD (safe: it never
touches the screen's timing).

## Caveat: the P1 Air

The P1 Air holds its camera only with the SC231AI driver that takes a frame
length range (fpvOS `screen-lock` b84b70e, not on `next` yet). Until that
lands, a P1 Air has no LEAD - and with NUDGE gone, no Refresh Sync but FOLLOW.

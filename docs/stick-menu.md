# RC Stick control: the menu on the radio's sticks

SYSTEM > RC Stick control (`stick_menu`, off by default) lets the pilot's sticks work
the menu while the aircraft is disarmed. Nothing is wired and nothing is set up
on the radio: the air unit asks the flight controller for the sticks (`MSP_RC`,
nine times a second, only while disarmed) and sends them down with the rest of
its MSP. Every receiver has it.

With Betaflight's STICK COMMANDS DISABLE mode on, the throttle may be anywhere: a
throttle that springs to its middle works too. Without the mode the keys need the
**throttle all the way down**:

| Sticks | Key |
|---|---|
| Both held in their outer bottom corners for 1 s (left stick down-left, right stick down-right) | opens the menu, or closes it: **only with Betaflight's STICK COMMANDS DISABLE mode on** |
| Right stick up, down, left, right | the arrows (they repeat while held) |
| Yaw right | OK |
| Yaw left | Back |

Between a key and the next the sticks go back to the centre.

## Set up Betaflight

In the Configurator's Modes tab, give **STICK COMMANDS DISABLE** a range on any
AUX channel, across its full width to have it always on, and save. Betaflight
then leaves the sticks alone: no OSD menu, no calibration, profile change or
save by stick, and no arming by stick.

The opening gesture needs it because those corners are Betaflight's "save", and
the way to them can be gyro calibration or a change to PID profile 3, which the
corner would then save. Without the mode the gesture does nothing; the menu
opens with the receiver's buttons, and the other keys work in it.

## Beside Betaflight's own sticks

The sticks go on reaching Betaflight, which has a menu and commands on them too.

- Its OSD menu opens with the throttle in the **middle**, yaw left and pitch up.
  With the throttle down nothing opens it. While it is open (an arming disable
  flag in `MSP_STATUS`) the sticks are left to it.
- Its commands at low throttle take the yaw to one side **and** the right stick:
  gyro calibration, PID profiles, save. The keys here are one axis each. Yaw left with the right stick thrown as
  well is still Betaflight's.
- Yaw right alone at low throttle **arms** an aircraft with no arm switch. The
  sticks are taken only where `MSP_MODE_RANGES` shows ARM on a switch.
- On a flight controller with camera control wired, pitch up at low throttle is
  one of its keys.

That is without STICK COMMANDS DISABLE; with it on, Betaflight takes none of them.
The mode is read from `MSP_MODE_RANGES` and the AUX channels in `MSP_RC`. The
flight controller is never changed from here.

## It does nothing when

the aircraft is armed; the sticks or `MSP_STATUS` are more than half a second
old; there is no arm switch; Betaflight's menu is open; the firmware is not
Betaflight; or the air unit is too old to ask for the sticks. With the menu open
the throttle up and STICK COMMANDS DISABLE off, moving a stick says so in the help text.

The logic is `ui/stick_keys.cpp`, fed by `MspOsd::sticks()`; its test holds each
gesture against Betaflight's rules. The air unit's side is kestrel-air's
`src/unit/fcpoll.c`.

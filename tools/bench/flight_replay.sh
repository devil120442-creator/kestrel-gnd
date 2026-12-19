#!/bin/sh
# A recorded flight's telemetry over the live picture on an AR9311 receiver,
# recording, and what it costs: kestrel-gnd --flight-script (ui/flight_script.hpp)
# with the script from tools/flight_script.py. Run on the receiver, with the
# runtime to test mounted at /opt/kestrel, an air unit linked (the picture
# and its recording are part of the cost) and HUD > Debug on (the
# once-a-second "hud:" line). The air unit's flight controller may stay
# connected: kestrel-gnd drops its MSP while a script runs.
#
#   RUNTIME=/mnt/sd/test.squashfs flight_replay.sh SCRIPT [SECONDS]
#
# RUNTIME: the runtime to test (default: the image's own); SECONDS: measured
# after REC starts (default 60); HOLD_US: the canopy figures' hold in us
# (0: none, for the comparison; default the runtime's own, 250000);
# OVERLAY_LEVEL: the overlay track's zlib level (default the runtime's own, 3).
#
# REC starts by itself when the script arms (DVR > Record on Arm); press
# REC otherwise. Fails over the limits, each overridable:
#   MAX_GND_AVG  kestrel-gnd's average, % of a core        (default 85)
#   MAX_GND_P90  in 9 seconds of 10, at most               (default 100)
#   MAX_REPLACED pictures replaced on the screen, a minute (default 120)
# On a P1 Nano VRX, 12-19, the 15:11 tricks flight (cfe781c6 + the hold):
# kestrel-gnd 80-82%, 9 s of 10 under 91-95%, replaced 87-110 a minute run
# to run; with HOLD_US=0 82-84%, under 97-101%, 78-105.
# The service is started again at the end, on the image's runtime.
set -u
SCRIPT=${1:?usage: flight_replay.sh SCRIPT [SECONDS]}
SECS=${2:-60}
MAX_GND_AVG=${MAX_GND_AVG:-85} MAX_GND_P90=${MAX_GND_P90:-100} MAX_REPLACED=${MAX_REPLACED:-120}
[ -r "$SCRIPT" ] || { echo "no $SCRIPT"; exit 2; }
OUT=${OUT:-/mnt/sd/bench}; mkdir -p "$OUT"
LOG=$OUT/flight-replay-$(date +%H%M%S).log
RUN=/run/kestrel-gnd/bench-run

/etc/init.d/S60kestrel-gnd stop >/dev/null 2>&1   # unmounts /opt/kestrel too
RUNTIME=${RUNTIME:-/usr/share/kestrel/runtime.squashfs}
mount -t squashfs -o loop,ro "$RUNTIME" /opt/kestrel || { echo "cannot mount $RUNTIME"; /etc/init.d/S60kestrel-gnd start; exit 1; }
# The service's wrapper, its own options kept and ours added after them.
sed 's/^set --$/:/' /usr/bin/kestrel-gnd-run > "$RUN" && chmod +x "$RUN"
if [ -n "${HOLD_US:-}" ]; then export KESTREL_FIGURE_HOLD_US=$HOLD_US; fi
if [ -n "${OVERLAY_LEVEL:-}" ]; then export KESTREL_OVERLAY_LEVEL=$OVERLAY_LEVEL; fi
"$RUN" --flight-script "$SCRIPT" > "$LOG" 2>&1 &
sleep 3
P=$(pidof kestrel-gnd) || { echo "kestrel-gnd did not start:"; tail -20 "$LOG"; umount /opt/kestrel; /etc/init.d/S60kestrel-gnd start; exit 1; }
# Then the service again, on the image's own runtime (its start mounts it).
trap 'kill $P 2>/dev/null; sleep 2; umount /opt/kestrel 2>/dev/null; /etc/init.d/S60kestrel-gnd start >/dev/null 2>&1' EXIT
echo "kestrel-gnd $P from $RUNTIME, log $LOG"

i=0
# The recording's encoder opening: REC is on (a refused REC logs no such line).
while ! grep -qE "^rec encoder: .*opened in" "$LOG"; do
    sleep 1; i=$((i+1))
    [ $i -eq 20 ] && echo "waiting for REC (press REC if the script does not arm)..."
    [ $i -gt 300 ] && { echo "FAIL: no REC in 5 minutes"; exit 1; }
done
n1=$(grep -c "" "$LOG")
echo "REC on; measuring $SECS s"
stat_of() { set -- $(cat /proc/$P/stat); echo "${14} ${15}"; }
set -- $(stat_of); u0=$1 s0=$2
sleep "$SECS"
kill -0 $P 2>/dev/null || { echo "FAIL: kestrel-gnd exited"; tail -20 "$LOG"; exit 1; }
set -- $(stat_of); u1=$1 s1=$2
HZ=100
GND=$(( (u1-u0+s1-s0) * 100 / (HZ*SECS) ))

tail -n +$n1 "$LOG" | awk -v gnd=$GND -v secs=$SECS -v ma=$MAX_GND_AVG -v mp=$MAX_GND_P90 -v mr=$MAX_REPLACED '
 /^hud: 1.0 s/ { match($0,/kestrel-gnd [0-9]+%/); g[n++]=substr($0,RSTART+12,RLENGTH-13)+0
                 match($0,/kestrel-hud [0-9]+%/); h+=substr($0,RSTART+12,RLENGTH-13)
                 match($0,/[0-9]+ sent/); sent+=substr($0,RSTART,RLENGTH-5) }
 /late flips/ { match($0,/replaced [0-9]+/); rp+=substr($0,RSTART+9,RLENGTH-9) }
 /last picture [0-9]+ ms ago/ { match($0,/last picture [0-9]+/); x=substr($0,RSTART+13,RLENGTH-13)+0; if(x>fz) fz=x }
 END {
   for(i=0;i<n;i++) for(j=i+1;j<n;j++) if(g[j]<g[i]) {t=g[i];g[i]=g[j];g[j]=t}
   p90 = n ? g[int(n*9/10) < n ? int(n*9/10) : n-1] : -1
   rpm = rp*60/secs
   printf "kestrel-gnd %d%% of a core (9 s of 10 under %d%%) | kestrel-hud %d%% | HUD sent %.1f/s | replaced %.0f a minute | longest freeze %d ms\n",
          gnd, p90, n ? h/n : -1, n ? sent/n : -1, rpm, fz
   if (!n) { print "FAIL: no hud: lines (HUD > Debug off?)"; exit 1 }
   bad = 0
   if (gnd > ma) { printf "FAIL: kestrel-gnd %d%% > %d%%\n", gnd, ma; bad=1 }
   if (p90 > mp) { printf "FAIL: kestrel-gnd over %d%% in more than a tenth of the seconds\n", mp; bad=1 }
   if (rpm > mr) { printf "FAIL: %.0f pictures replaced a minute > %d\n", rpm, mr; bad=1 }
   if (!bad) print "PASS"
   exit bad }'

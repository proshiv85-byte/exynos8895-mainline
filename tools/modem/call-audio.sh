#!/bin/sh
# Route a voice call through the A-Box (needs the call audio kernel support):
#   call-audio.sh on|off        (run by shannond when a call starts and ends)
# The voice firmware moves the samples between the CP and the call DMAs; the
# main playback and capture streams have to run so that UAIF0 is clocked.
# OUT (Earpiece, Speaker, Headphone) and EARVOL (HPOUT3, 128 = 0 dB).
D=/sys/kernel/debug/abox
S=/run/call-audio
U=$(id -u armtix 2>/dev/null)
pa() { [ -n "$U" ] && su armtix -c "XDG_RUNTIME_DIR=/run/user/$U $*" 2>/dev/null; }

case $1 in
on)
	[ -e $S.pids ] && exit 0
	amixer -c dream cget name=Output | sed -n "s/.*: values=//p" > $S.output
	pa pactl suspend-sink speaker 1
	sleep 0.3
	amixer -c dream -q cset name=Output "${OUT:-Earpiece}"
	amixer -c dream -q cset name="HPOUT3 Digital Volume" "${EARVOL:-140},${EARVOL:-140}"
	echo vss > $D
	aplay -q -D hw:dream,0 -f S16_LE -r 48000 -c 2 /dev/zero & echo $! > $S.pids
	arecord -q -D hw:dream,0 -f S16_LE -r 48000 -c 2 /dev/null & echo $! >> $S.pids
	sleep 0.5
	echo call > $D
	;;
off)
	[ -e $S.pids ] || exit 0
	echo nocall > $D
	kill $(cat $S.pids) 2>/dev/null
	rm -f $S.pids
	sleep 0.3
	[ -s $S.output ] && amixer -c dream -q cset name=Output "$(cat $S.output)"
	pa pactl suspend-sink speaker 0
	;;
*)
	echo "usage: $0 on|off" >&2
	exit 1
	;;
esac

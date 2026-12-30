#!/bin/sh
# Route a 2G/CS voice call through the A-Box (needs exynos8895-abox voice=1):
#   call-audio.sh on|off        (run by shannond when a CS call starts and ends)
# The voice firmware moves the samples between the CP and the call DMAs while
# /sys/kernel/debug/exynos8895-abox/call is held open; the main playback and
# capture streams have to run so that UAIF0 is clocked.
# OUT (Earpiece, Speaker, Headphones) and EARVOL (HPOUT3, 128 = 0 dB).
D=/sys/kernel/debug/exynos8895-abox/call
S=/run/call-audio
USER_NAME=${AUDIO_USER:-armtix}
U=$(id -u "$USER_NAME" 2>/dev/null || true)
pa() {
	[ -n "$U" ] || return 0
	su "$USER_NAME" -c "XDG_RUNTIME_DIR=/run/user/$U $*" 2>/dev/null || true
}
suspend_pa() {
	for s in $(pa "pactl list short sinks" | awk '{print $2}'); do
		pa "pactl suspend-sink $s $1"
	done
	for s in $(pa "pactl list short sources" | awk '$2 !~ /\.monitor$/ {print $2}'); do
		pa "pactl suspend-source $s $1"
	done
}
get_ctl() { amixer -c dream cget name="$1" | sed -n 's/^ *: values=//p'; }

case ${1:-} in
on)
	[ -e "$D" ] || exit 0
	[ -e "$S.pids" ] && exit 0
	get_ctl Output > "$S.output"
	get_ctl "HPOUT3 Digital Volume" > "$S.earvol"
	# Free both playback and capture PCMs (imsd/VoLTE needs a mic source in PA)
	suspend_pa 1
	n=0
	while [ "$n" -lt 10 ] && grep -qv closed /proc/asound/dream/pcm0*/sub0/status 2>/dev/null; do
		sleep 0.1
		n=$((n + 1))
	done
	# The driver starts call DMAs on UAIF0 (Earpiece or Headphones)
	init_out=${OUT:-Earpiece}
	[ "$init_out" = Speaker ] && init_out=Earpiece
	amixer -c dream -q cset name=Output "$init_out"
	amixer -c dream -q cset name="HPOUT3 Digital Volume" "${EARVOL:-140},${EARVOL:-140}"
	aplay -q -D hw:dream,0 -f S16_LE -r 48000 -c 2 /dev/zero & p_play=$!
	arecord -q -t raw -D hw:dream,0 -f S16_LE -r 48000 -c 2 /dev/null & p_rec=$!
	sleep 0.3
	( exec 3< "$D" && exec sleep 86400 ) & p_call=$!
	printf '%s %s %s\n' "$p_call" "$p_play" "$p_rec" > "$S.pids"
	if [ "${OUT:-}" = Speaker ]; then
		sleep 0.1
		amixer -c dream -q cset name=Output Speaker
	fi
	;;
off)
	[ -e "$S.pids" ] || exit 0
	read -r p_call p_play p_rec < "$S.pids" || true
	# Close the call debugfs fd first so call DMAs stop before UAIF0
	[ -n "${p_call:-}" ] && kill "$p_call" 2>/dev/null || true
	sleep 0.1
	for p in "${p_play:-}" "${p_rec:-}"; do
		[ -n "$p" ] && kill "$p" 2>/dev/null || true
	done
	rm -f "$S.pids"
	sleep 0.2
	[ -s "$S.earvol" ] && amixer -c dream -q cset name="HPOUT3 Digital Volume" "$(cat "$S.earvol")"
	# Leave Headphones alone if plugged in during the call (Output value 0)
	if [ -s "$S.output" ] && [ "$(get_ctl Output)" != 0 ]; then
		amixer -c dream -q cset name=Output "$(cat "$S.output")"
	fi
	rm -f "$S.earvol" "$S.output"
	suspend_pa 0
	;;
*)
	echo "usage: $0 on|off" >&2
	exit 1
	;;
esac

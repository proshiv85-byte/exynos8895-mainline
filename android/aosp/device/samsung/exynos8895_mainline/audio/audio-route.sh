#!/vendor/bin/sh
# Codec routes of the mainline card "dream", as rootfs/armtix-audio sets them
# on Linux: AIF1 to the headphones (HPOUT2) and the earpiece (HPOUT3/OUT3),
# the main mic (IN3L) to both capture channels. Speaker vs. headphones follows
# the jack in the kernel ("Output" control).
for i in $(seq 1 60); do
	[ -e /proc/asound/dream ] && break
	sleep 0.5
done
[ -e /proc/asound/dream ] || { log -t audio-route "no card dream"; exit 1; }
m() { /system/bin/tinymix -D 0 "$1" "$2" || log -t audio-route "failed: $1 = $2"; }
m "HPOUT2 Digital Switch" 1
m "HPOUT2L Input 1" AIF1RX1
m "HPOUT2R Input 1" AIF1RX2
m "HPOUT3 Digital Switch" 1
m "HPOUT3L Input 1" AIF1RX1
m "HPOUT3L Input 2" AIF1RX2
m "HPOUT3L Input 1 Volume" 26
m "HPOUT3L Input 2 Volume" 26
m "OUT3 Demux" HPOUT4
# loudspeaker amp at Samsung's gain (+13 dB). Samsung runs it with the
# limiter off behind Maxim DSM speaker protection; without DSM the amp's
# limiter (ALC, on by default) stays on.
m "Speaker Volume" 20
# main mic, without the DC step at the start of a recording
m "IN3L HPF Switch" 1
m "IN3L Digital Volume" 140
m "AIF1TX1 Input 1" IN3L
m "AIF1TX2 Input 1" IN3L
log -t audio-route "routes set"

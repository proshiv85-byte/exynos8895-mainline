#!/bin/sh
# Boot the CP and bring up LTE data on rmnet0 (APN=internet by default).
#   tools/modem/modem-up.sh            (on the phone, after setup.sh)
# With MM=1 ModemManager takes over once the radio is on: registration,
# calls, SMS, and data (mmcli -m any --simple-connect="apn=internet").
# Needs the samsung-shannon module and /root/modem/{shannond.py,shc,efs,
# radio.conf} (setup.sh); shannond boots the CP from RADIO.
APN=${APN:-internet}
D=/root/modem
. $D/radio.conf
PATH=$D:$PATH
# ModemManager lets go of the AT port first
rc-service -q modemmanager status 2>/dev/null && rc-service -q modemmanager stop
pkill -f "^python3 $D/shannond.py"; pkill -x cbd; sleep 1
modprobe -r samsung_shannon 2>/dev/null; modprobe samsung_shannon || exit 1
for i in $(seq 1 20); do [ -e /dev/umts_boot0 ] && break; sleep 0.2; done

rm -f $D/shannond.log
RADIO=$RADIO NV=$D/efs/nv_data.bin setsid python3 $D/shannond.py </dev/null >$D/shannond.out 2>&1 &

# wait for the SIM, then radio on and the data profiles
for i in $(seq 1 40); do shc status 2>/dev/null | grep -q "sim 0x8[23]" && break; sleep 1; done
shc status | grep -q "sim 0x8[23]" || { echo "no SIM ready"; shc status; exit 1; }
shc "radio on" "mobiledata on" "pdp define 1 $APN" "pdp lte 1 $APN" >/dev/null
sleep 3
# loose reverse path filter: replies on rmnet0 for sockets bound to it
# while the default route stays elsewhere
sysctl -qw net.ipv4.conf.rmnet0.rp_filter=2

if [ "$MM" = 1 ]; then
	# the AT port appears once the CP is online
	rc-service modemmanager restart >/dev/null
	for i in $(seq 1 30); do mmcli -m any >/dev/null 2>&1 && break; sleep 1; done
	mmcli -m any -e
	for i in $(seq 1 30); do mmcli -m any | grep -q "state: registered\|state: connected" && break; sleep 1; done
	mmcli -m any | grep -E "  state|operator name|access tech|signal"
	exit
fi
AT_TIMEOUT=10 shc "at AT+CFUN=1" "at AT+CREG=2" "at AT+CEREG=2" "at AT+CLIP=1" >/dev/null
shc "at AT+COPS=0" >/dev/null
for i in $(seq 1 30); do shc "at AT+CEREG?" "at AT+CREG?" | grep -q "REG: 2,[15]" && break; sleep 2; done
shc "pdp up 1" >/dev/null
for i in $(seq 1 15); do shc status | grep -q "calls {1:" && break; sleep 1; done
shc "at AT+COPS?" "at AT+CEREG?" status | grep -e "+C" -e sim

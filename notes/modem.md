# Modem (Shannon CP)

State 2026-11-28: the CP boots on mainline, registers on LTE, and mobile data
works on `rmnet0` (13.5 Mbit/s down, ~1 Mbit/s up on my indoor test, ping
15–30 ms). AT commands work. Since 2026-12-14 ModemManager drives the modem (own
plugin, see below): registration, voice calls and mobile data. Call audio
(downlink, earpiece) works on the `wip-call-audio` kernel branch, not merged
yet. Since 2026-12-27 also texts both ways, answering calls and suspend with
the CP up (a call or a text wakes the phone), tested on a Galaxy S8 with an EE
SIM and on the S8+. The call uplink (mic) through the CP on this
kernel is untested and PIN entry is missing. Voice over LTE works since
2026-12-29 and doesn't use the CP for the sound, see
[Voice over LTE](#voice-over-lte).

## Pieces

- **Kernel**: `drivers/misc/samsung-shannon.c` (`CONFIG_SAMSUNG_SHANNON_MODEM`),
  node `modem@15b40000` in `exynos8895.dtsi`, enabled in the board DT with
  the `modem_if@f4c00000` carve-out and the HW-revision straps. It does what
  Samsung's `modem_v1` + `mcu_ipc` + `pmu-cp` drivers do, with the same user
  space ABI:
  - CP power through the secure monitor (`SMC 0x82000700` READ/WRITE_CTRL on
    CP_CTRL_S/NS) and the PMU reset sequencer
  - the AP↔CP mailbox (MCU_IPC at 0x15b40000, SPI 97)
  - `/dev/umts_boot0` with the vendor ioctls (XMIT_BOOT, SECURITY_REQ,
    MODEM_ON, BOOT_ON/OFF, DL_START, STATUS, ...): Samsung's `cbd` or
    `shannond.py` boot the CP
  - the SBD ring buffers in the IPC region (same layout as the vendor
    driver, 8 link channels), the legacy boot queue, the zerocopy DL ring of
    the packet data channel (the CP always uses it as zerocopy: each DL slot
    holds a u64 offset into the ZMB area)
  - character devices `umts_ipc0/1` (Samsung IPC), `umts_rfs0` (RFS),
    `umts_router` (AT), `umts_csd`, `umts_dm0`, `umts_ramdump0` and raw-IP
    netdevs `rmnet0..7`
  - debugfs `shannon/rings` (ring pointers), module parameter `dump_rx`
- **User space** ([`tools/modem/`](../tools/modem)):
  - `setup.sh` (once, on the phone): finds RADIO (`radio.conf`) and copies
    EFS to `/root/modem/efs` (the CP's NV lives in `efs/nv_data.bin`; the
    real EFS is only mounted read-only)
  - `modem-up.sh`: loads the module, starts `shannond.py` (which boots the
    CP from RADIO, the sequence below, ~4 s), turns
    the radio on, sets the APN (`APN=internet` default) and brings up the
    data call; `rmnet0` gets the address, DNS servers go to
    `/run/shannon-rmnet0.dns`
  - `shannond.py`: owns ipc0/rfs0/router, answers the CP's NV reads/writes,
    logs all IPC to `/root/modem/shannond.log`; `shc` talks to it
    (`shc "at AT+CSQ" status "pdp up 1"`)
  - routing is left alone: use `ping -I rmnet0`, `curl --interface rmnet0`,
    or add a default route via `rmnet0` yourself

## Boot sequence (what cbd does, strace + driver log; `shannond.py` does the same)

1. reads the TOC of RADIO (`sda10`): BOOT → CP 0x40000000 (= AP 0xf4c00000),
   MAIN → +0x10000, VSS → +0x7a00000, NV (`/efs/nv_data.bin`) → +0x5900000
2. `SECURITY_REQ` mode 2 (re-init), `XMIT_BOOT` for each part,
   `SECURITY_REQ` mode 0 with the BOOT and MAIN sizes: the secure world
   checks the signatures and opens the memory to the CP (returns 0)
3. `MODEM_ON` (mailbox status words, PMU power-up), `BOOT_ON` (waits for
   the CP status bits), `DL_START` (boot magic), `BOOT_OFF` (waits for
   PHONE_START)
4. the CP sends `INIT_START`: the AP builds the SBD descriptors and answers
   `PIF_INIT_DONE`; then `PHONE_START` every 100 ms until `INIT_END`, which
   goes out once `umts_ipc0` and `umts_rfs0` are both open
   (between DL_START and BOOT_OFF: a handshake on `umts_boot0` itself,
   write u32 `0x900d` → read `0xa00d`, write `0x9f00` → read `0xaf00`;
   cbd sends the images in 62 KiB XMIT_BOOT chunks, one call per image
   works as well; NV is `nv_data.bin`, 1 MiB, at CP 0x45900000)
5. cbd keeps `umts_boot0` open to watch for crashes; after BOOT_OFF it
   clears the CP boot log (`CLR_CP_BOOTLOG`). Its other steps don't matter
   on mainline: a 5 s wait for an Android NV property, the dual-SIM
   setting from `/efs/factory.prop` (the driver sets single SIM)

## Protocols

- **IPC** (`umts_ipc0`): Samsung IPC as in libsamsung-ipc: header
  `{u16 len, u8 mseq, u8 aseq, u8 group, u8 index, u8 type}`; requests EXEC 1
  / GET 2 / SET 3, answers RESP 2 / NOTI 3; generic response `0x8001` =
  `{group, index, type, u16 code}` (0x8000 = OK). Layouts below are from
  libsec-ril's `IpcProtocol41*::IpcTx*`:
  - `01 07` PHONE_STATE EXEC `{u16 0x0202 normal | 0x0001 LPM}`
  - `0d 1d` mobile data setting SET `{on, roaming}`
  - `0d 01` define PDP context SET (134 B): `{1, cid, type 2=IPv4, apn[101], 0[23]}`
  - `0d 14` LTE attach profile SET (337 B): `{1, id, type, apn[101], 0[23],
    user[100], password[100], auth, roaming type 2, 0}`; without it the LTE
    attach never completes (`+CEREG: 2,2`)
  - `0d 04` PDP context SET (248 B): `{state 1=up 0=down, cid, u32 auth flags,
    user[100], password[100], ...}`
  - `0d 09` NOTI IP configuration: `{cid, ?, ?, ip[4], dns1[4], dns2[4], ...}`;
    data for cid N then flows on PS channel 9+N (`rmnet(N-1)`)
  - `05 01` NOTI SIM status (0x80 no card, 0x82 init done, 0x83 phonebook done)
- **RFS** (`umts_rfs0`): `{u32 len, u8 cmd, u8 id}`, a byte stream (frames are
  split over several reads). cmd 1 NV read `{off, len}` → `{1, off, len, data}`,
  2 NV write `{off, len, data}` → `{1, off, len}`, 0x11 open file
  `{flags, len, path}` → `{fd, errno}` (the CP asks for `CP_AUDIO_SLSI.bin`
  and an ID `\x01`, OMC data under `/vendor/etc`; answered ENOENT for now),
  3 read, 4 write, 5 lseek, 6 close, 7 put, 8 get, 9 rename, 0x0a file info,
  0x0b delete, 0x0c mkdir, 0x13 file info by handle, 0x14 create, 0x15 NV
  write all, 0x16 NV buffer start/end, 0x17 NV restore (from
  `Nv::ProcessRfsMessage`'s jump table)
- **AT** (`umts_router`): 3GPP AT commands (`ATI`, `+CGSN`, `+CPIN?`,
  `+CFUN`, `+COPS`, `+CREG`/`+CEREG`, `+CGDCONT`, `+CGACT`, `+CGPADDR`, ...).
  `AT+CFUN=1` only sticks after the IPC phone state is "normal" and the SIM
  is ready; contexts brought up with `AT+CGACT` are not routed to `rmnet`
  (activate through IPC `0d 04` instead)

## Voice calls

Call control works with plain AT commands on `umts_router` (`shc "dial
<number>"`, `answer`, `hangup` = `ATD<number>;`, `ATA`, `AT+CHUP`). Tested on
Kyivstar (2G voice, `CREG: 2,1`, AcT 0) by calling the free service number:

- `ATD466;` returns `OK` at once; `AT+CLCC` returns ERROR while dialing, then
  `+CLCC: 0,1,0,1,0,"466",0` once connected (stat 0 = active)
- the CP reports each change as IPC `02 05` (call status): `type, id, ?,
  status, ?, end cause`. Seen: status 1 dialing (first with id 0, then the
  real id 1), 3 connected (~5 s later), 4 released with cause 5 after
  `AT+CHUP`. `shannond` logs them as `voice call N: ...` and lists the calls
  in `status`
- `AT+CLIP=1` and `AT+CRC=1` are accepted (caller ID / ring type for
  incoming calls: not tried yet); `AT+CSVM?` (voicemail number) is not
  supported

Call audio, from the vendor kernel and audio HAL (`/vendor/etc/mixer_paths.xml`):
the HAL starts two ABOX streams marked `"call"` in the DT, `baseband_link` 4
= RDMA4 (downlink, CP → AP) and `baseband_capture_link` 10 = WDMA2 (uplink),
without feeding them: the voice processing firmware (VSS, loaded with the CP
image into the CP's shared memory, IOVA 0xA0000000 for the ABOX) connects them to
the CP. `route-cp-tx` sets `ABOX NSRC1 = UAIF0` (mic → WDMA2); the downlink
uses the normal playback route to UAIF0 and the device path (`incall_nb-handset`
= `route-playback` + `dev-handset-left-ch`, the earpiece). The vendor
`abox-vss` driver only clears a magic word at `cp_size + 0x500000` in the
shared memory.

## Voice over LTE

The CP only carries the packets of a VoLTE call; the signalling and the voice
run on the application processor, as in Samsung's imsservice. The sound is
normal playback and capture, so it doesn't need the CP's call audio path.
`tools/modem/imsd.py` is the client, `imsc` its command line:

    AUDIO_USER=<who runs PulseAudio> python3 tools/modem/imsd.py &
    tools/modem/imsc status | dial <number> | answer | hangup | dtmf <keys>

On Android the dialer drives it through a radio service, see
[android/aosp](../android/aosp/README.md). On Linux it needs shannond and ModemManager running (the IMSI and IMEI come from
there), `CONFIG_XFRM_USER`, `CONFIG_INET_ESP` and `CONFIG_CRYPTO_NULL` in the
kernel (in `config/exynos8895.fragment`), iproute2, the PulseAudio tools,
opencore-amr, and vo-amrwbenc for HD voice (`libvo-amrwbenc.so.0`, installed
or next to `imsd.py`; without it calls use narrowband AMR). PulseAudio needs a
real microphone source (`module-alsa-source device=hw:0,0`): the monitor of
the speaker is never used, and without a source the call sends silence.

How a registration goes:

- `pdp ims 2` defines a context with the APN `ims`. The last byte of
  DefinePdpContext asks for the call servers (P-CSCF): 1 IPv4, 2 IPv6, 3 both.
  Their IPv4 addresses are in the IP configuration (`0d09`) from byte 30 of
  the packet, three at most (`pdp pcscf 2`). The connection is `rmnet1`.
- The first REGISTER gets a 401 with RAND and AUTN. The SIM answers through
  IPC `05 09` (`aka <RAND> <AUTN>`): type 2 for the USIM, then RAND and AUTN,
  each with its length; the answer has RES, CK and IK. AT+CSIM is refused.
- IK keys four ESP states in transport mode (3GPP TS 33.203), RES is the
  password of the second REGISTER (AKAv1-MD5).
- The network sends requests over UDP to our server port. The answers have to
  leave from the client port to its server port. Sent back to where the
  request came from they are lost: the network repeats the INVITE and then
  rings the phone over the older network.

The microphones are quiet, and Samsung's call software raises the level; imsd
has a level control for that (up to 32 dB, after a 150 Hz high-pass). It logs the level of the speech at
the end of a call.

When the SIM answers a challenge with a resynchronisation (its counter is ahead
of the network's), its AUTS goes back in another REGISTER, and the network sends
a new challenge (RFC 3310).

Limits: IPv4 only, one call at a time, no ringing or dialer on Linux, no
handover to the older networks, and no emergency calls
(`imsc` refuses the numbers it knows). Tested on one network.

## ModemManager

The AT channel is also a WWAN AT port, `/dev/wwan0at0`, while the CP is
online; ModemManager finds it by itself. The generic plugin doesn't work with
this CP, so [`tools/modemmanager`](../tools/modemmanager) has a `shannon`
plugin, built on the phone against the source of the installed ModemManager
(`build-plugin.sh`, needs `glib2-devel`; the daemon's object layouts depend
on its build options, so they match the distribution's). What it changes:

- no `ATZ` when enabling (`+CME ERROR: 100`), voice support without the
  `ATH` check (`+CME ERROR: 3` without a call)
- LTE capability: the generic checks find only GSM/UMTS, then ModemManager
  doesn't follow the EPS registration and stays "searching" whenever the CS
  registration drops
- drops the `CLIR:255` line in the `ATD` response and the bare `CONNECT`
  the CP sends when a call connects (ModemManager took it as a command reply)
- the call list comes from shannond (IPC `02 05` / `02 02`), not `+CLCC`:
  that fails until a call is active and then reports an outgoing voice call
  as incoming data
- data: the bearer asks shannond to activate context 1 over IPC (`pdp up`)
  and reports `rmnet0` with the address the CP sends (static IPv4, /32)

Use: `MM=1 tools/modem/modem-up.sh` (shannond sets up the radio and the LTE
profile, then ModemManager takes over), then `mmcli -m any
--simple-connect="apn=internet"`, `mmcli -m any
--voice-create-call="number=..."` and `mmcli -o <call> --start`.
`modemmanager.initd` is an OpenRC service. It starts ModemManager with
`--test-quick-suspend-resume`: otherwise ModemManager drops the modem before
each sleep and adds it again, disabled, after it, and without NetworkManager
nothing enables it. The CP's own reports (`0f36`, `0805`) still wake the phone
about 10 s after the last data. shannond runs
`tools/modem/call-audio.sh` when a call starts and ends (WIP kernel only).

Call audio limits: the voice firmware on the ABOX meets the CP once per
firmware boot, so after a CP restart call audio needs a reboot. Booting the
ABOX firmware again while the CP runs hangs the phone.

## Next

- serve the RFS file requests (OMC/audio data), write NV back to EFS safely
  (and `nv_data.bin.md5`)
- call audio: from the `wip-call-audio` branch into proper code (ALSA or
  driver-side call routing), uplink test, ABOX restart for a new CP
- VoLTE: start at boot, ringing, key presses, other networks
- a dialer (Plasma Dialer or GNOME Calls, not packaged on ARMtix)
- CP crash handling (CRASH_EXIT, watchdog), suspend with the CP running
  (wakelock/status bits), DT binding and cleanup for upstream

# AOSP 17 on the mainline kernel

> [!WARNING]
> **Experimental.** A plain AOSP 17 build for the Exynos 8895 phones, running
> on this repository's mainline kernel instead of Samsung's 4.4. Developed on
> the S8+; the same images also run on the S8 (touch, cameras, Wi-Fi,
> Bluetooth and auto-rotate tested) and boot on the Note 8 (front camera
> tested, the rest not yet; no rear cameras). userdebug, SELinux permissive.
> Flashing it replaces SYSTEM, VENDOR and BOOT: keep TWRP and backups at hand.

Unlike [`../README.md`](../README.md) (the stock dream2lte ROM booted on
mainline, SYSTEM and VENDOR untouched), this is AOSP built from source with an
own device tree, [`device/samsung/exynos8895_mainline`](device/samsung/exynos8895_mainline)
(lunch target `aosp_exynos8895_mainline-cp2a-userdebug`):

- the mainline kernel and its modules ([`build-kernel.sh`](build-kernel.sh),
  [`kernel.fragment`](kernel.fragment)), in a boot image with the AOSP ramdisk
  and Samsung's DTBH `dt.img`, as S-Boot wants it
- graphics: Mesa panfrost (built by `android/gfx/build.sh`), minigbm gralloc
  ([`patches/`](patches)), drm_hwcomposer (HWC3)
- AOSP's default HALs where they fit the hardware: the AIDL audio HAL on the
  mainline ALSA card, the Bluetooth HAL on `hci0`, Wi-Fi through nl80211 and
  wpa_supplicant, plus own pieces: a sensors HAL on the sensor hub's IIO
  devices ([`sensors`](device/samsung/exynos8895_mainline/sensors)), Samsung's
  `lhd` in a chroot ([`shub`](device/samsung/exynos8895_mainline/shub)),
  `bt-addr` ([`bt`](device/samsung/exynos8895_mainline/bt)), the codec routing
  ([`audio`](device/samsung/exynos8895_mainline/audio)), and a radio service
  ([`radio`](device/samsung/exynos8895_mainline/radio)) in front of the modem
  and VoLTE daemons of [`tools/modem`](../../tools/modem)

## Status

| | State |
|---|---|
| Display, touch, GPU | works; every frame is GPU-composed (one plane for drm_hwcomposer) |
| Wi-Fi | works |
| Bluetooth | works: pairing, A2DP headphones |
| Audio | loudspeaker and main mic work; headphones untested; earpiece in calls |
| Sensors | works: auto-rotate, auto-brightness, proximity |
| Charging, USB (adb) | works; Android's suspend drops the USB connection (no VBUS wakelock): `settings put global stay_on_while_plugged_in 7` |
| Cameras | rear (12 MP sensor, binned to 2016x1512) and front (1632x1224) at 30 fps through the hardware ISP, autofocus, tap to focus; video 1080p (rear) and 720p (front) with sound, 15 fps in the dark with the front camera |
| Modem | works on the S8+: SIM, LTE, mobile data, and calls over VoLTE from the dialer (earpiece, loudspeaker). Outgoing and incoming calls and texts tested on one network. No hold or second call. Without VoLTE there are no calls, and **emergency calls have no sound** |
| Vibration | own HAL on the PMIC's motor ([`vibrator`](device/samsung/exynos8895_mainline/vibrator)); in the build, not confirmed with a ringing call yet |
| Fingerprint, screen lock | works on the S8+: enrolment and unlocking, with Samsung's Gatekeeper and Keymaster in the TEE ([`tee`](device/samsung/exynos8895_mainline/tee), [notes](../../notes/fingerprint.md)); not tried on the S8 and Note 8 |
| GPS | satellites and positions reach apps on the S8+, through Samsung's `gpsd` and HAL library behind AOSP's HIDL service ([`gnss`](device/samsung/exynos8895_mainline/gnss), [notes](../../notes/gnss.md)); how accurate they are is untested. No network assistance, so the first position takes longer; not tried on the S8 and Note 8 |
| NFC | not yet |

## Building

The firmware and `lhd` come from Samsung's stock VENDOR partition, which the
flashed `vendor.img` replaces: collect them first.

1. `out/aosp-firmware/`: the files [`tools/twrp/update-binary`](../../tools/twrp/update-binary)
   copies from VENDOR (Wi-Fi, Bluetooth, audio, video decoder, rear camera
   companion), under the same names, plus `exynos8895_acpm_dvfs.fw`
   ([`tools/get-firmware.sh`](../../tools/get-firmware.sh)), and the camera
   ISP's from the same VENDOR `firmware/`: `fimc_is_lib.bin`,
   `fimc_is_rta_2l2_3h1.bin`, `setfile_2l2.bin`, `setfile_3h1.bin`.
2. `android/aosp/get-shub.sh <rom vendor.img> <rom system.img> <samsung kernel source>`:
   `lhd` and the libraries it runs on into `out/aosp-shub/root`, the hub patch
   into `out/aosp-firmware`.
3. `android/aosp/get-tee.sh <rom vendor.img> <rom system.img> <stock libcrypto.so>`:
   Samsung's secure world services and trustlets into `out/aosp-tee`.
4. `android/aosp/get-gnss.sh <rom vendor.img>`: Samsung's GNSS daemon and its HAL
   library into `out/aosp-gnss`.
5. `android/gfx/build.sh` (Mesa), `tools/libcamera/build-android.sh` (libcamera),
   `android/aosp/build-kernel.sh` (kernel, modules, the ISP module).
6. `android/aosp/build.sh <aosp 17 tree> -j8`: copies the device tree and the
   prebuilts into the AOSP tree (`setup.sh`, also applies `patches/`), builds,
   and packs `boot-sboot.img`. Full parallelism ran out of memory with 30 GB of RAM.

## Flashing (from TWRP)

    OUT=<aosp>/out/target/product/exynos8895_mainline
    adb push $OUT/vendor.img $OUT/boot-sboot.img /tmp/
    adb shell 'P=/dev/block/platform/11120000.ufs/by-name
               simg2img /tmp/vendor.img $P/VENDOR &&
               dd if=/tmp/boot-sboot.img of=$P/BOOT bs=1M &&
               rm /tmp/*.img'
    adb push $OUT/system.img /tmp/
    adb shell 'P=/dev/block/platform/11120000.ufs/by-name
               simg2img /tmp/system.img $P/SYSTEM &&
               rm /tmp/system.img'

`/tmp` is in memory: once Android has used `/data`, the 4.4 kernel of TWRP can't
mount it for writing (fs-verity), and files pushed to `/data` are lost.

`system.img` and `vendor.img` are sparse images: write them with `simg2img` or
TWRP's Install Image, not with `dd`.

Or as one zip for TWRP, for the S8+, the S8 and the Note 8:

    android/aosp/make-twrp-zip.sh $OUT/boot-sboot.img $OUT/system.img $OUT/vendor.img

It checks the model, the partitions and the images before it writes anything,
and verifies each partition afterwards. It needs a VENDOR partition and an ext4
`/data`, which it leaves alone. Tested on the S8+ as an update. The zip contains Samsung's
firmware: don't publish it.

`/data` is USERDATA, unencrypted ext4. Coming from another system, or from a
build without the fingerprint sensor (its keys and screen lock don't work with
the TEE), format it first (TWRP: Wipe, Format Data). If it was F2FS, change it to ext4 (Wipe,
Advanced Wipe, Data, Repair or Change File System): the kernel has no F2FS, and
Android then stays at the boot animation forever. Both erase the phone's data.

## Root: KernelSU Next

    git clone https://github.com/KernelSU-Next/KernelSU-Next <dir>
    git -C <dir> checkout <release tag>
    KSU=<dir> android/aosp/build-kernel.sh

builds [KernelSU Next](https://github.com/KernelSU-Next/KernelSU-Next) into the
kernel (it can't be a module here: it needs kernel symbols that are not
exported, which its own loader would patch in). `drivers/kernelsu` is linked to
the checkout only during that build. Install the manager APK of the same
release.

On 7.3 and later the checkout needs commit f52c4d7b (first syscall argument in
`orig_x0`), which is in the `dev` branch but not in v3.4.2:

    git -C <dir> cherry-pick -n f52c4d7b

Without it the manager works but every `su` fails with "Bad file descriptor".
Tested with v3.4.2 plus that commit: `su` gives root to an app allowed in the
manager, and does not exist for the others.

## Notes

Things that are not obvious from the device tree:

- **Codec2:** `media.c2.hal.selection=aidl`. The default (HIDL) leaves
  media.swcodec with a dummy store: no decoders, so no app plays sound.
- **Audio HAL:** the AIDL HAL creates its modules only from
  `audio_policy_configuration.xml`, and its VINTF declares `default`,
  `r_submix` and `bluetooth`: all three must be in the XML, or audioserver
  waits forever and system_server hangs. The ABOX PCMs take only 2 periods
  (`ro.hardware.audio.tinyalsa.period_count=2`).
- **Bluetooth:** `hci0` stays unconfigured until it gets a public address
  (`bt-addr`, from `/efs/bluetooth/bt_addr`); each profile must be enabled
  with a `bluetooth.profile.*.enabled` property (by default only GATT and
  hearing aids).
- **Modules:** `/vendor/lib/modules` is loaded from `init.exynos8895.rc`
  (`modprobe --all=.../modules.load`); nothing else loads it.
- **Wi-Fi:** AOSP 17 has no wificond and no vendor Wi-Fi HAL is needed;
  wpa_supplicant needs its template config in `/vendor/etc/wifi`.
- **Cameras:** the frames go sensor, CSIS, memory, ISP, memory. The ISP module
  ([`isp`](isp)) loads Samsung's FIMC-IS libraries (they run in the kernel, at
  fixed addresses) and shows up as a memory-to-memory V4L2 device, which
  libcamera's simple pipeline uses instead of its software ISP. Samsung's 3A
  sets exposure, gain and focus. The rear camera focuses with the contrast
  statistics of the companion chip (S5C73C3). The calibration comes from the
  camera modules' own flash and EEPROM when the module loads, so `vendor.isp`
  loads it apart from the others and starts the camera provider when done.
  The camera provider picks the orientation of the rear sensor by model: the
  S8's is mounted 180 degrees from the S8+'s.
- **Modem:** `shannond.py` and `imsd.py` run on AOSP's own Python
  (`py3-launcher64`, the standard library in one zip), started by
  `radio/modem.sh`. The radio service shows VoLTE calls to Android as ordinary
  calls, so there is no ImsService. The modem works on a copy of the NV data in
  `/data/vendor/radio8895` (logs there too); EFS is only read. The call's sound
  is a normal AAudio stream (`ims-audio`), and the audio HAL sets the card's
  `Output` control for earpiece or loudspeaker
  (`patches/hardware_interfaces.patch`).
- **Camera power:** the rear camera's lens, sensor, companion and OIS share their
  power, and an open lens device keeps all of it on. libcamera only opens it
  while the camera is in use (`tools/libcamera/0007-*.patch`); before that the
  idle phone hissed and buzzed quietly.
- **Recording profiles:** zygote caches `media_profiles_V1_0.xml`; after a
  change only a restart of the framework shows it to apps.
- **Heap:** without a dalvik heap profile ART runs with 16 MB and apps crash
  in a loop (`phone-xhdpi-4096-dalvik-heap.mk`).
- **Reboot:** Android's reboot reasons ("shell", "userrequested") match no
  reboot mode; the kernel treats them as a normal reboot (otherwise the
  previous boot's mode, often recovery, stays set).

## Open

- headphones
- hardware composition (DECON windows as DRM planes), present timing (frames
  reach the panel a refresh late)
- a VBUS wakelock, so USB survives Android's suspend
- one kernel panic under load (instruction abort on a big core)
- calls: hold and a second call, emergency calls with sound, calls over the
  older networks
- GPS: accuracy, and a faster first position (network assistance is off)
- video is encoded in software: longer 1080p recordings drop frames on a hot
  phone
- cameras: full resolution photos, phase detection autofocus (the companion
  chip delivers it in the full sensor modes only)

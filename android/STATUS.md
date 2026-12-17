# Android on mainline: status of the stock ROM test boot

The stock dream2lte AOSP 17 ROM (built for Samsung's 4.4 kernel) on the
mainline kernel, SYSTEM and VENDOR untouched (README.md, fixes listed there).
The AOSP 17 build from source in [`aosp/`](aosp) replaces this as the way to
run Android on mainline; what is learned here carries over.

## State

- BOOT: `out/android/boot-android.img` (`build.sh`); `/metadata/mainline` holds
  the rest (`install.sh`).
- `/data` is USERDATA, unencrypted ext4 (`install.sh --wipe-data`).
- Audio: a tinyalsa HAL in [`audio/`](audio), loudspeaker only, playback runs but was
  never confirmed audible here (the AOSP build plays sound); jack
  detection not wired up, inputs silent.
- NFC disabled (no driver; the service crashed every 90 s).

## Measured (simulated input over adb)

| | before the fixes | after |
|---|---|---|
| Launcher scroll jank | 46.7% (median 21 ms) | 5.3% (median 11 ms) |
| App open/close (icon + Home): SF missed frames | ~15% | ~1% (8 of 843) |
| App open/close: launcher jank | 12.5% | 3.3% (median 10, p90 14 ms) |
| Boot to boot_completed | ~150 s | ~110 s |
| Restart loops / ANRs | camera, lhd, RIL, phone | none |
| Wi-Fi | no | scans 2.4/5 GHz (connect untested) |

## Next steps

1. **Display path latency.** SurfaceFlinger reports one-vsync-late presents and many
   `appBufferStuffing` frames: frames reach the panel a refresh later than it expects.
   Look at when exynosdrm/DECON (command-mode panel) signals the atomic-commit out-fence
   and the vblank event relative to TE, and at drm_hwcomposer's present fence.
2. **Hardware composition.** Every frame is GPU-composed (`clientCompositionFrames` =
   all): drm_hwcomposer gets only one plane. Exposing DECON's other windows as DRM planes
   would take most of SurfaceFlinger's GPU work away.
3. **CPU input/launch boost**: the Pixel power HAL's boost nodes don't exist on mainline;
   a uclamp/schedutil boost on touch could help first-frame latency.
4. Bluetooth (works in the AOSP build: `aosp/`), suspend, 32-bit graphics libs, GPU DVFS
   tuning.

## Measuring

    adb shell 'svc power stayon true; wm dismiss-keyguard'
    # icon taps at 1080x2220: Phone (123,1941), Messages (330,1941)
    dumpsys gfxinfo com.android.launcher3 reset; dumpsys SurfaceFlinger --timestats -clear -enable
    ... interact ...
    dumpsys SurfaceFlinger --timestats -dump | grep -E '^(missedFrames|totalFrames|jankyFrames|sf.*JankyFrames|app.*JankyFrames) '
    dumpsys gfxinfo com.android.launcher3 | grep -E 'Janky|percentile'

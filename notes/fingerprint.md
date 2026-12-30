# Fingerprint sensor and the secure world

Works on the S8+ in the [AOSP 17 build](../android/aosp/README.md): enrolment
and unlocking, also after a restart, with Samsung's Gatekeeper and Keymaster.
Not tried on the S8 and the Note 8, nor on Linux.

## Who does what

The sensor (Synaptics) is on SPI 0x10440000 (USI00), which belongs to the
secure world: reads from Linux give 0 or a bus error. S-Boot starts Trustonic's
Kinibi 400 there. A trustlet reads the sensor and matches the finger, and only
says yes or no.

| Part | Where |
|---|---|
| Kinibi driver, `/dev/mobicore*` | `drivers/misc/trustonic`, Trustonic's GPL driver from Samsung's 4.4 kernel |
| RPMB relay | `exynos-srpmb`, own |
| sensor: supply, clocks, interrupt, `/dev/vfsspi` | `vfsspi-secure`, own |
| daemon, trustlets, Gatekeeper, Keymaster, fingerprint HAL | Samsung's binaries, collected by [`get-tee.sh`](../android/aosp/get-tee.sh), never in this repository |

## What it took

- **RPMB.** Kinibi keeps the versions of its trustlets in the RPMB unit of the
  UFS chip and reads them through the kernel (interrupt SPI 69, shared buffer
  from SMC 0x82003811). Without the relay every trustlet with a version above
  0 fails with `DOWNGRADE_NOT_AUTHORIZED` (32), whatever its age. The relay
  refuses writes (module parameter `writable`); Gatekeeper tries one and goes
  on without it.
- **Mainline's UFS RPMB device** never appeared: its bus isn't registered. And
  the first command after a reset is only answered with a unit attention.
- **The PERIC0 sysreg clock** has to stay on. The secure world sets the SPI
  mode of USI00 there, and with the clock gated the sensor doesn't answer.
- **Enrolment needs the TEE's Gatekeeper.** The trustlet only accepts an
  authorisation token signed in the TEE, so AOSP's software Gatekeeper and
  KeyMint don't do.
- **The Keymaster** is `keystore.mdfpp.so` with trustlet `ffffffff…3e`.
  `keystore.exynos8895.so` wants a trustlet none of the images have.
  It needs `X509_REQ_INFO_it` from the libcrypto of the stock Android 9
  firmware, shipped next to the current one as `libcrypt9.so`.

## In Android

- Gatekeeper 1.0 and Keymaster 3.0 are HIDL: `hwservicemanager` is in the
  build, and `tee/framework_matrix.xml` lists both, at the level of
  `manifest.xml` (else the build stops, calling them deprecated).
- keystore wants the Keymaster right after `/data` is mounted, so
  `tee-exynos8895.rc` starts the daemon at post-fs. If the secure world didn't
  start on some phone, the boot could hang there.
- EFS stays read-only. `/efs/TEE` and `/efs/biometrics` get a copy on
  `/metadata`, mounted over them.
- Keys and screen locks of a build with the software KeyMint don't work with
  the TEE's, nor the other way round: format `/data` when changing.

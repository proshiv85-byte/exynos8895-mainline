# Sensors: the BCM4773 sensor hub

## Hardware

The S8, S8+ and Note 8 have no sensors on the AP's I2C buses: the LSM6DSL
(accelerometer + gyroscope), AK09916C (magnetometer), LPS22H (barometer)
and TMD4906 (light + proximity) hang off the Broadcom BCM4773, a GNSS
receiver with a Cortex-M sensor hub MCU. The AP talks to it over SPI
(USI8 / `spi_10` at 0x108c0000) with three handshake GPIOs:

| Line | GPIO | Direction |
|---|---|---|
| MCU_REQ | gpe6-1 | AP → hub: "I want the bus" |
| MCU_RESP | gpi1-5 | hub → AP: "go ahead" |
| HOST_REQ | gpa3-4 (EINT) | hub → AP: "I have data" (level high) |
| GPS_PWR_EN | gpf0-3 | GNSS core enable, toggled by lhd |
| shub power | gpa4-6 | held high |

The hub's 1.8 V comes from S2MPS17 LDO38 (`vdd_mcu_1p8`).

## Software stack (vendor)

Samsung's 4.4 kernel: `drivers/sensorhub/brcm`. `bbdpl/` is the Broadcom
side (SPI framing, the `/dev/ttyBCM` byte stream, the patch as a C header),
`ssp_*.c` the Samsung Sensor Protocol and the input/IIO devices. In
userspace `lhd` downloads the patch through the kernel (`/dev/bbd_patch` →
`/dev/ttyBCM`), synchronises its transport with the chip, and from then on
wraps the kernel's SSP packets (`/dev/bbd_sensor`) into its RPC calls. The
kernel takes the hub's answers (RPC 33, IRpcSensorResponse) out of the
byte stream itself.

## Mainline driver

`drivers/misc/bcm4773/` (patch 0084) does the same split: `bcm4773-core.c`
the link and the character devices lhd expects, `bcm4773-ssp.c` the SSP
protocol and six IIO devices. lhd runs unmodified in a chroot
([`tools/sensorhub`](../tools/sensorhub)).

Units, from the vendor sensor HAL (`sensors.sensorhub.so`), checked on the
phone (1 g, 990 hPa here, 50–60 µT away from magnets):

| Device | Raw | Scale |
|---|---|---|
| ssp-accel | s16 | 4096 LSB/g |
| ssp-gyro | s32 | 1/1000 of 35 mdps (HAL: raw × 0.00061087 / 1000 rad/s) |
| ssp-magn | s16 | 0.06 µT (AK09916C) |
| ssp-pressure | s32 | 4096 LSB/hPa |
| ssp-light | lux, CCT, R/G/B/clear | lux as reported |
| ssp-proximity | ADC | near at ≥ 2400 (the threshold the driver programs) |

The hub reports the accelerometer in the phone's frame the Android way
(+g along y with the phone upright). The device tree gives ssp-accel a
mount matrix that flips x and y (`in_mount_matrix`), so iio-sensor-proxy
reports normal, left-up, right-up and bottom-up the right way round.

## Gotchas

- **SPI clock.** The s3c64xx driver's `clk_set_rate()` never reaches the
  USI8 divider in CMU_TOP, which the bootloader leaves at 133 MHz. The SPI
  block then runs far too fast and every byte from the hub arrives shifted
  right by one bit (0xB0 read as 0x58, "SSI read status 0x80", lhd
  "FD:Timeout Sync"). The DTS assigns 53.3 MHz (2 × 26 MHz, as the vendor
  kernel). Other USI SPIs (codec on `spi_3`) may run too fast as well.
- The barometer's first report after it is enabled is a fixed value
  (3111487), not a sample; the driver drops it.
- AOSP 17's `libhardware_legacy` takes wake locks through binder and would
  block without a servicemanager: hence the stub libraries.
- lhd needs `/sys/devices/platform/bbd.0/{debug,DEV}` and
  `/sys/bbd/ssp_reset_count` to exist; `setup.sh` fakes them in the chroot.

## Open

- An own patch loader instead of lhd (the patch download and the
  transport sync are Broadcom's protocol: reverse engineering).
- Not tested on the S8 and Note 8 (the Note 8 needs its own patch file and
  device tree values).
- GNSS, the chip's other half, runs in the AOSP build only: [gnss.md](gnss.md).
- The magnetometer is not calibrated (hard-iron offsets; Samsung does that
  in the HAL).

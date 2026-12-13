# Sensor hub (BCM4773) userspace

The accelerometer, gyroscope, magnetometer, barometer, light and proximity
sensors of the Galaxy S8/S8+/Note 8 sit behind the BCM4773 GNSS + sensor hub
chip. The kernel driver (`bcm4773-sensorhub`, patch 0084) drives the SPI link
and turns the sensors into IIO devices, but the hub's ROM firmware only runs
them after a patch has been downloaded into it, and only Samsung's location
daemon `lhd` knows how. So `lhd` runs, unmodified, in a small bionic chroot
built from the phone's own VENDOR and SYSTEM partitions (the same idea as the
modem's `cbd`, see [`tools/modem`](../modem)). Details in
[notes/sensors.md](../../notes/sensors.md).

| File | What it is |
|---|---|
| `get-patch.py` | gets the hub patch from Samsung's kernel source or a Samsung kernel image (stock `boot.img`, BOOT dump) |
| `stubs.c`, `build-stubs.sh` | stand-ins for `libhardware_legacy.so` / `libutils.so`, so `lhd` needs no binder or servicemanager |
| `setup.sh` | builds the chroot in `/opt/shub/root` (run on the phone) |
| `lhd.conf` | Samsung's `lhd.conf` with the power and standby controls pointed at the driver's sysfs files, quieter logging |
| `shub-up.sh` | mounts what the chroot needs and runs `lhd`, restarting it if it exits |
| `shub.initd`, `iio-sensor-proxy.initd` | OpenRC services (Arch's iio-sensor-proxy ships only a systemd unit) |
| `app/` | a small sensor test app (QML, needs `qt6-declarative`) |

## Install (ARMtix, as root on the phone unless noted)

1. The hub patch (on the PC). From the GPL source of a Samsung kernel for the
   phone ([opensource.samsung.com](https://opensource.samsung.com)), or from
   a Samsung 4.4 kernel image:

       tools/sensorhub/get-patch.py ~/samsung-kernel-src out/
       tools/sensorhub/get-patch.py stock-boot.img out/

   It writes `bcm4773-sensorhub-dream.patch` (S8, S8+) and/or
   `bcm4773-sensorhub-great.patch` (Note 8), checked against the known
   sha256. Copy them to `/usr/lib/firmware/` on the phone.

2. The stubs (on the PC, needs an aarch64 cross gcc):

       tools/sensorhub/build-stubs.sh

3. Copy `setup.sh shub-up.sh lhd.conf` to `/opt/shub/`, `out/*.so` to
   `/opt/shub/stubs/`, the two `.initd` files to `/etc/init.d/shub` and
   `/etc/init.d/iio-sensor-proxy`, then:

       /opt/shub/setup.sh          # needs Samsung's VENDOR and SYSTEM partitions
       rc-update add shub default
       rc-update add iio-sensor-proxy default
       rc-service shub start
       rc-service iio-sensor-proxy start

   About 10 s after `lhd` starts, `dmesg` shows `hub ready, firmware ...`.

4. The test app: copy `app/sensors.qml` to `/opt/shub/` and
   `app/sensor-test.desktop` to `/usr/share/applications/`.

## Reading the sensors

    $ grep . /sys/bus/iio/devices/*/name
    $ cat /sys/bus/iio/devices/iio:deviceN/in_accel_x_raw   # x in_accel_scale = m/s²
    $ monitor-sensor                                          # iio-sensor-proxy

A sensor is switched on by the first read and off again after 5 s without
reads; the first read after that waits for a sample (up to a second).

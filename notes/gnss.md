# GNSS: the receiver on the sensor hub's chip

The receiver is the other half of the chip behind the [sensors](sensors.md); it
calls itself BCM4774. It has no connection of its own: `lhd`, which already
runs for the sensors, carries its data over the same SPI bus. The kernel needs
nothing new.

## Stack in the AOSP build

    app - LocationManager - android.hardware.gnss@1.0-service (AOSP, HIDL)
        - gps.default.so (Samsung) - gpsd (Samsung) - lhd (Samsung, chroot) - chip

`gpsd` computes the position. `gps.default.so` is a classic `gps.h` library,
which AOSP's HIDL 1.0 service still loads. The two binaries come from a vendor
image (`android/aosp/get-gnss.sh`) and stay out of the repository.

- **Shared folder:** the three meet in named pipes in `/data/vendor/gps`, bind
  mounted into lhd's chroot. lhd is root, the other two are user `gps`, so the
  folder is setgid.
- **Restarts:** gpsd ends when its client goes; init starts it again.
- **One callback more than gps.h:** the library reads a callback behind the end
  of `GpsCallbacks` (offset 96, a request for a rough network position) and
  calls it at every start. AOSP's service has other data there and crashed.
  A null after the struct is enough (`patches/hardware_interfaces.patch`). A
  service that stays dead blocks system_server until its watchdog restarts the
  framework.
- **Stand-ins** (`gnss/gpsd-stubs.c`): `libwrappergps` is the way to Samsung's
  rild, which isn't there; `libhardware_legacy` takes wake locks through a
  service without a vendor side, so gpsd gets a small library that writes to
  `/sys/power/wake_lock`. gpsd lets go of its wake lock about 16 s after the
  last request.
- **HIDL and VINTF:** the framework's matrices no longer list GNSS over HIDL;
  `tee/framework_matrix.xml` does.

## Configuration

`gnss/gps.xml` is Samsung's, with the log off (it holds positions), without the
sensors, and without the network services: SUPL and Broadcom's servers for
orbit data. The first position takes longer for it.

## State

On the S8+, apps get satellites with signal strength and orbit data, and
positions. That was with the same binaries and configuration put over a running
system. In the built image the services start at boot, take requests and leave
the 17 sensors alone, but there was no reception at the time, so satellites and
positions have not been seen with it yet.

## Open

- Accuracy, and the time to the first position under an open sky.
- `gldata.sto` in `/data/vendor/gps` keeps the last position and time. After
  wrong ones the receiver's clock starts wrong; with the file gone (stop
  `vendor.gpsd` first) it starts from nothing.
- S8 and Note 8.
- Linux: gpsd is a bionic binary and would have to join lhd in its chroot.

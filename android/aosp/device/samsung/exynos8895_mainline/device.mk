# Exynos 8895 phones on the mainline kernel
DEVICE_PATH := device/samsung/exynos8895_mainline

PRODUCT_SHIPPING_API_LEVEL := 37
PRODUCT_CHARACTERISTICS := phone
PRODUCT_AAPT_PREF_CONFIG := xxhdpi
# ART's userfaultfd GC: the mainline kernel has userfaultfd
PRODUCT_ENABLE_UFFD_GC := true

# ---- kernel: the prebuilt shim image (BoardConfig.mk); AOSP 17 wants the device to copy it
PRODUCT_COPY_FILES += \
    $(DEVICE_PATH)/prebuilt/kernel:kernel

# ---- boot: fstab (first stage from the ramdisk), init, ueventd
PRODUCT_COPY_FILES += \
    $(DEVICE_PATH)/fstab.exynos8895:$(TARGET_COPY_OUT_RAMDISK)/fstab.exynos8895 \
    $(DEVICE_PATH)/fstab.exynos8895:$(TARGET_COPY_OUT_VENDOR)/etc/fstab.exynos8895 \
    $(DEVICE_PATH)/init.exynos8895.rc:$(TARGET_COPY_OUT_VENDOR)/etc/init/hw/init.exynos8895.rc \
    $(DEVICE_PATH)/init.exynos8895.usb.rc:$(TARGET_COPY_OUT_VENDOR)/etc/init/hw/init.exynos8895.usb.rc \
    $(DEVICE_PATH)/ueventd.exynos8895.rc:$(TARGET_COPY_OUT_VENDOR)/etc/ueventd.rc

# ---- firmware (Samsung's, from the phone's stock VENDOR: android/aosp/setup.sh)
PRODUCT_COPY_FILES += \
    $(call find-copy-subdir-files,*,$(DEVICE_PATH)/prebuilt/firmware,$(TARGET_COPY_OUT_VENDOR)/firmware)

# ---- graphics: drm_hwcomposer on exynos-drm (card0), Mesa panfrost (prebuilt,
# android/gfx), minigbm gralloc
PRODUCT_PACKAGES += \
    android.hardware.composer.hwc3-service.drm \
    android.hardware.graphics.allocator-service.minigbm \
    mapper.minigbm \
    gralloc.minigbm \
    libEGL_mesa \
    libGLESv1_CM_mesa \
    libGLESv2_mesa \
    libgallium_dri
PRODUCT_VENDOR_PROPERTIES += \
    ro.hardware.egl=mesa \
    ro.hardware.gralloc=minigbm \
    ro.hardware.hwcomposer=drm \
    vendor.hwc.drm.device=/dev/dri/card0 \
    ro.opengles.version=196609 \
    debug.renderengine.backend=skiaglthreaded \
    ro.surface_flinger.max_frame_buffer_acquired_buffers=3
# minigbm's exynos backend: scanout from exynos-drm CMA, the rest from the system heap
$(call soong_config_set,minigbm,platform,exynos8895)
# panfrost: OpenGL ES 3.1, no Vulkan
PRODUCT_COPY_FILES += \
    frameworks/native/data/etc/android.hardware.opengles.aep.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.opengles.aep.xml

# ---- ART heap for 4 GB RAM (without it every app, system_server included,
# gets ART's 16 MB default and dies of OutOfMemoryError)
$(call inherit-product, frameworks/native/build/phone-xhdpi-4096-dalvik-heap.mk)

# ---- gesture navigation by default
PRODUCT_PACKAGES += \
    Exynos8895FrameworkOverlay \
    NavigationBarModeGesturalOverlay

# ---- sensors: BCM4773 hub (bcm4773-ssp IIO devices) through our AIDL HAL
# (sensors/); Samsung's lhd loads the hub patch (shub/shub.sh, chroot files
# from android/aosp/get-shub.sh)
PRODUCT_PACKAGES += \
    android.hardware.sensors-service.exynos8895
PRODUCT_COPY_FILES += \
    $(DEVICE_PATH)/shub/shub.sh:$(TARGET_COPY_OUT_VENDOR)/bin/shub.sh \
    $(call find-copy-subdir-files,*,$(DEVICE_PATH)/prebuilt/shub/root,$(TARGET_COPY_OUT_VENDOR)/shub/root) \
    frameworks/native/data/etc/android.hardware.sensor.accelerometer.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.sensor.accelerometer.xml \
    frameworks/native/data/etc/android.hardware.sensor.gyroscope.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.sensor.gyroscope.xml \
    frameworks/native/data/etc/android.hardware.sensor.compass.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.sensor.compass.xml \
    frameworks/native/data/etc/android.hardware.sensor.barometer.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.sensor.barometer.xml \
    frameworks/native/data/etc/android.hardware.sensor.light.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.sensor.light.xml \
    frameworks/native/data/etc/android.hardware.sensor.proximity.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.sensor.proximity.xml

# ---- system HALs from AOSP (no hardware behind them, or generic Linux interfaces)
PRODUCT_PACKAGES += \
    android.hardware.health-service.example \
    android.hardware.power-service.example \
    android.hardware.usb-service.example \
    android.hardware.usb.gadget-service.example \
    android.hardware.lights-service.example

# ---- secure world (tee/): the TEE's daemon, Samsung's Keymaster, Gatekeeper and
# fingerprint HAL (prebuilt, android/aosp/get-tee.sh) behind AOSP's HIDL
# services; keystore2 and gatekeeperd still speak HIDL, but need hwservicemanager
PRODUCT_HIDL_ENABLED := true
PRODUCT_PACKAGES += \
    hwservicemanager \
    android.hardware.keymaster@3.0-service \
    android.hardware.keymaster@3.0-impl \
    android.hardware.gatekeeper@1.0-service \
    android.hardware.gatekeeper@1.0-impl \
    android.hardware.biometrics.fingerprint-V4-ndk.vendor \
    android.hardware.biometrics.common-V4-ndk.vendor \
    android.hardware.biometrics.common.util.vendor \
    libbinder.vendor
PRODUCT_VENDOR_PROPERTIES += \
    ro.hardware.keystore=mdfpp
PRODUCT_COPY_FILES += \
    $(DEVICE_PATH)/tee/tee.sh:$(TARGET_COPY_OUT_VENDOR)/bin/tee.sh \
    $(DEVICE_PATH)/tee/tee-exynos8895.rc:$(TARGET_COPY_OUT_VENDOR)/etc/init/tee-exynos8895.rc \
    $(call find-copy-subdir-files,*,$(DEVICE_PATH)/prebuilt/tee,$(TARGET_COPY_OUT_VENDOR)) \
    frameworks/native/data/etc/android.hardware.fingerprint.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.fingerprint.xml

# ---- GNSS (gnss/): Samsung's gpsd and HAL library (prebuilt,
# android/aosp/get-gnss.sh) behind AOSP's HIDL service
PRODUCT_PACKAGES += \
    android.hardware.gnss@1.0-service \
    android.hardware.gnss@1.0-impl \
    android.frameworks.sensorservice@1.0.vendor \
    libwrappergps \
    libhardware_gpsdwl
PRODUCT_COPY_FILES += \
    $(DEVICE_PATH)/gnss/gnss-exynos8895.rc:$(TARGET_COPY_OUT_VENDOR)/etc/init/gnss-exynos8895.rc \
    $(DEVICE_PATH)/gnss/gps.xml:$(TARGET_COPY_OUT_VENDOR)/etc/gps.xml \
    $(call find-copy-subdir-files,*,$(DEVICE_PATH)/prebuilt/gnss,$(TARGET_COPY_OUT_VENDOR)) \
    frameworks/native/data/etc/android.hardware.location.gps.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.location.gps.xml

# ---- vibration motor (vibrator/): AOSP's example service moves nothing
PRODUCT_PACKAGES += \
    android.hardware.vibrator-service.exynos8895

# ---- audio: AOSP's default AIDL HAL (stub primary, r_submix, USB) and effects;
# AOSP 17's audioserver crashes without an IModule/default
PRODUCT_PACKAGES += \
    com.android.hardware.audio
$(call inherit-product, hardware/interfaces/audio/aidl/default/audio_effects.mk)
# the primary module plays to the card's one PCM, which takes 2 periods only
PRODUCT_VENDOR_PROPERTIES += \
    ro.hardware.audio.tinyalsa.period_count=2
# software codecs (media.swcodec) only register over AIDL, and this still
# defaults to HIDL: without it there is no decoder at all (no sound in any app)
PRODUCT_VENDOR_PROPERTIES += \
    media.c2.hal.selection=aidl
PRODUCT_PACKAGES += \
    tinymix
PRODUCT_COPY_FILES += \
    $(DEVICE_PATH)/audio/audio-route.sh:$(TARGET_COPY_OUT_VENDOR)/bin/audio-route.sh
# the HAL creates one module per <module> here; no file = no IModule/default
PRODUCT_COPY_FILES += \
    $(DEVICE_PATH)/audio/audio_policy_configuration.xml:$(TARGET_COPY_OUT_VENDOR)/etc/audio_policy_configuration.xml \
    $(DEVICE_PATH)/audio/primary_audio_policy_configuration.xml:$(TARGET_COPY_OUT_VENDOR)/etc/primary_audio_policy_configuration.xml \
    frameworks/av/services/audiopolicy/config/r_submix_audio_policy_configuration.xml:$(TARGET_COPY_OUT_VENDOR)/etc/r_submix_audio_policy_configuration.xml \
    frameworks/av/services/audiopolicy/config/bluetooth_with_le_audio_policy_configuration_7_0.xml:$(TARGET_COPY_OUT_VENDOR)/etc/bluetooth_with_le_audio_policy_configuration_7_0.xml \
    frameworks/av/services/audiopolicy/config/audio_policy_volumes.xml:$(TARGET_COPY_OUT_VENDOR)/etc/audio_policy_volumes.xml \
    frameworks/av/services/audiopolicy/config/default_volume_tables.xml:$(TARGET_COPY_OUT_VENDOR)/etc/default_volume_tables.xml

# ---- Bluetooth: hci_bcm on UART1 (BCM4347B0.hcd); AOSP's default HAL takes
# hci0 through an HCI user channel
PRODUCT_PACKAGES += \
    android.hardware.bluetooth-service.default \
    bt-addr
PRODUCT_COPY_FILES += \
    frameworks/native/data/etc/android.hardware.bluetooth.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.bluetooth.xml \
    frameworks/native/data/etc/android.hardware.bluetooth_le.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.bluetooth_le.xml

# Bluetooth profiles: the stack enables only those a device lists (classic
# audio/HID/transfer; no LE Audio)
PRODUCT_VENDOR_PROPERTIES += \
    bluetooth.profile.a2dp.source.enabled=true \
    bluetooth.profile.avrcp.target.enabled=true \
    bluetooth.profile.hfp.ag.enabled=true \
    bluetooth.profile.hid.host.enabled=true \
    bluetooth.profile.hid.device.enabled=true \
    bluetooth.profile.opp.enabled=true \
    bluetooth.profile.pan.nap.enabled=true \
    bluetooth.profile.pan.panu.enabled=true \
    bluetooth.profile.pbap.server.enabled=true \
    bluetooth.profile.map.server.enabled=true \
    bluetooth.profile.gatt.enabled=true \
    bluetooth.profile.asha.central.enabled=true

# ---- Wi-Fi: brcmfmac with plain nl80211, through wificond and wpa_supplicant
PRODUCT_PACKAGES += \
    wpa_supplicant \
    hostapd
PRODUCT_COPY_FILES += \
    external/wpa_supplicant_8/wpa_supplicant/wpa_supplicant_template.conf:$(TARGET_COPY_OUT_VENDOR)/etc/wifi/wpa_supplicant.conf \
    frameworks/native/data/etc/android.hardware.wifi.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.wifi.xml
PRODUCT_VENDOR_PROPERTIES += \
    wifi.interface=wlan0

# ---- modem (Shannon CP): the daemons of tools/modem on AOSP's Python, with an
# own radio service in front of them (radio/): SIM, network, data, texts, and
# calls over VoLTE. The files are put into radio/prebuilt by android/aosp/setup.sh
PRODUCT_PACKAGES += \
    android.hardware.radio-service.exynos8895 \
    ims-audio \
    libims_amr \
    py3-launcher
PRODUCT_COPY_FILES += \
    $(DEVICE_PATH)/radio/modem.sh:$(TARGET_COPY_OUT_SYSTEM_EXT)/etc/radio8895/modem.sh \
    $(call find-copy-subdir-files,*,$(DEVICE_PATH)/radio/prebuilt,$(TARGET_COPY_OUT_SYSTEM_EXT)/etc/radio8895) \
    frameworks/native/data/etc/android.hardware.telephony.gsm.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.telephony.gsm.xml

# ---- hardware features
PRODUCT_COPY_FILES += \
    frameworks/native/data/etc/handheld_core_hardware.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/handheld_core_hardware.xml \
    frameworks/native/data/etc/android.hardware.touchscreen.multitouch.jazzhand.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.touchscreen.multitouch.jazzhand.xml \
    frameworks/native/data/etc/android.hardware.usb.accessory.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.usb.accessory.xml \
    frameworks/native/data/etc/android.hardware.usb.host.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.usb.host.xml

# ---- debugging: adb as root, no authorization (bring-up)
PRODUCT_SYSTEM_PROPERTIES += \
    ro.adb.secure=0
PRODUCT_PRODUCT_PROPERTIES += \
    persist.sys.usb.config=adb

# a fixed serial for adb (no EFS serial reading yet)
PRODUCT_VENDOR_PROPERTIES += \
    ro.boot.serialno=mainline0001

# render at 1080x2220 for now, as the test boot (GPU composition of 1440x2960 is
# too slow): WindowManager's forced size, copied to /data/system at every boot
PRODUCT_COPY_FILES += \
    $(DEVICE_PATH)/display_settings.xml:$(TARGET_COPY_OUT_VENDOR)/etc/display_settings.xml

# The kernel compatibility matrices only list GKI LTS branches (6.12.y, 6.18.y);
# a mainline 7.x kernel matches none of them, so skip the build-time kernel check.
PRODUCT_OTA_ENFORCE_VINTF_KERNEL_REQUIREMENTS := false

# plain APEXes: no OTA here, and compressed ones would be unpacked to /data
PRODUCT_COMPRESSED_APEX := false

# ---- cameras: libcamera's camera3 HAL (simple pipeline) behind an own AIDL
# provider (camera/). The frames go through the hardware ISP (isp8895.ko,
# Samsung's libraries and setfiles from the firmware directory), through the
# software ISP without it; tuning files of the latter
PRODUCT_PACKAGES += \
    android.hardware.camera.provider-V1-service
PRODUCT_COPY_FILES += \
    $(DEVICE_PATH)/camera/prebuilt/libc++_shared.so:$(TARGET_COPY_OUT_VENDOR)/lib64/libc++_shared.so \
    $(DEVICE_PATH)/camera/camera_hal.yaml:$(TARGET_COPY_OUT_VENDOR)/etc/libcamera/camera_hal.yaml \
    $(DEVICE_PATH)/camera/camera_hal_dreamlte.yaml:$(TARGET_COPY_OUT_VENDOR)/etc/libcamera/camera_hal_dreamlte.yaml \
    $(DEVICE_PATH)/camera/media_profiles_V1_0.xml:$(TARGET_COPY_OUT_VENDOR)/etc/media_profiles_V1_0.xml \
    $(call find-copy-subdir-files,*,$(DEVICE_PATH)/camera/prebuilt/ipa,$(TARGET_COPY_OUT_VENDOR)/etc/libcamera/ipa) \
    frameworks/native/data/etc/android.hardware.camera.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.camera.xml \
    frameworks/native/data/etc/android.hardware.camera.front.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.camera.front.xml \
    frameworks/native/data/etc/android.hardware.camera.autofocus.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.camera.autofocus.xml

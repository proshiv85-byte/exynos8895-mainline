# Exynos 8895 phones (S8, S8+, Note 8) on the mainline kernel
DEVICE_PATH := device/samsung/exynos8895_mainline

# Architecture: 64-bit only
TARGET_ARCH := arm64
TARGET_ARCH_VARIANT := armv8-a
TARGET_CPU_ABI := arm64-v8a
TARGET_CPU_VARIANT := generic
TARGET_BOARD_PLATFORM := exynos8895
TARGET_BOOTLOADER_BOARD_NAME := exynos8895
TARGET_NO_BOOTLOADER := true
TARGET_NO_RADIOIMAGE := true
TARGET_NO_RECOVERY := true

# Kernel: the universal shim with the mainline Image and the three boards'
# DTBs (android/aosp/build-kernel.sh), as a prebuilt. S-Boot needs a v0 boot
# image with Samsung's DTBH dt.img appended (tools/mkbootimg_dtbh.py, run by
# android/aosp/build.sh after the build).
TARGET_NO_KERNEL := false
TARGET_PREBUILT_KERNEL := $(DEVICE_PATH)/prebuilt/kernel
BOARD_BOOT_HEADER_VERSION := 0
BOARD_KERNEL_BASE := 0x10000000
BOARD_KERNEL_PAGESIZE := 2048
BOARD_MKBOOTIMG_ARGS := --kernel_offset 0x00008000 --ramdisk_offset 0x01000000 --tags_offset 0x00000100
# the command line is built into the kernel (CONFIG_CMDLINE_FORCE)
BOARD_KERNEL_CMDLINE :=
BOARD_RAMDISK_USE_XZ := true
BOARD_VENDOR_KERNEL_MODULES := $(wildcard $(DEVICE_PATH)/prebuilt/modules/*.ko)
BOARD_VENDOR_KERNEL_MODULES_LOAD := $(strip $(shell cat $(DEVICE_PATH)/modules.load))

# Partitions: the S8+ layout (SYSTEM repartitioned to 12 GiB)
BOARD_BOOTIMAGE_PARTITION_SIZE     := 41943040      # BOOT     sda7
BOARD_SYSTEMIMAGE_PARTITION_SIZE   := 6815744000    # SYSTEM   sda17
BOARD_VENDORIMAGE_PARTITION_SIZE   := 629145600     # VENDOR   sda18
BOARD_USERDATAIMAGE_PARTITION_SIZE := 55248924672   # USERDATA sda27
BOARD_FLASH_BLOCK_SIZE := 4096
BOARD_HAS_LARGE_FILESYSTEM := true
TARGET_USERIMAGES_USE_EXT4 := true
BOARD_VENDORIMAGE_FILE_SYSTEM_TYPE := ext4
BOARD_USERDATAIMAGE_FILE_SYSTEM_TYPE := ext4
TARGET_COPY_OUT_VENDOR := vendor
# HIDDEN (sda22) is /metadata
BOARD_USES_METADATA_PARTITION := true
# mount point for EFS (Wi-Fi/BT MAC, IMEI), mounted by mount_all --early
BOARD_ROOT_EXTRA_FOLDERS := efs

BOARD_AVB_ENABLE := false
AB_OTA_UPDATER := false
TARGET_OTA_ALLOW_NON_AB := true

# Wi-Fi: brcmfmac, plain nl80211 (wificond + wpa_supplicant, no vendor Wi-Fi HAL)
WPA_SUPPLICANT_VERSION := VER_0_8_X
BOARD_WPA_SUPPLICANT_DRIVER := NL80211
BOARD_HOSTAPD_DRIVER := NL80211

# lhd and its bionic libraries (vendor/shub/root) and the secure world services
# (tee/) are copied, not built
BUILD_BROKEN_ELF_PREBUILT_PRODUCT_COPY_FILES := true

# VINTF
DEVICE_MANIFEST_FILE := $(DEVICE_PATH)/manifest.xml
DEVICE_FRAMEWORK_COMPATIBILITY_MATRIX_FILE += $(DEVICE_PATH)/tee/framework_matrix.xml

# SELinux: permissive (androidboot.selinux on the kernel command line) for now
BOARD_VENDOR_SEPOLICY_DIRS += $(DEVICE_PATH)/sepolicy/vendor

TARGET_SCREEN_DENSITY := 480

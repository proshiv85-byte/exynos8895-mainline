# Plain AOSP phone on the mainline kernel (S8 / S8+ / Note 8, Exynos 8895).
# 64-bit only: the mainline graphics stack (Mesa, minigbm) is built 64-bit.
$(call inherit-product, $(SRC_TARGET_DIR)/product/core_64_bit_only.mk)
$(call inherit-product, $(SRC_TARGET_DIR)/product/generic_system.mk)
$(call inherit-product, $(SRC_TARGET_DIR)/product/handheld_system_ext.mk)
$(call inherit-product, $(SRC_TARGET_DIR)/product/telephony_system_ext.mk)
$(call inherit-product, $(SRC_TARGET_DIR)/product/aosp_product.mk)
$(call inherit-product, $(SRC_TARGET_DIR)/product/handheld_vendor.mk)
$(call inherit-product, $(SRC_TARGET_DIR)/product/telephony_vendor.mk)

$(call inherit-product, device/samsung/exynos8895_mainline/device.mk)

PRODUCT_DEVICE := exynos8895_mainline
PRODUCT_NAME := aosp_exynos8895_mainline
PRODUCT_BRAND := samsung
PRODUCT_MODEL := Exynos 8895 (mainline)
PRODUCT_MANUFACTURER := samsung

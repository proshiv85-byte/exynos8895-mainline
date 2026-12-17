# AOSP for the Exynos 8895 phones on the mainline kernel
PRODUCT_MAKEFILES := \
    $(LOCAL_DIR)/aosp_exynos8895_mainline.mk

COMMON_LUNCH_CHOICES := \
    aosp_exynos8895_mainline-cp2a-userdebug \
    aosp_exynos8895_mainline-cp2a-eng

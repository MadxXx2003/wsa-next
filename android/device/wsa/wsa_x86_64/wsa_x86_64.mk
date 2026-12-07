# WSA-Next © 2026 Marek Wesołowski - wesmar
# Android 15 system images for the Windows Subsystem for Android 2407 host, on PCs with Intel and
# AMD processors. The common part is wsa_common.mk; this adds the x86 side.

$(call inherit-product, $(SRC_TARGET_DIR)/product/core_64_bit.mk)
$(call inherit-product, device/wsa/wsa_x86_64/wsa_common.mk)

# ARM translation: /system paths expected by the Houdini setup in WSA's vendor partition
PRODUCT_PACKAGES += \
    wsa_libhoudini_symlink \
    wsa_libhoudini64_symlink \
    wsa_houdini_mountpoint \
    wsa_houdini64_mountpoint \
    wsa_cpuinfo_arm
PRODUCT_ARTIFACT_PATH_REQUIREMENT_ALLOWED_LIST += \
    system/bin/houdini \
    system/bin/houdini64 \
    system/etc/cpuinfo.arm.txt \
    system/lib/libhoudini.so \
    system/lib64/libhoudini.so

# NFC stack configuration for the virtual Type-A / ISO-DEP controller.
# Place it in product: NfcConfig searches product/etc before vendor/etc.
PRODUCT_COPY_FILES += \
    device/wsa/wsa_x86_64/nfc/libnfc-nci.conf:$(TARGET_COPY_OUT_PRODUCT)/etc/libnfc-nci.conf
PRODUCT_PRODUCT_PROPERTIES += persist.nfc_cfg.config_file_name=libnfc-nci.conf

PRODUCT_NAME := wsa_x86_64
PRODUCT_DEVICE := wsa_x86_64

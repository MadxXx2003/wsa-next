PRODUCT_NAME := nfc_arm64
PRODUCT_DEVICE := nfc_arm64
PRODUCT_BRAND := Android
PRODUCT_MODEL := WSA-Next libnfc-nci build

# This product exists only to configure Soong for the NFC library target.
# No system image, vendor image, kernel, recovery, or ROM package set is built.
PRODUCT_PACKAGES := libnfc-nci
PRODUCT_SHIPPING_API_LEVEL := 32
PRODUCT_ENFORCE_ARTIFACT_PATH_REQUIREMENTS := relaxed

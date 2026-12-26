// WSA-Next © 2026 Marek Wesołowski
// Android HIDL 1.2 NFC HAL service entry point.
#define LOG_TAG "android.hardware.nfc@1.2-service.pcsc"

#include <android/hardware/nfc/1.2/INfc.h>
#include <hidl/LegacySupport.h>
#include <android/log.h>

#include "PcscNfc.h"

#include <memory>

using android::OK;
using android::sp;
using android::status_t;
using android::hardware::configureRpcThreadpool;
using android::hardware::joinRpcThreadpool;
using android::hardware::nfc::V1_2::INfc;
using android::hardware::nfc::V1_2::implementation::PcscNfc;

int main() {
    __android_log_print(ANDROID_LOG_INFO, LOG_TAG,
                        "Starting Android HIDL 1.2 native PN532 NFC HAL");
    // Match the AOSP/NXP HIDL service pattern: one Binder RPC worker and the
    // main thread joins the HIDL pool after registering the default instance.
    configureRpcThreadpool(1, true /* callerWillJoin */);
    sp<INfc> service = new PcscNfc();
    if (service == nullptr) {
        __android_log_print(ANDROID_LOG_FATAL, LOG_TAG,
                            "Could not allocate HIDL NFC service");
        return 1;
    }
    const status_t status = service->registerAsService("default");
    if (status != OK) {
        __android_log_print(ANDROID_LOG_ERROR, LOG_TAG,
                            "Could not register android.hardware.nfc@1.2::INfc/default: %d",
                            status);
        return 1;
    }
    __android_log_print(ANDROID_LOG_INFO, LOG_TAG,
                        "HIDL NFC service registered; joining RPC threadpool");
    joinRpcThreadpool();
    __android_log_print(ANDROID_LOG_ERROR, LOG_TAG,
                        "HIDL RPC threadpool unexpectedly returned");
    return 1;
}

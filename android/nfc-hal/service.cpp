// WSA-Next © 2026 Marek Wesołowski
// NFC AIDL HAL service entry point.
#define LOG_TAG "android.hardware.nfc-service.pcsc"

#include <android/binder_manager.h>
#include <android/binder_process.h>
#include <android/log.h>

#include "PcscNfc.h"

using aidl::android::hardware::nfc::pcsc::PcscNfc;

int main() {
    __android_log_print(ANDROID_LOG_INFO, LOG_TAG, "Starting ADB PC/SC NFC HAL");
    ABinderProcess_setThreadPoolMaxThreadCount(0);
    auto service = ndk::SharedRefBase::make<PcscNfc>();
    const std::string instance = std::string() + PcscNfc::descriptor + "/default";
    if (AServiceManager_addService(service->asBinder().get(), instance.c_str()) != STATUS_OK) {
        __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, "Could not register %s", instance.c_str());
        return 1;
    }
    ABinderProcess_joinThreadPool();
    return 0;
}

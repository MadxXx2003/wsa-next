// WSA-Next © 2026 Marek Wesołowski
// NFC AIDL HAL service entry point.
#define LOG_TAG "android.hardware.nfc-service.pcsc"

#include <android/binder_interface_utils.h>
#include <android/binder_status.h>
#include <android/log.h>

#include <dlfcn.h>
#include <cstdint>
#include <string>

#include "PcscNfc.h"

using aidl::android::hardware::nfc::pcsc::PcscNfc;

// Service-manager and process-threadpool entry points are Android platform APIs,
// deliberately omitted from the standalone NDK stub library. Resolve them from
// the device's platform libbinder_ndk at runtime instead of pretending they are
// part of the public NDK API.
template <typename Function>
Function ResolveBinderApi(const char* name) {
    auto function = reinterpret_cast<Function>(::dlsym(RTLD_DEFAULT, name));
    if (function == nullptr) {
        const char* error = ::dlerror();
        __android_log_print(ANDROID_LOG_ERROR, LOG_TAG,
                            "Missing platform Binder NDK symbol %s: %s",
                            name, error != nullptr ? error : "not exported");
    }
    return function;
}

int main() {
    using SetThreadPoolMaxThreadCount = void (*)(std::uint32_t);
    using JoinThreadPool = void (*)();
    using AddService = binder_exception_t (*)(AIBinder*, const char*);

    const auto setThreadPoolMaxThreadCount =
        ResolveBinderApi<SetThreadPoolMaxThreadCount>("ABinderProcess_setThreadPoolMaxThreadCount");
    const auto joinThreadPool =
        ResolveBinderApi<JoinThreadPool>("ABinderProcess_joinThreadPool");
    const auto addService =
        ResolveBinderApi<AddService>("AServiceManager_addService");
    if (setThreadPoolMaxThreadCount == nullptr || joinThreadPool == nullptr ||
        addService == nullptr) {
        return 1;
    }

    __android_log_print(ANDROID_LOG_INFO, LOG_TAG, "Starting ADB PC/SC NFC HAL");
    setThreadPoolMaxThreadCount(0);
    auto service = ndk::SharedRefBase::make<PcscNfc>();
    const std::string instance = std::string() + PcscNfc::descriptor + "/default";
    const binder_exception_t result = addService(service->asBinder().get(), instance.c_str());
    if (result != EX_NONE) {
        __android_log_print(ANDROID_LOG_ERROR, LOG_TAG,
                            "Could not register %s (Binder exception %d)",
                            instance.c_str(), static_cast<int>(result));
        return 1;
    }
    joinThreadPool();
    return 0;
}

#pragma once
#include <Arduino.h>
#include <stdint.h>

// Custom WSA-Next updater layout. The ROM USART bootloader is used only for
// the one-time combined image installation and remains available for recovery.
#define WSA_UPDATE_BOOT_BYTES 22528u
#define WSA_UPDATE_APP_ADDRESS (0x08000000u + WSA_UPDATE_BOOT_BYTES)
#define WSA_UPDATE_MAGIC 0xB007DA7Au

inline void WsaEnableBackupWrites() {
    RCC->APB1ENR |= RCC_APB1ENR_PWREN | RCC_APB1ENR_BKPEN;
    PWR->CR |= PWR_CR_DBP;
}
inline bool WsaUpdateRequested() {
    WsaEnableBackupWrites();
    return BKP->DR1 == WSA_UPDATE_MAGIC;
}
// Return success only after the backup-domain write is visible on readback.
// A system reset preserves BKP->DR1; the updater checks this same marker before
// deciding whether it may jump to the application.
inline bool WsaRequestUpdate() {
    WsaEnableBackupWrites();
    BKP->DR1 = WSA_UPDATE_MAGIC;
    __DSB();
    return BKP->DR1 == WSA_UPDATE_MAGIC;
}
inline bool WsaClearUpdateRequest() {
    WsaEnableBackupWrites();
    BKP->DR1 = 0;
    __DSB();
    return BKP->DR1 == 0;
}

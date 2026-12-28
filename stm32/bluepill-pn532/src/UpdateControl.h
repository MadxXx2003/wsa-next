#pragma once
#include <Arduino.h>
#include <stdint.h>

// Custom WSA-Next updater layout. The ROM USART bootloader is used only for
// the one-time combined image installation and remains available for recovery.
#define WSA_UPDATE_BOOT_BYTES 22528u
#define WSA_UPDATE_APP_ADDRESS (0x08000000u + WSA_UPDATE_BOOT_BYTES)
#define WSA_UPDATE_MAGIC 0xB007DA7Au

// STM32F1 backup data registers are 16-bit wide. Keep the 32-bit marker across
// DR1 (low half) and DR2 (high half); assigning the whole value to DR1 silently
// truncates it and makes a 32-bit readback comparison impossible.
#define WSA_UPDATE_MAGIC_LOW  static_cast<uint16_t>(WSA_UPDATE_MAGIC & 0xFFFFu)
#define WSA_UPDATE_MAGIC_HIGH static_cast<uint16_t>((WSA_UPDATE_MAGIC >> 16) & 0xFFFFu)

inline bool WsaEnableBackupWrites() {
    RCC->APB1ENR |= RCC_APB1ENR_PWREN | RCC_APB1ENR_BKPEN;
    // Read back the clock enables before accessing the backup domain.
    (void)RCC->APB1ENR;
    PWR->CR |= PWR_CR_DBP;
    return (PWR->CR & PWR_CR_DBP) != 0;
}
inline bool WsaUpdateRequested() {
    if (!WsaEnableBackupWrites()) return false;
    return BKP->DR1 == WSA_UPDATE_MAGIC_LOW &&
           BKP->DR2 == WSA_UPDATE_MAGIC_HIGH;
}
// Return success only after both 16-bit backup-register writes are visible.
// A system reset preserves DR1/DR2; the resident updater checks the same pair.
inline bool WsaRequestUpdate() {
    if (!WsaEnableBackupWrites()) return false;
    BKP->DR1 = WSA_UPDATE_MAGIC_LOW;
    BKP->DR2 = WSA_UPDATE_MAGIC_HIGH;
    __DSB();
    return BKP->DR1 == WSA_UPDATE_MAGIC_LOW &&
           BKP->DR2 == WSA_UPDATE_MAGIC_HIGH;
}
inline bool WsaClearUpdateRequest() {
    if (!WsaEnableBackupWrites()) return false;
    BKP->DR2 = 0;
    BKP->DR1 = 0;
    __DSB();
    return BKP->DR1 == 0 && BKP->DR2 == 0;
}

# PN532 End-to-End Lifecycle and Transport Audit

**Audit branch:** `pn532-audit-hardening`  
**Base branch:** `pn532-aosp12-completion`  
**Scope:** Android NCI HAL -> Windows host bridge -> PN32 USB CDC -> STM32 firmware -> PN532 I2C transport.

This records confirmed defects, the changes made in this branch, and the hardware tests still required. It separates implementation defects from hypotheses about the original intermittent failure.

## 1. Diagnostic correction

Windows error `0x80100016` is `SCARD_E_NOT_TRANSACTED`. It is the PC/SC status returned by the Windows bridge to the Android HAL; it is **not** the PN532 status byte.

The firmware returns a two-byte target-control result: operation status and detailed PN532 failure code. The Windows bridge deliberately maps any failed target-control operation to `SCARD_E_NOT_TRANSACTED`; therefore the Win32 description ("end a non-existent transaction") is not a diagnosis of the PN532 failure. Correlate Android failures with the Windows `failure=0x..` log.

Firmware failure `0xA7` means raw PN532 status `0x27` (unknown target / invalid current target context). A raw status is only trustworthy after validating the complete PN532 response frame.

## 2. Confirmed defects fixed

### 2.1 Transport failures were ignored

**Before:** I2C/SPI/UART reads and command writes could fail while the driver continued parsing the packet buffer. I2C readiness data was uninitialized before a failed read.

**Risk:** A transport failure could be misreported as a genuine PN532 status.

**Change:** `readdata()` and `writecommand()` now return success/failure; bus results are checked; failed reads clear the destination buffer; RDY is tested using bit 0; ACK reads reject incomplete transfers; UART ACK is handled as its six-byte special frame.

### 2.2 PN532 response frames were not fully validated

**Before:** Lifecycle functions checked only selected bytes and did not consistently validate preamble, LEN/LCS, TFI, response code, DCS and postamble.

**Risk:** A truncated, stale, shifted or corrupted read could be interpreted as a real PN532 status.

**Change:** Added a shared full-frame validator and applied it to GetFirmwareVersion, SAMConfiguration, InAutoPoll, InDataExchange, InDeselect, InSelect, InRelease and InJumpForDEP. PN532 status is forwarded only after frame integrity checks pass. APDU response lengths are checked against both frame capacity and caller capacity.

### 2.3 Duplicate response-ready polling

**Before:** `sendCommandCheckAck()` already waits for the command ACK and then waits for the response-ready state. Several callers polled `waitready()` a second time before reading the response.

**Risk:** The redundant I2C RDY transaction could desynchronize the response read and was not required by the driver contract.

**Change:** Removed duplicate polling from InDeselect, InSelect, InRelease, InAutoPoll, InJumpForDEP, InListPassiveTarget and InDataExchange. The send helper's success contract is now documented: response-ready has already been observed.

### 2.4 Windows could retain a released target forever

**Before:** Firmware `ForgetReleasedTarget()` erased its local inventory after successful InRelease but sent no inventory event. Windows maintains a separate target cache and updates it from TARGET_PRESENT / TARGET_LOST.

**Risk:** Windows could continue advertising a released Tg and stale card metadata. Android could later select a target handle that no longer exists in the PN532.

**Change:** InRelease(0) sends TARGET_LOST. Releasing one Tg sends a replacement TARGET_PRESENT inventory for remaining targets, or TARGET_LOST when none remain. The host processes these events while waiting for the release response.

### 2.5 I2C writes larger than 32 bytes were unsupported

**Before:** Adafruit BusIO limits a single `Adafruit_I2CDevice::write()` to `maxBufferSize()` (32 bytes on this STM32 target). PN532 framing adds eight bytes, so larger APDU command frames could not be sent in one call. The result was previously ignored.

**Change:** I2C command frames are sent in Wire-sized chunks. Intermediate chunks use `stop=false`; only the final chunk sends STOP, keeping the PN532 command frame continuous.

**Hardware verification still required:** confirm STM32 Wire emits repeated START between chunks and that PN532 accepts a long APDU frame split this way. Test an APDU whose complete PN532 frame exceeds 32 bytes.

### 2.6 Type-A ISO-DEP classification and activation

**Before:** A Type-A target returned by generic AutoPoll as type `0x10` with SAK bit `0x20` was neither accepted by `IsIsoDepTarget()` (which only accepted `0x20`) nor treated as MIFARE (the MIFARE classifier excludes SAK bit `0x20`). The host APDU path had the same narrow type check.

**Change:**
- ISO-DEP classification now uses the RF-level SAK bit for both AutoPoll result types `0x10` and `0x20`, while validating the raw Type-A record and allowing ATS to be absent during discovery.
- The Type-A poll profile now tries explicit PN532 AutoPoll type `0x20` before generic `0x00`. NXP specifies that generic `0x00` can resolve to specific result types such as MIFARE `0x10` or ISO14443-4A `0x20`, and AutoPoll stops when a target is found. Ordering the explicit `0x20` first gives the PN532 the opportunity to perform the ISO14443-4 activation/RATS path and return a real ATS before generic Type-A polling.
- Firmware PollControl now accepts type `0x20`.
- Host state and APDU validation accept SAK-confirmed ISO-DEP for both `0x10` and `0x20`.

**ATS distinction:** ATS is not required to classify or retain a discovered Type-A target. However, NCI ISO-DEP interface activation parameters require the genuine RATS response. If it is absent, activation must fail rather than fabricate an ATS. The explicit `0x20` poll is intended to obtain it.

### 2.7 Additional fixes

- Corrected the external declaration of `pn532_packetbuffer` to match the 255-byte definition.
- PN32 USB CDC writes now check partial writes and only report success after header, payload and CRC are queued.
- Low-level InDeselect(Tg=0) is accepted, as specified by NXP for deselecting all initialized targets.
- Target-control failures distinguish write/ACK failure, timeout, malformed response and validated raw PN532 status.

## 3. PN532 protocol facts

- InDeselect(Tg) retains target information; it does not release the target.
- InDeselect(Tg=0) deselects all initialized targets.
- InRelease(Tg) erases target information; InRelease(Tg=0) releases all known targets.
- InSelect(Tg) reselects a previously initialized and deselected target.
- InDeselect status 0x27 means the target is unknown or the current PN532 context does not permit the operation.
- If a target is already deselected, InDeselect should return success.
- During multi-target activation, the first initialized target is put into HALT/SLEEP and the latest initialized target remains active. The HAL tracks the last returned Tg as initially active.

## 4. End-to-end state invariants

1. HAL advertised targets must match the Windows bridge's current inventory.
2. Windows inventory must be replaced or cleared whenever firmware target state is released.
3. A PN532 Tg is active only after successful activation/selection.
4. After InDeselect(Tg), that Tg remains known but is marked sleeping/deselected.
5. After InSelect(Tg), that Tg is active and the previously active Tg is marked sleeping.
6. After InRelease(Tg), that Tg must not remain in any host-side inventory.
7. A failed transport read must never be translated into a raw PN532 status.
8. A raw PN532 status must never be trusted unless the full response frame validates.
9. Polling and target-control operations must remain serialized.
10. A failed InDeselect must not be converted into success or silently replaced with InRelease unless an explicit fallback is invoked and checked.

## 5. Hardware validation plan

Run with the BluePill + PN532, current Windows bridge and existing Android HAL. No HAL rebuild is required for these firmware/bridge tests.

### Startup and transport
- [ ] HELLO / CAPABILITIES / DEVICE_INFO succeeds repeatedly.
- [ ] Firmware version probe and SAMConfiguration succeed with validated response frames.
- [ ] Disconnect/reconnect PN532 I2C and confirm transport failure is not reported as a fabricated PN532 status.
- [ ] USB CDC remains binary-only.
- [ ] Reset the BluePill while the Windows COM handle remains open; confirm DEVICE_INFO invalidates the host's cached polling state and the next ReaderState request resends PollControl.

### Single-target lifecycle
- [ ] Detect one ISO-DEP card and record its actual Tg.
- [ ] Repeat InDeselect(Tg) and InSelect(Tg) at least 20 times.
- [ ] Run InRelease(Tg); confirm Windows inventory removes it.
- [ ] Confirm a subsequent poll advertises a valid new Tg.

### Two-target lifecycle
- [ ] Detect both cards and record ordered Tg values.
- [ ] For ISO-DEP Type-A cards, confirm the profile polls `0x20` before generic `0x00` and returns a genuine ATS.
- [ ] Confirm a `pollType=0x10, SAK=0x20` record is classified as ISO-DEP for discovery, but is not activated with a fabricated ATS.
- [ ] Confirm latest initialized target is active and earlier targets are sleeping.
- [ ] Select sleeping target: verify InDeselect(active Tg), then InSelect(selected Tg).
- [ ] Switch back and verify the reverse sequence.
- [ ] Repeat switching at least 20 times.
- [ ] Exercise Sleep, Idle and Discovery deactivation.
- [ ] After release, confirm Windows does not report the old target if no new card is detected.

### APDU and long-frame transport
- [ ] Exchange a short APDU.
- [ ] Exchange an APDU whose full PN532 command frame exceeds 32 bytes.
- [ ] Confirm no I2C STOP occurs before the final chunk.
- [ ] Confirm response DCS and postamble validation.
- [ ] Confirm oversized responses are rejected without buffer overrun.

### Android integration
- [ ] Capture RF_DISCOVER_CMD, RF_DISCOVER_NTF, RF_DISCOVER_SELECT_CMD, RF_INTF_ACTIVATED_NTF and RF_DEACTIVATE_CMD.
- [ ] Capture Windows DEP_RELEASE_REQUEST logs including operation, Tg, result and detailed firmware failure.
- [ ] Correlate each Android SCARD_E_NOT_TRANSACTED with the exact Windows failure code.
- [ ] Confirm no stale RF_INTF_ACTIVATED_NTF is emitted after failed selection.

## 6. Current status

- This branch contains firmware/library hardening and Windows inventory synchronization.
- No Android HAL functional changes are included.
- The branch has not yet been built on the user's machine or exercised against the physical PN532 after these changes.
- The chunked I2C write path specifically requires hardware verification.
- The PN32 APDU request currently caps the APDU at 62 bytes; NXP documents short C-APDUs up to 261 bytes for InDataExchange. The PN32 frame-size limit and host request/response buffers must be expanded before claiming full short-APDU maximum support.
- The PN532 response buffer and normal-frame parser currently cap returned APDU data at 245 bytes; NXP documents R-APDUs up to 258 bytes. Extended-frame support and end-to-end buffer sizing remain a separate feature gap.
- NFC-DEP discovery/activation is not yet equivalent to full AOSP support. The current compatibility path accepts valid NCI discovery entries but only translates implemented passive A/B/F polling modes. In addition, the separate NFC-DEP exchange/release path still assumes Tg=1 and does not fully restore DEP-active state after reselect. Do not interpret accepted NCI entries as backend capability.
- The PN532 library accepts low-level `InDeselect(Tg=0)`, but the current PN32/Windows control API only exposes Tg=0 for `InRelease`; all-target deselect is not yet routed end-to-end.
- Several legacy Adafruit convenience methods (GPIO, MIFARE, target-emulation and passive-target helpers) are not used by the current NCI path and still have older, weaker response validation. Do not use those methods in the production path until separately hardened.
- Do not merge this branch until firmware build and single-/two-target hardware tests pass.

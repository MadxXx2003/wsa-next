# NFC bridge protocol

The Windows host listens for the Android NFC HAL on Hyper-V socket/vsock port
`0x57534E46` (ASCII `WSNF`). The stream uses the common frame format in
`src/nfc/Protocol.h`.

## Frame

| Offset | Size | Meaning |
|---|---:|---|
| 0 | 4 | ASCII `WSNF` |
| 4 | 1 | Protocol version (`1`) |
| 5 | 1 | Message type |
| 6 | 4 | Payload length, unsigned big-endian |
| 10 | variable | Payload |

Payloads are limited to 1 MiB. A stream may split a frame across reads or
combine several frames in one read.

## Messages

| Type | Value | Direction | Payload |
|---|---:|---|---|
| Hello | 1 | Android → Windows | Empty |
| Hello | 1 | Windows → Android | ASCII `PCSC` |
| ReaderState | 2 | Android → Windows | Empty; request a fresh state |
| ReaderState | 2 | Windows → Android | State byte, protocol byte, ATR length (u16 BE), ATR; when unavailable due to PC/SC error, a u32 error code follows |
| ApduRequest | 3 | Android → Windows | Raw command APDU |
| ApduResponse | 4 | Windows → Android | PC/SC result (u32 BE) followed by response APDU on success |
| Error | 5 | Either | Reserved for protocol-level errors |
| Close | 6 | Either | Empty |

Reader state values: 0 = no card/reader currently enumerated, 1 = connected, 2 = PC/SC error.
Protocol values: 0 = unavailable, 1 = T=0, 2 = T=1.

The Android HAL should send an empty `ReaderState` request periodically while RF discovery is active (a 250–500 ms interval is a reasonable starting point). Every request causes the Windows endpoint to re-inspect PC/SC reader/card presence and refresh the ATR/protocol snapshot. A transition from state 0 to state 1 starts synthetic NFC target discovery; state 1 to state 0 deactivates the target. State 2 is a genuine PC/SC service/reader error, not an empty reader. This is read-only polling: it does not issue an APDU.\n\nThe bridge never sends an APDU on its own. It transmits only an explicit `ApduRequest` received from the Android side. PC/SC connections use shared mode and disconnect with `SCARD_LEAVE_CARD`.


Some USB readers are exposed by Windows only while a card is physically inserted. The host therefore treats `SCARD_E_NO_READERS_AVAILABLE`, `SCARD_E_NO_SMARTCARD`, `SCARD_E_READER_UNAVAILABLE`, and `SCARD_W_REMOVED_CARD` as the normal absent-target state. A reader that vanishes between enumeration and connection is also treated as absent. The next poll enumerates again, so reinsertion can create a new target without restarting the bridge.

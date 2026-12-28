# PN532 / Android 12 AOSP NCI completion plan

This document is the implementation map for the `pn532-aosp12-completion` branch.
It is deliberately written as an engineering checklist: each stage identifies the
protocol contract, the source files that own it, the tests required, and the evidence
needed before calling the stage complete.

## Compatibility target and rules

- Android framework/HIDL target: Android 12 NFC HAL 1.2.
- Controller protocol target: NCI 1.0 as currently advertised by `CORE_RESET_RSP`.
  Do not silently mix NCI 2.x packet layouts or status semantics into this controller.
- Primary behavioral reference: Android 12 `system/nfc` and `external/libnfc-nci`
  implementations, including the NCI packet definitions and RF discovery state machine.
- Hardware RF frontend: PN532. Its AutoPoll result types and InDataExchange limitations
  are not interchangeable with NCI protocol/interface identifiers.
- Preserve physical evidence exactly: UID/NFCID, ATQA/SENS_RES, SAK/SEL_RES, ATQB,
  ATS, ATTRIB_RES, FeliCa SENSF_RES, Jewel data, raw AutoPoll bytes, and PN532 Tg.
  Never fabricate a missing value or infer a protocol from a convenient but unrelated
  field. Discovery must not discard a physical target merely because one activation
  path is not yet implemented.
- Keep the existing working Type-A/Type-B ISO-DEP APDU route regression-tested.
- A successful NCI command response is not proof that the requested behavior exists.
  Unsupported features must be rejected or reported accurately, not acknowledged as
  successful no-ops.
- Every implementation stage must build, pass portable tests, and be reviewed against
  the pinned AOSP Android 12 source before it is marked complete. Physical reader tests
  are tracked separately from CI.

## Current implementation target — NFC-A ISO-DEP only

The active delivery target is deliberately narrower than the long-term roadmap:
**passive NFC-A, ISO-DEP protocol, ISO-DEP RF interface, genuine ATS, and APDU exchange**.
Type-B ISO-DEP, Frame technologies, NFC-DEP, listen mode, and other poll technologies
are out of scope until this path works end to end.

### NXP Android 12 reference

The reference implementation set used for this milestone is:

- NXP Android 12 integration: https://github.com/NXPNFCLinux/nxpnfc_android12
- NXP Android 12 HIDL implementation: https://github.com/NXPNFCProject/nfcandroid_nfc_hidlimpl/tree/br_android_ncihalx_row_12
- NXP Android 12 libnfc-nci fork: https://github.com/NXPNFCProject/NFC_NCIHAL_libnfc-nci/tree/br_android_ncihalx_row_12
- PN532 UM0701-02, InAutoPoll response and target lifecycle: https://www.nxp.com/docs/en/user-guide/141520.pdf

The NXP HIDL HAL is primarily the controller transport and callback boundary; RF
discovery/activation policy lives in the NCI controller and Android NFA state machines.
This project therefore mirrors NCI behavior and PN532 target lifecycle, rather than
copying NXP chip-specific firmware-download or I2C transport code.

### Activation state machine — preserve both paths

1. **One NCI-visible NFC-A ISO-DEP endpoint:** the NFCC activates that endpoint and
   sends `RF_INTF_ACTIVATED_NTF` directly. It does not first send `RF_DISCOVER_NTF`
   or wait for `RF_DISCOVER_SELECT_CMD`.
2. **More than one NCI-visible endpoint:** the NFCC sends one `RF_DISCOVER_NTF` per
   endpoint, marks every non-final result `MORE` and the final result `LAST`, then
   waits for `RF_DISCOVER_SELECT_CMD`. It selects the requested PN532 `Tg` with
   `InSelect` when that target is sleeping, responds to the select command, and only
   then sends `RF_INTF_ACTIVATED_NTF`.
3. These are distinct RF state-machine paths. They share physical-target validation
   and the activation-notification encoder, but a single endpoint must not be forced
   through host selection and a multi-endpoint batch must not be auto-activated.
4. NXP Android 12 libnfc-nci contains ISO-DEP priority logic that can deliberately
   request `RF_DEACTIVATE_CMD(Discovery)` after an initial ISO-DEP activation, resume
   polling, and accept a subsequent activation. The HAL must release the old PN532
   target, restart polling while NCI discovery remains active, and create a fresh
   activation from the new inventory. That first Discovery deactivation is not, by
   itself, proof that Android rejected the activation.
5. PN532 `InAutoPoll` returns the resolved target type, target-data length, and
   physical target record. The `0x00` request is generic passive Type-A; its response
   can identify a MIFARE-family target as `0x10`. `0x20` is explicit ISO14443-4A.
   A `0x10` result is accepted as ISO-DEP only when the actual SAK advertises ISO-DEP
   and a genuine ATS is present. Never infer ISO-DEP from the poll-type byte alone.

### Current capability contract

- `CORE_INIT_RSP` advertises only the ISO-DEP RF interface.
- `RF_DISCOVER_MAP_CMD` retains only the ISO-DEP-to-ISO-DEP mapping. Valid mappings
  for unsupported protocols are ignored; they do not create phantom support.
- `RF_DISCOVER_CMD` schedules passive NFC-A polling only. The PN532 uses explicit
  ISO14443-4A polling followed by generic passive Type-A fallback; only verified
  NFC-A ISO-DEP targets are exposed to Android.
- Discovery and activation packets contain the real ATQA, UID, SAK, and ATS. A target
  without genuine ATS data is not activated.
- NCI DATA on the ISO-DEP connection is reassembled as an APDU and forwarded unchanged
  to PN532 `InDataExchange`; the actual response is returned unchanged.
- The maximum complete ISO-DEP APDU is 62 bytes. This is the same limit reported by
  HIDL `maxIsoDepTransceiveLength` and enforced by the Windows bridge and Blue Pill
  firmware. The NCI reassembler rejects oversized fragmented APDUs before they reach
  the RF worker.
- Android's filtered `NFCSNOOP_LOG_SUMMARY` stores only the three-byte NCI DATA header,
  not the DATA payload. Use the unfiltered/full snoop mode to inspect APDU bytes; use
  HAL HIDL-write and bridge APDU logs to trace payload lengths without logging secrets.
- After PN532 publishes an inventory it pauses AutoPoll. A successful host
  `InRelease(all)` invalidates the Windows bridge's cached PollControl state, so
  the next active discovery iteration must resend PollControl even when the
  profile is unchanged. Without this, the firmware remains paused after the
  first activation/deactivation cycle and the NXP second activation never arrives.
- Other protocols and interfaces are not advertised or selected.

> **Documentation precedence:** The current NFC-A ISO-DEP-only capability contract above
> is authoritative. Later dated sections are historical engineering notes from earlier
> milestones; references there to Type-B, Type-F, Jewel, Frame, or NFC-DEP describe
> previous experiments or future work, not capabilities advertised by the current build.

## Source ownership map

| Component | Responsibility |
|---|---|
| `android/nfc-hal/Nci.h` | Portable NCI constants, packet encoders/decoders, target metadata, protocol-level validation helpers |
| `android/nfc-hal/PcscNfc.h` | HAL controller state: RF mapping, requested discovery configuration, target lifecycle, activation/interface state |
| `android/nfc-hal/PcscNfc.cpp` | HIDL callbacks, NCI command state machine, RF discovery scheduling, interface activation and data dispatch |
| `pc-host/Protocol.h` | Versioned host/Android bridge message contract |
| `pc-host/Bridge.cpp` | Windows bridge command handling and translation to PN532 operations |
| `pc-host/Pn532Serial.h` | Host-side serial framing and PN532 command transport |
| `stm32/bluepill-pn532/src/Pn532Controller.h/.cpp` | PN532 inventory, target lifecycle, RF exchange and raw response extraction |
| `stm32/bluepill-pn532/src/SerialProtocol.h/.cpp` | Firmware-to-host wire protocol and payload validation |
| `tests/nfc/ProtocolTests.cpp` | Portable packet, parser, state-transition, and regression tests |

## Stage 0 — Establish the baseline

Status: baseline inspected; completion evidence still to be recorded on this branch.

- [ ] Record the base commit and current PR relationship.
- [ ] Run the existing Windows NCI tests and bridge build.
- [ ] Run the Android ARM64 HIDL 1.2 HAL build.
- [ ] Run the Blue Pill firmware build.
- [ ] Save the exact workflow run URLs and artifact identifiers.
- [ ] Add regression fixtures for the known-good Type-A ISO-DEP path and Type-B activation
      packet layout before changing shared discovery state.
- [ ] Capture a hardware baseline showing discovery, selection, activation, and APDU exchange.

Exit criteria: reproducible clean baseline and known-good regression tests. No protocol
feature is changed in this stage.

## Stage 1 — NCI configuration and discovery semantics

### 1A. RF_DISCOVER_MAP

Implement the NCI 1.0 mapping table as controller state, not a no-op.

- Parse the count and every three-byte mapping entry:
  `RF_PROTOCOL, MODE, RF_INTERFACE`.
- Validate packet length, legal protocol/interface combinations, mode bits, duplicate
  entries, and the NCI maximum entry count according to the Android 12 NCI definitions.
- Store the mapping atomically only after the complete command validates.
- Apply mappings when constructing discovery notifications and validating
  `RF_DISCOVER_SELECT_CMD`. A selection must match a supported protocol/interface
  mapping for the selected target and polling/listen mode.
- Preserve NCI's default Frame mapping semantics where no explicit mapping exists.
- Do not advertise an interface that has no implemented activation and data path.
- Return the correct command response status for malformed, unsupported, or
  state-inappropriate commands.

Tests:
- Zero entries, maximum entries, truncated entries, extra bytes, invalid mode bits,
  invalid protocol/interface pairs, duplicate entries, valid replacement, failed
  replacement preserving the previous table, and selection against mapped/unmapped pairs.
- Compare encoded response and state transitions with Android 12 NCI code.

### 1B. RF_T3T_POLLING

Implement the actual NCI 1.0 command semantics.

- Parse the complete four-byte payload: big-endian System Code, Request Code, Time Slot
  Number.
- Validate values and command state per NCI 1.0.
- Translate the requested polling parameters into a PN532 FeliCa polling operation only
  when the PN532 backend can honor them exactly.
- Preserve the complete SENSF_RES bytes and parsed IDm/PMm/System Code as supplied;
  do not invent a response when no FeliCa target answers.
- Emit the matching NCI response and notification format, including the actual target
  result data. If the PN532 API cannot honor a requested parameter, return an accurate
  unsupported/failed status instead of pretending the poll happened.
- Define timeout, no-target, malformed-response, and multiple-target behavior explicitly.

Tests:
- Byte-order tests for System Code, all Request Code values supported by the controller,
  time-slot boundaries, malformed lengths, no target, valid SENSF_RES, and invalid/truncated
  SENSF_RES.
- Cross-check command and notification layouts against Android 12 NCI packet definitions
  and the NFA T3T polling implementation.

### 1C. RF_DISCOVER_CMD and technology scheduler

- Parse every `RF_TECH_AND_MODE` and frequency entry; retain the requested ordered set.
- Validate legal poll/listen modes and frequency values instead of reducing them to a
  single boolean.
- Build the PN532 AutoPoll technology list from the requested technologies only.
- Define how NCI frequency weights map to PN532 AutoPoll's fixed polling cadence. If exact
  weighting cannot be represented, document the deterministic approximation and do not
  claim exact timing equivalence.
- Reconfigure or stop the current poll loop safely when a new discovery cycle starts.
- Preserve raw inventory records, including technologies that currently have no activation
  path. Filter only when creating an NCI notification for a supported and mapped path.
- Handle empty discovery configuration, unsupported technology, duplicate modes,
  discovery already active, and deactivation/restart transitions consistently.

Tests:
- A-only, B-only, F-only, mixed A/B/F, empty, unsupported, listen-only, invalid frequency,
  duplicate entries, reconfiguration, and target discovery while each configuration is active.
- Verify that the PN532 command actually receives the expected technology list.

Stage 1 exit criteria: mapping and discovery commands alter real controller/backend behavior;
all parser and state tests pass; Android 12 NCI behavior is source-reviewed; ISO-DEP regression
tests remain green.

## Stage 2 — Frame interface (Type 1 / Type 2 / Type 3)

Do not implement this as an alias for ISO-DEP. Frame RF uses raw technology-specific frames.

### 2A. Frame activation and NCI notifications

- Add explicit per-target activation capability metadata derived from the physical inventory.
- Implement `RF_DISCOVER_SELECT_CMD` for valid Frame mappings and protocol values.
- Build the appropriate `RF_INTF_ACTIVATED_NTF` technology parameters for Type 1, Type 2,
  and Type 3 using the AOSP NCI 1.0 field ordering and lengths.
- Preserve the exact poll response bytes required by each technology.
- Keep the current ISO-DEP activation builder unchanged unless a regression test proves a
  shared correction is required.

### 2B. Raw frame exchange

- Extend the bridge wire protocol with explicit frame exchange request/response messages.
- Firmware must select the right PN532 operation for each technology. Do not assume
  `InDataExchange` is interchangeable with Type-1/T2T/T3T raw-frame operations.
- Define timeout, CRC/parity, framing, retry, chaining, and error behavior per PN532 command.
- Keep APDU messages and frame messages separate in the wire protocol and HAL dispatch.
- Bound payload sizes at every boundary and reject malformed lengths before touching RF.

### 2C. Per-technology support

- Type 1 / Jewel: implement only operations supported by the PN532 firmware API and validate
  response framing against the NCI Frame interface.
- Type 2 / MIFARE Ultralight-compatible: support raw frame commands; do not claim proprietary
  MIFARE Classic authentication or sector operations unless explicitly implemented.
- Type 3 / FeliCa: implement raw frame exchange and the NCI Frame activation path; keep
  `RF_T3T_POLLING` discovery semantics distinct from generic frame transceive.
- Unsupported commands must return truthful failures. No synthetic success frames.

Tests:
- Exact NCI activation fixtures per technology; frame request/response round trips;
  zero-length and maximum payloads; timeout; CRC/parity errors; malformed firmware frames;
  target loss during exchange; deactivation while a request is queued; and ISO-DEP isolation.

Stage 2 exit criteria: each advertised Frame technology can be selected, activated, exchanged,
and deactivated on the actual PN532 hardware. If any technology is incomplete, do not advertise
it as supported in CORE_INIT.

## Stage 3 — NFC-DEP and complete Type-B behavior

### 3A. NFC-DEP capability and mapping

- Advertise NFC-DEP only after the complete activation and data path exists.
- Implement the correct protocol/interface mapping and selection combinations.
- Preserve ATR_REQ/ATR_RES bytes and negotiated parameters exactly.
- Support passive A and passive F paths only when the PN532 returns the required DEP
  information. Active mode/listen mode must not be advertised unless implemented.

### 3B. NFC-DEP data transport

- Implement NCI data packet transport to the PN532 DEP exchange operation.
- Handle DEP packet chaining, MI/NAK, timeout, target loss, and deactivation semantics.
- Keep NFC-DEP transport independent from ISO-DEP APDU reassembly and Frame raw exchange.

### 3C. Type-B ISO-DEP completeness

- Validate the exact SENSB_RES and ATTRIB_RES source offsets and lengths from PN532 AutoPoll.
- Build discovery and activation notifications matching AOSP's Type-B parser.
- Preserve all 12 SENSB_RES bytes and the complete ATTRIB_RES response.
- Route ISO-DEP APDUs through the same well-tested APDU path without translating Type-B
  metadata into Type-A fields.
- Test absent, zero-length, truncated, and maximum-length ATTRIB_RES responses according to
  the actual NCI and PN532 contracts.

Tests:
- AOSP parser-compatible byte fixtures for passive DEP A/F, DEP activation, Type-B discovery,
  Type-B activation, data chaining, error/deactivation, and the existing Type-A ISO-DEP flow.
- Hardware traces must demonstrate select response, activation notification, at least one
  successful exchange, and clean deactivation.

Stage 3 exit criteria: all advertised DEP and Type-B combinations are protocol-tested and
hardware-tested. Anything not implemented remains unadvertised and is documented as unsupported.

## Stage 4 — Final compatibility and regression gate

- Rebuild Android ARM64 HIDL 1.2, Windows bridge, portable NCI tests, and all firmware variants.
- Run static analysis or compiler warnings with the repository's configured warning policy.
- Review every command against the Android 12 NCI 1.0 definitions and AOSP state machine.
- Run a full hardware matrix: Type-A ISO-DEP, Type-B ISO-DEP, Type-1, Type-2, Type-3,
  passive DEP A/F, target removal, multiple targets, reconnect, Android NFC service restart,
  and repeated open/close.
- Record each result as one of: code-reviewed, unit-tested, build-tested,
  protocol-tested, or hardware-tested. Never conflate these evidence levels.
- Update this document with commit IDs, CI run URLs, test output, and known limitations.

## Required implementation notes in source

New state fields and non-obvious packet handlers must have short comments explaining:
1. which NCI/AOSP state or field they represent;
2. which source bytes they preserve or transform;
3. which component owns the next operation (HAL, Windows bridge, or PN532 firmware);
4. what happens for unsupported or malformed input.

Comments should explain intent and invariants, not restate the code line-by-line.

## Reference sources

- Android NCI packet definitions: https://android.googlesource.com/platform/system/nfc/+/android-12.0.0_r1/src/nci_packets.pdl
- Android NCI native implementation: https://android.googlesource.com/platform/system/nfc/+/android-12.0.0_r1/src/nfc/nfc/nfc_ncif.cc
- Android NFA RF discovery state machine: https://android.googlesource.com/platform/external/libnfc-nci/+/android-12.0.0_r1/src/nfa/dm/nfa_dm_act.cc
- Android NFA Type 3 polling implementation: https://android.googlesource.com/platform/external/libnfc-nci/+/android-12.0.0_r1/src/nfc/nci/nci_hmsgs.cc
- Android 12 NFC application/native manager: https://android.googlesource.com/platform/packages/apps/Nfc/+/android-12.0.0_r1/nci/jni/NativeNfcManager.cpp
- NXP PN7160 Android 12 reference delivery: https://github.com/NXPNFCLinux/nxpnfc_android12
- PN532 User Manual UM0701-02: https://www.nxp.com/docs/en/user-guide/141520.pdf

## Current implementation baseline (before this plan)

The inherited branch has:
- a workingly structured NCI 1.0 command/data packet parser and ISO-DEP APDU reassembly;
- Type-A and Type-B ISO-DEP discovery/activation packet builders;
- a PN532 AutoPoll inventory parser retaining raw target records;
- an existing Windows bridge and Blue Pill PN532 firmware transport;
- existing tests for NCI framing, discovery packets, activation layouts, and APDU fragmentation.

Known incomplete behavior at branch creation:
- RF_DISCOVER_MAP validates only the outer payload length and does not store/apply mappings;
- RF_T3T_POLLING validates only the payload length and does not perform requested polling;
- RF_DISCOVER_CMD reduces all requested modes/frequencies to a boolean;
- Frame is advertised in CORE_INIT although Frame selection/activation/data exchange is incomplete;
- NFC-DEP discovery encoders exist but full activation/data exchange is incomplete;
- Type-B requires end-to-end hardware proof.

Do not change this baseline section retroactively. Append dated implementation entries below.

## Implementation log

### 2026-12-27 — Plan and source map created

- Created the dedicated `pn532-aosp12-completion` branch from
  `pn532-iso-dep-aosp12l-fix`.
- Added this document before feature implementation so every later code change has a
  traceable stage, owner, protocol contract, and acceptance test.
- No runtime code has been changed in this commit.
- Evidence: branch creation succeeded; no build or hardware claim is made by this planning commit.

### 2026-12-27 — Stage 1 discovery-map slice

- Added a portable RF_DISCOVER_MAP_CMD decoder for protocol/mode/interface triples. It validates the entire table before state replacement, rejects malformed lengths, duplicate protocol/mode entries, unknown protocols, and incompatible interfaces.
- The HAL now stores the map table and filters PN532 inventory before emitting RF_DISCOVER_NTF; discovery IDs are assigned only to mapped, encodable targets. ISO-DEP selection rechecks the configured mapping for the selected target's actual NFC-A or NFC-B polling mode.
- Added the NCI NFC-DEP interface identifier to mapping validation so an NFC-DEP mapping can be represented accurately, although NFC-DEP activation remains unsupported.
- Added portable tests for valid Type-A/Type-B ISO-DEP mappings, malformed/truncated tables, duplicate entries, incompatible interfaces, and Type-3 polling parameter decoding.
- RF_T3T_POLLING_CMD now validates the four SENSF_REQ parameter bytes and explicitly rejects a valid request because the current bridge/firmware contract cannot transport System Code, Request Code, and TSN to a parameterized PN532 poll. This replaces the previous false-success no-op. Actual T3T polling response/notification support remains open.
- Added the completion branch to the workflow's push trigger and the target base branch to the pull-request trigger. No Actions run was visible for the resulting commits when checked; therefore no CI pass is claimed.
- Evidence level: code changes committed; portable tests authored but not executed in this environment; Android build and physical PN532/Android validation remain pending.
- Current limitation: RF_DISCOVER_CMD still collapses requested technology modes and polling frequencies to a boolean; Frame/NFC-DEP/Type-3 activation and data paths remain incomplete. This is a partial Stage 1 implementation, not a Stage 1 exit.
### 2026-12-27 — RF mapping conformance correction

- Cross-checked RF_DISCOVER_MAP against NCI 1.0 Table 42/43: the Mode octet is a POLL/LISTEN bitmask, not the RF technology/mode in RF_DISCOVER_CMD. Corrected the parser, duplicate-protocol rule, and default-Frame behavior accordingly.
- Corrected the runtime policy: mapping does not suppress discovery notifications, and RF_DISCOVER_SELECT_CMD explicitly overrides the default mapping. The HAL now keeps compact discovery IDs for all encodable physical targets and validates an explicit ISO-DEP selection against the real target and supported interface.
- Corrected Type-3 polling semantics: the four command bytes are preserved as opaque SENSF_REQ parameters. A valid command currently receives STATUS_SEMANTIC_ERROR because this HAL has not activated the poll-side Frame interface and the bridge cannot yet transport the SENSF_REQ. This is deliberately not acknowledged as successful.
- These corrections supersede the earlier Stage 1 mapping-slice wording above where it described per-technology mode triples or filtering targets by the mapping table.
- Reference check: NCI 1.0 specifies the mapping mode bits, default Frame mapping, explicit select override, and T3T polling state preconditions. No runtime build or hardware test is claimed.
### 2026-12-27 — First full CI pass

- GitHub Actions run [52052739884](https://github.com/MadxXx2003/wsa-next/actions/runs/52052739884) completed successfully on code/test commit ce7ded97fd1bba75b51e685f494f2772253f21b4.
- Windows job: portable NFC protocol/NCI tests passed; PC/SC host compiled; artifact upload passed.
- Android ARM64 job: Android 12L HIDL 1.2 HAL module compiled; Magisk module and vendor installer packaging passed; artifact upload passed.
- This verifies compilation and portable tests only. It does not verify NFC RF behavior, target activation, Type-F polling, Frame/NFC-DEP exchanges, or the physical SM-T585 + PN532 setup.

### 2026-12-27 — Stage 1: discovery scheduling and PN532 poll-profile transport

- Implemented strict NCI 1.0 RF_DISCOVER_CMD parsing for passive NFC-A, NFC-B, and NFC-F polling entries. The parser checks exact payload length, duplicate technology modes, and discovery-frequency values 1 through 10. Unsupported active/listen modes are rejected with STATUS_INVALID_PARAM rather than acknowledged and ignored.
- Converted NCI technology requests into actual PN532 InAutoPoll type/frequency pairs: NFC-A -> generic passive A plus Jewel; NFC-B -> generic passive B plus ISO14443-4B; NFC-F -> 212 and 424 kbps FeliCa/passive-DEP poll types.
- Extended the HAL-to-Windows READER_STATE control payload to carry the poll profile, then forwarded it over the existing PN532 serial PollControl command. The firmware validates and stores the profile and returns the configured count in its acknowledgement.
- Reworked the Blue Pill poller to build each InAutoPoll list from technologies due in the current discovery round. A technology with frequency N is included every Nth scheduler round; skipped rounds are not misreported as empty RF inventories. Type-B fallback only retries without B entries after an explicit PN532 command rejection.
- Preserved the selected profile across PN532 controller re-probes and reset the round counter when a profile changes.
- Added portable tests for A/B/F configuration parsing, invalid/unsupported modes, duplicate entries, malformed payloads, zero configurations, and conversion to PN532 type/frequency pairs.
- Important timing limitation: the frequency ratio is enforced over firmware discovery rounds, currently scheduled by the existing approximately 200 ms main-loop cadence and PN532 InAutoPoll transaction duration. It is not yet calibrated against Android's configured NCI TOTAL_DURATION or proven against the exact RF discovery-period timing in the NCI 1.0 specification. Do not claim cycle-accurate timing.
- Added a dedicated PlatformIO Blue Pill firmware build job to CI. The job has been added but its first run is pending.
- Evidence level: code committed and portable tests authored; Windows, Android, and firmware CI results pending; physical PN532/Android behavior not yet verified.

### 2026-12-27 — CI feedback and NCI status-code correction

- The first CI attempt after adding firmware coverage exposed two integration issues, not protocol-test failures: the Windows host switch needed a scope around ReaderState-local variables, and the Ubuntu runner's pipx executable was not at the hard-coded `~/.local/bin/pio` path. Both have been corrected; the workflow now invokes PlatformIO via `pipx run`.
- Windows portable protocol/NCI tests passed on the first attempt. The Windows host compile failed on the switch-scope issue above; it is fixed in commit d85698abfa767159edebbfc08b69dccaa7936dc1.
- Blue Pill firmware compilation did not start on the first attempt because of the PlatformIO executable path. The corrected workflow will retry it.
- Android ARM64 build was still running when this entry was written.
- Corrected NCI response status values for the new discovery handlers: malformed command lengths -> STATUS_SYNTAX_ERROR (0x05), unsupported/RFU technology parameters -> STATUS_INVALID_PARAM (0x09), invalid T3T state -> STATUS_SEMANTIC_ERROR (0x06), and active discovery -> STATUS_DISCOVERY_ALREADY_STARTED (0xA0).

### 2026-12-27 — Stage 2: NFC-A Type-2 Frame interface path

- Added real NCI Frame-interface activation notifications for NFC-A Type-1/Jewel and Type-2 targets. Type-1 uses PROTOCOL_T1T with SENS_RES and zero NFCID1/SEL_RES lengths; Type-2 uses PROTOCOL_T2T with the retained SENS_RES, NFCID1 and SEL_RES. Both advertise the actual 62-byte raw-frame transport limit and zero activation-parameter bytes.
- RF_DISCOVER_NTF now retains and advertises genuine Jewel records (PN532 poll type 0x04, Tg + SENS_RES + four-byte JEWELID). RF_DISCOVER_SELECT_CMD accepts the explicit (PROTOCOL_T1T, Frame) pair only for that validated record, and (PROTOCOL_T2T, Frame) only for a poll type 0x10 record with SAK 0x00, valid NFCID1, and exact raw-record consistency. ISO-DEP selection remains separate and unchanged.
- Added distinct host wire FrameRequest/FrameResponse message types, separate PN532 serial FrameRequest/FrameResponse commands, a dedicated PN532 raw-frame exchange routine, and HAL dispatch based on the active RF interface. Type-2 commands are not passed through the APDU compatibility path or SELECT workaround.
- Raw Frame errors do not generate synthetic APDU 6F00 responses. The Frame interface leaves RF protocol/timeout error interpretation to the DH, consistent with NCI's Frame-interface behavior.
- Added tests for Type-2 Frame activation packet bytes and the distinct host wire message types.
- Scope limitation: Type-1 support is limited to PN532-native Jewel RALL/READ/RSEG/WRITE-NE/WRITE-NE8/WRITE-E/WRITE-E8/RID command opcodes handled by InDataExchange; nonstandard bit-level operations outside the PN532-supported Jewel command set are rejected rather than approximated. Type-2 supports raw byte-frame exchange. Type-3 now has Frame activation, FeliCa data exchange, and state-gated SENSF_REQ polling; these paths still need physical tag proof. NFC-DEP and physical read/write proof remain outstanding. Type-B Frame discovery, activation and raw data transport are now implemented and covered by portable packet tests.
- Evidence level: Windows protocol tests, Windows host compile, Android ARM64 HAL build, and Blue Pill PlatformIO firmware build passed on the previous discovery-scheduler commit (Actions run 52054484022). The current Frame-interface changes are queued for a fresh CI run; no build pass is claimed for them yet.
### 2026-12-27 — Stage 2 extension: Type-1/Jewel Frame support

- Corrected the PN532 Jewel AutoPoll record length to seven bytes (Tg + SENS_RES + four-byte JEWELID), based on UM0701-02. The earlier nine-byte check was too strict and would have discarded valid Type-1 records.
- The HAL now preserves the raw Jewel record, exposes its real SENS_RES in RF_DISCOVER_NTF, and builds a PROTOCOL_T1T + Frame RF_INTF_ACTIVATED_NTF with no fabricated NFCID1/SEL_RES.
- Type-1 Frame requests use a distinct host/serial Frame transport and PN532 InDataExchange. Firmware currently allows the eight Jewel command opcodes documented for PN532 InDataExchange: RALL, READ, RSEG, WRITE-NE, WRITE-NE8, WRITE-E, WRITE-E8, and RID; other Type-1 commands needing raw bit framing/CIU register control fail explicitly.
- Added Type-1 discovery and activation packet tests. Subsequent CI runs passed the Windows protocol suite, Android HIDL build and Blue Pill firmware build; no Type-1 runtime or physical-tag success is claimed.
### 2026-12-27 — Stage 2 extension: NFC-F Type-3 Frame and T3T polling

- Added strict Type-3 target validation for PN532 passive FeliCa records (poll type 0x11/0x12, 18/20-byte POL_RES, response code 0x01) and a Frame-interface RF_INTF_ACTIVATED_NTF carrying the real SENSF_RES, bit rate, and zero activation parameters.
- RF_DISCOVER_SELECT_CMD now accepts (PROTOCOL_T3T, Frame) only for a validated Type-3 record. Frame data exchange routes the full FeliCa LEN/CMD/data frame through PN532 InDataExchange.
- Implemented RF_T3T_POLLING_CMD for the correct NCI state only: activated poll-side Frame interface + PROTOCOL_T3T. The four SENSF_REQ parameter bytes are preserved and sent as LEN/CMD/parameters; the HAL returns RF_T3T_POLLING_RSP and then a validated RF_T3T_POLLING_NTF containing one SENSF_RES or STATUS_FAILED with no additional fields. Invalid state returns STATUS_SEMANTIC_ERROR and no notification.
- Added portable tests for Type-3 discovery/activation bytes and successful/failed T3T polling notification layouts. These are protocol tests only; actual SENSF_REQ RF behavior remains unverified on the physical PN532.
### 2026-12-27 — Full CI pass after Frame/Type-3 implementation

- GitHub Actions run [52056608802](https://github.com/MadxXx2003/wsa-next/actions/runs/52056608802) passed all three jobs on commit 0ab3c38e97de72159bc35ce1fc117b1830ca2a00.
- Windows: NCI/protocol regression tests passed; PC/SC host and bridge compiled; artifacts uploaded.
- Android: Android 12L HIDL 1.2 ARM64 HAL compiled; Magisk module and vendor installer packaging passed; artifacts uploaded.
- Firmware: PlatformIO Blue Pill PN532 build passed.
- This validates source compilation and portable packet tests for the Type-1, Type-2, Type-3 and T3T notification paths. It does not establish RF interoperability, tag read/write behavior, SENSF_REQ operation on real FeliCa, or NFC-DEP support.
### 2026-12-27 — Stage 2 extension: NFC-B Frame and NFC-F discovery configuration

- Implemented NFC-B Poll Frame discovery/selection/activation for genuine PN532 Type-B inventory records (poll type 0x03 with an empty ATTRIB_RES). The endpoint is advertised as PROTOCOL_UNDETERMINED + Frame; Type-B ISO-DEP remains a separate PROTOCOL_ISO_DEP + ISO-DEP path.
- Corrected NCI Table 56 SENSB_RES encoding for both discovery and activation: the PN532 ATQB includes the 0x50 response code, but NCI carries bytes 2..12/13, so the code now removes 0x50 and emits the 11-byte response parameter with a 0x0B length. Type-B ISO-DEP activation uses the same corrected technology-specific parameters and retains the real ATTRIB_RES separately.
- Added portable tests for Type-B Frame discovery/activation, Type-B ISO-DEP parameter lengths, malformed Type-B inventory, and 212/424 kbps NFC-F poll-profile selection.
- Added NCI 1.0 PF_BIT_RATE (0x18), default 212 kbps, with valid 212/424 kbps selection mapped to PN532 InAutoPoll generic F poll types. PF_RC_CODE (0x19) is exposed with its default value 0; non-default values are rejected as invalid because the current PN532 InAutoPoll API does not accept custom SENSF_REQ initiator data. No silent fallback to a different request code is performed.
- Fresh GitHub Actions run [52058984825](https://github.com/MadxXx2003/wsa-next/actions/runs/52058984825) passed all three jobs on commit ec3496c37cf6215501b5971fd379e1ad5734d568: Windows NCI/protocol tests and PC/SC host build; Android 12L ARM64 HIDL 1.2 build and installer packaging; Blue Pill PN532 firmware build.
- These results prove packet layout tests and compilation only. NFC-B RF operation, FeliCa 424 kbps polling, Type-B tag read/write, and all Type-3/Type-1 physical operations still require a real PN532 and tags.
### 2026-12-27 — NCI 1.0 capability/configuration audit and Type-A MIFARE support

- Added MIFARE protocol selection over the Frame RF interface. Only genuine PN532 0x10 records with a consistent NFCID1 and a non-DEP SAK are accepted; MIFARE Classic/Plus-family raw exchanges use the same separate Frame transport as Type-1/Type-2. SAK values indicating unresolved ISO-DEP or NFC-DEP are not misreported as MIFARE.
- Implemented `RF_PARAMETER_UPDATE_CMD` validation against the active RF technology and fixed TX/RX rates. Requests that would require unsupported rate changes or NFC-B timing changes return invalid-parameter status and identify the rejected parameter IDs.
- Corrected `CORE_INIT_RSP` capability claims: RF discovery-frequency configuration is advertised; the static RF logical connection is reported; listen-routing size and large-parameter segmentation are reported as zero; only Frame and ISO-DEP interfaces are advertised. No NFC-DEP interface or dynamic connection is claimed.
- Implemented NCI `CORE_SET_CONFIG` Len=0 reset-to-default semantics and preflight validation of the entire TLV stream before applying updates. Supported defaults include TOTAL_DURATION, PB_AFI, PB_ATTRIB_PARAM1, PB_SENSB_REQ_PARAM, PF_BIT_RATE, PF_RC_CODE, PB_H_INFO, PI_BIT_RATE and PA_ADV_FEAT. Unsupported PA/PB bail-out controls, non-default PF_RC_CODE, non-default NFC-B request settings and unsupported bit rates are rejected instead of silently accepted.
- `TOTAL_DURATION` is now carried from the Android HAL through the Windows bridge to the Blue Pill scheduler. The scheduler uses it as the discovery period and the requested duration is extended when necessary to cover the configured PN532 poll technologies (approximately 150 ms per technology), as permitted by NCI 1.0. Poll-frequency values are scheduled against these actual discovery periods.
- Invalid `RF_DISCOVER_MAP_CMD` configurations now put the mapping state into an invalid state until a valid map is installed or a reset-configuration reset occurs. A keep-configuration reset preserves the mapping state.
- Unsupported operations are no longer acknowledged as successful no-ops: dynamic `CORE_CONN_CREATE_CMD` requests, non-empty listen-routing tables and RF SLEEP/SLEEP_AF deactivation are rejected. NFC-DEP Type-A records are not advertised as MIFARE, and NFC-DEP Type-F records are not advertised as Type-3 until a real NFC-DEP activation/data path exists.
- Full CI run [52061411806](https://github.com/MadxXx2003/wsa-next/actions/runs/52061411806) passed all three jobs on commit 733ee56eba09651f5a276e70922032aabb1f13bf: Windows NCI/protocol tests and host build; Android 12L ARM64 HIDL 1.2 build and both installer packages; Blue Pill firmware build.
- Remaining major protocol gap: NFC-DEP polling activation/data exchange/release. Listen mode, NFC-DEP target mode, unsupported sleep/deactivation sequences, advanced Type-1 bit framing, and physical-tag validation remain outstanding.

### 2026-12-27 — Android 12 startup configuration and host routing correction

- Added the NCI 1.0 `LF_T3T_MAX` configuration parameter (ID `0x52`) with value zero because this reader-only NFCC does not expose local Type-3 card-emulation IDs. This is the parameter queried by AOSP 12 `NativeNfcManager` during startup; it is readable and remains read-only to `CORE_SET_CONFIG`.
- Advertised a bounded 253-byte listen-mode routing table in `CORE_INIT_RSP`. AOSP's `RoutingManager` installs default protocol/technology routes to the DH even when no off-host secure element exists. A zero capacity caused the observed `nfa_ee_api_set_proto_cfg Exceed LMRT size` errors.
- Implemented NCI 1.0 host-only routing-table staging and readback: validates routing TLV structure, accepts only DH NFCEE ID 0, supports the More/last-message sequence, enforces the advertised capacity, clears the table on malformed/unsupported updates, and returns the current table in `RF_GET_LISTEN_MODE_ROUTING_NTF`. Off-host routes remain rejected because no UICC/eSE is present.
- The capacity is 253 bytes rather than 255 so the complete table plus the two-byte GET_ROUTING notification header fits within the advertised 255-byte NCI control payload.
- Added/updated the CORE_INIT response regression fixture and retained portable protocol tests. GitHub Actions is rebuilding the Windows protocol suite, Android ARM64 HIDL 1.2 HAL, and Blue Pill firmware; results are not claimed until the run for the final commit completes.
- The HCI Access Interface warning is not addressed by inventing an NFCEE: this device has no secure element, so the HAL continues to report zero NFCEEs. The immediate startup configuration failures above are addressed independently.

## 2026-12-27 RF discovery compatibility correction

The Android 12L startup trace exposed a valid mixed NCI RF discovery profile that the PN532-specific parser had incorrectly rejected. The request contained passive Poll A/B/F, passive Listen A, Poll V, and proprietary Listen mode (0xFF). The old parser accepted only Poll A/B/F, returned STATUS_INVALID_PARAM (0x09) for the whole request, and consequently never enabled PN532 polling.

The parser now validates standard and proprietary NCI technology/mode values and their discovery-frequency fields without confusing valid-but-unimplemented modes with malformed NCI. The PN532 profile builder still translates only the implemented passive Poll A/B/F modes; valid listen, active, Poll V, and proprietary modes are retained as accepted request entries but are not falsely represented as PN532 capabilities. This lets Android's mixed discovery request start while keeping the physical reader's actual capabilities explicit.

Regression coverage includes the exact six-entry Android 12L profile, the five resulting PN532 poll-profile entries, valid-but-unimplemented active polling, and rejection of a reserved technology/mode value.


## 2026-12-27 PN532 poll-control validation correction

The first hardware retest confirmed that Android's mixed RF_DISCOVER request now receives STATUS_OK and the HAL emits a five-entry PN532 poll profile. The Windows serial backend then disconnected because its SetPolling validator rejected technology value 0x00. That value is not a missing/invalid entry: it is the PN532 InAutoPoll generic passive NFC-A (106 kbps) poll type, and the Blue Pill firmware already accepts and dispatches it.

Removed the incorrect nonzero-type check while retaining the frequency range validation. This allows the exact profile generated for the Android 12L request to reach the firmware, where the existing poll-control parser validates the supported technology list and returns an acknowledgement. This fixes the observed immediate host-side rejection; actual RF inventory still requires a hardware retest.

The trace also shows separate CORE_SET_CONFIG/CORE_GET_CONFIG parameter mismatches (SET IDs 0x51/0x58; GET IDs 0x30/0x31/0x32/0x38/0x50). Those are not silently accepted as part of this polling fix and remain a distinct AOSP configuration-fidelity task.



### 2026-12-27 — Poll-A discovery notification investigation

- Reviewed the physical retest's exact `RF_DISCOVER_NTF` bytes against NCI 1.0 and AOSP's `nfc_ncif_decode_rf_params()`. The Poll-A technology parameters correctly include SENS_RES[2], NFCID1 length, NFCID1, SEL_RES response length, and SEL_RES. The `0x01` before `0x20` is required and must not be removed.
- A speculative encoder change that removed this required field was immediately reverted. Regression tests now explicitly assert the required SEL_RES length and value.
- The notification in the supplied trace is structurally consistent with that AOSP parser. The remaining failure is after discovery notification delivery and before successful target selection; no successful `RF_DISCOVER_SELECT_CMD`/activation is present in the trace.
- Next investigation target: AOSP's RF discovery/select state handling and the HAL's RF_DISCOVER_MAP semantics, including whether the target's protocol/interface mapping matches Android's expected ISO-DEP endpoint. Do not alter the valid Poll-A parameter layout.

## 2026-12-27 — NCI single-endpoint automatic activation (AOSP/NXP review)

### Root cause corrected

The previous HAL treated every RF discovery as a two-phase operation: send RF_DISCOVER_NTF, wait for RF_DISCOVER_SELECT_CMD, then send RF_INTF_ACTIVATED_NTF. That policy was incorrect for a single remote endpoint supporting one RF protocol.

NCI 1.0 section 5.2 distinguishes the states:

- **One remote endpoint, one RF protocol:** the NFCC automatically performs the protocol activation required by the mapped RF interface, sends RF_INTF_ACTIVATED_NTF, and enters RFST_POLL_ACTIVE. It does not send RF_DISCOVER_NTF and does not wait for host selection.
- **Multiple endpoints, or one endpoint supporting multiple RF protocols:** the NFCC sends discovery notifications with MORE/LAST semantics, enters the host-selection path, and waits for RF_DISCOVER_SELECT_CMD.
- **Automatic activation failure:** the NFCC sends CORE_GENERIC_ERROR_NTF with DISCOVERY_TARGET_ACTIVATION_FAILED and remains in discovery.

This is specified in NCI 1.0 section 5.2.2–5.2.4 and is also shown in NXP's PN7120 UM10819, Figure 42: with ISO-DEP mapped to the ISO-DEP interface, the NFCC performs Type-A anticollision, RATS/ATS, and optional PPS before sending RF_INTF_ACTIVATED_NTF. NXP's Figure 43 shows the separate multi-endpoint host-selection case.

### PN532 activation evidence

The PN532 User Manual UM0701-02 defines InAutoPoll type 0x20 as passive 106-kbps ISO14443-4A and 0x23 as passive ISO14443-4B. Its AutoPoll target records include the real ATS for Type-A ISO14443-4 targets and the ATTRIB_RES for Type-B targets. The PN532 performs the corresponding activation before the host uses InDataExchange. The HAL therefore treats pollType=0x20 plus a real ATS as the completed Type-A ISO-DEP activation, and Type-B ISO-DEP only when a real ATTRIB_RES is present. A Type-A SAK bit by itself is not proof that RATS/ATS has completed.

### Implementation

- **android/nfc-hal/Nci.h**
  - Added CoreGenericErrorNotification() for the NCI activation-failure notification.
  - Added ResolveTargetProtocolInterface() to resolve the one physical target against the committed RF_DISCOVER_MAP_CMD table and only choose interfaces with an implemented data path.
  - Added TargetActivatedNotification() to build the appropriate Frame or ISO-DEP activation notification from the actual PN532 record. Type-A ISO-DEP requires a non-empty, validated ATS; Type-B ISO-DEP requires the actual ATTRIB_RES. No UID, ATS, or ATTRIB_RES is synthesized.
- **android/nfc-hal/PcscNfc.cpp**
  - Replaced the unconditional two-phase discovery path.
  - For exactly one physical target, resolves its protocol/interface, stores its PN532 Tg and NCI discovery ID, establishes the active RF session, and sends RF_INTF_ACTIVATED_NTF directly. No RF_DISCOVER_NTF or host RF_DISCOVER_SELECT_CMD is emitted on this path.
  - If that single endpoint cannot complete a valid activation, sends CORE_GENERIC_ERROR_NTF(DISCOVERY_TARGET_ACTIVATION_FAILED); it does not misreport an incomplete endpoint as activated.
  - For multiple physical targets, retains the existing discovery batch with MORE on intermediate notifications and LAST on the final notification. The existing RF_DISCOVER_SELECT_CMD handler remains the host-selection path.
  - Retains a failed single-target inventory snapshot to avoid repeatedly emitting the same activation error on every reader poll. A changed or removed inventory clears the latch.
- **tests/nfc/ProtocolTests.cpp**
  - Added a Type-A ISO-DEP single-target fixture with real ATS bytes and asserts the direct ISO-DEP activation notification.
  - Asserts that a missing ATS causes activation failure and checks the exact generic-error notification.
  - Adds a Type-2 Frame single-target auto-activation fixture and verifies NCI's default Frame mapping.

### Source review and source availability

- AOSP's NativeNfcManager::handleRfDiscoveryEvent() waits while the NCI discovery notification says MORE, then invokes NfcTag::selectFirstTag() for the completed discovery batch. NfcTag::selectFirstTag() selects the protocol and corresponding Frame/ISO-DEP interface. See [AOSP NativeNfcManager.cpp](https://android.googlesource.com/platform/packages/apps/Nfc/+/f9b31a4902e766e244d1ef3619f40fc495d7a2cd/nci/jni/NativeNfcManager.cpp), [AOSP NfcTag.cpp](https://android.googlesource.com/platform/packages/apps/Nfc/+/e6a269743d7bc12d93407d7334a17e78e69d9b1c/nci/jni/NfcTag.cpp), and [AOSP NFA discovery state machine](https://android.googlesource.com/platform/system/nfc/+/d401452/src/nfa/dm/nfa_dm_discover.cc). This is the host-selection path, not a reason for the NFCC to send a discovery notification for a single endpoint that should already have been auto-activated.
- I also inspected NXP's actual [Android-12 NCI HAL source branch](https://github.com/NXPNFCProject/NFC_NCIHAL_Nfc/tree/br_android_ncihalx_comm_12/nci/SN100x/jni): its NativeNfcManager.cpp waits for MORE and then calls selectFirstTag(), and its NfcTag.cpp selects ISO-DEP with NFA_INTERFACE_ISO_DEP. That confirms the AOSP selection behavior. The NXP branch README's Android-12 matrix lists PN557/PN560 and SN100/SN110/SN220 families, not PN7120. It is therefore useful corroboration, but it is not a PN7120 Android-12 implementation.
- NXP's [Android-12 release matrix](https://github.com/NXPNFCProject/NFC_NCIHAL_docs) has no PN7120 Android-12 release. The public [PN7120 Nougat integration patches](https://github.com/NXPNFCLinux/nxpnfc_android_nougat) and [PN7120 Lollipop integration patches](https://github.com/NXPNFCLinux/nxpnfc_android_lollipop) are older Android 7.1/5.1 integrations. No PN7120 Android-12 HAL implementation was found to copy; the PN7120 UM10819 NCI behavior and Android-12 AOSP/NXP source are used as normative references instead. Do not substitute PN557/SN-series vendor code and call it PN7120 code.

### Verification status

GitHub Actions run [52156938583](https://github.com/MadxXx2003/wsa-next/actions/runs/52156938583) passed all three jobs on implementation commit 0fd86252bcb22639685812674b21a3681e7f6f86: Windows NCI/protocol tests and PC/SC host build; Android 12L HIDL 1.2 ARM64 HAL build plus Magisk/vendor installer packaging; and Blue Pill PN532 firmware build. The run uploaded the Windows host, Android HAL installer, and Blue Pill firmware artifacts.

This CI pass proves compilation, packaging, and the portable packet fixtures; it does not prove physical RF activation or APDU exchange on the SM-T585 setup. The next hardware trace must show, for one ISO-DEP card, the PN532 AutoPoll record with poll type 0x20 and actual ATS, followed by RF_INTF_ACTIVATED_NTF and no RF_DISCOVER_NTF / RF_DISCOVER_SELECT_CMD. Then verify an APDU round trip. For two endpoints, verify MORE/LAST followed by Android's select command and activation.

## 2026-12-27 — Poll-side RF deactivation and sleeping-target reactivation

### Specification findings

The previous implementation rejected both SLEEP and SLEEP_AF for every active target. That was too broad and caused the hardware trace's repeated Android timeout. NCI 1.0 §5.2.5 and §7.3.2 require the NFCC to perform the RF-protocol deactivation before sending the response/notification pair, retain the discovery entry as sleeping, and move to RFST_W4_HOST_SELECT. NCI 1.0 §8.3.2.3 allows Sleep Mode on the poll-side ISO-DEP interface but explicitly disallows Sleep_AF there. NCI 1.0 §8.4.3.3 defines NFC-DEP deactivation differently: Idle/Discovery require RLS_REQ; Sleep_AF requires DSL_REQ; Sleep Mode is not allowed.

NXP PN532 UM0701-02 §§7.3.10–7.3.12 confirms the correct command mapping:
- InDeselect (D4 44 Tg / D5 45 Status) preserves the target context and uses the technology-specific deselect action. For ISO/IEC 14443-4 it sends S(DESELECT); for NFC-DEP it sends DSL_REQ; for Type A/B it sends HLTA/HLTB.
- InRelease (D4 52 Tg / D5 53 Status) removes the target context. For ISO/IEC 14443-4 it sends DESELECT; for NFC-DEP it sends RLS_REQ.
- InSelect (D4 54 Tg / D5 55 Status) reactivates a previously deselected target. For ISO/IEC 14443-4 Type A it repeats WUPA/anticollision/SELECT and RATS; for passive NFC-DEP it performs the technology-specific wake-up and ATR activation.
- InDataExchange can automatically reselect a deselected target, but that is too late to use as the NCI activation procedure: the NFCC must finish activation before it sends RF_INTF_ACTIVATED_NTF.

### Code changes

- **stm32/bluepill-pn532/lib/Adafruit_PN532/Adafruit_PN532.cpp/.h**
  - Added checked InDeselect and InSelect commands. Both validate the PN532 response direction, response opcode, and status byte; neither fabricates a successful result.
- **stm32/bluepill-pn532/src/Pn532Controller.cpp/.h**
  - Added a target lifecycle operation. NCI Idle/Discovery route to InRelease; Sleep/Sleep_AF route to InDeselect; the bridge-private reselect operation routes to InSelect.
- **stm32/bluepill-pn532/src/main.cpp**
  - Extended the existing target-control request payload to carry both PN532 Tg and operation. The response reports the actual PN532 command result.
- **pc-host/Pn532Serial.h and pc-host/Bridge.cpp**
  - Forward Tg and operation without translating a PN532 status into success. The existing wire message identifiers are retained for compatibility with the current v2 bridge framing; the payload contract is now two bytes.
- **android/nfc-hal/PcscNfc.cpp/.h**
  - Added a generic target-control bridge operation.
  - Implemented RF_DEACTIVATE_CMD in RFST_W4_HOST_SELECT: the deactivation type is ignored, discovery stops, retained PN532 targets are released, and only RF_DEACTIVATE_RSP is sent (no RF_DEACTIVATE_NTF), matching NCI 1.0 §5.2.4.
  - SLEEP is accepted for the Poll ISO-DEP interface; SLEEP_AF is accepted for Poll NFC-DEP; incompatible interface/type combinations are rejected without an NTF, as NCI requires.
  - Successful Sleep/Sleep_AF keeps the advertised discovery collection and marks the NCI discovery ID as sleeping. A later host selection issues PN532 InSelect before RF_INTF_ACTIVATED_NTF.
  - Idle/Discovery now release the active PN532 target instead of only clearing software state.
  - If a required protocol deactivation fails, the HAL falls back to an Idle notification with RF_Link_Loss rather than claiming that the requested sleep succeeded.
  - RF_DISCOVER_SELECT activation failures are reported as CORE_GENERIC_ERROR_NTF(DISCOVERY_TARGET_ACTIVATION_FAILED), separate from the successful RF_DISCOVER_SELECT_RSP, and the controller remains in host-select state.
- **android/nfc-hal/Nci.h and PcscNfc.cpp**
  - Added CORE_INTERFACE_ERROR_NTF encoding with the NCI 1.0 RF_TRANSMISSION_ERROR (0xB0), RF_PROTOCOL_ERROR (0xB1), and RF_TIMEOUT_ERROR (0xB2) statuses.
  - Invalid ISO-DEP NCI data chains now report RF_PROTOCOL_ERROR. A failed empty I-Block presence check reports RF_TIMEOUT_ERROR and leaves the interface in POLL_ACTIVE for the DH to decide what to do.
  - Failed APDU RF exchanges no longer synthesize the APDU response 6F00. They report RF_TRANSMISSION_ERROR and do not deliver a fake response. Stale RF errors from an older activation epoch are discarded.
- **tests/nfc/ProtocolTests.cpp**
  - Added exact packet assertions for Idle, Sleep, Sleep_AF, and Discovery RF_DEACTIVATE_NTF payloads, plus all three RF CORE_INTERFACE_ERROR_NTF statuses. Hardware-specific PN532 command execution still requires the firmware build and physical retest.

### Full-project audit findings still open

This is not a claim that the entire NCI 1.0 feature set is complete. The first pass against NCI 1.0, the Android 12 AOSP NFA/NCI state machine, and PN532 UM0701-02 identified these separate work items:
1. **NFC-DEP:** activation, ATR/PSL parameter handling, complete data exchange/chaining/error recovery, and correct RLS_REQ/DSL_REQ lifecycle still need end-to-end conformance tests. Do not infer NFC-DEP support from an ISO-DEP target.
2. **RF discovery collection:** PN532 InAutoPoll returns when a poll family finds a target; it is not a simultaneous inventory across all NCI technologies. The firmware's current pause-on-target behavior needs review against NCI greedy collection, multiple technologies, multiple endpoints, and sleeping-target rediscovery.
3. **CORE_SET_CONFIG / CORE_GET_CONFIG:** the hardware trace contained unresolved parameter IDs (SET 0x51/0x58 and GET 0x30/0x31/0x32/0x38/0x50). Validate each against the NCI 1.0 parameter tables and Android 12's actual request sequence; do not accept unknown IDs as no-op success.
4. **Frame RF interface:** Type-1 bit-level framing, NFC-V, technology-specific sleep handling, and complete Type-3/FeliCa payload and time-slot semantics require separate coverage.
5. **RF_DISCOVER_MAP and RF_DISCOVER_SELECT:** test atomic map replacement, protocol/interface compatibility, invalid IDs, multiple protocols per endpoint, and activation failures against AOSP's state machine.
6. **NCI connection/data path:** audit CORE_CONN_CREATE/CLOSE, connection credits, static connection ID, data packet segmentation/reassembly, maximum payload, queue cancellation, and timeout/error notification behavior under concurrent deactivation.
7. **Lifecycle and reset:** test CORE_RESET, CORE_INIT, HIDL open/close/death, reader removal, USB bridge loss, and reset during in-flight APDUs so stale RF sessions cannot survive.
8. **Physical validation:** CI cannot prove RF correctness. Required hardware evidence includes Type-A ISO-DEP APDU/NDEF read, repeated Sleep/Select cycles, Idle and Discovery release, multiple tags, Type-B, Type-2 Frame, and a clean NFC disable/enable cycle.

Each item remains open until source review, targeted tests, CI, and where relevant physical-reader evidence are recorded.

### CORE_SET_CONFIG / CORE_GET_CONFIG parameter-table correction

A second pass against NCI 1.0 Table 101 found a real tag error in the default parameter map: `LF_T3T_MAX` is tag `0x4E`, not `0x52` (`0x52` is RFU). The old initializer also contained the duplicate `0x52` entry. The map now reports the read-only `LF_T3T_MAX=0` value at `0x4E` and rejects writes to it. Poll-mode `PA_BAIL_OUT` (`0x08`) and `PB_BAIL_OUT` (`0x11`) are now represented with their supported default value of zero. The global `RF_FIELD_INFO` (`0x80`) and `RF_NFCEE_ACTION` (`0x81`) defaults are also exposed; enabling RF field notifications is rejected because field sensing is not implemented. `TOTAL_DURATION=0` is accepted as the NCI-defined NFCC-selected timing value rather than being incorrectly rejected.

The previously observed GET IDs `0x30/0x31/0x32/0x38/0x50` and SET IDs `0x51/0x58` are Listen-mode parameters. This HAL is Poll-mode-only and does not advertise Listen activation, so those parameters remain explicitly unsupported instead of being accepted as inert settings. This distinction is intentional and should remain covered by Android 12 initialization logs.


### CORE_INIT_RSP capability correction

The NCI 1.0 Table 8 resource fields were also overstated. The static RF connection is mandatory and is not counted in Max Logical Connections; because CORE_CONN_CREATE is unsupported, that field is now `0`. Listen Mode Routing is not implemented, so Max Routing Table Size is now `0x0000` as required by NCI 1.0 §4.2. NFC-DEP was removed from the advertised RF interface list because the current branch does not yet implement its complete activation, data, and LLCP lifecycle. CORE_INIT_RSP now advertises only Frame and ISO-DEP, which have working poll-side paths. The feature byte still advertises discovery-frequency configuration only; all routing and power-state feature bits remain clear. The exact 22-byte response is asserted by `NciCoreInitCapabilities`.


### Reset and Frame-interface follow-up audit

- `CORE_RESET_CMD` now invalidates the APDU activation epoch and clears queued/reassembly work before reset, releases retained PN532 Tg targets best-effort, and clears the active PN532 target ID. Reset Type 0 preserves the committed RF configuration and Listen Routing Table; Reset Type 1 clears them and restores defaults. This matches NCI 1.0 §4.1's distinction between keeping and resetting RF configuration.
- Frame RF-interface responses now include the mandatory trailing Status octet: `STATUS_OK` after a successful frame exchange, or a status-only `STATUS_RF_FRAME_CORRUPTED` data message on failure. The HAL does not send CORE_INTERFACE_ERROR_NTF for Frame-interface failures, as NCI 1.0 §8.2.3.4 explicitly forbids that.
- AOSP's `NativeNfcTag::reSelect()` performs `NFA_Deactivate(TRUE)`, waits for the Sleep deactivation callback, and then issues `NFA_Select()` for the requested interface. This validates the Sleep → Select lifecycle now implemented by the HAL; the target must be physically deselected and reselected, not merely relabelled in software.
- Frame-interface Sleep is allowed for the supported Type-2/Type-3 poll protocols. Sleep_AF remains limited to Poll NFC-DEP by the NCI compatibility helper; however, NFC-DEP is intentionally not advertised in CORE_INIT_RSP until its activation, Frame mapping, DEP data exchange, and LLCP paths are complete. The NFC-DEP deactivation helper is therefore a dormant future path, not a claim of current NFC-DEP support.


- PN532 UM0701-02 §7.3.11 explicitly defines `InRelease(Tg=0x00)` as release of all known targets. The library's old guard incorrectly rejected Tg=0; it has been removed, so reset and discovery-stop cleanup now use the documented all-target operation rather than issuing repeated single-target releases.
- **AOSP routing compatibility exception:** the HAL advertises zero Listen Mode Routing capacity, but Android builds may still send a default DH-only `RF_SET_LISTEN_MODE_ROUTING_CMD`. The current handler caches such DH-only entries for GET consistency and rejects off-host NFCEE destinations; it does not implement Listen activation or route RF traffic. This is a compatibility shim, not full Listen Mode Routing support, and must not be described as such.


- Frame-interface activation advertises a 62-byte maximum Data packet payload (`0x3E`), while ISO-DEP advertises 240 bytes (`0xF0`). The response fragmenter now uses the active interface's advertised limit; Frame responses (including their trailing status octet) are split at 62 bytes instead of incorrectly using the ISO-DEP 240-byte default.


- HIDL `close()`/session shutdown now performs a best-effort PN532 `InRelease(Tg=0)` before the bridge is closed. This prevents a target left selected by the previous Android NFC session from contaminating the next open/discovery cycle.

- Poll Frame Sleep coverage includes Type-B targets as well: PN532 InDeselect sends HLTB and InSelect performs the Type-B wake/reselect sequence. Jewel/Type-1 Sleep remains rejected because PN532 UM0701-02 specifies no InDeselect RF action for Jewel.


### Multi-target PN532 activation ordering

NXP UM0701-02 §7.3.13 states that when InAutoPoll finds two targets, the first initialized target is placed in HALT/SLEEP and the latest initialized target remains active. The previous NCI host-select path treated every returned Tg as if it were already active. It now records which NCI discovery IDs correspond to PN532-sleeping targets. When the DH selects an earlier target, the HAL first issues InDeselect on the currently active Tg, then InSelect on the selected Tg, following UM0701-02 Fig. 78. The sleeping mask is updated after each successful physical operation. Idle/Discovery transitions use InRelease(Tg=0) so every target in the batch is released, not only the currently active one.

- APDU queue exhaustion no longer returns the fabricated `6F00` status word. ISO-DEP queue exhaustion sends `CORE_INTERFACE_ERROR_NTF(RF_TRANSMISSION_ERROR)`; Frame queue exhaustion and empty Frame DATA packets return a status-only Frame DATA message.


### Remaining PN532 discovery limitation

PN532 UM0701-02 §7.3.13 also specifies that InAutoPoll stops the current poll sequence as soon as it finds one or more targets. Consequently, the current single InAutoPoll command can return multiple targets from the first matching technology, but it cannot guarantee an exhaustive cross-technology inventory when an earlier technology already has a target. The profile still includes all supported passive A/B/F poll modes; this is not an NFC-A/MIFARE filter in the HAL, but a controller command limitation. A true cross-technology greedy scan would require a separate multi-pass design that preserves/reselects target contexts between poll types. It is not claimed as implemented or hardware-verified here.


### Remaining multi-protocol endpoint limitation

AOSP's NFA/NfcTag path also handles a single physical tag that exposes multiple RF protocols: it can receive multiple discovery notifications for the same discovery ID, deactivate the currently selected protocol to Sleep, and select the next protocol. The current PN532 inventory model exposes one protocol per returned Tg and does not synthesize multiple NCI protocol entries for one physical endpoint. Because InAutoPoll exits on the first matching technology, full multi-protocol enumeration (for example, a tag exposing both a Type-2/Frame and ISO-DEP interface) remains outstanding. The implemented Sleep/reselect lifecycle is a prerequisite, not proof that this multi-protocol discovery feature is complete.


### PN532 target-control diagnostics

The Blue Pill keeps USB CDC binary-only. Target-control failures are returned in the existing DepReleaseResponse as two bytes: success flag and diagnostic code. The Windows bridge consumes the second byte and emits exactly one diagnostic word:

| Word | Meaning |
|---|---|
| OK | PN532 target operation completed |
| ARG | Invalid target number or operation |
| ACK | PN532 command ACK was not received |
| TIME | PN532 did not become ready, or the host timed out waiting for the response |
| FRAME | PN532 response did not match the expected response frame |
| STATUS | PN532 returned a non-zero command status |
| LINK | Host serial transport could not send the request or the backend was unavailable |

Both InDeselect (Sleep) and InRelease (Idle/Discovery cleanup) use a 1000 ms PN532 command timeout and preserve their distinct ACK, readiness, response-frame, and PN532-status failure classes. This instrumentation is diagnostic only: it does not convert a failed RF operation into success and does not fabricate tag metadata or APDU responses. Reproduce the Sleep/Idle sequence and record the single word printed after Tg=<n> operation=<n> before changing RF state handling again.

## Resident USB updater diagnostics

The updater's DATA-packet failure responses are intentionally distinct:

- `ECRC`: the packet arrived, but its CRC over the six-byte offset/length
  header plus payload did not match. Investigate USB CDC transport or host/device
  packet framing before changing flash programming.
- `EFLA`: packet CRC validation passed, but the STM32 flash programming routine
  failed. Investigate flash status/protection and the target address before
  retrying.
- `ERRP`, `ERRT`, `ERRD`, and `ERRV` retain their packet-format, receive-timeout,
  finalization, and whole-image verification meanings.
- Older updater builds may still return `ERRW`, which combines packet CRC and
  flash-programming failures and is not sufficiently diagnostic.

A DATA-packet failure occurs after the updater has erased the application region.
The resident updater remains available; do not use the PN532 application command
or repeat UART flashing merely because the application no longer starts. First
build and install a diagnostic updater/host pair, then interpret the specific
error code. UART is reserved for first installation or recovery if the resident
updater itself cannot be reached.


### USB updater CRC diagnostics and transport pacing

The resident updater now expands an `ECRC` response from four bytes to twelve:
the ASCII `ECRC` marker, the CRC calculated by the STM32 (little-endian
32-bit), and the CRC sent by the host (little-endian 32-bit). The Windows
updater reads the extra eight bytes and prints both values with the packet
offset and length. If the detail bytes do not arrive, it reports that the
resident updater may be an older build or that the response was truncated.
The CRC failure is still returned before any flash programming operation.

The Windows updater sends each DATA header and payload in one contiguous
`WriteFile` sequence and supports two optional environment variables:

- `WSA_UPDATE_CHUNK`: DATA payload size, 16–256 bytes, even only. Default: 64.
- `WSA_UPDATE_DELAY_MS`: delay after each acknowledged packet, 0–1000 ms.
  Default: 2 ms.

These are USB CDC pacing controls, not UART baud-rate controls. COM10 is a
USB virtual COM port: changing its configured 115200 baud value does not
slow the USB electrical signaling. Smaller payloads and a delay between
acknowledged packets reduce burst pressure and make transport behavior easier
to isolate. The updater still waits for an ACK after every packet, so it never
sends the next DATA packet before the STM32 has accepted the previous one.

Example PowerShell tuning for a conservative retry after installing the
matching updater and host builds:

```powershell
$env:WSA_UPDATE_CHUNK = "32"
$env:WSA_UPDATE_DELAY_MS = "20"
nfc-pcsc-bridge.exe --update COM10 bluepill-usb-update.bin
```

The resident updater source changed, so this diagnostic protocol extension
must be installed in the updater itself before the host can receive CRC detail.
A normal application-only USB update cannot replace the resident updater;
the combined first-flash image is required for that updater revision. Do not
attempt this until the matching CI artifact has been built and published.


### Finalization fix: validity metadata

The application data pages and the final metadata page are erased at the start
of an update. After all DATA packets are acknowledged, the updater validates
the CRC of the programmed application bytes. Only then does it write the
`WSA1` validity record into the reserved final flash page, including the image
size, image CRC, and metadata CRC. It then runs the normal `ValidApplication()`
check before returning `OKAY` and resetting.

This ordering is essential: `ValidApplication()` requires that record, so
checking it before writing it makes every otherwise successful update fail
with `ERRV`. A metadata-write failure is reported as `EFLA`; a failed
application or metadata verification remains `ERRV`.

The Windows host now distinguishes a failed DONE write, a missing/partial
final response, and a four-byte device rejection such as `ERRD` or `ERRV`.


## Resident updater hardening follow-up

The updater path now verifies both backup-register transitions instead of assuming
that a write succeeded:

- STM32F1 backup data registers are 16-bit. The 32-bit `WSA_UPDATE_MAGIC`
  is stored as its low half in DR1 and high half in DR2; treating DR1 as a
  32-bit register silently truncates the marker and makes readback fail.
- The application enables the backup-domain clocks and DBP write access, writes
  both halves, and verifies both before sending a successful
  `BootloaderResponse`. A failed write/access/readback returns status `0x02`
  and does not reset the MCU.
- The resident updater checks the same DR1/DR2 pair and clears both registers
  only after the application bytes and WSA1 validity record have passed
  verification. It reads both halves back; failure returns `ERRM` and leaves
  the updater request asserted.
- On updater startup, a fixed 12-byte diagnostic record is sent before the
  periodic `UPD1` banner: `DBG1`, a little-endian 32-bit update-request flag,
  and a little-endian 32-bit application-valid flag. The Windows host scanner
  ignores these aligned four-byte words while waiting for `UPD1`.
  `DBG1 / 1 / 1` means the request marker was seen and the installed
  application metadata/CRC/vector table are valid. `DBG1 / 0 / 0` means the
  updater was entered without a request and the application is invalid.
- The application image limit is now calculated against
  `flashEnd - kMetadataBytes`; the final 1 KiB page is reserved exclusively
  for the WSA1 validity record and cannot be overwritten by an application.
- The application handoff masks and clears external NVIC interrupts, stops
  SysTick, clears pending SysTick/PendSV, sets VTOR, and enters the validated
  Thumb reset vector through a naked assembly trampoline. No ordinary C++
  instructions execute after MSP is changed.

These checks harden the updater state machine, but they do not prove that a
particular board has the resident updater installed. The first-flash combined
image must still be installed at `0x08000000`; the application-only update
binary is linked at `0x08005800`. After installing a new updater build, capture
the `DBG1` record and the first `UPD1` banner to confirm the board actually
reached the resident updater.


### Released-target inventory coherence fix

The STM32 now updates its cached inventory after a successful PN532
`InRelease`. Releasing Tg=0 clears the cached inventory; releasing an
individual Tg removes only that target. This prevents a later HELLO or reader
state exchange from re-advertising a target handle that the PN532 has already
released, including after the HAL's best-effort all-target fallback.

`InDeselect` is intentionally different: it retains the target context because
NCI Sleep must allow a later `InSelect` to reactivate that same physical target.
Failed release commands do not alter the cache. The fix changes only firmware
bookkeeping after a confirmed successful command; it does not reinterpret
PN532 status 0x27 or turn a failed `InDeselect` into success.


### HAL build identity for device-log correlation

Every HIDL `open` now logs the literal build marker
`pn532-aosp12-completion-target-cache-fix-1`. Capture that line before
interpreting RF deactivation traces. In this source, a host-requested
Sleep failure followed by a successful all-target InRelease clears the active
PN532 target number before the HAL can process another deactivation command.
The corresponding fallback notification uses NCI reason `DH_REQUEST`
(`0x00`). A device log that instead shows a host-requested fallback with
reason `0x02`, or repeated Tg-specific InDeselect requests after the fallback,
does not match this build's state transitions and must be correlated with the
installed binary and the complete RX/TX NCI command sequence.

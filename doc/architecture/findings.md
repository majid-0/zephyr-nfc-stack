<!--
Copyright (c) 2026 zephyr-nfc-stack contributors
SPDX-License-Identifier: Apache-2.0
Sources: none
-->

# Findings

A report, not a list of fixes. The items were written by reading the source before a round of
fixes; nothing in them was run. Under each heading, the line starting **Status (2026-11-29)** says
what the fix round did with the item. The text of an item is the finding as it was written, and
its line numbers are those of the code before the fixes. A few commit ids in this file name a commit
of the earlier development history, which is not published.

How to read an item:

- **Where**: file and line.
- **Evidence**: what the code does.
- **Impact**: what can go wrong, and when.
- **Direction**: where a fix or a decision could go. Not a patch.
- **Confidence**: *shown* means the cited lines prove the behaviour. *inferred* means the code
  suggests it but it depends on timing, hardware behaviour or a caller that was not traced to
  the end. *checked* marks items whose cited lines were re-read during the final pass of this
  report; the others rest on one careful reading.

Severity: **High** can give wrong results or lose data in a supported configuration. **Medium**
is a real gap with a narrower trigger, or a risk to diagnosis and recovery. **Low** is a
contract mismatch, a latent defect or dead code.

Items are ranked by impact inside each group.

## High

### 1. Digital backend keeps the last technology across a stop

**Status (2026-11-29):** fixed. A stop now resets the technology to NFC-A; tested with an NFC-F target, stop, manual NFC-A start. (5b2979b1)

- **Where**: `subsys/nfc_stack/backend/digital/digital_backend.c:2070-2082`,
  `subsys/nfc_stack/backend/digital/digital_backend.c:1004-1006`,
  `subsys/nfc_stack/backend/digital/digital_backend.c:665-673`,
  `subsys/nfc_stack/backend/digital/digital_backend.c:1237`,
  `subsys/nfc_stack/backend/digital/digital_backend.c:1302`.
- **Evidence**: `active_tech` is set to B, F or V when such a device is found. It is set back to
  A in `to_polling()` and on an NFC-A activation. `dig_stop()` clears the count, the index and
  the sleep list but not `active_tech`, and `discovery_start` does not either. The NFC-A path
  that enters CANDIDATES does not set it.
- **Impact**: stop while an NFC-B or NFC-V target is active or listed, start again, and let the
  NFC-A poll find two cards (or one in manual mode). `candidates()` and `select()` then read the
  NFC-B or NFC-V device array instead of the NFC-A one: the application gets stale identifiers
  and `select()` judges the protocol from the wrong array. Needs `CONFIG_NFC_STACK_POLL_B` or
  `_POLL_V`, which are off by default.
- **Direction**: reset `active_tech` wherever the device arrays are invalidated; a test that
  stops in an NFC-B session and restarts into an NFC-A collision.
- **Confidence**: shown, checked.

### 2. A damaged listen frame can be delivered as good (ST25R3916)

**Status (2026-11-29):** fixed. Damage bits read with another event are kept for the next frame. (07d43bec)

- **Where**: `drivers/nfc/st25r3916/st25r3916_listen.c:788-805`,
  `drivers/nfc/st25r3916/st25r3916_listen.c:727-758`.
- **Evidence**: error bits (CRC, parity, framing) read before the end-of-receive bit are carried
  to the next loop pass only when the pass produced no event. If they arrive in the same status
  read as another event (field on, selected), the function returns that event and the error
  bits, already cleared in the chip, are dropped. The following end-of-receive is then reported
  as a clean frame.
- **Impact**: a corrupt frame reaches the Type 2 or ISO-DEP logic as valid. It needs the thread to
  be slow enough that two interrupts are collected in one read.
- **Direction**: carry the damage bits across an early return as well.
- **Confidence**: inferred. The code path is as described (checked); whether the chip raises the
  error bits apart from end-of-receive in practice was not established.

## Medium

### 3. Type 2 NDEF write can overwrite TLVs that follow the NDEF TLV

**Status (2026-11-29):** documented (behaviour unchanged). The write may overwrite TLVs after the NDEF TLV, as the Type 2 specification allows; code and rw.h now say so. (95da3b39, 4228efb0)

- **Where**: `subsys/nfc_stack/tag/t2t.c:1096-1099`; compare
  `subsys/nfc_stack/tag/t5t.c:762-774`.
- **Evidence**: on Type 2 the room for the new message is everything from the NDEF TLV to the end
  of the data area. On Type 5 the room ends at the next TLV.
- **Impact**: writing a longer message to a Type 2 tag that carries a proprietary TLV after its
  NDEF TLV destroys that TLV without any error.
- **Direction**: decide whether Type 2 should stop at a following TLV as Type 5 does, or state the
  behaviour in `rw.h`, which states the rule for Type 5 only (`include/nfc_stack/rw.h:87-88`).
- **Confidence**: shown, checked. The impact on real tags is inferred.

### 4. An abort is not seen during NFC-B, NFC-F and NFC-V activities

**Status (2026-11-29):** fixed. A stop now reaches NFC-B, NFC-F and NFC-V activities; tested at the first NFC-B frame. (42992b23)

- **Where**: `subsys/nfc_stack/backend/digital/digital_backend.c:1981-1998`,
  `subsys/nfc_stack/backend/digital/activity_wait.h:38-55`.
- **Evidence**: the B and F activities wait with `nfcs_act_wait_until()`, which looks only at
  the radio's abort flag; the V activity busy-waits and reads no abort flag at all
  (`subsys/nfc_stack/backend/digital/activity_nfcv.c:140-147`). `dig_abort()` sets that flag only when LPCD is built and the radio has
  it. Otherwise it sets the backend's own flag, which these activities never read.
- **Impact**: `nfcs_stop()` during an NFC-B resolution (up to 31 slots) or NFC-V inventory (up to
  32 rounds) waits until the activity ends by itself, hundreds of milliseconds. The header
  promises the flag is read before every frame
  (`subsys/nfc_stack/backend/digital/digital_backend.h:48-52`).
- **Direction**: one abort source for all four technologies.
- **Confidence**: shown, checked.

### 5. `nfcs_stop()` has no upper bound

**Status (2026-11-29):** documented (behaviour unchanged). The wait stays unbounded; it is stated as a requirement on backends and callbacks. (d5240e59)

- **Where**: `subsys/nfc_stack/core/stack.c:502-504`.
- **Evidence**: the loop waits for `in_backend == 0` with no limit.
- **Impact**: a backend operation that does not honour abort (item 4), or an application handler
  that does not return, blocks the stopping thread for good. There is no `-ETIMEDOUT`.
- **Direction**: a design decision: document it as a hard requirement on handlers, or add a
  bounded variant.
- **Confidence**: shown for the loop; the impact needs a misbehaving callee.

### 6. Recovery reset of the ST25R3916 gives up before its real step

**Status (2026-11-29):** fixed. The chip reset always reaches its power cycle; the mild steps are best effort. (2857e4c6)

- **Where**: `subsys/nfc_stack/rf/rf_st25r3916.c:536-546`.
- **Evidence**: `chip_reset` first ends the listener, finishes wake-up and switches the field
  off. If any of these fails it returns `-EIO` and never reaches the suspend-and-resume cycle,
  which is the only step that resets the chip. Without `CONFIG_PM_DEVICE` it returns 0 after the
  field-off alone, with no identity check.
- **Impact**: the recovery path fails in the case it exists for, a chip that no longer answers
  ordinary register writes. `rf.h` describes trying steps from the mildest until one works
  (`include/nfc_stack/rf.h:902-912`).
- **Direction**: treat the mild steps as best effort and always attempt the power cycle.
- **Confidence**: shown, checked.

### 7. The ST25R3916 never checks for another reader's field

**Status (2026-11-29):** documented (behaviour unchanged). Rf.h says the collision check is optional per radio; the ST25R3916 still switches the field on at once, and the provider names the chip mechanism it leaves out. (59ace0d9, 8de5fae6)

- **Where**: `drivers/nfc/st25r3916/st25r3916_rf.c:222-231`,
  `subsys/nfc_stack/rf/rf_st25r3916.c:90-92`.
- **Evidence**: field on is one register write. `rf.h` says the radio applies initial RF
  collision avoidance and may return `-EAGAIN` (`include/nfc_stack/rf.h:925-951`); this provider
  never does.
- **Impact**: two readers close together disturb each other; a requirement of the NFC Forum
  Activity specification is not met. The departure is stated in the provider and the README.
- **Direction**: use the chip's field-on command with collision avoidance, or keep the stated
  departure and make `rf.h` say that the check is optional per radio.
- **Confidence**: shown.

### 8. Digital backend: no presence check for any target

**Status (2026-11-29):** open. No change; the digital backend still returns -EAGAIN from presence.

- **Where**: `subsys/nfc_stack/backend/digital/digital_backend.c:1919-1925`.
- **Evidence**: `presence` returns `-EAGAIN` whenever a target is active.
- **Impact**: on an ST25R3916 `nfcs_rw_presence()` never answers the question. An application
  that waits for card removal must send a command of its own. The NCI backend has a real check
  for ISO-DEP, so behaviour differs by radio.
- **Direction**: an ISO-DEP R(NAK) probe and a Type 2 READ would make both backends alike.
- **Confidence**: shown, checked.

### 9. Emulated Type 4 tag: data is written before the answer, and the "written" event differs by path

**Status (2026-11-29):** fixed. One rule for both paths: the write is carried out on arrival and the written event comes once the answer went out. (713ea7ee)

- **Where**: `subsys/nfc_stack/ce/ce_t4t.c:235-284`, `subsys/nfc_stack/ce/ce_engine.c:497-500`,
  `subsys/nfc_stack/core/listen_be.c:253-259`.
- **Evidence**: UPDATE BINARY changes the application's buffer and length, then the answer is
  sent. On a radio, `NFCS_EVT_CE_NDEF_WRITTEN` is reported even when the answer was too late to
  send. On a controller, a failed send returns before the event, though the buffer has changed.
  The Type 2 path does the opposite and applies a write only after its ACK went out.
- **Impact**: the application can hold a changed message with no event (controller), or an event
  for a write the reader believes failed (radio). `ce.h` says the event comes once the answer is
  sent (`include/nfc_stack/ce.h:343`).
- **Direction**: one rule for both paths and both tag types.
- **Confidence**: shown.

### 10. PN7160 listen: an Idle-type deactivation leaves the card unreachable

**Status (2026-11-29):** fixed. An Idle deactivation the controller made on its own now restarts discovery; the exchange-path point was not real. (213b05bd)

- **Where**: `subsys/nfc_stack/nci/nci_backend.c:2145-2157`.
- **Evidence**: in listen, any RF_DEACTIVATE_NTF sets the backend state back to LISTEN without
  looking at the deactivation type. The poll side has a flag for "the controller went to idle"
  and restarts discovery; the listen side has none.
- **Impact**: if the controller ever deactivates to RFST_IDLE on its own in listen, no
  RF_DISCOVER_CMD follows and the card is silent until the stack is restarted. Related: the
  exchange path loses the deactivation type the same way
  (`subsys/nfc_stack/nci/nci_backend.c:2636-2640`).
- **Direction**: read the type; restart discovery on Idle.
- **Confidence**: inferred. Whether a PN7160 does this in listen was not established.

### 11. NCI core: an abort can orphan a response that has already been read

**Status (2026-11-29):** fixed. A response already read is dropped and nothing is owed after an abort. (03d5b153)

- **Where**: `subsys/nfc_stack/nci/nci.c:805-815`, `subsys/nfc_stack/nci/nci.c:1005-1009`.
- **Evidence**: the wait loop tests the abort flag before it tests "response complete". An abort
  that lands just after the response packet was stored makes the command return `-ECANCELED` and
  marks the response as owed, while the response sits in the ring.
- **Impact**: the next command waits for a response that will not come, times out and returns
  `-EIO`, which is a fault and a controller reset. The trigger is a stop at exactly that moment.
- **Direction**: test the condition before the abort, or clear the debt when the record is
  already present.
- **Confidence**: inferred for the consequence; the order of the two tests is shown.

### 12. A tag the controller cannot fully describe faults the stack

**Status (2026-11-29):** fixed. A tag with another NFCID1 length is left out of range instead of faulting the stack. (933e596a)

- **Where**: `subsys/nfc_stack/nci/nci_backend.c:943-956`.
- **Evidence**: NFC-A parameters with an NFCID1 length other than 4, 7 or 10 return `-EIO` from
  the parser, which becomes a fault. The same function's comment notes the SEL_RES length is 0
  for a Type 1 tag.
- **Impact**: presenting an unsupported NFC-A tag type to a PN7160 could put the stack in FAULT
  and force a controller reset, instead of the tag being ignored.
- **Direction**: skip a target that cannot be parsed; keep `-EIO` for truly malformed packets.
- **Confidence**: inferred. What the PN7160 reports for such a tag was not established.

### 13. PN7160 crystal settings are skipped on newer firmware

**Status (2026-11-29):** fixed. The three firmware bytes are compared as one version against 12.50.11. (8f4ff50e)

- **Where**: `drivers/nfc/pn7160/pn7160_vendor.c:367-371`.
- **Evidence**: the test is "major 12h, minor 50h, patch at least 11h". Comments and Kconfig say
  "12.50.11 or later".
- **Impact**: a later minor or major version is treated as too old; the crystal kick boost and
  the retry notification are silently not applied, on exactly the boards that need them.
- **Direction**: compare the three bytes as one version number.
- **Confidence**: shown, checked.

### 14. Selectable paths with no passing hardware run

**Status (2026-11-29):** partly fixed. The PN7160 SPI transport and NFCT with collision resolution off now select EXPERIMENTAL; NFC-V polling and NFC-F listen on the ST25R3916 and tests/hw/nfct_check are unchanged. (38974977) On 2026-11-30 NFC-F listen on the ST25R3916 passed on the bench, a PN7160 as reader (`doc/status.md`, "Shell bench").

- **Where**: `drivers/nfc/pn7160/pn7160_bus_spi.c:15` (the SPI transport ran on the emulated chip
  only); NFC-V polling on the ST25R3916 (`doc/status.md`, hardware matrix: no radio on the kit presents NFC-V);
  NFC-F listen on the ST25R3916 (`doc/status.md`, hardware matrix: the PN7160 saw a target and its activation
  failed); `drivers/nfc/nfct/Kconfig:57-79` (the collision-resolution-off path "did not work on
  the bench"); `tests/hw/nfct_check` (build only).
- **Impact**: these are in the tree and selectable. Their only passing evidence is against
  emulators written by the same hands as the drivers, and two of them failed when tried.
- **Direction**: mark them experimental in Kconfig, or run and fix them.
- **Confidence**: shown, from the repository's own statements.

### 15. ST25R3916: RF-shaping registers are left at reset values; no declared settings

**Status (2026-11-29):** fixed. Receiver, transmitter driver and field detector thresholds can be declared in devicetree, read, written only when different and logged; the regulator control register and the NFC-B correlator value are not covered. (57a61f3f)

- **Where**: `drivers/nfc/st25r3916/st25r3916_power.c:109-129`,
  `drivers/nfc/st25r3916/st25r3916_bus.c:151-168`.
- **Evidence**: only the supply mode and the I/O drive come from devicetree. No tuned receiver,
  antenna-driver or threshold value is ever written (the regulator control register is only
  toggled during bring-up, and one correlator register is set to a fixed value). The read-modify-write helper
  `st25r3916_reg_update()` is used by tests only.
- **Impact**: RF behaviour on a new antenna cannot be tuned without changing the driver. This is
  the opposite of the PN7160 driver, where every RF setting is declared and verified.
- **Direction**: decide which registers deserve devicetree properties.
- **Confidence**: shown.

### 16. A stuck interrupt line is never reported as a fault (ST25R3916)

**Status (2026-11-29):** fixed. A pin high with nothing read for 1 s is now a stuck line and the wait returns -EIO. (c667bfd8)

- **Where**: `drivers/nfc/st25r3916/st25r3916_irq.c:301-324`.
- **Evidence**: when the pin stays high and the status registers read zero, the wait warns once
  and keeps re-reading every 1 ms at most, until the caller's deadline; then `-EAGAIN`. The
  wake-up header documents `-EIO` for a stuck line, which the code never returns.
- **Impact**: with `K_FOREVER` in listen, a stuck pin means an SPI read every millisecond for
  ever and no fault for the application to see.
- **Direction**: a cap on fruitless re-reads that turns into `-EIO`.
- **Confidence**: shown.

### 17. NFCT header describes the opposite of the default crystal behaviour

**Status (2026-11-29):** fixed. The header now describes the default crystal behaviour. (a46ac59a)

- **Where**: `include/nfc_stack/drivers/nfct.h:38-41` against
  `drivers/nfc/nfct/nfct.c:1627-1634` and `drivers/nfc/nfct/Kconfig:87-96`.
- **Evidence**: the header says the crystal is off while listening without a field. By default it
  is requested at listen start and held.
- **Impact**: wrong power expectations for a battery design.
- **Direction**: correct the header.
- **Confidence**: shown.

### 18. Stale documentation and comments

**Status (2026-11-29):** fixed. Every row corrected in code comments, Kconfig help, headers, footprint.py and doc/testing.md. (e9c05c95, 3b58fe56, 892f24bf, 79835113, 0795c85d, 759eaaf0, 0eaf4d59)

Each of these says something the code no longer does.

| Where | Says | Code |
|---|---|---|
| `include/nfc_stack/drivers/pn7160.h:41-42` | The NCI backend has no listen side yet. | It listens on NFC-A and NFC-B (`subsys/nfc_stack/nci/nci_backend.c:2220-2232`). Checked. |
| `doc/testing.md` | No backend conformance suite, no mutated-input cases, no `tests/hw/three_radios`; every suite runs in QEMU. | All three exist; two suites are board-only. |
| `doc/testing.md`, `scripts/footprint.py:70-75` | Commands `nfcs verify`, `nfcs gate`, `nfcs build`. | No such tool in the repository. `footprint.py --check` cannot run from a clean checkout. |
| `subsys/nfc_stack/rf/Kconfig:26-30` | The ST25R3916 radio polls and listens NFC-A only. | Also poll B, F, V and listen F. |
| `subsys/nfc_stack/nci/Kconfig:63-69` | NFC-A poll, Type 2 and ISO-DEP. | A/B/F/V poll, A/B listen. |
| `subsys/nfc_stack/backend/digital/digital_backend.h:485-499` | Capabilities and start accept exactly NFC-A. | A mask of the built technologies. |
| `Kconfig:577-583` | NFC-F polls at 212 and 424 kbit/s. | 212 only. |
| `subsys/nfc_stack/nci/nci_backend.h:666` | TC(1) announces no CID. | CID support is set (`subsys/nfc_stack/nci/nci_backend.c:1760-1761`). |
| `include/nfc_stack/xfer.h:148-149` | A second thread gets `-EBUSY`. | `-EPERM` (`subsys/nfc_stack/core/stack.c:157-160`). |
| `subsys/nfc_stack/nci/nci_trace.h:46` | Lines of at most 159 characters. | The buffer is 200. |
| Old `doc/architecture.md`, section 14 | No shell, two samples. | A shell and six samples exist. |

- **Impact**: a reader of the headers is misled; the first row could make someone conclude card
  emulation is impossible on the PN7160.
- **Confidence**: shown.

## Low

### 19. Fault record lost on a refused start

**Status (2026-11-29):** fixed. A refused start puts the earlier fault record back. (6237dac6)

`nfcs_fault_clear()` runs before the checks that can still refuse the start
(`subsys/nfc_stack/core/stack.c:383-393`). `errors.h` says a refused start keeps the record
(`include/nfc_stack/errors.h:144-146`). The shell hits this: it starts in manual mode, gets
`-ENOTSUP`, and starts again. Confidence: shown, checked.

### 20. A failed stop after a fault is not recorded

**Status (2026-11-29):** documented (behaviour unchanged). The first record of a run is kept, as errors.h says; stack.h now says so. (407e06a2)

`stack.h` says the failed step is in `nfcs_last_fault()`, but only the first record of a run is
kept (`subsys/nfc_stack/core/stack.c:57-80`). The usual case of a failing stop is a stop after a
fault. Confidence: shown.

### 21. Digital backend fault notes

**Status (2026-11-29):** fixed. The first cause is kept, field-off failures are noted, and an NFC-B/F/V refusal is a radio error. (7f53bc9b)

`fault_note()` overwrites, so a later release failure replaces the first cause
(`subsys/nfc_stack/backend/digital/digital_backend.c:89-92`), against "the layer that first saw
it". Some field-off failures return `-EIO` with no note. Radio refusals of NFC-B/F/V frames
(`-EINVAL`, `-ENOTSUP`) are treated as "nothing answered"
(`subsys/nfc_stack/backend/digital/digital_backend.c:1025-1030`). Confidence: shown.

### 22. NCI backend: listen parameter buffer is one byte short in the worst case

**Status (2026-11-29):** fixed. The buffer is sized from the parameters that can be sent, with build-time checks. (291eb590)

`LISTEN_VALS` counts 42 value bytes (`subsys/nfc_stack/nci/nci_backend.c:1609-1614`); with a
caller TB(1) the worst case is 43 (`subsys/nfc_stack/nci/nci_backend.c:1767-1769`). A guard
returns `-EIO` instead of overflowing (`subsys/nfc_stack/nci/nci_backend.c:1912-1916`). It needs
a 10-byte NFCID1, 15 historical bytes, a TB(1) and every parameter differing from the chip at
once. Confidence: shown by arithmetic, checked.

### 23. Late S(DESELECT) answer puts the card to sleep

**Status (2026-11-29):** fixed. A late S(DESELECT) answer keeps the card activated. (704acbab)

`ce.h` and a comment in `ce_isodep.c` say a DESELECT answer that is too late leaves the state so
the reader's next DESELECT is answered. The engine's own late path calls
`skip(stack, next)` with "go to sleep" (`subsys/nfc_stack/ce/ce_engine.c:407-411`). Harmless for
a reader that is leaving anyway. Confidence: shown, checked.

### 24. Debug logging before the answer on two listen paths

**Status (2026-11-29):** fixed. Nothing is logged before a Type 2 NACK, a Type 4 answer or an ST25R3916 listen answer. (2754ed83, e61c5ac0)

`subsys/nfc_stack/ce/ce_t4t.c:291` dumps the command before the answer is built, and the Type 2
refusal paths log before the NACK. Only at debug level. It contradicts the rule the engine
follows. Confidence: shown.

### 25. PN7160 driver details

**Status (2026-11-29):** documented (behaviour unchanged). The discovery period, supply voltage and retry-notification points are stated where the code is; behaviour unchanged. (9bcdce75)

- `discovery_period_ms` is fixed at 1000 while `CONFIG_NFC_STACK_PN7160_TOTAL_DURATION_MS` can
  change the chip's real period (`drivers/nfc/pn7160/pn7160.c:124`); the backend's sleep list
  timing relies on the fixed value.
- The discovery-period write is not followed by a reset or verify of its own
  (`drivers/nfc/pn7160/pn7160_vendor.c:642-699`).
- The retry-notification setting overwrites the whole byte, not one bit
  (`drivers/nfc/pn7160/pn7160_vendor.c:781`).
- For a supply below 3.0 V the transmitter voltage is set above "supply minus 0.3 V" with no
  warning (`drivers/nfc/pn7160/pn7160_vendor.c:327-339`).
- The VEN low pulse is exactly the datasheet minimum, 10 us, with no margin
  (`drivers/nfc/pn7160/pn7160_priv.h:45-49`).

Confidence: shown for the code; impact inferred.

### 26. NFCT: interrupt and thread both write the shortcut register

**Status (2026-11-29):** partly fixed. The shortcut bit of SHORTS is now the handler's and the comment lists what it writes; the other error-status bits are still cleared unread. (51168d7f)

`go()` rewrites SHORTS and re-arms the field shortcut under `irq_lock` only at its end
(`drivers/nfc/nfct/nfct.c:825-915`). A field that returns in between is missed until it cycles;
the code admits this class of loss. The handler's documented "who touches what" list is narrower
than what it does. Other error-status bits than the frame-delay timeout are cleared unread
(`drivers/nfc/nfct/nfct.c:930-936`). Confidence: shown for the window; impact inferred.

### 27. Radio layer contract mismatches

**Status (2026-11-29):** partly fixed. LPCD return mode, same-mode listen, the CRC_A bytes and the owner check in listen_start_b are fixed; the detach point is left. (1d2468d7, 9dfad17f, 47e3e698, a4472949)

- After LPCD the ST25R3916 provider always sets up NFC-A again, whatever poll mode was set
  (`subsys/nfc_stack/rf/rf_st25r3916.c:928`). The digital backend sets the mode before every
  poll, so only a direct `rf.h` user is affected. Checked.
- A same-mode `set_mode(listen)` while listening stops the provider's listener but `rf.c` still
  records "listening" (`subsys/nfc_stack/rf/rf_st25r3916.c:1029-1038`).
- `listen_start_b` checks an argument before the owner (`subsys/nfc_stack/rf/rf.c:1260-1266`).
- `detach` runs the provider's clean-up without the in-call bit
  (`subsys/nfc_stack/rf/rf.c:600-602`).
- On a CRC error in NFC-A the received bytes are not left for the caller
  (`subsys/nfc_stack/rf/rf_st25r3916.c:689-697`).

Confidence: shown for the code; impacts inferred.

### 28. NCI details

**Status (2026-11-29):** documented (behaviour unchanged). The retry wait, NCI 1.x error, stop in SELECTING and field reset on a gone target are stated in the code; the unserved-protocol point stays inferred and unchanged. (a5f008f8)

- The write-retry wait has no deadline check while packets keep arriving
  (`subsys/nfc_stack/nci/nci.c:927-940`); it is bounded only by the ring filling up. Checked.
- A stop in SELECTING does not wait for the deactivation notification, yet marks the controller
  idle for a warm start (`subsys/nfc_stack/nci/nci_backend.c:3355-3362`); a late notification
  could be read by the next run. Inferred.
- `NFCS_RELEASE_FIELD_RESET` does nothing when the target is already gone
  (`subsys/nfc_stack/nci/nci_backend.c:3114-3123`), though the backend contract promises a field
  off time.
- An NCI 1.0 controller fails with `-EIO` (no reset notification), not the documented
  `-ENOTSUP`. Inferred.
- A target with a protocol the stack does not serve is deactivated and found again every period.
  Inferred.

### 29. Tag layer details

**Status (2026-11-29):** documented (behaviour unchanged). Rw.h lists the Type 5 causes of -ENOENT and -EACCES; the other points are unchanged. (4228efb0)

- A tag with a valid capability container but no NDEF TLV returns `-EPROTO` and cannot be written
  (`subsys/nfc_stack/tag/t2t.c:798-800`, `subsys/nfc_stack/tag/t5t.c:540-542`). Blank tags that
  ship with an empty NDEF TLV are fine.
- Type 5 accepts a 1 to 3 byte message for writing that it then refuses to read
  (`subsys/nfc_stack/tag/t5t.c:605`).
- Type 5 rewrites the block that holds the capability container when the TLV starts in it; a tag
  that locks that block would refuse. Inferred.
- `rw.h` does not list the Type 5 causes of `-ENOENT` and `-EACCES`.
- Type 4 file selects use one P2 value with no fall-back; documented.

### 30. Timeouts that read `.ticks` directly

**Status (2026-11-29):** fixed. Absolute timeouts are taken through a time point on NFC-B, NFC-F, NFC-V and in the NCI wait. (6d672507, 508e6744)

The raw NFC-B and NFC-F exchanges convert `xfer->timeout.ticks`
(`subsys/nfc_stack/backend/digital/digital_backend.c:1595`,
`subsys/nfc_stack/backend/digital/digital_backend.c:1649`), and the NCI core adds one tick to it
(`subsys/nfc_stack/nci/nci.c:198`). An absolute timeout is encoded differently and would be
misread. Confidence: inferred.

### 31. Sharing and locking by convention only

**Status (2026-11-29):** open. No change; both rules are still by convention.

Application buffers of an emulated tag are written by the pump with no lock and no "write in
progress" flag (`include/nfc_stack/ce.h:356-359`). `nfcs_target_*()` accessors have no context
check and trust the pointer they are given (`subsys/nfc_stack/core/stack.c:937-953`). Both are
documented rules; neither is enforced.

### 32. Dead or unused code

**Status (2026-11-29):** partly fixed. The unreachable special-frame branch is removed; the other items remain. (e8c8ee42)

- `NFCS_CALL_STOP` and its table row; the entry and exit hooks of the state table
  (`subsys/nfc_stack/core/state.c:54-57`).
- `nfcs_act_nfcf_resolve`, `nfcs_act_nfcb_mode`, `nfcs_act_nfcf_mode`, `nfcs_act_nfcv_detect`,
  `nfcs_act_nfcv_mode`: never called by the backend.
- The NFC-B guard-time branch for SFGI: the backend always passes "not extended"
  (`subsys/nfc_stack/backend/digital/digital_backend.c:854-860`).
- `st25r3916_reg_update()`: tests only.
- Session handles in `rf.c`: no provider defines one.
- The special-frame branch of the ST25R3916 provider: `rf.c` refuses the flag first.
- A fallback for "no technology" in the NCI backend's discover function that the caller makes
  unreachable (`subsys/nfc_stack/nci/nci_backend.c:434-437`).
- NFCT register definitions and two interrupt bits that are never enabled.

### 33. Test and tooling gaps

**Status (2026-11-29):** partly fixed. Mutated reader frames and APDUs for card emulation now exist and found no defect; the other gaps remain. (9f564476)

- `subsys/nfc_stack/shell/nfc_shell.c` is built by one scenario and executed by none.
- Parsers of received bytes without a mutation case: card emulation (reader frames and APDUs)
  and the PN7160 TAG-CMD answers. Inferred from the list of `test_mutate.c` files.
- `scripts/verify.sh` runs neither the MISRA check nor the footprint budget check.
- Backend conformance covers NFC-A polling only.
- Wake-up measurements are not modelled, so LPCD is tested for entry and exit only
  (`drivers/nfc/st25r3916/st25r3916_emul.h:905-908`).
- `subsys/nfc_stack/test/README.md` says NFC-B/F/V card models exist on the ST25R3916 only; the
  header says both emulated chips have them. Checked 2026-11-30: the README's section "NFC-B,
  NFC-F and NFC-V cards" says both chips too; no gap.

### 34. Structure notes

**Status (2026-11-29):** partly fixed. The Doxygen stop in nfct.h and the undocumented items are fixed; the structure notes are unchanged. (320bfaf9, 0eaf4d59, a4268f6b)

- `subsys/nfc_stack/core/listen_be.c` is card-emulation code that lives in the core directory and
  logs as the card-emulation module (`subsys/nfc_stack/core/listen_be.c:50`). The include rules
  allow it; the directory layout does not say so.
- Card emulation has two parallel implementations (radio engine and backend path) with no shared
  test body, unlike the radio and backend contracts. Items 9 and 23 are differences between
  them.
- The two contributor guides (`doc/skills/add-ce-kind/SKILL.md`,
  `doc/skills/add-nfc-technology/SKILL.md`) state that
  a card-emulation kind or a technology has no single place where it plugs in. That is still
  true: a new kind touches `ce.h`, both card-emulation paths and the start checks.
- The generated API documentation does not build with the Doxygen found on this machine: it
  stops at `include/nfc_stack/drivers/nfct.h:189` ("unbalanced grouping commands", warnings
  are errors). This is in the tree as it was, not caused by this set.

## Not determined

- Whether the items marked *inferred* happen on real chips. None was run.
- What the `nfcs` command does; it is outside the repository.
- Measured current per radio and state: nothing in the tree records it.
- Whether the bench-derived numbers (512 fc added to the no-response time, 768 fc mask-receive
  time, 4 ms reply window, the wake-up threshold) hold on other antennas. The comments mark them
  as chosen or tuned on one bench.

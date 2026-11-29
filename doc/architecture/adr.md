<!--
Copyright (c) 2026 zephyr-nfc-stack contributors
SPDX-License-Identifier: Apache-2.0
Sources: none
-->

# Architecture decisions

The decisions that can be read out of the code, its comments and `CHANGELOG.md`. Each has: the
context, the decision, the consequences, and alternatives. "Reason: stated" means a comment or
help text gives the reason; "inferred" means this document concluded it from the code.

## 1. No thread: the caller pumps

- **Context.** An NFC stack must wait for interrupts and timers. The usual answer is a stack
  thread with an event queue.
- **Decision.** The stack has no thread and no work item. It runs in the thread that calls
  `nfcs_process()`; that thread is recorded and checked
  (`subsys/nfc_stack/core/stack.c:120-133`, `subsys/nfc_stack/core/stack.c:384`).
- **Consequences.** RAM, stack size and priority are the application's. Calls block. Handlers
  run on the pump and their run time counts against reply windows. A second thread gets `-EPERM`.
  Stop from another thread needs a protocol of its own (decision 2).
- **Alternatives.** A stack thread with a message queue: simpler for the application, but a
  fixed RAM cost and one more latency in every listen reply. `samples/pump_thread` shows how an
  application adds the thread itself.
- Reason: stated (`include/nfc_stack/stack.h:22-31`).

## 2. Stop by flag, counter and abort; no lock across chip calls

- **Context.** `nfcs_stop()` must work from another thread while the pump is blocked in a chip
  call that may last seconds.
- **Decision.** An atomic counter marks the pump as inside the chip code; an atomic flag marks a
  stop. The pump increments then reads the flag; the stopper sets the flag then reads the
  counter. The stopper calls `abort()`, which is the only operation allowed from outside, and
  waits on a semaphore (`subsys/nfc_stack/core/stack.c:16-21`,
  `subsys/nfc_stack/core/stack.c:155-184`).
- **Consequences.** No mutex is held while blocking, so no priority inversion through the stack.
  Every blocking loop in every layer must check an abort flag. The stop wait has no timeout.
- **Alternatives.** A mutex around every backend call: stop would block for the whole call.
  Stopping from the pump only: unusable for a watchdog or UI thread.
- Reason: stated.

## 3. Static memory only

- **Decision.** No heap call anywhere; the gate script fails on one
  (`scripts/check_gates.sh:352-360`). A stack, a backend and a chip instance are objects defined
  at build time. Exchange and message buffers are the caller's.
- **Consequences.** Deterministic RAM, measurable per profile (`doc/footprint.md`). Buffer sizes
  are Kconfig symbols. A profile's session lives in the profile object, so one profile serves one
  running stack at a time (`include/nfc_stack/ce.h:359-360`).
- **Alternatives.** Slabs for frames: flexible, but another failure mode at run time.
- Reason: inferred from the gate and the definition macros.

## 4. Two seams: targets (backend) and frames (radio)

- **Context.** A front end moves frames; an NCI controller reports targets. One interface would
  either hide what a front end can do or demand what a controller cannot.
- **Decision.** The core polls through `backend.h`. Frame radios implement `rf.h`. The digital
  backend adapts a radio to the backend interface. Card emulation uses the backend if it can
  listen, else the radio (`subsys/nfc_stack/core/stack.c:233-252`).
- **Consequences.** The core contains no chip name and no protocol code. Adding a front end is
  one provider; adding a controller is one chip part. Card emulation has two code paths
  (`ce_engine.c` and `listen_be.c`) that must be kept in step by hand.
- **Alternatives.** Emulate NCI on top of the front end: one path, but a large layer whose only
  purpose is to hide capability.
- Reason: stated (`subsys/nfc_stack/backend/backend.h:10-15`). `CHANGELOG.md` records the later
  step that a stack with the digital backend can also emulate on its node's radio.

## 5. Layering is enforced by a script, card families stay out

- **Decision.** Include rules, the heap rule and a ban on card-family names are checked by
  `scripts/check_gates.sh`, which also tests itself by planting violations
  ([modules.md](modules.md)).
- **Consequences.** A layering break fails before review. The NCI core cannot name a chip even
  in a comment, so chip-specific knowledge is forced into the chip part and its description
  struct. Proprietary card families are served through generic hooks only (vendor interface,
  raw frames).
- **Alternatives.** Convention and review only.
- Reason: stated in the script's comments.

## 6. A constant state table, not the state machine framework

- **Decision.** Eight states, one setter, one constant transition table
  (`subsys/nfc_stack/core/state.c:58-71`).
- **Consequences.** Illegal transitions are refused in one place and logged. No RAM. No
  hierarchy, no run-to-completion.
- **Alternatives.** Zephyr SMF. Rejected because there is no event loop for it to run.
- Reason: stated (`subsys/nfc_stack/core/state.c:17-19`).

## 7. One error table, one translation per boundary

- **Decision.** `errors.h` gives each errno one meaning and one action. A lower-level cause is
  translated once, by one function per boundary
  ([errors-and-states.md](errors-and-states.md)).
- **Consequences.** The application can act on the code alone. Backend conformance tests check
  that both backends return the same code for the same condition. Some distinctions are lost on
  purpose (many NCI statuses become `-EIO`).
- Reason: stated (`include/nfc_stack/errors.h:11-48`).

## 8. A chip fault stops the stack; the application restarts it

- **Decision.** `-EIO` moves the stack to FAULT. Only `nfcs_stop()` is legal. The backend then
  "owes the chip a reset", made by its `stop()` (`subsys/nfc_stack/backend/backend.h:220-237`).
  The first fault of a run is recorded with layer, cause and detail.
- **Consequences.** No hidden reset loops. The cause survives for diagnosis. The application must
  implement three lines of recovery.
- **Alternatives.** Automatic restart inside the stack: needs a thread or timer and hides broken
  hardware.
- Reason: stated.

## 9. One macro for every radio, resolved by weak symbols

- **Decision.** `NFCS_STACK_DT_DEFINE` takes a devicetree node and names no chip. It refers
  weakly to a backend object and a radio object named after the node
  (`include/nfc_stack/stack.h:523-595`).
- **Consequences.** Changing the radio is a devicetree change. No registry, no init-time lookup.
  A node with neither object builds and fails at `nfcs_start()` with `-ENODEV`, not at build
  time.
- Reason: inferred.

## 10. The radio dispatch layer checks; providers only do chip work

- **Decision.** `rf.c` checks everything a table can answer, in a fixed documented order; a
  provider sees only valid calls (`subsys/nfc_stack/rf/rf_provider.h:17-44`).
- **Consequences.** Three providers behave the same on misuse. A provider's capability table and
  its operation table must agree; a check function verifies that.
- Reason: stated.

## 11. ST25R3916 listen: chip automaton for anticollision, host mode after selection

- **Context.** The chip can answer NFC-A anticollision by itself. On the bench, with that
  automaton left on after selection, a 4-bit ACK from the host arrived damaged at readers.
- **Decision.** Load the identity into the chip and let the automaton run until the "selected"
  interrupt; then switch the automaton off so every frame goes through the FIFO; switch it back
  on when the card leaves the selected state
  (`drivers/nfc/st25r3916/st25r3916_listen.c:30-43`,
  `drivers/nfc/st25r3916/st25r3916_listen.c:314-334`).
- **Consequences.** Anticollision timing is the chip's (exact). Type 2 emulation works. The host
  sees HLTA as a normal frame and must act on it.
- **Alternatives.** Host-handled anticollision: the host cannot meet the bit-grid timing.
  Automaton always on: no working 4-bit answers.
- Reason: stated; the comment marks the root cause as inferred from the bench.

## 12. A late listen answer is not sent

- **Context.** A reader that has timed out and sent its next command would take a late answer as
  the answer to that command.
- **Decision.** Three guards. The engine drops an answer past the reply time or the protocol's
  limit (`subsys/nfc_stack/ce/ce_engine.c:402-411`). The ST25R3916 driver refuses to transmit if
  the field is gone, a newer frame has arrived, or the reply time has passed, checked twice
  (`drivers/nfc/st25r3916/st25r3916_listen.c:489-563`). The ISO-DEP ATS announces an FWI at least
  as long as the radio's reply time, so the reader waits that long
  (`subsys/nfc_stack/ce/ce_isodep.c:201-220`).
- **Consequences.** A slow handler causes a missed answer, recovered by the reader's retry. The
  card never sends S(WTX). The default 4 ms window on the ST25R3916 bounds handler time tightly.
- **Alternatives.** S(WTX) from the card: needs the stack to know in advance that it will be
  late, which without a thread of its own it cannot.
- Reason: stated (`include/nfc_stack/ce.h:264-283`).

## 13. A start window of fast polls

- **Decision.** For 300 ms after start, an empty poll is followed by the next after 10 ms, not
  200 ms (`subsys/nfc_stack/backend/digital/digital_backend.c:233-260`).
- **Consequences.** A card that became ready just after the first poll is found at once. A little
  more field time at start.
- Reason: stated.

## 14. The sleep list

- **Context.** A released card stays on the antenna and answers the next wake-up.
- **Decision.** Remember the NFCID1 of cards released with SLEEP and hide them, until a poll no
  longer sees them. Do not remember random or non-unique identifiers
  (`subsys/nfc_stack/backend/digital/digital_backend.h:117-145`). Both backends do it.
- **Consequences.** An application can walk through several cards one by one. A card with a
  random identifier is reported again every poll.
- Reason: stated.

## 15. PN7160 configuration: read, compare, write only what differs

- **Context.** The chip stores configuration in EEPROM with limited write cycles, and whatever
  was written last persists.
- **Decision.** Every RF-shaping setting is declared in devicetree or Kconfig. At start the
  driver reads the chip, writes only differences, logs each write, resets, and verifies
  (`drivers/nfc/pn7160/pn7160_vendor.c:17-19`). Resets use "keep configuration". Clock settings
  need an extra Kconfig permission.
- **Consequences.** Behaviour does not depend on the chip's history. No EEPROM wear in normal
  operation. First start after a configuration change takes two initialisation passes.
- Reason: stated.

## 16. PN7160: Standby off for listen and for plain polling; `nxp,standby-disable`

- **Context.** In Standby the chip may NACK the host; once a reader has activated the card it
  refuses the power-mode command; on a crystal board the crystal restart after Standby can fail
  and be retried.
- **Decision.** Switch Standby off before listen discovery starts and while polling without the
  tag detector (`drivers/nfc/pn7160/pn7160_vendor.c:1044-1078`). Offer `nxp,standby-disable` to
  keep it off for good (`dts/bindings/nfc/nxp,pn7160-common.yaml:93-126`).
- **Consequences.** Higher idle current in exchange for sessions that do not fail. With runtime
  PM auto, the chip is fully off (VEN low) when stopped anyway.
- **Alternatives.** Leave Standby on and retry failed host writes: the bench showed lost reads.
- Reason: stated, with bench numbers in the binding text.

## 17. PN7160 listens on one technology per profile

- **Decision.** An NFC-A profile makes the controller listen on NFC-A only; an NFC-B profile on
  NFC-B only (`subsys/nfc_stack/nci/nci_backend.h:183-185`).
- **Context and reason.** Listening on both, the controller answered a reader's NFC-B poll for an
  NFC-A card and the reader's NFC-A session then failed. `CHANGELOG.md` records the bench case:
  read right after a reset, such a card failed 5 of 6 times. Reason: stated.
- **Consequences.** A card is visible on one technology. Listen parameters of the other
  technology are still written back to chip defaults.

## 18. NCI warm start

- **Decision.** A start after a clean stop does not reset the controller
  (`subsys/nfc_stack/nci/nci_backend.c:579-606`). A start after a fault does a hard reset.
- **Consequences.** Faster starts and no needless clock restart. Correctness depends on the stop
  having left the controller in a known idle state.
- Reason: stated (`subsys/nfc_stack/nci/nci_backend.h:92-95`).

## 19. SPI speed of the ST25R3916 is bounded at build time, with a documented condition

- **Decision.** The build refuses more than 10 MHz. The condition "above 5 MHz only with an I/O
  supply of 3.0 V or more" is carried in a header comment and the binding text
  (`drivers/nfc/st25r3916/st25r3916_reg.h:55-59`, `dts/bindings/nfc/st,st25r3916.yaml:11-13`). The bench runs recorded in `CHANGELOG.md` and the hardware test overlay use 2 MHz.
- **Consequences.** The condition is not enforced; a board at 8 MHz and 1.8 V I/O builds.
- Reason: stated.

## 20. NFCT: time-critical register work in the interrupt, hardware behind a seam

- **Decision.** The interrupt handler arms the receiver at SELECTED because the next frame can
  come in 86 us (`drivers/nfc/nfct/nfct.c:20-46`). All register access goes through
  `nfct_hw.h` so that a model can replace the SoC.
- **Consequences.** The driver is testable in QEMU. The interrupt and the thread both write some
  of the same registers, which needs care ([findings.md](findings.md)).
- Reason: stated.

## 21. NFCT crystal held for the whole listen by default

- **Decision.** Request the crystal at listen start, release at stop
  (`drivers/nfc/nfct/Kconfig:87-104`).
- **Consequences.** Activation never waits for crystal start-up and can never be left half done
  by a field that disappears. Higher current while listening with no reader.
- **Alternatives.** Per-field request, available as an option with a stated hazard.
- Reason: stated.

## 22. Tag layers keep no state; detection runs on every call

- **Decision.** Each NDEF call detects again; layers reach the tag through one function pointer
  (`include/nfc_stack/rw.h:305`).
- **Consequences.** Nothing stale after a tag swap; no RAM per tag; layers are unit-testable.
  A few extra exchanges per call.
- Reason: stated.

## 23. Writes: zero length first, real length last, no read-back

- **Decision.** All three tag layers write length 0, then the data, then the length
  (`include/nfc_stack/rw.h:689-691`). No layer reads back.
- **Consequences.** A torn write leaves an empty tag, not a corrupt one. The old message is lost
  on failure. Success means "all writes acknowledged".
- **Alternatives.** Read-back verify: doubles the exchanges; left to the application.
- Reason: stated for the order; the absence of verify is documented, not argued.

## 24. Emulated Type 2 tag: the write lands only after its ACK is out

- **Decision.** Check, send ACK, then modify the image
  (`subsys/nfc_stack/ce/ce_t2t.h:44-47`).
- **Consequences.** Reader and image agree when an ACK is late. The Type 4 path does the opposite
  (writes, then answers); see [findings.md](findings.md).
- Reason: stated, as a choice.

## 25. ISO-DEP reader: a failed exchange kills the session

- **Decision.** After any failure once a frame went out, every exchange returns `-EPROTO` until
  release (`subsys/nfc_stack/backend/digital/digital_isodep.h:1056-1065`).
- **Consequences.** No risk of pairing a stale answer with a new command. One timeout from a slow
  card costs a re-activation.
- Reason: stated.

## 26. Frames are logged after the answer is out

- **Decision.** On time-critical paths a frame is dumped only after its answer or after the
  transmit (`subsys/nfc_stack/ce/ce_engine.c:610-613`,
  `subsys/nfc_stack/backend/digital/digital_isodep.c:410`).
- **Consequences.** Debug logging does not change whether a reply makes its window. A frame tap
  exists for tracing without logs.
- Reason: stated.

## 27. Test doubles are written from the specification and count violations

- **Decision.** The NCI emulator is written from the NCI specification, not from the host code
  (`subsys/nfc_stack/nci/nci_emul.h:11-13`). The chip emulators count every use the datasheet
  forbids.
- **Consequences.** Host and emulator are two readings that must agree. The limits are stated in
  the emulator headers. See [testing.md](testing.md) for what this does not prove.
- Reason: stated.

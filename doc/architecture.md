<!--
Copyright (c) 2026 zephyr-nfc-stack contributors
SPDX-License-Identifier: Apache-2.0
Sources: none
-->

# Architecture of zephyr-nfc-stack

This is the approved architecture of the stack. It is written in the present tense for the state
the stack is to reach; section 14 lists where the code is not there yet.

## 1. What the stack is

A layered NFC stack for Zephyr, built as one Zephyr module (`nfc_stack`). It reads and writes
NFC Forum tags, exchanges raw commands with a target, and emulates cards, on three kinds of radio:

| Radio | Bus | Kind | Roles |
|---|---|---|---|
| ST25R3916 / ST25R3916B | SPI | register-level front end | poll A, B, F, V; listen A (F when built) |
| PN7160 | I2C or SPI | NCI 2.0 controller | poll (controller-run); listen through the ISO-DEP RF interface |
| nRF54LM20 NFCT | SoC peripheral | listen-only front end | listen A |

Card families, ciphers and applications are not part of the stack. They live above it and use only
its public headers.

## 2. Layers

```
application                         uses include/nfc_stack/*.h only
-------------------------------------------------------------------------------
L4  tag, ndef, ce                   Type 2/3/4/5 tag layers, NDEF codec, card-emulation kinds
L3  core                            one stack instance: states, events, exchange path, stop
L2  backend                         makes one chip look like a controller
      digital  (host runs the NFC Forum Digital and Activity procedures over L1)
      nci      (the controller runs them; the host speaks NCI)
L1  rf                              frame-level radio interface and its providers
L0  drivers/nfc/<chip>              chip layers: registers, bus, interrupts, power
```

Rules, each checked by `scripts/check_gates.sh`:

1. A layer includes only its own headers, the public headers, and the interface of the layer
   directly below. Each layer has its own include path; there is no shared flat path.
2. A chip layer includes no other chip's header and nothing above L1.
3. Code above the backend interface (`backend/backend.h`) names no chip.
4. A public header includes no private header and no Kconfig-dependent type of another layer.
   Types shared by L1 and L3 (`enum nfcs_tech`, the name macros) live in `<nfc_stack/types.h>`,
   so `rf.h` does not include `stack.h`.
5. The card-emulation engine is L4 (`ce/`). The core calls it through one internal interface
   (`ce/ce_engine.h`); the core holds no card-emulation protocol code.

Public headers:

| Header | Content |
|---|---|
| `types.h` | technologies, protocols, identifiers, version |
| `errors.h` | the error table (section 4) and the fault record |
| `stack.h` | stack instance, start, stop, process, targets, events |
| `rw.h`, `xfer.h` | exchange with the active target, NDEF read and write |
| `ce.h` | card-emulation profiles and handlers |
| `rf.h` | frame-level radio, for code that needs frames instead of targets |
| `ndef.h`, `ndef_wkt.h` | NDEF codec, Text and URI records |
| `drivers/<chip>.h` | what only that chip offers |

`compat.h` sits beside these headers because chip layers and the stack both include it, and a
chip layer includes nothing from the stack's own directories. It is internal: not API, not in the
generated documentation, not in the API snapshot.

## 3. States

A stack instance has exactly one state. One function, `nfcs_state_set()`, makes every transition
and refuses any transition that is not in the table below; one table says which public call is
legal in which state. No other code assigns the state.

| State | Meaning |
|---|---|
| `STOPPED` | not started; every radio the stack owns is in its lowest-power mode |
| `DISCOVERING` | polling for targets |
| `CANDIDATES` | a poll resolved one or more targets; the application chooses (section 6) |
| `ACTIVE` | one target is activated; exchanges are allowed |
| `LISTENING` | a card is presented; no reader has activated it |
| `CE_ACTIVE` | a reader has activated the emulated card |
| `FAULT` | the chip misbehaved (`-EIO`); only `nfcs_stop()` is legal |
| `STOPPING` | `nfcs_stop()` is waiting for the pump to leave the backend |

```
STOPPED --start(poll)--> DISCOVERING --one target, automatic--> ACTIVE
                         DISCOVERING --targets, manual-------> CANDIDATES --select--> ACTIVE
                         CANDIDATES --process / candidates gone--> DISCOVERING
                         ACTIVE --release / target lost--> DISCOVERING
STOPPED --start(listen)--> LISTENING <--> CE_ACTIVE
any started state --chip fault--> FAULT
any started state, FAULT --stop--> STOPPING --> STOPPED
```

Each backend keeps its own sub-state (the digital backend's poll phases, the NCI RF state
machine of NCI 2.0 section 5.2) behind the same pattern: one setter, one table. A backend's
sub-state never leaks above the backend interface.

The core state machine is a constant table and a setter, not Zephyr's State Machine Framework:
the stack is driven by blocking calls on the caller's thread, has eight states and no hierarchy,
and the table costs no RAM. A component that grows a run-to-completion event loop of its own may
use SMF.

## 4. Errors

Every function of the stack returns `0` or a negative `errno`. One table, in `errors.h`, gives
each code one meaning and one action for the caller; no layer invents a code or reuses one for
another condition. A backend conformance suite checks, per backend, that each condition produces
the code of the table.

| Code | Meaning | What the caller does |
|---|---|---|
| `-EINVAL` | an argument is wrong | fix the call |
| `-ENOTSUP` | this build, backend, radio or tag does not do that | change the build or skip the tag |
| `-EMSGSIZE` | a command, answer or message does not fit a buffer | give a larger buffer |
| `-EALREADY` | the stack is already in the state the call asks for | nothing |
| `-EBUSY` | the state does not allow the call, or the radio is held; nothing was done | call in the right state |
| `-EPERM` | the calling context may not make this call: not the pump thread, an interrupt, or a stop from inside a handler | call from the right context |
| `-ENOTCONN` | the session the call addresses does not exist: no active target, target lost, reader gone | wait for the next event |
| `-EAGAIN` | a wait ended with nothing to report; state unchanged | wait again |
| `-ETIMEDOUT` | the target did not answer in time | retry or release |
| `-EBADMSG` | the answer was damaged on air | retry |
| `-EPROTO` | the answer breaks the protocol, or the tag refused the command | release the target |
| `-ENOENT` | the tag holds no NDEF data | format or skip |
| `-ENOSPC` | the message does not fit the tag | shorten it |
| `-EACCES` | the tag does not grant the access | skip |
| `-ECANCELED` | `nfcs_stop()` ended the call | leave the pump loop |
| `-EIO` | the chip misbehaved; the stack is in `FAULT` | `nfcs_stop()`, then `nfcs_start()` |
| `-ENODEV` | the device is not ready | fix the devicetree or the board |

Rules:

- A lower-layer cause is translated once, at the boundary where it is first known, by one
  mapping function per boundary (NCI status to `errno`; chip status to `errno`).
- `-EIO` never hides its cause: the layer that raises it stores a fault record (layer, cause
  code, the NCI status or chip register that showed it) in the stack instance and logs it once
  at error level. `nfcs_last_fault()` returns the record.
- No result is dropped. A call that cannot return a failure of a clean-up step (a release
  during stop) stores it in the fault record and returns `-EIO`.
- The NDEF codec's fault enums stay: they say where in a message the fault is; the return value
  is still a code of the table.
- Nothing a chip sends unasked is dropped silently. A notification of a controller (for example
  CORE_GENERIC_ERROR_NTF) or an unexpected interrupt status is handled, or at the least logged
  with its code and counted in a per-instance counter that tests and the shell can read.

## 5. Threads, events and timing

The stack has no thread, no work item and no heap. It runs in the thread that calls
`nfcs_process()`: the pump. Results reach the application in three ways, all in the pump thread:

- the return value and the `struct nfcs_event` of `nfcs_process()`;
- the return value of a reader/writer call (`rw.h`);
- card-emulation handlers and the frame tap, called from inside `nfcs_process()`.

| Call | Context | Blocks |
|---|---|---|
| `nfcs_start`, `nfcs_process`, `nfcs_select`, `nfcs_rw_*` | pump thread only; `-EPERM` otherwise | yes, bounded by its timeout plus the documented overrun |
| `nfcs_stop` | any thread, not an interrupt, not a handler | until the pump has left the backend |
| backend `abort`, radio `abort` | any thread or interrupt | never |
| handlers, frame tap | called on the pump | must not block longer than the reply budget |

The pump is recorded at `nfcs_start()` and checked on every call. Interrupt handlers of chip
layers only signal a semaphore or, on the NFCT, write peripheral registers; no bus transaction
and no log call runs in an interrupt.

An application that wants events on a queue runs the pump in a thread of its own; a sample shows
it. The stack does not own that thread, so its RAM stays the application's choice.

Timing:

- Minimum times of a protocol (frame delay, guard times) are busy-waits or chip timers and do not
  depend on the system tick.
- Maximum times (frame waiting time, reply deadline) are chip timers where the chip has one, and
  a cycle-counter check otherwise.
- Every wait loop has a deadline that is checked on every pass, including passes that consumed
  an unrelated message, and every loop driven by received data has a cap: chained ISO-DEP
  blocks, waiting-time extensions, NCI packets drained per call.
- Every exchange takes a finite `k_timeout_t`; `K_FOREVER` is refused at every backend entry.

## 6. Several targets in the field

Discovery resolves up to `CONFIG_NFC_STACK_TARGETS_MAX` targets in one poll (1 to 4; with 1 the
collision-resolution loop keeps only what one target needs).

- Automatic (default): the stack activates the first target resolved and reports
  `NFCS_EVT_TARGET_FOUND`, as before.
- Manual (`NFCS_DISCOVERY_SELECT_MANUAL` in the discovery configuration): the stack reports
  `NFCS_EVT_TARGETS_FOUND` and enters `CANDIDATES`. `nfcs_targets()` copies out one
  `struct nfcs_candidate` per target: technology, identifier, the NFC-A SENS_RES and SEL_RES or
  the NFC-B SENSB_RES, and the protocols the target offers. `nfcs_select(stack, index, protocol,
  timeout)` activates one and returns the active target; the session is then the same as in
  automatic mode.

Every technology has its activation data behind an accessor of the same shape:
`nfcs_target_nfca()`, `nfcs_target_nfcb()` (SENSB_RES, and the ATTRIB response when ISO-DEP was
activated), `nfcs_target_iso_dep()`, `nfcs_target_vendor()`. A target that offers no protocol
above its technology, such as a Type B card without ISO-DEP, is activated with
`NFCS_PROTO_NONE`, and exchanges carry its frames as they are. Both backends poll every
technology their chip offers: the NCI backend maps NFC-B, NFC-F and NFC-V as it does NFC-A.

Candidates are valid until `nfcs_select()`, the next `nfcs_process()` or `nfcs_stop()`. After a
session, `nfcs_rw_release(stack, NFCS_RELEASE_SLEEP)` puts the target to sleep; the next poll
lists the others, so an application walks through all cards in the field one session at a time.
On an NCI controller the candidates are the controller's `RF_DISCOVER_NTF` series and the choice
is `RF_DISCOVER_SELECT_CMD`; a choice not made by the next `nfcs_process()` returns the
controller to discovery.

## 7. Memory

Static only. A stack instance, a backend instance and a chip instance are objects defined at
build time from devicetree or a `…_DEFINE()` macro; `config` is constant, `data` is mutable. The
gate script fails the build tree on any heap call.

Buffers:

| Buffer | Owner | Size |
|---|---|---|
| command and answer of an exchange | the caller (`struct nfcs_xfer`), borrowed for the call | caller's |
| NDEF message | the caller | caller's |
| one work buffer per backend instance | L2 | `CONFIG_NFC_STACK_DIGITAL_BUF_SIZE`; `CONFIG_NFC_STACK_NCI_*_SIZE` |
| one frame buffer per front-end instance | L1 provider | `CONFIG_NFC_STACK_RF_FRAME_MAX` |
| card-emulation frame and APDU buffers | the stack instance and the profile | `CONFIG_NFC_STACK_CE_FRAME_MAX`, `CONFIG_NFC_STACK_CE_T4T_APDU_MAX` |

Each layer copies a frame at most once. Every size is a Kconfig symbol with a range, and the
default follows from the features enabled (ISO-DEP or not, the largest tag command), so a small
profile gets small buffers without setting sizes by hand. Large tags and long messages are
options: Type 2 dynamic memory and sectors, ISO-DEP chaining, Type 5 extended commands.

The stack's stack use is documented per profile as the deepest call chain of the pump, measured
with the compiler's stack-usage output and checked on a board with the thread analyzer.

## 8. Configuration

One symbol per component, with dependencies stated; a feature that can be switched off has a
build scenario without it. The symbols form a matrix:

| Axis | Symbols |
|---|---|
| role | `NFC_STACK_POLL`, `NFC_STACK_CE` |
| poll technology | `NFC_STACK_POLL_A`, `_B`, `_F`, `_V` |
| several targets | `NFC_STACK_TARGETS_MAX` (1 switches collision bookkeeping and the list API off) |
| tag layer | `NFC_STACK_TAG_T2T`, `_T3T`, `_T4T`, `_T5T`, each with `_WRITE` |
| NDEF | `NFC_STACK_NDEF` (parse), `NFC_STACK_NDEF_BUILD`, `NFC_STACK_NDEF_WKT` |
| ISO-DEP | `NFC_STACK_DIGITAL_ISODEP`, `_CHAINING` |
| card-emulation kind | one symbol per kind (`NFC_STACK_CE_T2T`, `NFC_STACK_CE_T4T`, the frame and APDU kinds) |
| chip features | per chip: listen, low-power card detection, technologies beyond A |
| power | `NFC_STACK_PM` |
| diagnostics | log level per module under one default, frame tap, shell |

Every chip setting that shapes RF behaviour (clock source and crystal start, supply and
transmitter regulator, discovery period, guard times, card detector) is declared in devicetree or
Kconfig. At start the chip layer reads it from the chip, writes it only if it differs, and logs
what it found and what it wrote; nothing is left to what the chip's non-volatile memory happens
to hold.

Named profiles are Kconfig fragments; the samples are six, by task, not one per profile. The
footprint of every profile is measured by `scripts/footprint.py` from the build's RAM and ROM
reports and published in `doc/footprint.md`; the release check fails when a profile exceeds its
recorded budget.

## 9. Logging and diagnostics

- One log module per component, registered once. Each has its own level symbol whose default is
  `CONFIG_NFC_STACK_LOG_DEFAULT_LEVEL`.
- Error level: only where the stack returns `-EIO` or `-ENODEV`, once, with the cause.
  Warning: a recovered fault. Info: start, stop, target found. Debug: every state change, every
  error return with its cause, frames where they are built and parsed.
- Nothing is logged in an interrupt, and nothing between receiving a frame and sending its
  answer on the listen side; a frame is dumped after its answer is out.
- The frame tap gives an application every frame sent and received, for tracing without logs.
- `CONFIG_NFC_STACK_SHELL` adds bring-up commands: radios and their capabilities, start, stop,
  one poll, read a tag.

## 10. Power

One rule for every radio: a radio is powered only while the stack state needs it, and the stack
state alone decides.

| Stack state | Reference held | ST25R3916 | PN7160 | NFCT |
|---|---|---|---|---|
| `STOPPED` | no | Power-down | VEN low | disabled, crystal released |
| `DISCOVERING`, between polls | no | Power-down, or Wake-up mode with low-power card detection | Standby, or the controller's low-power card detection | not applicable |
| `DISCOVERING`, during a poll | yes | Ready, field on | discovery running | not applicable |
| `CANDIDATES`, `ACTIVE` | yes | Ready, field on | Standby off | not applicable |
| `LISTENING` | yes | listen with the external field detector | listen, Standby allowed | sense; crystal on field only |
| `CE_ACTIVE` | yes | Ready | active | active, crystal on |

- The reference is Zephyr device runtime PM (`pm_device_runtime_get()` and `_put()`), taken and
  dropped by one helper in the core that both backends and the card-emulation engine call; a
  chip layer implements `SUSPEND` as its lowest-power mode and `RESUME` as ready to use.
- A device PM `SUSPEND` request while a reference is held returns `-EBUSY`, on every radio.
- `CONFIG_NFC_STACK_PM=n`, or a node without runtime PM: the stack works and never sleeps; each
  radio's idle mode in that case is stated in its driver header.
- A radio leaves a low-power mode only into a state in which its next discovery is as reliable
  as without sleep; a hardware test counts late and missing discoveries after each sleep mode,
  and a mode that fails it is not used by default.
- Wake sources: low-power card detection (poll), external field detect (listen), the chip's
  interrupt line. The measured current per radio and state, and the time from each mode to the
  first poll or the first answer, are published with the bench results.

## 11. Fault recovery

A chip fault (bus error, no answer, an interrupt line that stays active, an oscillator that does
not start, a controller that resets itself) puts the stack in `FAULT` with a fault record.
`nfcs_stop()` then resets the chip (the radio's `chip_reset`, or VEN on a controller) and
`nfcs_start()` brings it up again. The stack does not restart itself: the application decides,
and a sample shows the three-line recovery loop.

## 12. Testing

| Level | Proves | Where | Runs on |
|---|---|---|---|
| unit | a codec or tag layer against the documents | `tests/ndef*`, `tests/tag/*` | QEMU |
| core | states, errors, stop, events on a fake backend | `tests/core`, `tests/ce` | QEMU |
| conformance | one contract, one test body, run once per implementation: radio providers (`tests/rf/conformance`) and backends (`tests/backend/conformance`) | QEMU |
| chip | a chip layer against its emulated chip | `tests/drivers/*` | QEMU |
| integration | a whole path on emulated chips and modelled cards | `tests/integration/*` | QEMU |
| robustness | every parser of received bytes against mutated input, fixed seed | beside the parser's unit suite | QEMU |
| hardware | the three radios against each other, hands-free | `tests/hw/three_radios` | the development kit |

A change adds the smallest set of tests that fails without it, in the existing suite of its
area. A configuration variant (device PM, a slow tick) runs only the cases that depend on it,
never a whole suite again. `doc/testing.md` says where a test for a given change goes.

## 13. Versioning

Semantic versioning from 1.0.0, in `types.h` (`NFCS_VERSION_*`). The public API is the set of
symbols in `include/nfc_stack/`; a snapshot of it is checked in, and the gate fails when the
headers and the snapshot differ without a `CHANGELOG.md` entry. A symbol is deprecated for one
minor release before it is removed.

## 14. Where the code differs today

Checked against the tree when this document was written. Each line is a place the sections above
describe a state the code has not reached; none of them changes a rule.

- Log modules are named `nfc_stack_<component>` (for example `nfc_stack_nci`,
  `nfc_stack_rf_st25r3916`) for the stack and `<chip>` (`st25r3916`, `pn7160`, `nfct`) for the chip
  layers, not `nfcs_<layer>_<component>`; section 9 gives no name for that reason.
- There is no `CONFIG_NFC_STACK_SHELL` and no shell command of the stack (sections 4, 8, 9).
- There are two samples (`samples/tag_scan`, `samples/ndef_rw`), not six (section 8). Both show
  the recovery loop (section 11); neither runs the pump in a thread of its own (section 5).
- There is no `NFC_STACK_TAG_T3T` symbol: the stack has no Type 3 tag layer. Type 3 targets are
  activated and exchanged with, and `nfcs_rw_t3t_poll()` sends SENSF_REQ (section 8).
- The frame and raw card-emulation kinds have no Kconfig symbol of their own; the kinds with one
  are Type 2 (`NFC_STACK_CE_T2T`), Type 4 (`NFC_STACK_CE_T4T`) and APDU (`NFC_STACK_CE_APDU`)
  (section 8).
- Nothing records a measured current per radio and state (section 10).
- A kind or a technology has no single place where it plugs in: `doc/skills/add-ce-kind` and
  `doc/skills/add-nfc-technology` list what a contributor must touch today.

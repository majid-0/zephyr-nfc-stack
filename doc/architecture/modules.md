<!--
Copyright (c) 2026 zephyr-nfc-stack contributors
SPDX-License-Identifier: Apache-2.0
Sources: none
-->

# Modules

What each directory is for, what it offers, and what it may depend on.

## Layering rules

The rules are enforced by `scripts/check_gates.sh`, which greps `#include` lines. The build also
gives each layer its own include path, so a wrong include does not even compile
(`subsys/nfc_stack/CMakeLists.txt:10-19`, used at `subsys/nfc_stack/CMakeLists.txt:72-95`).

| Rule | Where it is checked |
|---|---|
| A chip layer includes no other chip's header. | `scripts/check_gates.sh:208-219` |
| A chip layer includes nothing of the stack above it (`stack.h`, `rw.h`, `xfer.h`, `rf.h`, `ce.h`, `rf_provider.h`, `backend.h`, `stack_priv.h`). | `scripts/check_gates.sh:221-223` |
| Core, tag layers, card emulation and the NDEF codec include no chip header. | `scripts/check_gates.sh:225-229` |
| Nothing under `subsys/nfc_stack/` includes a chip header. One exact exemption: `rf/rf_<chip>.c` may include `<nfc_stack/drivers/<chip>.h>` of its own chip. | `scripts/check_gates.sh:231-263` |
| The ST25R3916 NFC-B/F/V reader calls are used only by its radio provider. | `scripts/check_gates.sh:265-276` |
| The NCI core names no chip, not even in a comment. | `scripts/check_gates.sh:278-284` |
| `rf.h` and the chip headers do not include `stack.h`. Shared types live in `types.h`. | `scripts/check_gates.sh:286-291` |
| The core reaches card emulation only through `ce/ce_engine.h`. One exemption: `core/rw.c` may include the three tag headers. | `scripts/check_gates.sh:293-322` |
| `compat.h` is internal. | `scripts/check_gates.sh:324-335` |
| Tag layers and card emulation do not include a backend's own files. | `scripts/check_gates.sh:337-339` |
| The NDEF codec includes no stack, tag or backend header. | `scripts/check_gates.sh:341-343` |
| A public header includes no private header. | `scripts/check_gates.sh:345-350` |
| No heap call anywhere (`malloc`, `k_malloc`, `k_heap_alloc`, ...). | `scripts/check_gates.sh:352-360` |
| No card-family name in the stack, its public headers or its tests. | `scripts/check_gates.sh:438-455` |
| Every `bool` or `tristate` option with a prompt has a scenario that builds with it off. A short list is exempt (the module switch, options that follow the devicetree, the emulators). | `scripts/check_gates.sh:457-506` |
| The public API equals the snapshot `doc/api-symbols.txt`. | `scripts/check_gates.sh:508-517` |

The rules are include-based. They do not stop a file from *calling* something it got through an
allowed header. One case of that is recorded in [findings.md](findings.md): `core/listen_be.c`
lives in the core directory but is card-emulation code and logs as the card-emulation module
(`subsys/nfc_stack/core/listen_be.c:50`).

Why these rules: a new chip must be added by writing one chip layer and, at most, one provider or
one definition line, without touching the core. And card families (which need licences or ciphers)
must stay in the application.

## Public headers: `include/nfc_stack/`

| Header | Content |
|---|---|
| `types.h` | Technologies, protocols, version numbers, the names of devicetree-defined objects. |
| `errors.h` | The error table and the fault record (`struct nfcs_fault`). |
| `stack.h` | The stack object, start, stop, process, events, candidates, target accessors, frame tap. |
| `xfer.h` | `struct nfcs_xfer`: one command and its answer. |
| `rw.h` | Exchange with the active target, release, presence, NDEF read and write. |
| `ce.h` | Card-emulation profiles, handlers, caller ATS, latency record. |
| `rf.h` | The frame-level radio. For code that wants frames, not targets. |
| `ndef.h`, `ndef_wkt.h` | NDEF record codec; Text and URI payloads. |
| `drivers/st25r3916.h`, `drivers/nfct.h`, `drivers/pn7160.h`, `drivers/skelfe.h` | What only that chip offers. |
| `test/card_model.h` | Card models for tests on emulated chips. Never in a product image. |
| `compat.h` | Internal helper shared by chip layers and the stack. Not API. |

## `subsys/nfc_stack/core/` (L3)

Purpose: one stack instance. It owns the state machine, the pump rule, the stop protocol, events
and the fault record. It holds no protocol code.

| File | Role |
|---|---|
| `stack.c` | `nfcs_start`, `nfcs_stop`, `nfcs_process`, `nfcs_select`, `nfcs_targets`, the bracket, faults. |
| `state.c` | The state table and its one setter (`subsys/nfc_stack/core/state.c:58-83`). |
| `rw.c` | The reader/writer calls; dispatches NDEF calls to a tag layer. |
| `listen_be.c` | Card emulation on a backend that listens (the NCI backend). |
| `power.c`, `power.h` | Runtime-PM helper used by the providers and the NCI backend. |
| `xfer_check.c` | Argument check of one exchange. |
| `stack_priv.h` | What the core's files share. |

Key structure: `struct nfcs_stack` (`include/nfc_stack/stack.h:489-514`). Members and what
guards each:

| Member | Guard |
|---|---|
| `backend`, `rf`, `idle` | Constant after the define macro. |
| `flags` | Atomic bits STARTED, STOPPING, RF_CLAIMED, MANUAL, ON_RADIO (`subsys/nfc_stack/core/stack_priv.h:73-92`). |
| `in_backend` | Atomic counter: the bracket. |
| `state` | Written only by `nfcs_state_set()` under one spinlock (`subsys/nfc_stack/core/state.c:85-131`). Read without a lock. |
| `pump` | Plain write in `nfcs_start()` (`subsys/nfc_stack/core/stack.c:384`). |
| `fault` | A second spinlock (`subsys/nfc_stack/core/stack.c:55-80`). |
| `target`, `nfca`, `nfcb`, `iso_dep`, `vendor`, `cand_count`, `ce` | Pump only, no lock. |

The stack object is defined by `NFCS_STACK_DT_DEFINE(name, node)` or `NFCS_STACK_DEFINE(name,
backend)` (`include/nfc_stack/stack.h:523-595`). The devicetree form names no chip. It declares
*weak* references to a backend object and to a radio object named after the node's dependency
ordinal. Whichever exists is linked; the other is NULL. The backend objects are defined in
`subsys/nfc_stack/backend/digital_dt.c:27-35` (ST25R3916 nodes) and
`subsys/nfc_stack/backend/nci_dt.c:26-30` (PN7160 and the skeleton controller). The radio objects
are defined at the end of each provider. Why weak symbols: the application needs one macro for
every radio, and the choice is made at link time with no registry and no RAM.

## `subsys/nfc_stack/backend/` (L2)

`backend.h` is the contract between the core and a chip backend: sixteen operations
(`subsys/nfc_stack/backend/backend.h:112-239`) and five event kinds
(`subsys/nfc_stack/backend/backend.h:50-64`). Rule: one thread inside a backend at a time; only
`abort()` may come from elsewhere (`subsys/nfc_stack/backend/backend.h:16-18`).

`backend/digital/` is the *digital backend*: the host runs the NFC Forum Digital Protocol and
Activity procedures over a radio of `rf.h`.

| File | Role |
|---|---|
| `digital_backend.c/.h` | The backend operations, the poll loop, the sleep list. |
| `activity_nfca.c`, `activity_nfcb.c`, `activity_nfcf.c`, `activity_nfcv.c` | Detection, collision resolution and activation per technology. |
| `digital_nfca.c`, `digital_nfcb.c`, `digital_nfcf.c` | Frame building and parsing per technology. |
| `digital_t2t.c` | One Type 2 command and its answer (ACK/NACK, CRC). |
| `digital_isodep.c/.h` | ISO-DEP poll side: RATS, blocks, chaining, WTX, DESELECT. |
| `activity_wait.h` | A sleep that an abort on the radio ends. |
| `digital_trace.c` | Optional field on/off log lines. |

It may include `backend/` and `rf/` only (`subsys/nfc_stack/CMakeLists.txt:82-91`). It includes no
chip header: it works on any radio whose capabilities are enough.

## `subsys/nfc_stack/nci/` (L2)

| File | Role |
|---|---|
| `nci.c`, `nci.h` | The *NCI core*: packets, segmentation, the response/notification ring, credits, reset and init. Chip-neutral. |
| `nci_backend.c/.h` | The *NCI backend*: the backend operations on top of the NCI core. |
| `nci_trace.c/.h` | Optional readable trace of control packets. |
| `nci_emul*.c/.h` | A generic NCI controller for tests. Not in a product image. |

A controller chip plugs in by implementing `struct nfcs_nci_chip_api`
(`subsys/nfc_stack/nci/nci.h:496-661`) and filling `struct nfcs_nci_chip_desc`
(`subsys/nfc_stack/nci/nci.h:411`) with its timeouts and quirks.

## `subsys/nfc_stack/rf/` (L1)

| File | Role |
|---|---|
| `rf.c` | The dispatch layer: owner, state, argument and capability checks, abort flag. |
| `rf_provider.h` | What a provider supplies: a capability table and an operation table. |
| `rf_st25r3916.c` | Provider for the ST25R3916 and ST25R3916B. |
| `rf_nfct.c` | Provider for the NFCT. |
| `rf_skelfe.c` | Provider for the skeleton front end of the porting guide. |

Key structures: `struct nfcs_rf_caps` (`subsys/nfc_stack/rf/rf_provider.h:153-175`),
`struct nfcs_rf_api` (`subsys/nfc_stack/rf/rf_provider.h:187-255`), `struct nfcs_rf_state`
(`subsys/nfc_stack/rf/rf_provider.h:262-280`).

## `subsys/nfc_stack/ce/` (L4)

| File | Role |
|---|---|
| `ce_engine.c/.h` | The listen session loop over a radio of `rf.h`. |
| `ce_t2t.c/.h` | Type 2 tag answered from a memory image. |
| `ce_t4t.c/.h` | Type 4 tag: the NDEF application's APDUs. |
| `ce_isodep.c/.h` | ISO-DEP listen side: ATS, blocks, chaining, DESELECT. |

`ce_engine.c`, `ce_t2t.c` and `ce_isodep.c` are built only when a radio of `rf.h` is built;
`ce_t4t.c` is also used on a controller (`subsys/nfc_stack/CMakeLists.txt:38-44`).

## `subsys/nfc_stack/tag/` and `ndef/` (L4)

`tag/t2t.c`, `t4t.c`, `t5t.c`: NDEF detection, read and write per tag type. A tag layer keeps no
state between calls and talks to the tag through one function pointer
(`include/nfc_stack/xfer.h:154`), so it can be tested without a stack.

`ndef/ndef.c`: record walk, validation, append. `ndef/wkt.c`: Text and URI payloads. The codec
works on byte buffers and knows nothing of tags.

## `subsys/nfc_stack/shell/` and `test/`

`shell/nfc_shell.c`: bring-up commands `nfc radios`, `start`, `stop`, `poll`, `read`. It defines
its own stack objects on every polling node, so an application that defines a stack on the same
node does not link (`subsys/nfc_stack/shell/nfc_shell.c:12-15`).

`test/card_model.c`: card models for the emulated chips; needs `CONFIG_EMUL`
(`subsys/nfc_stack/test/Kconfig:6-14`).

## `drivers/nfc/` (L0)

| Directory | Chip | Production files |
|---|---|---|
| `st25r3916/` | ST25R3916, ST25R3916B | `st25r3916.c`, `_bus.c`, `_irq.c`, `_power.c`, `_rf.c` (NFC-A reader), `_poll.c` (B/F/V reader), `_listen.c`, `_wake_up.c` |
| `nfct/` | nRF54 NFCT | `nfct.c`, `nfct_hw_soc.c` (register and clock access) |
| `pn7160/` | PN7160, PN7161 | `pn7160.c`, `pn7160_bus_i2c.c`, `pn7160_bus_spi.c`, `pn7160_vendor.c`, `pn7160_tagcmd.c` |
| `skelfe/`, `skelnci/` | Skeleton front end and skeleton controller | Templates for the porting guide (`doc/porting.md`). |

Files named `*_emul*` and `nfct_model.c` are test doubles; see [testing.md](testing.md).

Log modules are named `nfcs_<layer>_<component>`, for example `nfcs_l3_core`
(`subsys/nfc_stack/core/stack.c:49`), `nfcs_l2_nci` (`subsys/nfc_stack/nci/nci.c:52`),
`nfcs_l0_st25r3916` (`drivers/nfc/st25r3916/st25r3916.c:41`). Each has its own level symbol whose
default is `CONFIG_NFC_STACK_LOG_DEFAULT_LEVEL` (`log_level.kconfig:5-8`).

## `dts/bindings/nfc/`

One binding per chip and bus. The properties are listed in
[power-and-config.md](power-and-config.md).

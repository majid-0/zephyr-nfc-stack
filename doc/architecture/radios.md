<!--
Copyright (c) 2026 zephyr-nfc-stack contributors
SPDX-License-Identifier: Apache-2.0
Sources: none
-->

# Radios

The frame-level radio interface, the three chips behind it, and how their differences are hidden.

## Two abstractions, not one

A register-level front end and an NCI controller are too different for one interface:

- A front end moves frames. It can send a 7-bit short frame or a 4-bit ACK. It knows nothing of
  targets.
- A controller reports targets and moves payloads. It never shows the host an anticollision
  frame.

So the stack has two seams. The **backend interface** (`subsys/nfc_stack/backend/backend.h`)
speaks of targets and is what the core uses for polling. The **radio interface**
(`include/nfc_stack/rf.h`) speaks of frames. The digital backend turns a radio into a backend.
The NCI backend needs no radio.

## The radio interface (`rf.h`)

### Capabilities, asked in advance

A provider publishes a constant table (`subsys/nfc_stack/rf/rf_provider.h:153-175`). Callers ask:

- `nfcs_rf_tiers(rf, role, tech)`: RF (any frame, short frames, CRC per frame), FRAME (whole
  bytes) or ISO_DEP (`include/nfc_stack/rf.h:166-176`).
- `nfcs_rf_has(rf, feature)`: DIRECT_CLAIM, COLLISION_POS, POLL_CALLER_PARITY,
  LISTEN_CALLER_PARITY, LISTEN_AUTO_SDD, LISTEN_EXACT_A, FIELD_INFO, LPCD, LISTEN_AUTO_SLEEP
  (`include/nfc_stack/rf.h:181-223`).
- `nfcs_rf_limit(rf, limit, tech)`: MAX_FRAME, NFCID1_MAX, REPLY_US, TRANSPORT_MS, FWT_FC_MAX, bit
  rates (`include/nfc_stack/rf.h:226-289`).

A call the radio cannot carry returns `-ENOTSUP` *before anything reaches the chip*
(`include/nfc_stack/rf.h:21-26`). This is how differences are hidden: upper layers either ask
first and choose a path, or get a clean refusal. The card-emulation engine, for example, refuses a
Type 2 profile on a radio without the RF tier, because a Type 2 tag must send a 4-bit ACK
(`subsys/nfc_stack/ce/ce_engine.c:167-184`).

### The dispatch layer (`rf.c`)

`rf.c` sits between callers and providers. It checks everything a table can answer: NULL
pointers, owner thread, state, frame flags and lengths, tier, feature, limit, pending abort. A
provider is called only with arguments that passed, from the owner thread, with no abort pending
(`subsys/nfc_stack/rf/rf_provider.h:17-44`). The exceptions are `release` and `listen_stop`,
which may come from another thread and with an abort pending. The provider judges only what needs the chip: an
identity it cannot present, a short-frame value, a bit-rate pair, the reply time.

Why: three providers would otherwise each re-implement the same forty checks, and each would do it
slightly differently. A conformance test suite then runs one body against every provider
([testing.md](testing.md)).

State kept by `rf.c`, per radio: one atomic word with the bits CLAIMED, MODE, FIELD, LISTENING,
LISTEN_PARITY, DATA_PENDING, ABORT, SESSION_OPEN, IN_CALL, ATTACHED
(`subsys/nfc_stack/rf/rf.c:58-87`), plus the owner thread, role, technology and bit rates.

```
 released --claim--> claimed --set_mode--> mode set --field(on)--> field on    (poll)
                                               \--listen_start--> listening --DATA--> data pending
                                                                      ^--- send / skip ---/
 any --release--> released
```

### Claim: one owner at a time

- `nfcs_rf_claim()` gives a thread exclusive use. It needs the DIRECT_CLAIM feature.
- A stack that polls *attaches* instead (`subsys/nfc_stack/rf/rf.c:554-580`). While attached, a
  direct claim from any thread gets `-EBUSY`. The backend then claims and releases per poll.
- There is no queue and no sharing. Conflict is always `-EBUSY`.
- A thread that is not the owner may call `release` or `listen_stop` while no call is in
  progress; it takes the claim in one atomic step (`subsys/nfc_stack/rf/rf.c:340-357`). That is
  how `nfcs_stop()` ends a listen session whose owner is idle.

Power is tied to the claim: the provider takes a runtime-PM reference in `claim` and gives it back
in `release` (`subsys/nfc_stack/rf/rf_st25r3916.c:380-445`,
`subsys/nfc_stack/rf/rf_nfct.c:108-149`). So "is the chip awake?" has the same answer as "does
somebody own it?".

### Abort

`nfcs_rf_abort()` is safe from any thread or interrupt, touches no bus, and is sticky: an abort
sent just before the call it is meant for is not lost (`include/nfc_stack/rf.h:90-99`). `claim`,
`release` and `reset` clear it.

### Reply time in listen

Software cannot place an answer on the NFC-A bit grid, so the radio does. What software must do
is *start the send in time*. The caller learns the limit from `NFCS_RF_LIMIT_REPLY_US`
(`include/nfc_stack/rf.h:236-252`). A late `nfcs_rf_listen_send()` returns `-ETIMEDOUT`, sends
nothing, and the session goes on (`include/nfc_stack/rf.h:1192-1194`).

## ST25R3916 and ST25R3916B

Two layers: the chip driver in `drivers/nfc/st25r3916/` and the provider
`subsys/nfc_stack/rf/rf_st25r3916.c`.

### Bus

SPI, 8-bit, MSB first, CPHA 1, CPOL 0 (`drivers/nfc/st25r3916/st25r3916.c:43-49`). The build
refuses more than 10 MHz (`drivers/nfc/st25r3916/st25r3916.c:211-215`). The datasheets give the
read timing above 5 MHz only for an I/O supply of 3.0 V or more
(`drivers/nfc/st25r3916/st25r3916_reg.h:55-58`); the code cannot check the supply, so the binding
text carries the condition. Any SPI error becomes `-EIO`. The bus layer has no lock; it relies on
the one-thread rule (`drivers/nfc/st25r3916/st25r3916_bus.h:13`).

### Interrupts

Described in [run-context.md](run-context.md). Two details matter here:

- **Reading clears.** One burst reads the four status registers and clears them in the chip. The
  driver ORs the result into `irq_collected`, owned by the thread
  (`drivers/nfc/st25r3916/st25r3916_irq.c:111-116`).
- **A pin that stays high with nothing to read.** The wait re-reads up to 8 times back to back,
  then backs off: it waits 100 us, doubling to 1000 us, between reads, and returns to 100 us when
  a read finds bits (`drivers/nfc/st25r3916/st25r3916_irq.c:301-342`,
  `drivers/nfc/st25r3916/st25r3916_irq.h:219-235`). It warns once per episode. A pin that stays
  high while every read finds nothing for 1000 ms is a stuck line: the wait logs an error and
  returns `-EIO`. Otherwise it ends with `-EAGAIN` at the caller's deadline.

### Power and bring-up

| PM action | What the driver does |
|---|---|
| TURN_ON | Check the chip identity, Set Default, mask and clear interrupts, write the two I/O configuration registers from devicetree (`drivers/nfc/st25r3916/st25r3916_power.c:60-141`). Ends in power-down. |
| RESUME | Start the oscillator (wait up to 100 ms), adjust regulators (10 ms), on the 3916B also RC calibration (10 ms) (`drivers/nfc/st25r3916/st25r3916_power.c:274-337`). |
| SUSPEND | Mask all, clear, operation control 0. Refused with `-EBUSY` while in use (`drivers/nfc/st25r3916/st25r3916_power.c:344-392`). |

All waits are on the interrupt semaphore. There is no `k_sleep` or busy-wait in the driver.

The supply mode and the I/O drive strength come from devicetree. The receiver configuration, the
transmitter driver and the field detector thresholds can be declared there too; at power-on each
declared register is read, written only if it differs, and logged. A register the node does not
declare is left at its reset value.

ST25R3916 versus ST25R3916B: the identity code, one test-register write (3916 only), RC
calibration (3916B only), which interrupt bits are valid, and how wake-up references behave.

### Poll side

- **Field on** writes one register. There is no check for another reader's field first
  (`drivers/nfc/st25r3916/st25r3916_rf.c:222-231`). `rf.h` describes that check as the radio's
  job; this provider does not do it (`subsys/nfc_stack/rf/rf_st25r3916.c:90-92`).
- **NFC-A frames.** REQA and WUPA are direct commands. Anticollision uses the chip's
  anticollision frame mode and reads the collision position from a register. Each frame programs
  the no-response timer and the mask-receive timer first
  (`drivers/nfc/st25r3916/st25r3916_rf.c:461-487`).
- **Two bench-tuned numbers.** 512 fc is added to every no-response time, because without it no
  REQA was answered (`drivers/nfc/st25r3916/st25r3916_rf.c:87-94`). The mask-receive time is
  768 fc (`subsys/nfc_stack/rf/rf_st25r3916.c:179-198`).
- **NFC-B, -F, -V** live in `st25r3916_poll.c`. B uses the chip's framing and CRC. F computes
  its CRC in software. V is coded and decoded in software in the chip's stream mode. The header
  says V has not run on a real chip.
- **Errors.** Interrupt bits map to `-EBADMSG` with a damage kind (framing, collision, CRC,
  parity) (`drivers/nfc/st25r3916/st25r3916_rf.c:910-971`); the no-response timer to
  `-ETIMEDOUT` (`drivers/nfc/st25r3916/st25r3916_rf.c:769-772`); FIFO overflow to `-EMSGSIZE`
  (`drivers/nfc/st25r3916/st25r3916_rf.c:1003-1006`).

### Listen side: automaton, then host mode

The chip has a built-in NFC-A responder, the *automaton*. The driver loads the card's identity
(NFCID1, SENS_RES, SEL_RES) into the chip's passive-target memory
(`drivers/nfc/st25r3916/st25r3916_listen.c:373-424`) and the chip answers SENS_REQ, ALL_REQ,
anticollision and SELECT with no host involvement. The host sees one interrupt when the card has
been selected.

```
              listen_start_a: identity loaded, automaton ON, "go to sense"
                        |
   +------------------> v
   |      [ chip handles anticollision by itself ]
   |                    |  interrupt: selected (WU_A)
   |                    v
   |      host_mode(): automaton OFF, every frame through the FIFO
   |                    |
   |        frame in -> DATA event -> host answers (or skips)
   |                    |
   |   HLTA seen by host, or host chooses idle/sleep, or field lost
   |                    v
   +---- automaton ON again, "go to sense" or "go to sleep"
```

Why switch the automaton off after selection (`drivers/nfc/st25r3916/st25r3916_listen.c:30-43`):
with it left on, a 4-bit ACK from the host arrived at the reader as a damaged frame. The datasheet
says the bit that disables the automatic responses makes the chip operate fully through the FIFO,
and that in the selected state the host handles all commands. The comment marks the conclusion
that this bit was the cause as inferred from the bench, not proven.

Other listen facts:

- The transmitter enable bit is **not** set in listen. With it set, another reader found nothing
  (`drivers/nfc/st25r3916/st25r3916_listen.c:59-71`).
- Every listen start ends with "go to sense". Without it, a start after a reader's HLTA stayed
  silent because the automaton was still in its sleep state
  (`drivers/nfc/st25r3916/st25r3916_listen.c:418`).
- **Reply guards** (`drivers/nfc/st25r3916/st25r3916_listen.c:489-563`). Before sending, the
  driver refuses the answer with `-ETIMEDOUT` if the field has gone, if a newer frame has already
  arrived, or if more than the reply time has passed since the interrupt pin rose for the frame.
  The time is checked twice: before the FIFO is touched and again just before the transmit
  command. A refused answer is not sent late; the receiver is re-armed.
- The field detector is automatic; field-on and field-off arrive as interrupts and become FIELD
  events.
- NFC-F listen exists behind `CONFIG_NFC_STACK_ST25R3916_LISTEN_F` (off by default). It works
  on the emulated chip; on the bench the first attempt failed and the shell bench of 2026-11-30,
  a PN7160 as reader, passed (`doc/status.md`, "Shell bench").

### Wake-up (LPCD)

`st25r3916_wake_up_wait()` puts the chip in wake-up mode: every 100 ms it measures antenna
amplitude and phase against an auto-averaged reference and raises an interrupt on a difference of
2 units (`drivers/nfc/st25r3916/st25r3916_wake_up.c:35-54`). The period and threshold are fixed;
the header marks the threshold as chosen, not taken from a document. On return the driver runs a
full resume. The 3916B re-measures its reference on every entry, so a card already on the antenna
when the mode is entered is not seen.

## nRF54 NFCT

The NFCT is a listen-only NFC-A peripheral inside the SoC. Driver: `drivers/nfc/nfct/nfct.c`.
Provider: `subsys/nfc_stack/rf/rf_nfct.c`.

### Hardware seam

The driver never touches a register directly. It calls `nfct_hw_read()` and `nfct_hw_write()`
with register offsets, three clock calls and one query for the activation delay
(`drivers/nfc/nfct/nfct_hw.h:236-294`). Exactly one
implementation is linked: `nfct_hw_soc.c` on the SoC, or `nfct_model.c` in tests. Why: the driver
can then run in QEMU against a model of the peripheral, with no Nordic HAL.

### States

```
 CLOSED --open--> OPEN (peripheral disabled)
   --listen_start--> SENSE              waiting for a field
   --field detected--> ACTIVATED/IDLE   hardware activates by a shortcut, no thread in between
   --hardware anticollision--> SELECTED interrupt arms the receiver
   --frame--> FRAME PENDING             host must send, skip, or go idle/sleep
   --send--> SELECTED
   --SLP_REQ or host choice--> IDLE or SLEEP
   any --field lost--> SENSE            (hardware shortcut)
   any --stop/close--> disabled
```

Events to the caller: FIELD_ON, FIELD_OFF, SELECTED, FRAME, SLEEP, DESELECTED
(`include/nfc_stack/drivers/nfct.h:141-160`). The driver itself recognises one command: SLP_REQ
(`drivers/nfc/nfct/nfct.c:1296-1300`). An ISO-DEP DESELECT is just a frame to it.

### Quirks the driver works around

| Quirk | What the driver does |
|---|---|
| Activating with no field leaves the peripheral in a ramp-up state no task can leave. | Never activate without a field: wait in sense mode, let a hardware shortcut activate on field detect, bound the disable poll to 1 ms (`drivers/nfc/nfct/nfct.c:92-114`, `drivers/nfc/nfct/nfct.c:226-232`). |
| No shortcut from SELECTED to "enable receive". | The interrupt handler arms the receiver (`drivers/nfc/nfct/nfct.c:528-537`). |
| With the frame-delay window at maximum, no timeout came after SLP_REQ and readers did not take the answers. | Keep the window at its reset value until SELECTED (`drivers/nfc/nfct/nfct.c:135-151`). |
| `MAXLEN` may change once a transmission starts. | Restore it in the interrupt at STARTED (`drivers/nfc/nfct/nfct.c:506`). |
| A reader whose field is already on at listen start is not reported. | Documented: it is seen after it cycles its field (`include/nfc_stack/drivers/nfct.h:286-289`). |
| A reader found the tag only with automatic collision resolution left on while selected. | `CONFIG_NFC_STACK_NFCT_AUTOCOLRES_ALWAYS_ON`, default y. The other setting did not work on the bench (`drivers/nfc/nfct/Kconfig:57-79`). |

### Crystal

By default the high-frequency crystal is requested at listen start and held until the listener
stops, so an activation never waits for the crystal to start
(`drivers/nfc/nfct/Kconfig:87-104`). `CONFIG_NFC_STACK_NFCT_CLOCK_PER_FIELD` requests it per
field instead; that saves power with no field but risks an activation without a field when the
field goes during start-up.

### Timing

Frame-delay mode is "window grid": minimum 1152 fc, maximum 0xFFFFF fc while selected
(`drivers/nfc/nfct/nfct.c:204`, `drivers/nfc/nfct/nfct.c:454`). The peripheral puts the answer on
the bit grid. A host that starts the send after the window has closed gets `-ETIMEDOUT`.

### Capabilities

Listen NFC-A at 106 kbit/s, RF tier, NFCID1 up to 10 bytes, frames up to 255 bytes, caller-supplied
parity, automatic sleep on SLP_REQ (`subsys/nfc_stack/rf/rf_nfct.c:320-328`). No poll. Both
devicetree compatibles share the same code.

## PN7160

The PN7160 is an NCI 2.0 controller. Three pieces drive it.

```
 NCI backend   subsys/nfc_stack/nci/nci_backend.c   targets, events, listen setup
 NCI core      subsys/nfc_stack/nci/nci.c           packets, ring, credits, reset/init
 chip part     drivers/nfc/pn7160/                  bus, pins, vendor configuration
```

### Chip part

It implements the nine operations of `struct nfcs_nci_chip_api`: `ready`, `pending` (the IRQ pin
level), `write`, `read`, `hard_reset`, `vendor_init`, `ntf_hook`, `session_state`, `session_end`
(`drivers/nfc/pn7160/pn7160.c:133-159`).

- **I2C**: a write is the raw packet; a read is the 3-byte header, then the payload
  (`drivers/nfc/pn7160/pn7160_bus_i2c.c:45-81`). Every write failure is reported as "refused, try
  again", because the I2C API cannot tell a NACK from a bus fault.
- **SPI**: a direction byte, then the packet; the read holds chip-select across header and payload
  (`drivers/nfc/pn7160/pn7160_bus_spi.c:48-134`). The SPI transport has run only against the
  emulated chip (`drivers/nfc/pn7160/pn7160_bus_spi.c:15`).
- **Reset**: DWL_REQ low (or the chip enters download mode), VEN low for 10 us, VEN high; the
  core then waits 2.5 ms (`drivers/nfc/pn7160/pn7160.c:199-242`).
- **Suspend** drives VEN low: hard power-down, all state lost
  (`drivers/nfc/pn7160/pn7160.c:316-364`).

### Vendor initialisation: read, compare, write only what differs

The PN7160 keeps its configuration in EEPROM. Writing on every boot would wear it, and a setting
left to whatever the EEPROM holds makes behaviour depend on the chip's history. So after
CORE_INIT the chip part (`drivers/nfc/pn7160/pn7160_vendor.c:1096-1240`):

1. activates the proprietary extensions;
2. reads every declared parameter in one CORE_GET_CONFIG;
3. compares with what devicetree and Kconfig declare (clock, TXLDO, standby timeout, tag
   detector, poll profile, guard time, RF blocks);
4. writes only the ones that differ, logging each write as a warning;
5. if anything was written, asks the core to reset and initialise again, and on the second pass
   treats any remaining difference as `-EIO`.

Clock parameters are compared but written only with
`CONFIG_NFC_STACK_PN7160_WRITE_CLOCK_CFG`, because a wrong clock setting can stop the chip from
working.

### Standby

Covered in [power-and-config.md](power-and-config.md). In short: the chip enters Standby by
itself after a timeout; the driver switches the mode per session state, and
`nxp,standby-disable` keeps it out of Standby for good.

### NCI core

- **One owner thread, no reader thread.** The owner reads packets inside its own waits; the
  interrupt only gives a semaphore (`subsys/nfc_stack/nci/nci.c:722-761`,
  `drivers/nfc/pn7160/pn7160.c:188-197`).
- **A ring of whole messages.** Notifications and data are reassembled from segments and stored
  until asked for (`subsys/nfc_stack/nci/nci.c:13-34`). When the ring is full the core stops
  reading; the controller keeps its packet and its request line, so nothing is lost
  (`subsys/nfc_stack/nci/nci.h:70-73`).
- **Owed responses.** If a command's wait is cut short, the response is still owed; the next
  command first waits for it, because NCI allows no new command before the response
  (`subsys/nfc_stack/nci/nci.h:51-56`).
- **Credits.** Data is sent only with a credit; a credit that does not come within the chip's
  timeout is `-EIO`, because the credit is the controller's own acknowledgement, not a card's
  answer (`subsys/nfc_stack/nci/nci.h:124-127`).
- **Self-reset.** A CORE_RESET_NTF outside initialisation marks the controller as reset. Commands
  and data then return `-EIO` until `nfcs_nci_init()` runs again
  (`subsys/nfc_stack/nci/nci.c:439-450`).
- **Init** accepts NCI 2.x only; another major version is `-ENOTSUP`,
  except an NCI 1.x controller, which sends no CORE_RESET_NTF and fails with `-EIO`
  (`subsys/nfc_stack/nci/nci.c:1183-1198`).

The core does not judge the Status octet of ordinary responses and has no RF state machine; both
belong to the NCI backend.

### NCI backend

It keeps its own state (`subsys/nfc_stack/nci/nci_backend.h:353-362`), mapped onto the NCI RF
states:

| Backend state | NCI RF state |
|---|---|
| IDLE | RFST_IDLE, or not set up |
| DISCOVERY | RFST_DISCOVERY |
| CANDIDATES, SLEPT | RFST_W4_HOST_SELECT |
| SELECTING | RFST_W4_HOST_SELECT (the select command is out) |
| ACTIVE | RFST_POLL_ACTIVE |
| LISTEN | RFST_DISCOVERY or LISTEN_SLEEP |
| LISTEN_ACTIVE | RFST_LISTEN_ACTIVE |

NCI status codes are translated to errno once, in one function
(`subsys/nfc_stack/nci/nci_backend.c:305-332`). Anything it does not know becomes `-EIO` with a
fault note. The flows are in [polling.md](polling.md) and [emulation.md](emulation.md).

Warm and cold start: a start after a clean stop skips the controller reset
(`subsys/nfc_stack/nci/nci_backend.c:579-606`), because a reset restarts the controller's clock
for no gain. A start after a fault does a hard reset with "keep configuration".

## Capability comparison

| | ST25R3916(B) | PN7160 | NFCT |
|---|---|---|---|
| Seen by the core as | digital backend + radio | NCI backend | radio |
| Poll A / B / F / V | yes / option / option / option | yes / yes / yes / yes | no |
| Targets per poll | up to 4 | up to 2 (chip limit) | - |
| Listen | NFC-A (F optional) | NFC-A or NFC-B, ISO-DEP only | NFC-A |
| Card kinds it can emulate | T2T, T4T, APDU, frame handler | T4T, APDU | T2T, T4T, APDU, frame handler, raw |
| Who runs anticollision in listen | chip automaton | controller | peripheral |
| Who runs ISO-DEP | host | controller | host |
| Field events in listen | yes | no | yes |
| Low-power card detection | wake-up mode | tag detector | - |
| NFCID1 in listen | up to 7 bytes | up to 10 | up to 10 |

The core hides this with three mechanisms: the backend interface (targets look the same), the
capability tables (a path that cannot work is refused at start), and `nfcs_start()` choosing
"listen on the backend" or "listen on the radio" by itself
(`subsys/nfc_stack/core/stack.c:233-252`).

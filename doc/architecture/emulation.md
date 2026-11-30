<!--
Copyright (c) 2026 zephyr-nfc-stack contributors
SPDX-License-Identifier: Apache-2.0
Sources: none
-->

# Card emulation

How the stack presents a card to a reader.

## What can be emulated

A *profile* describes the card. It is a constant object made by a macro in
`include/nfc_stack/ce.h`.

| Kind | Macro | What answers the reader |
|---|---|---|
| Type 2 tag | `NFCS_CE_T2T_DEFINE` (`include/nfc_stack/ce.h:896`) | The stack, from a memory image the application owns. |
| Type 4 tag | `NFCS_CE_T4T_DEFINE` (`include/nfc_stack/ce.h:945`) | The stack, from an NDEF message buffer. |
| APDU handler | `NFCS_CE_APDU_A_DEFINE`, `_A_ATS_DEFINE`, `_B_DEFINE` (`include/nfc_stack/ce.h:1034-1104`) | The stack runs ISO-DEP; the application answers each APDU. |
| Frame handler | `NFCS_CE_FRAME_A/B/F/V_DEFINE` | The application answers each frame. |
| Raw NFC-A | `NFCS_CE_RAW_A_DEFINE` (`include/nfc_stack/ce.h:995`) | As frame handler, and the application supplies the parity bits too. |

Which kind works where:

| Kind | ST25R3916 | NFCT | PN7160 |
|---|---|---|---|
| Type 2 tag | yes | yes | no |
| Type 4 tag | yes | yes | yes |
| APDU on NFC-A | yes | yes | yes |
| APDU on NFC-B | no | no | yes |
| Frame handler NFC-A | yes | yes | no |
| Raw NFC-A | no (no caller parity in listen) | yes | no |

A kind the radio cannot serve is refused by `nfcs_start()` with `-ENOTSUP`; nothing fails later
at run time. On a radio the checks are `check_profile()` and `radio_can()`
(`subsys/nfc_stack/ce/ce_engine.c:117-184`); on a controller they are in
`nfcs_listen_be_start()` (`subsys/nfc_stack/core/listen_be.c:56-128`).

Why the PN7160 emulates only ISO-DEP cards: to the host the chip offers listen only through the
ISO-DEP RF interface (`include/nfc_stack/drivers/pn7160.h:36-40`). A Type 2 tag or a frame handler
needs frames, which the controller never shows.

## Two engines

`nfcs_start()` picks the path (`subsys/nfc_stack/core/stack.c:233-252`):

- the stack has a radio, and no backend or a backend that cannot listen: **radio engine**
  (`subsys/nfc_stack/ce/ce_engine.c`);
- otherwise: **backend path** (`subsys/nfc_stack/core/listen_be.c`).

The flag `ON_RADIO` records the choice for the run. The two paths share the Type 4 APDU logic
(`ce_t4t.c`) and nothing else.

## Radio engine

### Start

`nfcs_listen_start()` (`subsys/nfc_stack/ce/ce_engine.c:224-292`):

1. Check the profile and the radio's capabilities.
2. For ISO-DEP kinds, prepare the ISO-DEP session (frame size, ATS values).
3. Claim the radio. Then check that no stop began before the claim: the claim cleared the abort
   flag, so a stop that came first would otherwise be lost
   (`subsys/nfc_stack/ce/ce_engine.c:261-265`).
4. Set listen mode at the lowest bit rate the radio offers, and start the listener with the
   profile's identity.

### The loop

```
 nfcs_process()
   loop:
     nfcs_rf_listen_wait()                      block
       FIELD       -> return NFCS_EVT_FIELD
       ACTIVATED   -> state CE_ACTIVE, return NFCS_EVT_CE_ACTIVATED
       DEACTIVATED -> state LISTENING, return NFCS_EVT_CE_DEACTIVATED
       DATA        -> t0 = now
                      on_frame(): raw? ISO-DEP kind? not NFC-A? SLP_REQ? T2T? handler
                      answer_out(): too late? -> skip, count a miss
                                    else nfcs_rf_listen_send()
                      card left the selected state -> return NFCS_EVT_CE_DEACTIVATED
                      NDEF written                 -> return NFCS_EVT_CE_NDEF_WRITTEN
                      otherwise loop
```

Source: `subsys/nfc_stack/ce/ce_engine.c:649-736`.

The loop does not return to the application for each frame. A whole NDEF read by a phone happens
inside one `nfcs_process()` call. Why: returning per frame would add the application's latency to
every reply, and the reply window is short.

### The deadline

`answer_out()` (`subsys/nfc_stack/ce/ce_engine.c:379-455`) takes the smaller of the radio's reply
time and the protocol's own limit. If more time than that has passed since the frame was
received, it sends nothing and counts a miss. Then the radio applies its own guard and may also
refuse with `-ETIMEDOUT`. A late answer is never sent late: a reader that has already timed out
would read it as the answer to its *next* command.

The optional latency record (`include/nfc_stack/ce.h:617-640`) counts sent and missed answers and
keeps min, max and sum of the time from "frame received" to "send called". Handler time is
included.

### Sleep and idle

NFC-A has two rest states: IDLE (answers SENS_REQ and ALL_REQ) and SLEEP (answers ALL_REQ only).
The engine tracks which one the card was woken from (`from_sleep`). On a frame it cannot answer,
the card goes back to the state it came from (`subsys/nfc_stack/ce/ce_engine.c:334-337`). SLP_REQ
puts it to SLEEP. Field off clears the memory.

The radio keeps presenting the identity after a deactivation, so there is no re-arm step.

### Stop

`nfcs_stop()` aborts the radio; the pump's wait returns `-ECANCELED`; whichever thread gets there
first releases the radio (`subsys/nfc_stack/core/stack.c:550-557`,
`subsys/nfc_stack/ce/ce_engine.c:294-324`). If the release fails with `-EBUSY`, the flag
`RF_CLAIMED` stays set and the pump releases at its next call.

## Type 2 tag

`subsys/nfc_stack/ce/ce_t2t.c:187-223`. Commands are recognised by exact length and first byte:

| Command | Answer |
|---|---|
| READ (30h, block) | 16 bytes; reading past the end wraps to the start. Block out of range: NACK. |
| WRITE (A2h, block, 4 bytes) | ACK or NACK by the rules below. |
| SECTOR SELECT packet 1 | NACK: one sector only. |
| Anything else | No answer. The card leaves the selected state. |

ACK is the 4-bit value Ah, NACK is 0h (`subsys/nfc_stack/ce/ce_t2t.h:27-31`). After a NACK the
card goes to idle or sleep; `ce.h` records this as a choice (`include/nfc_stack/ce.h:246-249`).

Write rules (`subsys/nfc_stack/ce/ce_t2t.c:132-178`): a read-only profile and blocks 0 and 1
refuse everything. Lock bytes and the capability container are OR-ed, never cleared, as on a real
tag. A data block covered by a set lock bit refuses. The dynamic lock layout is computed once at
start from the capability container.

**The write lands only after its ACK was sent** (`subsys/nfc_stack/ce/ce_engine.c:517-523`). The
command is checked without touching the image; the ACK is sent; only on success is the block
written. Why: if the ACK could not be sent in time the reader believes the write failed, and the
image must agree.

There is no event for a Type 2 write. The application reads the image between pump calls.

## ISO-DEP, listen side

`subsys/nfc_stack/ce/ce_isodep.c`. Used by the Type 4 tag and APDU kinds on a radio.

### ATS construction

On RATS the card builds its ATS (`subsys/nfc_stack/ce/ce_isodep.c:237-276`):

| Byte | Value | Reason |
|---|---|---|
| TL | 5 + historical bytes | |
| T0 | 70h + FSCI | TA, TB and TC are all present. |
| TA(1) | The caller's, else 00h | 00h = 106 kbit/s only. The stack runs at 106 whatever TA(1) offers. |
| TB(1) | FWI in the high nibble, SFGI in the low | See below. |
| TC(1) | 02h | CID supported, NAD not. |
| Historical bytes | The caller's | Cut to fit the reader's frame size. |

**FSCI** (`subsys/nfc_stack/ce/ce_isodep.c:186-199`). The largest code 0 to 8 whose frame fits
the smaller of the stack's frame buffer (`CONFIG_NFC_STACK_CE_FRAME_MAX`) and the radio's largest
frame. A caller-supplied FSCI replaces it only if it is lower: the caller may ask for smaller
frames, never for more than the buffers hold.

**FWI floor** (`subsys/nfc_stack/ce/ce_isodep.c:201-220`). FWI is the smallest value 0 to 8 whose
FWT is at least the radio's reply time. A caller-supplied TB(1) can raise it, not lower it. Why
(`include/nfc_stack/ce.h:264-273`): the radio still sends any answer that starts within its reply
time, so the reader must be told to wait at least that long. Otherwise the card could send an
answer the reader has already given up on. With the ST25R3916 default of 4 ms that gives FWI 4
(4.8 ms); with the NFCT's 77 ms it gives FWI 8.

**SFGI** is 0 unless the caller's TB(1) sets it.

### Blocks

- I-block: the payload is appended to the command buffer; a chained block gets R(ACK); the last
  block hands the whole APDU to the Type 4 logic or the application's handler
  (`subsys/nfc_stack/ce/ce_isodep.c:394-453`).
- A response longer than one frame is chained; the reader's R(ACK) fetches the next block.
- R(NAK) with the card's current block number: the last block is sent again. This is the
  recovery for an answer that was late and not sent (`include/nfc_stack/ce.h:312-316`).
- S(DESELECT): answered, then the card goes to sleep.
- PPS: the first frame after the ATS may be a PPS; it is answered by echoing its first byte.
- The card **never sends S(WTX)**. Every answer is expected to be built well within FWT
  (`include/nfc_stack/ce.h:281-283`). A slow handler means a missed answer, not a time extension.
- Anything malformed is ignored in silence; the reader's own recovery repeats it.

### 4-bit ACK and NAK

The Type 2 kind, the frame handler and the raw kind send them. They need a radio with the RF
tier, since a frame-tier radio can only send whole bytes with CRC. For Type 2 and raw this is
checked at start (`subsys/nfc_stack/ce/ce_engine.c:167-184`); for the frame handler when an
answer is sent (`subsys/nfc_stack/ce/ce_engine.c:533-545`). On the ST25R3916 the 4-bit frame is the reason the
automaton is switched off after selection ([radios.md](radios.md)).

## Type 4 tag

`subsys/nfc_stack/ce/ce_t4t.c`. The NDEF tag application, mapping version 2.0.

| APDU | Behaviour |
|---|---|
| SELECT by name | Only the NDEF application name is accepted. |
| SELECT by file id | E103h (capability container) or E104h (NDEF file). |
| READ BINARY | From the selected file. The NDEF file is the 2-byte length followed by the message buffer. |
| UPDATE BINARY | NDEF file only, unless read-only. A length above the buffer's capacity is refused and nothing changes. |

Status words: 6700 wrong length, 6E00 wrong class, 6D00 unknown instruction, 6A82 not found, 6986
no file selected, 6982 not allowed, 6B00 bad offset (`subsys/nfc_stack/ce/ce_t4t.c:152-308`).

The capability container is built at start (`subsys/nfc_stack/ce/ce_t4t.c:92-114`). The largest
read and write sizes it announces are capped at 255 so that readers use short length fields.

`NFCS_EVT_CE_NDEF_WRITTEN` is reported when an UPDATE BINARY sets a non-zero length, once its
answer has gone out. The
application's buffer and length are written in place by the pump, with no lock; the rule is "read
them between pump calls" (`include/nfc_stack/ce.h:356-359`).

## Controller path (PN7160)

### Setup

`listen_start()` in the NCI backend (`subsys/nfc_stack/nci/nci_backend.c:2020-2110`):

```
 power on / warm start
 tell the chip part "LISTENING"        -> Standby off (see power-and-config.md)
 read listen parameters, write only those that differ
 (if written to non-volatile memory: reset and init again, keep configuration)
 RF_DISCOVER_MAP_CMD        ISO-DEP protocol -> ISO-DEP RF interface, listen mode
 RF_SET_LISTEN_MODE_ROUTING ISO-DEP -> device host (by protocol, or by technology)
 RF_DISCOVER_CMD            NFC-A passive listen  (or NFC-B for an NFC-B profile)
```

Listen parameters written for an NFC-A profile
(`subsys/nfc_stack/nci/nci_backend.c:1702-1790`): the bit-frame and NFCID1 size bits, platform
configuration, SEL_RES bits, NFCID1, TC(1) with CID support, the historical bytes, the bit rate,
and TB(1) only when the caller gave one. There is no FWI floor here and no FSCI parameter: the
controller runs ISO-DEP and keeps its own reply time.

The NFCID1 size bits are written by the host because the controller did not derive them from the
NFCID1 itself (`subsys/nfc_stack/nci/nci_backend.c:1554-1558`).

Routing: one protocol-based entry, ISO-DEP to the host. A controller that announces only
technology-based routing gets one technology entry instead; one that announces neither gets no
routing command. There is no AID routing
(`subsys/nfc_stack/nci/nci_backend.c:1961-2018`).

### One technology at a time

An NFC-A profile listens on NFC-A only; an NFC-B profile on NFC-B only. The reason is in the
header (`subsys/nfc_stack/nci/nci_backend.h:183-185`): when the controller listened on both, it
answered a reader's NFC-B poll for an NFC-A card and the reader's NFC-A session then failed.

### Session

```
 controller                                   host (pump)
   reader activates the card
   RF_INTF_ACTIVATED_NTF  ------------------>  LISTEN_ACTIVATED -> NFCS_EVT_CE_ACTIVATED
   data message (one APDU) ----------------->  LISTEN_DATA -> Type 4 logic or APDU handler
                          <------------------  data message (one response)
   RF_DEACTIVATE_NTF      ------------------>  DEACTIVATED -> NFCS_EVT_CE_DEACTIVATED
```

Source: `subsys/nfc_stack/core/listen_be.c:263-335`,
`subsys/nfc_stack/nci/nci_backend.c:2112-2200`.

Differences from the radio engine:

- The controller runs anticollision, RATS, blocks and chaining, and answers within FWT by
  itself. The host has no reply deadline of its own and counts no missed answers.
- No field events: the backend uses no field notification.
- An APDU longer than the buffer is flagged as overflow and answered with 6700.
- After the reader leaves, the backend sends nothing; the controller goes back to listening by
  its own rules.

## Field loss

| Radio | What the application sees |
|---|---|
| ST25R3916 | `CE_DEACTIVATED` if a reader was active, then `NFCS_EVT_FIELD` with field off. The driver turns the automaton back on. |
| NFCT | The same two events. The hardware returns to sense mode by a shortcut. |
| PN7160 | `CE_DEACTIVATED` only. |

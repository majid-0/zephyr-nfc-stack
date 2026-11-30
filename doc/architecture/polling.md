<!--
Copyright (c) 2026 zephyr-nfc-stack contributors
SPDX-License-Identifier: Apache-2.0
Sources: none
-->

# Polling

How a card is found, activated and talked to. Two implementations sit behind the same backend
interface: the digital backend (host does the work, ST25R3916) and the NCI backend (controller
does the work, PN7160).

## From the application's side

```
 nfcs_start(cfg)            state STOPPED -> DISCOVERING
 nfcs_process()  ---------> NFCS_EVT_TARGET_FOUND         state ACTIVE        (automatic)
                 \--------> NFCS_EVT_TARGETS_FOUND        state CANDIDATES    (manual)
                              nfcs_targets(), nfcs_select() -> ACTIVE
 nfcs_rw_*()                exchanges with the active target
 nfcs_rw_release(mode)      state -> DISCOVERING
```

In automatic mode the core picks for you: it asks the backend for the first candidate, takes the
lowest protocol bit it offers and selects it (`subsys/nfc_stack/core/stack.c:647-678`). In manual
mode (`NFCS_DISCOVERY_SELECT_MANUAL`) every discovery, even of one target, goes through
CANDIDATES. Candidates not selected by the next `nfcs_process()` are dropped
(`subsys/nfc_stack/core/stack.c:808-934`).

## Digital backend: the discovery loop

`wait_event` is a loop (`subsys/nfc_stack/backend/digital/digital_backend.c:1202-1222`):

```
 loop:
   if next_poll is due: poll_once()
        event or error -> return it
   if the caller's deadline has passed -> -EAGAIN
   wait until min(next_poll, deadline)     (sleep, or the chip's LPCD)
```

A poll that has started runs to its end, so the call can overrun its timeout by one poll.

### One poll

`poll_once()` tries the technologies in a fixed order: **A, B, F, V**. The first technology with
a device wins; the others are not tried in that poll
(`subsys/nfc_stack/backend/digital/digital_backend.c:1034-1056`). Each technology is its own
field cycle: field off and radio released in between.

For NFC-A (`subsys/nfc_stack/backend/digital/digital_backend.c:564-676`):

1. Claim the radio (wakes the chip).
2. Set mode poll, NFC-A, 106 kbit/s.
3. Field on.
4. Sleep the guard time, 5.1 ms.
5. Detect: SENS_REQ. Any answer, even a damaged one, means "something is there".
6. Resolve: ALL_REQ and the collision-resolution loop.
7. Filter the devices; activate one, or report candidates.

Guard times after field on:

| Technology | Guard time | Defined |
|---|---|---|
| A | 5100 us | `subsys/nfc_stack/backend/digital/activity_nfca.h:73` |
| B | 5000 us | `subsys/nfc_stack/backend/digital/digital_nfcb.h:91` |
| F | 20000 us | `subsys/nfc_stack/backend/digital/digital_nfcf.h:54` |
| V | 5000 us | `subsys/nfc_stack/backend/digital/activity_nfcv.h:98` |

### Poll period and the start window

Between polls that found nothing the backend waits `CONFIG_NFC_STACK_DIGITAL_POLL_PERIOD_MS`
(default 200 ms), never less than 5.1 ms
(`subsys/nfc_stack/backend/digital/digital_backend.c:61`).

The **start window** is a short burst of faster polling right after `nfcs_start()`. For
`CONFIG_NFC_STACK_DIGITAL_POLL_START_MS` (default 300 ms) a poll that found nothing is followed by
the next after `CONFIG_NFC_STACK_DIGITAL_POLL_START_PERIOD_MS` (default 10 ms) instead of the full
period (`subsys/nfc_stack/backend/digital/digital_backend.c:233-260`). Why: a card that was not
yet ready at the first SENS_REQ, for example another device that had just started listening, is
found a few milliseconds later instead of a whole period later. Setting the window to 0 switches
it off.

### LPCD between polls

With `CONFIG_NFC_STACK_POLL_LPCD` and a radio that has the feature, the wait between polls is the
chip's low-power card detection, not a sleep
(`subsys/nfc_stack/backend/digital/digital_backend.c:300-355`). A detection pulls the next poll
forward, but not before the field has been off for 5.1 ms.

### Several targets and the sleep list

Collision resolution keeps up to `CONFIG_NFC_STACK_TARGETS_MAX` devices (1 to 4).

After `nfcs_rw_release(NFCS_RELEASE_SLEEP)` an NFC-A card is asleep but still on the antenna. The
next poll wakes every card again (ALL_REQ), so without help the application would be handed the
same card forever. The **sleep list** remembers the NFCID1 of cards released with SLEEP and hides
them from the next reports (`subsys/nfc_stack/backend/digital/digital_backend.h:117-145`). Rules:

- Only a fixed, unique NFCID1 is remembered. A random one (first byte 08h) changes at each field
  reset; a non-unique one could hide a different tag.
- An entry is forgotten after one complete poll that did not see the card, and the whole list is
  dropped when a SENS_REQ gets no answer at all.
- For B, F and V, SLEEP behaves as DROP: there is no list for them.

### Abort

`abort()` sets an atomic flag and gives the `wake` semaphore
(`subsys/nfc_stack/backend/digital/digital_backend.c:1981-1998`). NFC-A code reads the flag
before every frame and after every sleep. The NFC-B, NFC-F and NFC-V activities
run with a flag set, and while it is set `abort()` also aborts the attached radio, which those
activities do read.

## NFC-A activation (digital backend)

```
 poller                                 card
   SENS_REQ (26h, 7 bits)  ---------->
                           <----------  SENS_RES
   SLP_REQ                 ---------->                    (put it back to sleep)
   ALL_REQ (52h, 7 bits)   ---------->
                           <----------  SENS_RES
   SDD_REQ  93h 20h        ---------->                    cascade level 1
                           <----------  4 UID bytes + BCC   (collision? set the bit to 1, repeat)
   SEL_REQ  93h 70h + UID  ---------->
                           <----------  SEL_RES            cascade bit set -> level 2 (95h), 3 (97h)
   ... SLP_REQ, SENS_REQ: more cards? repeat ...
```

- SDD needs a radio that reports the collision position; without it the loop cannot work
  (`subsys/nfc_stack/backend/digital/digital_nfca.c:388`). Up to 33 SDD_REQ per level
  (`subsys/nfc_stack/backend/digital/activity_nfca.c:89-183`).
- NFCID1 sizes 4, 7 and 10 bytes; three cascade levels.
- SEL_RES decides the protocol (`subsys/nfc_stack/backend/digital/digital_nfca.h:259-278`): bits
  7,6 = 00 is Type 2; bit 6 set is ISO-DEP. If both apply ISO-DEP is chosen. An NFC-DEP-only
  device is dropped; there is no NFC-DEP in the stack.
- Wait for an answer: the frame-delay time plus a 256 fc margin
  (`subsys/nfc_stack/backend/digital/digital_nfca.h:114-122`). The margin is marked as chosen, to
  be tuned on a chip.
- No retries during activation. A failed frame ends that device's resolution and keeps the devices
  found so far.

## NFC-B, NFC-F, NFC-V (digital backend, options)

| Technology | Detect / resolve | Activation |
|---|---|---|
| B (`CONFIG_NFC_STACK_POLL_B`) | SENSB_REQ with one slot; on collision ALLB_REQ and slot markers, up to 16 slots (`subsys/nfc_stack/backend/digital/activity_nfcb.c:197-300`). | A Type 4B card gets ATTRIB and becomes ISO-DEP. Any other is reported with no protocol and its frames go through raw. |
| F (`CONFIG_NFC_STACK_POLL_F`) | SENSF_REQ, system code FFFFh, 4 time slots for detection, 212 kbit/s only. | None needed. Reported as Type 3. An NFC-DEP NFCID2 is rejected. |
| V (`CONFIG_NFC_STACK_POLL_V`) | INVENTORY with 1 slot, then up to 32 rounds of 16 slots with masks. | None needed. Reported as Type 5, commands are addressed by UID. |

These three are off by default.

## Exchanges with a non-ISO-DEP target

**Type 2** (`subsys/nfc_stack/backend/digital/digital_t2t.c:275-298`). The command goes out with
CRC. The answer is either a 4-bit ACK/NACK with no CRC, or data with CRC, so the CRC is checked in
software. ACK is Ah. A NACK is `-EPROTO`. Waits: READ about 24 ms, WRITE about 29 ms
(`subsys/nfc_stack/backend/digital/digital_t2t.h:97-122`).

Recovery (`subsys/nfc_stack/backend/digital/digital_backend.c:1487-1585`): after a NACK or a
timeout a Type 2 tag falls back to idle and stops answering. For READ and WRITE the backend
re-activates the tag (ALL_REQ, SEL_REQ), restores the sector if one was selected, and sends the
command once more. After a failed SECTOR SELECT it re-activates only; the caller repeats the
command. Recovery does not run when the caller's own timeout cut the wait short. So a single lost
frame of a READ or WRITE does not surface to the tag layer.

**NFC-F, raw NFC-B**: length byte handled by the backend, CRC by the radio, one try, wait from
the caller's timeout. **NFC-V**: up to 3 tries on timeout or damage
(`subsys/nfc_stack/backend/digital/activity_nfcv.c:285-342`).

## ISO-DEP, poll side

File: `subsys/nfc_stack/backend/digital/digital_isodep.c`.

### Activation

RATS is `E0 80`: FSDI 8 (the reader accepts 256-byte frames), CID 0. Both are constants. Sent
once. The ATS is parsed (`subsys/nfc_stack/backend/digital/digital_isodep.c:99-173`):

| ATS field | Use |
|---|---|
| FSCI | FSC, the largest frame the card takes. A code above 8 is read as 8 (256). |
| TA(1) | Read, not used: the reader stays at 106 kbit/s. No PPS is ever sent. |
| TB(1) | FWI gives FWT = 4096 x 2^FWI fc. SFGI gives the guard time before the first block. |
| TC(1), historical bytes | Not used by the reader. The raw ATS is given to the application. |

After the ATS the reader waits SFGT: a busy-wait under 1 ms, otherwise an abortable sleep
(`subsys/nfc_stack/backend/digital/digital_isodep.c:447-466`).

For NFC-B the ATTRIB answer supplies FWT and FSC; the same block engine then runs.

### Blocks

```
 reader                                       card
   I(0) + command    ------------------------>
                     <------------------------  S(WTX) "I need more time"
   S(WTX) response   ------------------------>
                     <------------------------  I(0) + answer, chained
   R(ACK)            ------------------------>
                     <------------------------  I(1) + rest of answer
```

- **Block numbers** start at 0 and toggle on each valid exchange
  (`subsys/nfc_stack/backend/digital/digital_isodep.c:679-683`).
- **Chaining out.** A command longer than FSC - 3 bytes is cut into chained I-blocks; the card
  acknowledges each with R(ACK).
- **Chaining in.** Answer bytes are copied straight into the caller's buffer, with no reassembly
  buffer. If the buffer is too small the reader follows the chain to its end and returns
  `-EMSGSIZE`; the session survives
  (`subsys/nfc_stack/backend/digital/digital_isodep.c:686-721`).
- **Errors.** After a damaged frame or a timeout the reader sends R(NAK), at most 3 in a row;
  inside a chained answer it repeats R(ACK). A frame that breaks the protocol is `-EPROTO` at
  once (`subsys/nfc_stack/backend/digital/digital_isodep.c:920-988`).
- **WTX.** The reader echoes the multiplier and waits FWT x multiplier, capped at the FWT of
  FWI 14 (`subsys/nfc_stack/backend/digital/digital_isodep.c:91-97`). There is no limit on the
  number of WTX requests except the caller's budget.
- **Wait per block**: FWT + 257976 fc of margins, cut to the radio's maximum
  (`subsys/nfc_stack/backend/digital/digital_isodep.h:344-346`).

### The caller's timeout is a budget

`xfer->timeout` is checked *between* frames, never during a wait
(`subsys/nfc_stack/backend/digital/digital_isodep.c:739-748`). A wait that has started runs to
its end. With a slow card (FWI 14, about 5 s) a 100 ms timeout can still block for seconds. The
header gives the exact bound.

### After a failure the session is dead

Any exchange that failed after a frame went out marks the session dead (the one exception is an
answer too long for the caller's buffer, above); every later exchange
returns `-EPROTO` until the target is released
(`subsys/nfc_stack/backend/digital/digital_isodep.c:1109-1114`). Why
(`subsys/nfc_stack/backend/digital/digital_isodep.h:992-1011`): the card may answer the next
command with its old, pending block, and the reader cannot tell that from a fresh answer.

### Release and presence

- `NFCS_RELEASE_SLEEP` sends S(DESELECT) once, then cuts the field. DROP and FIELD_RESET just cut
  the field.
- There is **no presence check** on the digital backend: `presence` returns `-EAGAIN`, "cannot
  tell without a tag command"
  (`subsys/nfc_stack/backend/digital/digital_backend.c:1919-1925`). The application learns that a
  card left when an exchange times out.

## Release modes

| Mode | Digital backend | NCI backend |
|---|---|---|
| `NFCS_RELEASE_SLEEP` | SLP_REQ or S(DESELECT); field off; NFCID1 onto the sleep list. | SLP_REQ on the frame interface, RF_DEACTIVATE(Sleep); NFCID1 onto the sleep list. |
| `NFCS_RELEASE_DROP` | Field off; next poll after the period. | RF_DEACTIVATE(Discovery). |
| `NFCS_RELEASE_FIELD_RESET` | Field off; next poll after 5.1 ms. | RF_DEACTIVATE(Idle), sleep 5.1 ms, RF_DISCOVER again. |

## NCI backend: polling on a controller

The controller runs discovery, anticollision and ISO-DEP itself. The backend's job is to
configure it and translate its notifications.

```
 host                                           controller
   [cold start: reset, CORE_RESET, CORE_INIT, vendor init]
   RF_DISCOVER_MAP_CMD   ---------------------->   T2T->Frame, ISO-DEP->ISO-DEP, T3T/T5T->Frame
   RF_DISCOVER_CMD       ---------------------->   A, B, F, V poll, every period
                              ... controller polls by itself ...
   one card:   <----------------------  RF_INTF_ACTIVATED_NTF            -> ACTIVATED
   several:    <----------------------  RF_DISCOVER_NTF (more follow) ... -> DISCOVERED
   RF_DISCOVER_SELECT_CMD ---------------------->
               <----------------------  RF_INTF_ACTIVATED_NTF            -> ACTIVATED
```

- Mapping and discovery: `subsys/nfc_stack/nci/nci_backend.c:2259-2385`. No CORE_SET_CONFIG is
  sent on the poll path; the discovery period is the chip's own.
- The controller activates a lone card by itself. In manual mode the backend *holds* that
  activation and reports it as a candidate list of one, so the application sees the same sequence
  as on the digital backend.
- A choice not made by the next wait is dropped: the backend restarts discovery
  (`subsys/nfc_stack/nci/nci_backend.c:2419-2430`).
- A target with a protocol the stack does not serve is deactivated and not reported
  (`subsys/nfc_stack/nci/nci_backend.c:1436-1446`).
- The PN7160 needs at least 25 ms between RF_DEACTIVATE_RSP and the next RF_DISCOVER_CMD, or it
  may not poll (`drivers/nfc/pn7160/pn7160.c:101-105`). The backend waits that floor.

### Exchanges

- **Frame RF interface (Type 2, 3, 5).** The last octet of each data message is an NCI status.
  A 4-bit answer comes back as "status: n bits"; for a Type 2 target the backend turns nibble Ah
  into the same ACK the digital backend reports and any other 4-bit value into `-EPROTO`
  (`subsys/nfc_stack/nci/nci_backend.c:2525-2580`). So the Type 2 tag layer sees the same thing on
  both backends.
- **Type 2 recovery.** On a timeout of READ or WRITE the backend re-activates the tag and sends
  the command once more (`subsys/nfc_stack/nci/nci_backend.c:2889-2955`).
- **ISO-DEP RF interface.** The backend sends an APDU and receives an APDU. The controller does
  blocks, chaining and WTX; the caller's timeout is the budget for the whole answer.
- **Presence.** For ISO-DEP the backend uses the controller's NAK presence command and waits up
  to 5 s for its notification (`subsys/nfc_stack/nci/nci_backend.c:3247-3295`). For other
  protocols it returns `-EAGAIN`.
- **Sleep list.** The same idea as on the digital backend, for NFC-A, at most 4 entries. The
  controller switches its field off between discovery periods and a woken target answers again
  (`subsys/nfc_stack/nci/nci_backend.h:164-168`).

### Vendor interface

A chip part may declare a proprietary RF interface (`subsys/nfc_stack/nci/nci.h:391`). The
PN7160's TAG-CMD interface is the one in the tree, behind `CONFIG_NFC_STACK_PN7160_TAGCMD`. A
target activated on it is reported with `NFCS_PROTO_VENDOR`; `nfcs_rw_exchange()` and
`nfcs_rw_vendor()` pass through the chip part's wrap and unwrap functions
(`drivers/nfc/pn7160/pn7160_tagcmd.c:93-186`). The stack itself knows nothing about what the
interface is for.

<!--
Copyright (c) 2026 zephyr-nfc-stack contributors
SPDX-License-Identifier: Apache-2.0
Sources: none
-->

# Errors and states

## The stack state machine

A stack has exactly one state (`include/nfc_stack/stack.h:446-464`). One function,
`nfcs_state_set()`, makes every transition and refuses any that is not in a constant table
(`subsys/nfc_stack/core/state.c:58-71`, `subsys/nfc_stack/core/state.c:87-131`).

```
                     start(poll)                       one target, automatic
   STOPPED ---------------------------> DISCOVERING ---------------------------> ACTIVE
      ^   \                              |   ^   ^                                 |
      |    \ start(listen)       targets |   |   |      release / target lost     |
      |     \                    manual  v   |   +---------------------------------+
      |      \                       CANDIDATES --select--> ACTIVE
      |       v                          (process, or candidates gone: back to DISCOVERING)
      |    LISTENING <----> CE_ACTIVE
      |
      |    any started state --- chip fault (-EIO) ---> FAULT
      |
   STOPPING <--- stop --- any started state, and FAULT
```

| State | Meaning | Legal calls |
|---|---|---|
| STOPPED | Not started. | start, set event callback, set frame tap |
| DISCOVERING | Polling. | process, stop; rw calls return `-ENOTCONN` |
| CANDIDATES | Targets found; the application chooses. | targets, select, process (drops them), stop |
| ACTIVE | One target activated. | rw calls, stop. `nfcs_process()` returns `-EBUSY`. |
| LISTENING | A card is presented; no reader yet. | process, stop |
| CE_ACTIVE | A reader has activated the card. | process, stop |
| FAULT | The chip misbehaved. | stop only |
| STOPPING | A stop is waiting for the pump. | - |

The call table is `allowed_in[]` (`subsys/nfc_stack/core/state.c:74-83`).

Why a table and a setter rather than Zephyr's state machine framework
(`subsys/nfc_stack/core/state.c:17-19`): the stack is driven by blocking calls on the caller's
thread and has no run-to-completion loop; it has eight states and no hierarchy; a constant table
costs no RAM. The table has slots for entry and exit actions but none is used today.

Each backend keeps its own sub-state behind the same idea (one setter). The digital backend has
IDLE, POLLING, CANDIDATES, SELECTED, ACTIVE
(`subsys/nfc_stack/backend/digital/digital_backend.h:269`); the NCI backend's states are in
[radios.md](radios.md). A backend's sub-state never shows above the backend interface.

## Error codes

Every function returns 0 or a negative errno. `include/nfc_stack/errors.h:20-48` gives each code
one meaning and one action.

| Code | Meaning | What to do |
|---|---|---|
| `-EINVAL` | An argument is wrong. | Fix the call. |
| `-ENOTSUP` | This build, backend, radio or tag does not do that. | Change the build or skip the tag. |
| `-EMSGSIZE` | Something does not fit a buffer. | Give a larger buffer. |
| `-EALREADY` | The stack is already in the state asked for. | Nothing. |
| `-EBUSY` | The state does not allow the call, or the radio is held. Nothing was done. | Call in the right state. |
| `-EPERM` | Wrong context: not the pump, an interrupt, or a stop from inside a handler. | Call from the right context. |
| `-ENOTCONN` | No session: no active target, target lost, reader gone. | Wait for the next event. |
| `-EAGAIN` | A wait ended with nothing to report. | Wait again. |
| `-ETIMEDOUT` | The target did not answer in time. | Retry or release. |
| `-EBADMSG` | The answer was damaged on air. | Retry. |
| `-EPROTO` | The answer breaks the protocol, or the tag refused the command. | Release the target. |
| `-ENOENT` | The tag holds no NDEF data. | Format or skip. |
| `-ENOSPC` | The message does not fit the tag. | Shorten it. |
| `-EACCES` | The tag does not grant the access. | Skip. |
| `-ECANCELED` | `nfcs_stop()` ended the call. | Leave the pump loop. |
| `-EIO` | The chip misbehaved. The stack is in FAULT. | Stop, then start. |
| `-ENODEV` | The device is not ready. | Fix the devicetree or the board. |

Checks run in a fixed order (`include/nfc_stack/errors.h:78-83`): arguments, context, state,
session. So a wrong argument is reported even from the wrong thread.

### Where codes are translated

A lower-layer cause is translated once, where it is first known:

| Boundary | Function |
|---|---|
| ST25R3916 interrupt bits to errno | `answer_check()` (`drivers/nfc/st25r3916/st25r3916_rf.c:910-971`) |
| Radio errno to backend errno | `radio_to_errno()` (`subsys/nfc_stack/backend/digital/digital_backend.c:104-123`) |
| NCI status to errno | `nci_status_to_errno()` (`subsys/nfc_stack/nci/nci_backend.c:305-332`) |
| Type 4 status word to errno | `nfcs_t4t_resp_check()` (`subsys/nfc_stack/tag/t4t.c:239-290`) |
| Type 5 response flags to errno | `nfcs_t5t_resp_check()` (`subsys/nfc_stack/tag/t5t.c:236-285`) |

### Codes with a second life per area

| Code | Area | Specific meaning |
|---|---|---|
| `-EPROTO` | ISO-DEP poll | Also: the session is dead after an earlier failure. Release the target. |
| `-EPROTO` | Type 2 exchange | The tag answered NACK. |
| `-EAGAIN` | `nfcs_rw_presence` | The backend cannot tell without disturbing the session. |
| `-ETIMEDOUT` | `nfcs_rf_listen_send` | The answer came too late and was not sent. The session goes on. |
| `-ENOTCONN` | `nfcs_rw_reactivate` | The target did not come back; it was released. |
| `-EMSGSIZE` | `nfcs_rw_read_ndef` | `*len` holds the needed size. |
| `-EBUSY` | `rf.h` | Not the owner, or a session or stack holds the radio. |

## Faults

### What a fault is

`-EIO` means the chip did something the stack cannot continue from: a bus error, an interrupt
that never came, a controller that reset itself, an oscillator that did not start, an NCI status
with no other meaning. It never means "the card did something odd".

### The record

`struct nfcs_fault` (`include/nfc_stack/errors.h:129-140`): the layer that first saw it (CORE,
BACKEND, NCI or RADIO), the cause code, and a detail word (an NCI status or a chip register
value). `nfcs_last_fault()` copies it out from any thread.

Only the **first** fault of a run is kept (`subsys/nfc_stack/core/stack.c:57-80`); it is logged
once at error level. Later ones are logged at debug level.

### The path of an `-EIO`

```
 chip layer returns an error
   -> backend maps it, notes {layer, cause, detail}, returns -EIO
   -> nfcs_backend_leave(-EIO): asks the backend's fault() op for the note,
        which also makes the backend "owe the chip a reset"
   -> public call: nfcs_fault_on_eio(): state -> FAULT, returns -EIO
 application: nfcs_stop()   -> backend stop() resets the chip because a reset is owed
              nfcs_start()  -> clears the record, brings the chip up again
```

Sources: `subsys/nfc_stack/core/stack.c:87-118`, `subsys/nfc_stack/backend/backend.h:220-237`.

What "reset" is per chip:

- ST25R3916: suspend and resume through power-down
  (`subsys/nfc_stack/rf/rf_st25r3916.c:528-562`).
- PN7160: a VEN pulse and a full NCI initialisation with "keep configuration"
  (`subsys/nfc_stack/nci/nci_backend.c:3307-3337`).
- NFCT: a software disable. The peripheral is disabled and every event, status and interrupt
  is cleared; the driver stays open (`drivers/nfc/nfct/nfct.c:1569-1580`).

### Why the stack does not restart itself

In FAULT only `nfcs_stop()` is legal. The application decides whether and when to start again.
A stack that restarted by itself would hide a broken board behind an endless reset loop, and
would need a thread or a timer of its own. The samples show the recovery loop.

### Stop after a fault

`nfcs_stop()` always ends in STOPPED. If a clean-up step fails it returns `-EIO`
(`subsys/nfc_stack/core/stack.c:513-519`). Because only the first record of a run is kept, a
clean-up failure after an earlier fault is not stored; see [findings.md](findings.md).

## Recovery paths that are not faults

| Problem | Recovery | Who |
|---|---|---|
| Type 2 tag stops answering after a NACK or a lost frame | Re-activate and resend once | Backend, automatically |
| ISO-DEP block damaged or lost | R(NAK) / R(ACK), up to 3 | Backend, automatically |
| ISO-DEP session dead after a failed exchange | `nfcs_rw_release()` and poll again, or `nfcs_rw_reactivate()` | Application |
| Target left the field | The exchange returns `-ETIMEDOUT` or `-ENOTCONN`; release | Application |
| Listen answer too late | Not sent; the reader repeats or sends R(NAK) | Reader |
| Reader left | `NFCS_EVT_CE_DEACTIVATED`; the card keeps listening | Automatic |
| PN7160 crystal restart retried | Logged from the notification hook (`drivers/nfc/pn7160/pn7160.c:260-314`) | Chip |
| NCI controller reset itself | `-EIO`, FAULT, stop and start | Application |

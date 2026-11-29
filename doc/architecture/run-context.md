<!--
Copyright (c) 2026 zephyr-nfc-stack contributors
SPDX-License-Identifier: Apache-2.0
Sources: none
-->

# Run context

Who runs what, where it blocks, and what protects shared data.

## The short answer

- The stack creates **no thread and no work item**. A search of `subsys/` and `drivers/` for
  `K_THREAD_DEFINE`, `k_thread_create`, `k_work` and `k_mutex` finds them only in test doubles
  (`*_emul*`, `nfct_model.c`, `test/card_model.c`). So there are no stack priorities and no stack
  sizes to configure: both are those of the application thread that pumps.
- Everything runs in the **pump**: the thread that called `nfcs_start()`. It is recorded there
  (`subsys/nfc_stack/core/stack.c:384`) and checked on every pump-only call while the stack is started
  (`subsys/nfc_stack/core/stack.c:120-133`).
- Three interrupt handlers exist, one per chip. Each does as little as possible.
- One kernel timer exists, in the NFCT driver.
- `nfcs_stop()` is the one call made for another thread.

Why no thread: RAM and priority stay the application's choice, and a blocking call model needs no
event queue. An application that wants events on a queue runs the pump in a thread of its own;
`samples/pump_thread` shows it.

## Contexts

```
 application thread = pump            other thread            interrupt
 ---------------------------          ---------------         ---------------------------
 nfcs_start()                         nfcs_stop()             ST25R3916 IRQ pin edge
 nfcs_process()   <-- blocks          nfcs_last_fault()         -> timestamp + k_sem_give
 nfcs_select(), nfcs_targets()                                PN7160 IRQ pin edge
 nfcs_rw_*()      <-- blocks                                    -> k_sem_give
 event callback                                               NFCT interrupt
 CE handlers, frame tap                                         -> register writes + k_sem_give
                                                              NFCT delay timer expiry
                                                                -> k_sem_give
```

| Call | Who may call | Blocks |
|---|---|---|
| `nfcs_start` | Any thread while stopped; it becomes the pump. | For the chip bring-up. |
| `nfcs_process` | Pump only. | Up to its timeout, plus one poll that already started. |
| `nfcs_select`, `nfcs_rw_*` | Pump only. | Up to the timeout, with the overruns in [polling.md](polling.md). |
| `nfcs_targets`, target accessors | Pump only. | No. |
| `nfcs_stop` | Any thread. Not an interrupt. Not the pump while it is inside the bracket. | Until the pump has left the chip code. No upper bound. |
| `nfcs_last_fault` | Any thread. | No. |
| Backend `abort`, `nfcs_rf_abort` | Any thread or interrupt. | Never. |
| Event callback | Called on the pump, after the bracket is left (`subsys/nfc_stack/core/stack.c:798-803`). | - |
| Card-emulation handlers, frame tap | Called on the pump, inside the bracket. | Must return within the reply window. |

A call from the wrong thread or from an interrupt returns `-EPERM`.

## The bracket and the stop protocol

Every time the pump goes into chip code it passes `nfcs_backend_enter()` and comes out through
`nfcs_backend_leave()` (`subsys/nfc_stack/core/stack.c:155-184`). The bracket is one atomic
counter, `in_backend`:

- `enter` increments it. If it was already non-zero a second thread is inside: `-EPERM`. Then it
  reads the flags; if the stack is not running it leaves again and returns `-ECANCELED`.
- `leave` decrements it and, if a stop is waiting, gives the `idle` semaphore. On `-EIO` it first
  takes the backend's fault record, while still inside, so no `stop()` of the backend runs at the
  same time.

`nfcs_stop()` from another thread (`subsys/nfc_stack/core/stack.c:464-533`):

```
 stopper thread                                   pump thread
 --------------                                   -----------
 set STOPPING flag (test-and-set)
 state -> STOPPING
 abort: backend abort() or nfcs_rf_abort()  ----> blocked op returns -ECANCELED
 loop: k_sem_take(idle, 10 ms)                    nfcs_backend_leave(): in_backend = 0,
       until in_backend == 0            <----     k_sem_give(idle)
 backend stop() / release the radio               nfcs_process() returns -ECANCELED
 state -> STOPPED
 clear STARTED, then STOPPING
```

The order is the point (`subsys/nfc_stack/core/stack.c:16-21`): the pump increments the counter
*then* reads the flag; the stopper sets the flag *then* reads the counter. Whichever way the two
interleave, either the pump sees the flag and backs out, or the stopper sees the counter and
waits. No lock is held across a blocking chip call.

Consequences:

- The wait has no timeout. It relies on every backend operation honouring `abort()` and on every
  application handler returning. See [findings.md](findings.md).
- `nfcs_stop()` from inside a handler or the frame tap is refused with `-EPERM`
  (`subsys/nfc_stack/core/stack.c:482`), because the pump would wait for itself.
- On a radio run, the radio is claimed by the pump thread. The stopper may release it only
  because `rf.h` lets another thread call `release` and `listen_stop` while no call is in
  progress (`include/nfc_stack/rf.h:38-53`).

## Synchronisation, by object

| Object | Primitive | Protects |
|---|---|---|
| Stack flags, `in_backend` | Atomics | Start/stop against the pump. |
| Stack `state` | One global spinlock (`subsys/nfc_stack/core/state.c:85`) | The pump and the stopper both write it. |
| Fault record | One global spinlock (`subsys/nfc_stack/core/stack.c:55`) | Any thread reads it. |
| Radio state word | One atomic word; the in-call bit and the claim bit are taken by compare-and-swap (`subsys/nfc_stack/rf/rf.c:275-298`, `subsys/nfc_stack/rf/rf.c:495-502`) | Owner calls against take-over by a stopper. |
| Digital backend | Atomic `cancelled` flag plus a `wake` semaphore (`subsys/nfc_stack/backend/digital/digital_backend.c:1981-1998`) | Abort against sleeps. |
| NCI core | Atomic flags plus a `wake` semaphore (`subsys/nfc_stack/nci/nci.c:1079-1097`) | Abort and the IRQ against waits. |
| ST25R3916 driver | `irq_sem` (limit 1, `drivers/nfc/st25r3916/st25r3916_irq.c:154`) and an atomic edge timestamp (`drivers/nfc/st25r3916/st25r3916_irq.c:79-90`) | IRQ against the waiting thread. |
| NFCT driver | Atomics `fired`, `isr`, `rx_end`, `inten`; `irq_lock` once (`drivers/nfc/nfct/nfct.c:912-915`) | ISR against the owner thread. |

Everything else is owned by one thread and has no lock at all. This is deliberate: the "one thread
inside at a time" rule is enforced once, at the bracket and at the radio claim, instead of with a
lock per layer.

Why a semaphore and not `k_wakeup()` for abort: a wake-up sent just before the sleep starts
would be lost; a semaphore count is not
(`subsys/nfc_stack/backend/digital/digital_backend.h:63-66`).

## Interrupt handlers

**ST25R3916** (`drivers/nfc/st25r3916/st25r3916_irq.c:79-90`). The GPIO callback stores the
cycle counter in an atomic and gives a semaphore. No SPI in the interrupt. The thread then reads
the four status registers itself. The thread trusts the *pin level*, not the semaphore
(`drivers/nfc/st25r3916/st25r3916_irq.c:10-15`): the pin is a level from the chip but the GPIO
interrupt is edge-triggered, so an edge can be missed when the pin never went low between two
events.

**PN7160** (`drivers/nfc/pn7160/pn7160.c:188-197`). The callback calls `nfcs_nci_rx_signal()`,
which gives the NCI core's semaphore. The owner thread reads packets while the pin says one is
waiting (`subsys/nfc_stack/nci/nci.c:722-761`).

**NFCT** (`drivers/nfc/nfct/nfct.c:483-552`). This one does real work, because the hardware
leaves no time for a thread: a reader's next frame can come 86 us after the previous one
(`drivers/nfc/nfct/nfct.c:20-23`). In the interrupt:

- event registers are read and cleared, and collected in an atomic for the thread;
- at SELECTED the receiver is armed (frame-delay window, receive buffer, `ENABLERXDATA`);
- at STARTED of a transmission, `MAXLEN` is restored for the next receive;
- the "activate on field" shortcut is re-armed;
- on a field detection, when the activation delay is in use, the delay timer is started
  (`drivers/nfc/nfct/nfct.c:498-503`);
- the semaphore is given.

Everything else (frame decode, clock requests, going to sleep or idle) runs in the owner thread.

**NFCT delay timer** (`drivers/nfc/nfct/nfct.c:2054-2060`). A `k_timer` whose expiry only gives
the semaphore. It times an optional delay before activation on parts with a specific erratum; the
delay is 0 by default.

All chip drivers initialise at `POST_KERNEL`, priority 80 by default
(`CONFIG_NFC_STACK_ST25R3916_INIT_PRIORITY`, `_NFCT_INIT_PRIORITY`, `_PN7160_INIT_PRIORITY`).

## One poll cycle, by context (ST25R3916, digital backend)

All of this is the pump thread inside `nfcs_process()`.

```
 nfcs_process()
   nfcs_backend_enter()
   dig wait_event loop                      subsys/nfc_stack/backend/digital/digital_backend.c:1202-1222
     next_poll due?  -> poll_once()
        claim radio (PM resume: oscillator start, blocks on IRQ semaphore)
        set mode, field on
        sleep guard time  (k_sem_take on wake: abort ends it)
        SENS_REQ ... SEL_REQ: each frame =
            busy-wait 500 us, SPI writes, block on IRQ semaphore until TXE, then RXE or timer
        found  -> return event
        nothing -> field off, release radio (PM suspend), next_poll = now + gap
     not due -> sleep on wake until next_poll or the caller's deadline
   nfcs_backend_leave()
   event callback
```

Between polls the thread sleeps and the chip is in power-down (or in wake-up mode with LPCD).
While a target is active the radio stays claimed and the field stays on; the pump is outside the
bracket between `nfcs_rw_*` calls.

On a PN7160 the same `nfcs_process()` call sleeps on the NCI core's semaphore until the
controller raises its IRQ pin; the controller polls by itself
(`subsys/nfc_stack/nci/nci_backend.c:2388`).

## One listen session, by context

Radio run (ST25R3916 or NFCT), all in the pump inside `nfcs_process()`
(`subsys/nfc_stack/ce/ce_engine.c:648-735`):

```
 nfcs_rf_listen_wait()     blocks on the chip's semaphore
   chip answers SENS_REQ / SDD / SEL by itself (no host code runs)
 <- ACTIVATED              process returns NFCS_EVT_CE_ACTIVATED
 nfcs_rf_listen_wait()
 <- DATA                   t0 = cycle counter
   dispatch -> T2T / ISO-DEP / handler     (application handler runs here)
   deadline check, nfcs_rf_listen_send()   blocks until the frame is out
   (log the frame only now)
 loop without returning, until an event the application must see
```

Controller run (PN7160): the controller answers everything up to and including ISO-DEP blocks.
The pump only sees whole APDUs as NCI data messages and sends whole responses
(`subsys/nfc_stack/core/listen_be.c:263-335`).

## Timing constraints

| Constraint | Value | Who keeps it |
|---|---|---|
| NFC-A answer on the bit grid (FDT) | Exact | The chip: ST25R3916 logic, NFCT frame-delay timer. Software cannot. |
| Latest entry into "send" after a received frame, ST25R3916 | `CONFIG_NFC_STACK_ST25R3916_LISTEN_REPLY_US`, default 4000 us, measured from the IRQ pin edge | The driver refuses a late answer (`drivers/nfc/st25r3916/st25r3916_listen.c:431-445`). |
| Same, NFCT | About 77 ms (`include/nfc_stack/drivers/nfct.h:106`) | The peripheral's FRAMEDELAYMAX and a software check. |
| NFCT receiver armed after SELECTED | 86 us | The interrupt handler. |
| ISO-DEP listen answer | The FWT the ATS announced | The engine drops a late answer (`subsys/nfc_stack/ce/ce_engine.c:402-411`). |
| Poll: gap before each NFC-A frame | 500 us busy-wait (`subsys/nfc_stack/backend/digital/digital_nfca.c:144`) | Pump. |
| Poll: wait for an answer | Chip no-response timer, value per command | Chip, with a software bound behind it. |
| Poll: guard time after field on | 5.1 ms A, 5 ms B, 20 ms F, 5 ms V | Pump sleep, rounded up by one tick. |
| Abort latency of a radio call | 30 ms (`include/nfc_stack/rf.h:90-99`) | Provider. |

Rules that follow from the table:

- Nothing is logged between receiving a listen frame and sending its answer; the frame is dumped
  afterwards (`subsys/nfc_stack/ce/ce_engine.c:610-613`). Two debug-level exceptions are in
  [findings.md](findings.md).
- Minimum times are busy-waits or chip timers. Sleeps are used only where being late by a tick is
  harmless, and they add one tick so they are never short
  (`subsys/nfc_stack/backend/digital/digital_backend.c:125-133`).
- Every exchange takes a finite timeout: `K_FOREVER` and `K_NO_WAIT` are refused
  (`subsys/nfc_stack/core/xfer_check.c:13-37`). Only `nfcs_process()` accepts `K_FOREVER`.

## Stack use

The deepest call chains run on the pump's stack. Notable frames: the NCI reset path keeps a
255-byte response buffer on the stack (`subsys/nfc_stack/nci/nci.c:1131`); the PN7160 SPI write
copies one packet into a stack buffer (`drivers/nfc/pn7160/pn7160_bus_spi.c:48-67`); the Type 4
tag layer uses about 325 bytes (`subsys/nfc_stack/tag/t4t.h:196-204`). `scripts/footprint.py`
reads the compiler's stack-usage files per profile; the numbers are in `doc/footprint.md`.

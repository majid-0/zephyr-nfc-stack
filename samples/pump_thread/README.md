<!--
Copyright (c) 2026 zephyr-nfc-stack contributors
SPDX-License-Identifier: Apache-2.0
Sources: none
-->

# pump_thread

The stack has no thread of its own. It runs in the thread that calls `nfcs_start()`, the pump, and
every other call of `stack.h` and `rw.h` must come from that thread (`-EPERM` otherwise). This
sample starts the pump in a thread of its own and hands the events to the main thread.

## How it works

- `pump_main()` calls `nfcs_start()`, then `nfcs_process()` in a loop. It also releases each target
  (`nfcs_rw_release()`), since only the pump may call the stack.
- `on_event()` is set with `nfcs_set_event_cb()` before the start. The stack calls it in the pump
  with every event; it copies the event to a `k_msgq` and does not block. A full queue drops the
  event and counts it.
- `main()` waits on the queue and prints what it receives. It never calls the stack.

The events carry a copy of the target (technology, identifier), not its pointer: the stack's
target is valid until the pump releases it.

## Recovery after -EIO

A chip fault puts the stack in `FAULT`, where only `nfcs_stop()` is legal (`stack.h`, "After
-EIO"). The pump recovers in three lines, and the stack does not restart itself:

    (void)nfcs_stop(&stack);     /* resets the chip */
    k_msleep(RESTART_WAIT_MS);
    ret = nfcs_start(&stack, &cfg);

The pump is the thread that starts the stack again, so it stays the pump.

## Build and run

On the emulated board, in QEMU:

    west build -p -b mps2/an385 samples/pump_thread -t run

No card answers the emulated chip, so the main thread reports silence:

    pump_thread: pump: start: 0
    pump_thread: app: no event in 1 s, 0 dropped

On a board with an ST25R3916 or ST25R3916B (the app uses the digital backend's poll period), give
its node the label `nfc` as `boards/mps2_an385.overlay` does. A card in the field then produces
`app: event 0, tech 0, id 4 bytes` (event 0 is `NFCS_EVT_TARGET_FOUND`).

## Files

- `src/main.c`: the whole app.
- `boards/mps2_an385.*`: the emulated chip.
- `prj.conf`: the stack, the SPI and GPIO drivers; the pump thread's 4 KiB is in `src/main.c`.

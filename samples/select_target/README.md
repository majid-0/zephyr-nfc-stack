<!--
Copyright (c) 2026 zephyr-nfc-stack contributors
SPDX-License-Identifier: Apache-2.0
Sources: none
-->

# select_target

Several cards in the field: list them, choose one, read it.

The app starts discovery with `NFCS_DISCOVERY_SELECT_MANUAL`. A poll that finds targets does not
activate one; `nfcs_process()` returns `NFCS_EVT_TARGETS_FOUND` and the stack waits in its
`CANDIDATES` state. The app then:

1. copies the candidates out with `nfcs_targets()`: technology, identifier, the protocols each
   offers;
2. chooses one with `nfcs_select()` (here: the first that offers ISO-DEP, else the first);
3. reads its NDEF message with `nfcs_rw_read_ndef()` and prints it as hex;
4. releases it with `NFCS_RELEASE_SLEEP`, so that the next poll lists the others.

Everything runs in the main thread, which is the pump of the stack.

## Build and run

On the emulated board, in QEMU:

    west build -p -b mps2/an385 samples/select_target -t run

No card answers the emulated chip, so the output is the start and the empty polls:

    select_target: start manual discovery: 0
    select_target: no target in the field (1 empty polls)

On a board with an ST25R3916 or ST25R3916B, add its node to the devicetree with the label `nfc`
(`boards/mps2_an385.overlay` shows the node) and build for the board. With two cards on the
antenna the output has one `candidate` line for each, then the choice and the message. The app
needs a radio served by the digital backend: it uses that backend's poll period.

## Files

- `src/main.c`: the whole app.
- `boards/mps2_an385.*`: the emulated chip.
- `prj.conf`: the stack, the SPI and GPIO drivers, a 4 KiB main stack.

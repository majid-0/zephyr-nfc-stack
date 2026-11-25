<!--
Copyright (c) 2026 zephyr-nfc-stack contributors
SPDX-License-Identifier: Apache-2.0
Sources: none
-->

# ce_t4t

The board is a Type 4 tag. A phone or a reader that touches the antenna reads one NDEF record, the
URI `https://example.org`.

## How it works

- `NFCS_CE_T4T_DEFINE()` defines the tag: its NFC-A identity (`struct nfcs_listen_a`), the buffer
  that holds the NDEF message, and its length. A reader that writes the message changes the buffer
  and the length.
- `main()` builds the message with the NDEF codec (`nfcs_ndef_uri_build()`, `nfcs_ndef_append()`),
  starts card emulation with `nfcs_start()` (`.listen` set, no technology to poll) and loops on
  `nfcs_process()`.
- The stack answers every frame of the reader inside `nfcs_process()`. The call returns for the
  events of the card: the field came or went, a reader activated the tag, the tag was
  deactivated, a reader wrote a message.

The identity (`SEL_RES` 20h) tells the reader that the tag speaks ISO-DEP; the NFCID1 is a value
the app chose.

## Build and run

On the emulated board, in QEMU, over the model of the NFCT:

    west build -p -b mps2/an385 samples/ce_t4t -t run

No reader faces the model, so the tag starts and waits:

    ce_t4t: message: 0, 16 bytes
    ce_t4t: start card emulation: 0
    ce_t4t: waiting for a reader (1 idle waits)

On a board with an NFCT (the nRF54LM20 development kit), build for the board; its devicetree has
the node `nfct`, which the app names:

    west build -p -b nrf54lm20dk/nrf54lm20b/cpuapp samples/ce_t4t

Hold a phone to the antenna. The phone shows the URI, and the console prints
`a reader activated the tag`.

`include/nfc_stack/ce.h` says which kinds of card each radio can emulate.

## Files

- `src/main.c`: the whole app.
- `boards/mps2_an385.*`: the model of the NFCT.
- `prj.conf`: the stack and the NFCT chip layer.

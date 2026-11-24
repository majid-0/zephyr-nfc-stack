<!--
Copyright (c) 2026 zephyr-nfc-stack contributors
SPDX-License-Identifier: Apache-2.0
Sources: none
-->

# nfct_check

Bench check of the NFCT radio on an nRF54LM20 DK
(`nrf54lm20dk/nrf54lm20b/cpuapp` or `nrf54lm20dk/nrf54lm20a/cpuapp`).

It claims the radio of the `nfct` node, starts listening as an NFC-A
listener with a fixed double-size NFCID1 (5F 01 02 03 04 05 06) and
SEL_RES 00h, and
prints every event. It answers READ with four blocks of a small Type 2 Tag
image holding an empty NDEF message, and NACKs anything else. A phone shows
an empty NFC tag; a reader shows the activation and the frames.

Build, with the nRF Connect SDK or Zephyr tree in `ZEPHYR_BASE`:

```bash
west build -b nrf54lm20dk/nrf54lm20b/cpuapp tests/hw/nfct_check
west flash
```

The log goes to the DK's first virtual COM port at 115200 baud. Do not
enable Nordic's NFC platform library in the same build: the chip layer
refuses to build with `CONFIG_NFC_PLATFORM`.

Nothing here has run on hardware yet.

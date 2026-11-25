<!--
Copyright (c) 2026 zephyr-nfc-stack contributors
SPDX-License-Identifier: Apache-2.0
Sources: none
-->

# low_power

Sleep between polls, wake on a card. The sample switches on the two parts of the power rule of
`plans/ARCHITECTURE-target.md` section 10 that an application chooses:

- **The stack state decides the radio's power.** The radio is powered only while the stack needs
  it, and is suspended (the ST25R3916: Power-down) once the stack stops. This needs runtime PM on
  the device: `CONFIG_PM_DEVICE_RUNTIME` in `prj.conf` and `zephyr,pm-device-runtime-auto` on the
  node in the overlay.
- **Low-power card detection fills the wait between polls.** With `CONFIG_NFC_STACK_POLL_LPCD`,
  on a radio that has the feature (`NFCS_RF_FEAT_LPCD` of `rf.h`), the stack holds the radio
  between two polls and spends the wait in the chip's card detection (the ST25R3916's Wake-up
  mode) instead of leaving the field idle. The next poll starts when the period ends or when
  something changes near the antenna, whichever comes first. A radio without the feature polls
  as before.

## What the app prints

`nfcs_process()` is where the sleeping happens, so each call is one sleep and its return is the
wake. The wait of 2000 ms is ten poll periods, so the radio stays in its card detection; a wait
shorter than the chip's Wake-up timer interval would only cycle the chip.

    low_power: [       0 ms] start: 0
    low_power: [       0 ms] sleep: up to 2000 ms, between polls the radio waits for a card
    low_power: [    2140 ms] wake: nothing found

A card ends the sleep early with `wake: card, tech 0, id 4 bytes`; the app then reads its NDEF
message with `nfcs_rw_read_ndef()` and releases it, and the next sleep begins.

## Build and run

On the emulated board, in QEMU:

    west build -p -b mps2/an385 samples/low_power -t run

The emulated chip models Wake-up mode (`st25r3916_emul_wake_up_*`), so the sample runs there; no
card is in its field, so every wake finds nothing. That the radio entered Wake-up mode is not seen
from the console: the `lpcd` scenario of `tests/backend/digital` checks it. The current, the
detection latency and the thresholds depend on the chip and the antenna, and are not measured by
this sample.

The app is written for a radio served by the digital backend. On a board with an ST25R3916 or
ST25R3916B give its node the label `nfc` and `zephyr,pm-device-runtime-auto`, as
`boards/mps2_an385.overlay` does.

## Files

- `src/main.c`: the whole app.
- `boards/mps2_an385.*`: the emulated chip, with runtime PM.
- `prj.conf`: the stack, runtime PM and low-power card detection.

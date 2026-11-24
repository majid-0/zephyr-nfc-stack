<!--
Copyright (c) 2026 zephyr-nfc-stack contributors
SPDX-License-Identifier: Apache-2.0
Sources: none
-->

# Card models: a card on an emulated reader, for an application's tests

`<nfc_stack/test/card_model.h>`, with `CONFIG_NFC_STACK_TEST_CARD_MODEL=y`,
puts one NFC-A card on the antenna of an emulated reader chip. The emulated
ST25R3916 (and ST25R3916B) and the emulated PN7160 present the card to their
reader, so the application's tag-handling code runs through the whole stack,
`nfcs_start()` and `nfcs_process()` to `nfcs_rw_exchange()` or
`nfcs_rw_read_ndef()`, against a card, on each chip. The same card works on
every chip.

It is test support, never part of a product image: the option needs an
emulated chip (`CONFIG_EMUL`, and the chip's emulator). Builds run on
`mps2/an385` in QEMU, with the emulated buses of `tests/support/emul_buses.dtsi`.

## The card

One of three kinds, each with an NFC-A identity (`struct nfcs_card_model_a`:
SENS_RES, SEL_RES, NFCID1 of 4, 7 or 10 bytes, and for ISO-DEP the FSCI, FWI
and historical bytes of the ATS):

| Kind | Set up with | What answers after selection |
|---|---|---|
| Type 2 tag | `nfcs_card_model_init_t2t()` | the model, from a memory image the test owns: READ, WRITE, NACK |
| Frame card | `nfcs_card_model_init_frame()` | the application's frame function, every frame (CRC_A removed); an answer of whole bytes gets CRC_A, one of 1 to 7 bits goes as it is |
| ISO-DEP card | `nfcs_card_model_init_apdu()` | the model runs RATS and the ISO-DEP blocks; the application's APDU function gets each whole command APDU |

`nfcs_card_model_t4t_apdu()` is a ready-made APDU function: a Type 4 tag with
one NDEF file (`struct nfcs_card_model_t4t`, set up with
`nfcs_card_model_t4t_init()` on a buffer that holds NLEN and the message).

A card family the application knows (its own card logic) is a frame card or
an ISO-DEP card whose function the application writes. The model itself knows
only NFC-A, Type 2 memory, ISO-DEP and the NDEF Tag Application.

## Which card is on which antenna

```c
#include <nfc_stack/rw.h>
#include <nfc_stack/stack.h>
#include <nfc_stack/test/card_model.h>

NFCS_STACK_DT_DEFINE(reader, DT_NODELABEL(nfc));

static uint8_t file[128] = {0x00, 0x03, 0xD0, 0x00, 0x00}; /* NLEN 3: an empty record */
static struct nfcs_card_model_t4t t4;
static struct nfcs_card_model card;
static const struct nfcs_card_model_a id = {
        .sens_res = {0x44, 0x00},
        .sel_res = 0x20,                /* ISO-DEP */
        .nfcid1 = {0x04, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66},
        .nfcid1_len = 7,
        .fwi = 8,
};

ZTEST(app, test_reads_the_tag)
{
        const struct nfcs_discovery_cfg cfg = {.poll_techs = NFCS_TECH_BIT(NFCS_TECH_A)};
        struct nfcs_event evt;
        uint8_t msg[64];
        size_t len;

        zassert_ok(nfcs_card_model_t4t_init(&t4, file, sizeof(file), false));
        zassert_ok(nfcs_card_model_init_apdu(&card, &id, nfcs_card_model_t4t_apdu, &t4));
        zassert_ok(nfcs_card_model_place(DEVICE_DT_GET(DT_NODELABEL(nfc)), &card));

        zassert_ok(nfcs_start(&reader, &cfg));
        zassert_ok(nfcs_process(&reader, &evt, K_SECONDS(5)));
        zassert_equal(evt.type, NFCS_EVT_TARGET_FOUND);
        zassert_ok(nfcs_rw_read_ndef(&reader, msg, sizeof(msg), &len));
        zassert_ok(nfcs_stop(&reader));

        zassert_ok(nfcs_card_model_remove(DEVICE_DT_GET(DT_NODELABEL(nfc))));
}
```

- `nfcs_card_model_place(reader, card)` puts the card on the antenna of the
  reader chip's device, in place of the card there; `NULL` or
  `nfcs_card_model_remove()` leaves it empty, and a reader then finds
  nothing. Placing and removing work while the reader polls. One card per
  antenna, one antenna per card (`-EBUSY`). A card placed again starts from
  power-up.
- `nfcs_card_model_fault()` makes the next commands go unanswered or damaged
  (after a number of good ones, for a number of them or all);
  `nfcs_card_model_stats_get()` counts field-ons, activations, frames,
  commands and faults; `nfcs_card_model_set_event_fn()` reports field on and
  off, activation and deactivation.

## Rules for the functions an application writes

The frame, APDU and event functions run inside the emulator, with its spin
lock held, on the thread that drives the chip (the thread of `nfcs_process()`
or `nfcs_rw_*()`). They compute an answer and return: no blocking, no sleep,
no call to the stack or to `card_model.h` (`nfcs_card_model_t4t_apdu()`
excepted). The answer of a frame function holds at most
`CONFIG_NFC_STACK_TEST_CARD_MODEL_FRAME_MAX` bytes; an APDU at most
`CONFIG_NFC_STACK_TEST_CARD_MODEL_APDU_MAX`.

## What differs between the chips

On the emulated ST25R3916 the model takes every frame on air and does
detection, collision resolution, selection, SLP_REQ, CRC_A, RATS and the
ISO-DEP blocks itself. On the emulated PN7160 the controller does collision
resolution and selection from the card's identity, sends the card's ATS as
its RATS response and runs ISO-DEP itself (NCI 2.0 sections 7 and 8.3): the
model sees Type 2 frames or whole APDUs, and its frame count stays 0 for an
ISO-DEP card. The application's functions see the same commands on both. A
controller powers its targets up at each poll, so the field-on count grows
with the polls there.

The header's file comment lists the choices the model makes where the
specifications leave one. Only NFC-A exists; the technology field is where
NFC-B, NFC-F and NFC-V cards will go.

## Suites that use it

- `tests/card_model/`: the model on its own, frame by frame.
- `tests/rf/st25r3916/` (`src/test_card_model.c`): the ST25R3916 radio
  provider's frames against the model.
- `tests/nci_backend/` (`src/test_card_model.c`): the NCI backend's
  operations against the model on the emulated PN7160.
- `tests/integration/card_model/`: NDEF read and write from the public API on
  a modelled Type 2 tag and a modelled Type 4 tag through both chips, with
  public headers only, as an application's test.

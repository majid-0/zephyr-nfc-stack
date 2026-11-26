<!--
Copyright (c) 2026 zephyr-nfc-stack contributors
SPDX-License-Identifier: Apache-2.0
Sources: none
-->

# Card models: a card on an emulated reader, for an application's tests

`<nfc_stack/test/card_model.h>`, with `CONFIG_NFC_STACK_TEST_CARD_MODEL=y`,
puts one card, NFC-A, and on the ST25R3916 also NFC-B, NFC-F or NFC-V, on the
antenna of an emulated reader chip. The emulated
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
NFC-A, NFC-B, NFC-F and NFC-V identities, Type 2 memory, ISO-DEP and the NDEF Tag
Application.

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
  nothing. Placing and removing work while the reader polls. One antenna per
  card (`-EBUSY`). A card placed again starts from power-up.
- `nfcs_card_model_add(reader, card)` puts a card beside the ones already on
  the antenna, and `nfcs_card_model_remove_card(card)` takes one away. The
  reader lists all of them in its discovery, so a test above the stack can
  check `nfcs_targets()` and `nfcs_select()` with a Type 2 tag and a Type 4
  tag in one field, on either chip. At most
  `CONFIG_NFC_STACK_TEST_CARD_MODEL_CARDS` cards (default 4) are on an antenna
  (`-ENOMEM` past that); `nfcs_card_model_cards()` lists them, the oldest
  first, and `nfcs_card_model_on()` is the first.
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
ISO-DEP blocks itself; with several cards each answers on its own and the
emulator shows the collision, which the reader resolves with split SDD_REQ
frames that the model answers. On the emulated PN7160 the controller does collision
resolution and selection from the card's identity, sends the card's ATS as
its RATS response and runs ISO-DEP itself (NCI 2.0 sections 7 and 8.3): the
model sees Type 2 frames or whole APDUs, and its frame count stays 0 for an
ISO-DEP card. The application's functions see the same commands on both. A
controller powers its targets up at each poll, so the field-on count grows
with the polls there.

The header's file comment lists the choices the model makes where the
specifications leave one.

## NFC-B, NFC-F and NFC-V cards

Both emulated chips also present NFC-B, NFC-F and NFC-V cards. On the
emulated PN7160 the controller answers the detection itself (SENSB_REQ and
ATTRIB, SENSF_REQ, INVENTORY_REQ) from what `nfcs_card_model_poll_res()` gives
of the card, and runs ISO-DEP on NFC-B; the model sees each later frame, or
each APDU of an NFC-B ISO-DEP card, and the host's RF_T3T_POLLING_CMD reaches
an NFC-F card as a SENSF_REQ. The table says what the model answers on the
emulated ST25R3916.

| Card | Set up with | What answers |
|---|---|---|
| NFC-B, ISO-DEP | `nfcs_card_model_init_b_apdu()` | the model: SENSB_RES (Type 4B Tag Platform), SLPB_RES, the ATTRIB response, the ISO-DEP blocks; the application's APDU function gets each command APDU |
| NFC-B, no ISO-DEP | `nfcs_card_model_init_b_frame()` | the model: SENSB_RES (Protocol_Type 0) and SLPB_RES; once selected, the application's frame function gets every other frame |
| NFC-V | `nfcs_card_model_init_v_frame()` | the model: INVENTORY_RES in 1 slot and 16 slot mode; the application's frame function gets every other command that is not addressed to another UID |
| NFC-F | `nfcs_card_model_init_f_frame()` | the model: SENSF_RES to a SENSF_REQ for SC FFFFh or the card's own, with the system code as RD for RC 01h, in the card's time slot; the application's frame function gets every other frame, LEN first, and answers LEN first |

The identity is `struct nfcs_card_model_b` (NFCID0, application data, AFI,
FSCI, FWI, and the slot the card takes, fixed instead of random),
`struct nfcs_card_model_f` (system code, NFCID2 and the 8 pad bytes as
`struct nfcs_listen_f` has them, and the time slot, 0 to 15, fixed instead of
random) or `struct nfcs_card_model_v` (UID with E0h as byte 8, DSFID). Frames
are without their CRC, which the chip adds and checks; an answer is whole
bytes.

## Suites that use it

- `tests/card_model/`: the model on its own, frame by frame.
- `tests/rf/st25r3916/` (`src/test_card_model.c`): the ST25R3916 radio
  provider's frames against the model.
- `tests/nci_backend/` (`src/test_card_model.c`): the NCI backend's
  operations against the model on the emulated PN7160.
- `tests/integration/card_model/`: NDEF read and write from the public API on
  a modelled Type 2 tag and a modelled Type 4 tag through both chips, and a
  Type 4B card, a Type B card without ISO-DEP, an NFC-F card and an NFC-V card through both
  chips, with public headers only, as an application's test.

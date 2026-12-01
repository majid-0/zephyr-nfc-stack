<!--
Copyright (c) 2026 zephyr-nfc-stack contributors
SPDX-License-Identifier: Apache-2.0
Sources: none
-->

# Changelog

All notable changes to the public API of this module are recorded here. The
layout follows [Keep a Changelog 1.1.0](https://keepachangelog.com/en/1.1.0/)
and the version numbers follow [Semantic Versioning 2.0.0](https://semver.org/spec/v2.0.0.html).

The public API is the symbols of the headers in `include/nfc_stack/` and
`include/nfc_stack/drivers/` outside `@cond INTERNAL_HIDDEN`, and the
`NFC_STACK_*` Kconfig symbols. `doc/api-symbols.txt` records them, and
`scripts/check_api.py` compares the headers and the Kconfig files with that
record. The version is `NFCS_VERSION_MAJOR`, `NFCS_VERSION_MINOR` and
`NFCS_VERSION_PATCH` in `<nfc_stack/types.h>`.

## [Unreleased]

Nothing yet.

## [1.1.1] - 2026-12-02

The first public release. The public API is that of 1.1.0; only the patch
version changes.

### Changed

- Tested against upstream Zephyr v4.5.0 (was v4.5.0-rc2); the README and the
  workflow use that version.
- Documentation: a trademark notice in the README and `NOTICE`; comments that
  quoted datasheet or specification sentences now paraphrase them, with the
  table or section number.
- The ST25R3916 driver logs the chip's IC type and revision at debug level,
  not info: the line came at every power-up of the chip, every poll period in
  `samples/tag_scan`.
- README: the Python requirements are installed before `west zephyr-export`,
  which needs them on a fresh workspace.

## [1.1.0] - 2026-11-30

### Added

- ST25R3916 and ST25R3916B devicetree properties `st,receiver-configuration`
  (Receiver configuration registers 1 to 4), `st,tx-driver` (TX driver
  register) and `st,field-detector-thresholds` (external field detector
  activation and deactivation thresholds), all optional. A declared value is
  read after Set default at power-on, written only if it differs, and logged;
  without them the registers keep their reset values, as before.
- `NFC_STACK_DIGITAL_POLL_START_MS` (default 300) and
  `NFC_STACK_DIGITAL_POLL_START_PERIOD_MS` (default 10): for the first
  300 ms after a discovery start the digital backend polls again 10 ms after a
  poll that found nothing, instead of after `NFC_STACK_DIGITAL_POLL_PERIOD_MS`.
  A card that misses the first SENS_REQ (started together with the reader),
  or whose first activations fail, is found tens of milliseconds later, not a
  period later per failed poll. GT and
  tFIELD_OFF are kept; after the window the period is unchanged. 0 turns the
  window off.
- Devicetree property `nxp,standby-disable` of the PN7160 binding: the driver
  sends CORE_SET_POWER_MODE_CMD with Mode 0x00 (Standby disabled, UM11495
  section 10.6.1) at the end of every initialisation and never switches
  Standby on again, so a crystal-clocked board does not restart its crystal
  after each session. The chip idles in Idle, not Standby, while VEN is high;
  Hard Power Down with runtime PM is unchanged. The PN7160 driver also logs
  each CORE_GENERIC_ERROR_NTF with Status E9h (crystal start retried) at
  warning level.
- `NFC_STACK_ST25R3916_LISTEN_REPLY_US` (default 4000): the ST25R3916 chip
  layer's reply window in NFC-A listen. `st25r3916_listen_send()` now returns
  `-ETIMEDOUT` and sends nothing when the answer is later than this after its
  frame, when the field went or a newer frame is pending, or when the field
  was lost while the answer was on air (before, `-EIO` or a stale answer).
  The ST25R3916 radio states it as `NFCS_RF_LIMIT_REPLY_US` for NFC-A (it was
  0), so an ISO-DEP card on it presents FWI 4 instead of 8.
- `NFC_STACK_SHELL` (default n, needs `SHELL`): the shell command `nfc` with
  `radios`, `start`, `stop`, `poll` and `read` for bringing up a board. It
  defines a stack of its own on every node a polling backend serves, so an
  application with its own stack on that node leaves it off.
- `NFC_STACK_POLL_LPCD` (default n): between two polls the radio waits in its
  low-power card detection, and a poll follows a detection or the poll period,
  whichever comes first. The digital backend uses it on a radio that has
  `NFCS_RF_FEAT_LPCD`; on one without it nothing changes.
- `st25r3916_power_cycle()`: takes an ST25R3916 or ST25R3916B through Power-down
  and back to Ready mode while the caller keeps holding it. The ST25R3916
  provider's chip reset without runtime PM uses it, so no other user can take the
  chip in between.
- PN7160 devicetree properties `nxp,tag-detector`, `nxp,tag-detector-threshold`,
  `nxp,tag-detector-fallback-count`, `nxp,techdet-after-lpcd`,
  `nxp,poll-profile` and `nxp,guard-time-nfca`: the PN7160 configures its own
  low-power card detector and poll settings from them, writing a setting only
  when the chip holds another value. With the low-power option every PN7160
  node must declare `nxp,tag-detector = "on"`, and the chip sleeps in Standby
  between its polls.
- Several cards on one antenna in the test support
  `<nfc_stack/test/card_model.h>`: `nfcs_card_model_add()` puts a card beside the
  ones there, `nfcs_card_model_remove_card()` takes one away, and
  `nfcs_card_model_cards()` lists them. The emulated reader lists them all in its
  discovery, on the emulated ST25R3916 and on the emulated PN7160, so
  `nfcs_targets()` and `nfcs_select()` can be tested above the stack.
  `nfcs_card_model_place()` is as before: one card in place of the cards there.
  `NFC_STACK_TEST_CARD_MODEL_CARDS` (default 4) bounds the cards of one antenna.
  An NFC-A card now answers split SDD_REQ frames (NVB 20h to 67h), for a reader to
  resolve a collision.
- `struct nfcs_listen_b` members `protocol_info` and `protocol_info_len`: the
  Protocol Info of SENSB_RES as on air, 3 or 4 bytes, or 0 for not stated (as in
  an identity written for 1.0.0, which builds and behaves as before). A radio
  presents a stated one or refuses the start with -ENOTSUP; another length is
  -EINVAL. On an NCI controller the host's fields of it are written (ce.h,
  "Controller").
- `NFCS_CE_APDU_A_ATS_DEFINE()` and `struct nfcs_ce_ats` (members `ta1`, `hist`,
  `hist_len`): an ISO-DEP card on NFC-A with the caller's TA(1) and historical
  bytes in its ATS. On a radio of rf.h TA(1) is sent as given and the stack stays
  at 106 kbit/s both ways; a TA(1) with the RFU bit b4 set is -EINVAL. On an NCI
  controller the historical bytes and the highest bit rate TA(1) offers are
  written to the controller, which forms TA(1). `NFCS_CE_APDU_A_DEFINE()` keeps
  TA(1) 00h.
- An NFC-F card in the test support `<nfc_stack/test/card_model.h>`:
  `struct nfcs_card_model_f` (members `system_code`, `nfcid2`, `pad`, as
  `struct nfcs_listen_f` has them, and `slot`), `nfcs_card_model_init_f_frame()`
  and, for emulated chips, `nfcs_card_model_rf_f()`. The card answers SENSF_REQ
  itself and hands every other frame, LEN first, to the application's frame
  function. The emulated ST25R3916 presents it.
- NFC-B, NFC-F and NFC-V cards of the card model on the emulated NCI controller
  (the emulated PN7160): each becomes the controller's target of its kind, so
  `nfcs_card_model_place()` and `nfcs_card_model_add()` take all four
  technologies on both emulated chips. `nfcs_card_model_poll_res()`, for
  emulated chips: what a controller's discovery reports of a card (its SENSB_RES,
  SENSF_RES or INVENTORY_RES).
- `struct nfcs_ce_ats` has a member `tb1`: the TB(1) a caller states for an APDU card of
  `NFCS_CE_APDU_A_ATS_DEFINE()`, so that an emulated card presents a stored card's FWI and
  SFGI. On a radio the stack announces its SFGI as given and the larger of its FWI and the
  one the stack would choose, so the frame waiting time announced still covers the radio's
  reply time; 0, as left out, is not stated and gives the TB(1) of today. An FWI or SFGI
  above 8 (Digital 2.3 Table 114) is -EINVAL at `nfcs_start()`. On a controller the NCI
  backend writes a stated TB(1) to LI_A_RATS_TB1 as given, with no FWI floor, and leaves the
  controller's own where none is stated.
- `struct nfcs_ce_ats` has a member `fsci`: the FSCI of T0 a caller states for an APDU
  card of `NFCS_CE_APDU_A_ATS_DEFINE()`. On a radio the stack announces it when it is
  not above the FSCI it would choose, and its own otherwise; 0, as left out, is not
  stated. 1h and Dh to Fh are -EINVAL at `nfcs_start()`. On a controller the FSCI stays
  the controller's.
- ce.h names the NFC-F listen of the ST25R3916: with `NFC_STACK_ST25R3916_LISTEN_F`
  (still off by default) `NFCS_CE_FRAME_F_DEFINE()` starts through a stack, and
  `tests/integration/st25r_ce` has a scenario in which such a profile answers the
  emulated reader. It has not run on hardware.

### Changed

- On an NCI controller (the PN7160) the ATS of an NFC-A APDU card now carries the
  profile's historical bytes (LI_A_HIST_BY), where ce.h said they were not
  presented, and every NFC-A listen start, a Type 4 tag's included, writes
  LI_A_HIST_BY and LI_A_BIT_RATE where they differ, so a card never inherits the
  last card's. For a profile without historical bytes or TA(1) these are the
  PN7160's defaults (empty, 106 kbit/s).

- `NFCS_CE_APDU_B_DEFINE()` starts on a stack whose backend is an NCI controller
  (the PN7160): the controller listens on NFC-B alone with the profile's NFCID0,
  Application Data and Protocol Info fields, runs ISO-DEP, and each command APDU
  goes to the handler. It was -ENOTSUP on every provider; it stays so on a radio of
  rf.h. A stated Protocol Info that does not say Type 4B is -EINVAL.
- On an NCI controller a Type 4 tag or NFC-A APDU card puts the Listen B parameters
  back to their defaults (NCI 2.0's, or the chip's), and an NFC-B card without a
  Protocol Info its Protocol Info fields, so nothing of an NFC-B card started before
  is presented; the first such start writes them once.
- PN7160: a listen session keeps Standby mode off, from before its discovery: the chip
  refuses the mode command once a reader has activated the card, and in Standby it may
  NACK the host, which ended a card session on the bench. It costs the Standby current
  while a card is armed.
- NFCT: `nfct_listen_start()` puts the peripheral in its sense mode and activates it
  at the first field, instead of activating it at once. A reader whose field is
  already on when the listen starts is seen once it switches the field off and on
  again. With collision resolution off (caller parity, or
  `NFC_STACK_NFCT_AUTOCOLRES_ALWAYS_ON=n`) the way back to idle or sleep activates
  again only while a field is present, and otherwise ends in the sense mode,
  reported as a field loss.
- `NFC_STACK_NFCT_CLOCK_PER_FIELD` now defaults to n: the crystal oscillator (HFXO)
  runs from listen start to listen stop, which costs its current while a listen is
  armed. Set it to y to request the crystal per field; its help says what that
  risks (doc/status.md, "NFCT without a field").
- A stack that polls can also emulate a card. On a node with a backend that listens on
  no technology (the digital backend) and a radio of rf.h, such as the ST25R3916 with
  the digital backend, `nfcs_start()` with a profile runs on the node's radio, where it
  was -ENOTSUP; a start that polls runs on the backend as before, and one run is one or
  the other. A backend that listens (an NCI controller) keeps every profile.

### Fixed

- Emulated Type 4 tag on a radio: `NFCS_EVT_CE_NDEF_WRITTEN` was reported for an
  UpdateBinary whose answer the stack could not send in time. It now comes once the 9000h
  has gone out, also when that is the block sent again on the reader's R(NAK), once per
  write, as on a controller. `ce.h` states the one rule of both paths: the data are in the
  buffer when the command arrives, the event only once its answer has gone out.
- Card emulation on a radio (ISO-DEP): an S(DESELECT) answer that the stack could no
  longer start in time put the card to sleep, so the reader's repeated S(DESELECT) went
  unanswered. The card now stays activated and answers it, as `ce.h` states (Digital 2.3
  Req 16.2.7.7).
- An NCI controller emulating an NFC-A ISO-DEP card (the PN7160) presents the NFCID1 size
  bits of SENS_RES byte 1: the backend writes them to LA_BIT_FRAME_SDD from the NFCID1
  length (a 7-byte NFCID1 read as single size before). LI_A_RATS_TC1 offers DID, as the
  stack's own ISO-DEP does on a radio, and a TB(1) the caller states goes to LI_A_RATS_TB1.
- ST25R3916 and ST25R3916B as an NFC-A card: a 4-bit answer (a Type 2 tag's ACK
  or NACK) is sent again, as ntx and nbtx with Transmit without CRC, so a Type 2
  tag on this chip is writable; `st25r3916_listen_send()` no longer returns
  -ENOTSUP for a partial last byte. Once selected the passive target now runs
  with the automatic NFC-A anticollision off (d_106_ac_a, DS13541 Table 33),
  every frame the host's, and switches it on again before Go to sense, Go to
  sleep and at the loss of the field. The 4-bit ACK the driver sent with the
  automaton left on was a damaged frame to a PN7160 and a phone; an earlier
  library on the same chip that switched it off at selection had its ACKs
  accepted. On the bench (2026-11-28) a PN7160 wrote an NTAG215 image to the
  chip's card, pages 4 to 129 read back the same, and a phone wrote an NDEF Text
  record (doc/status.md, finding 3).
- PN7160 (NCI backend): an NFC-A card profile (Type 4 tag, `NFCS_CE_APDU_A_DEFINE()`)
  now listens on NFC-A alone, its technology-based route NFC-A alone, so it no
  longer answers a reader's NFC-B poll. Read by the ST25R3916B right after a DK
  reset, such a card failed 5 of 6 times (-5): the PN7160 first activated on NFC-B,
  then every NFC-A activation ended in link loss (doc/status.md, PN7160).
- PN7160: `nfcs_rw_presence()` on an ISO-DEP card returned -ENOTCONN while the
  card was there. The chip (firmware 12.50.11) answers the R(NAK) presence check
  with the Status of NCI 2.0 section 8.3.2.5, 00h when the card answered, not with
  the 01h of UM11495 Table 73; the driver now takes 00h, so the check gives 0 for
  a card that is there and -ENOTCONN once it has gone (doc/status.md, finding 2).
  With `NFC_STACK_PN7160_POLL_CFG_LOG` the log also shows the chip's
  PA_DEVICES_LIMIT.
- NFCT: a listen that never saw a reader's field no longer fails its stop with
  -EIO and leaves every later `nfct_open()` and card start at -EIO until a reset;
  the same after the raw NFC-A card's sessions. The peripheral is no longer
  activated without a field, which it could not leave (doc/status.md, "NFCT without
  a field").
- NFCT: after a raw NFC-A listen (`NFCS_CE_RAW_A`) under a polling reader, the
  stop could still fail with -EIO and leave every later card start at -EIO until a
  reset: the peripheral stayed in RampUp after an activation in the session. The
  suspected activation is the way back to idle or sleep with caller parity, which
  triggered TASKS_ACTIVATE right after TASKS_SENSE; which one it was is not read.
  With the crystal oscillator held (the default) the
  peripheral is now activated at the field by the FIELDDETECTED_ACTIVATE shortcut
  (nRF54LM20 datasheet section 8.13.1), and that way back triggers no activation:
  it ends in the sense mode, reported as a field loss, and the reader's next field
  activates the card. A reader that keeps its field on across the way back sees the
  card once it switches the field off and on (doc/status.md, "NFCT without a field").
- NFCT: the ST25R3916 with the digital backend never found a raw NFC-A card
  (`NFCS_CE_RAW_A`, caller parity) on the NFCT, whatever its SEL_RES or NFCID1
  length. Its poll puts each card it resolves to sleep with SLP_REQ and wakes it
  with ALL_REQ in the same field, and the raw card's way back ended in the sense
  mode, deaf until the field went off and on. Automatic collision resolution now
  stays on with caller parity too (with `CONFIG_NFC_STACK_NFCT_AUTOCOLRES_ALWAYS_ON`,
  the default), so SLP_REQ takes the card to SLEEP_A and ALL_REQ wakes it; with the
  parity and CRC checks off, a frame with a wrong parity bit or CRC_A does not
  restart collision resolution (measured, doc/status.md, "NFCT raw NFC-A card under
  the ST25R3916"). The way back to the sense mode of the entry above now holds only
  with `CONFIG_NFC_STACK_NFCT_AUTOCOLRES_ALWAYS_ON=n`.
- ST25R3916 and ST25R3916B: the NFC-B poll found no card on hardware. The wait
  for an answer ended before the chip counted the card's SENSB_RES as started,
  which it does only after the answer's SoS; an NFC-B frame now waits that SoS
  too, 1824 carrier periods (Digital 2.3 Table 110) on top of the frame wait
  (doc/status.md, finding 5).
- ST25R3916 and ST25R3916B as an NFC-A card: after a Type 2 tag's WRITE the PN7160
  no longer misses the chip's cards in the rounds that follow (on the bench, 24 of
  24 rounds in 4 of 4 runs). The -ENOTSUP for a 4-bit answer that this first
  brought, and with it a read-only Type 2 tag on this chip, is superseded by the
  4-bit ACK entry above.
- PN7160 with `NFC_STACK_PN7160_TAGCMD`: a raw exchange whose short answer (a
  4-bit ACK, say) the chip coded as NCI 2.0 codes it on the Frame RF Interface,
  with a status of 11h to 17h (NCI 2.0 section 8.2.1.2, Table 129; UM11495
  section 7.1.4), gave the caller -EIO and left the stack in a fault, with the
  card dropped. `nfcs_rw_exchange()` now returns 0 with the one data byte, its
  bits above n cleared, `rx_len` 1 and `rx_last_bits` 0, as for the STATUS_OK
  form of UM11495 Table 51; an answer the chip part still does not understand
  leaves a warning with its length and status octet. This is per the documents;
  the octet was not read on the chip.
- Digital backend: a stop no longer keeps the technology of the run's last target. A
  start that then selected by hand on NFC-A reported, and judged `nfcs_select()` by, the
  NFC-B, NFC-F or NFC-V device of the run before instead of the NFC-A cards found.
- Digital backend: `nfcs_stop()` during an NFC-B, NFC-F or NFC-V poll ends it at its next
  frame or wait. The abort reached only the NFC-A activities, so the stop waited until an
  NFC-B resolution (up to 31 slots) or an NFC-V inventory (up to 32 rounds) ended by itself.
- `nfcs_start()` refused with `-ENOTSUP` or `-EINVAL` after the check for a started stack
  (such as a manual selection the backend does not offer) keeps the fault record of the run
  before, as `errors.h` states; it was cleared.
- Digital backend fault record: the first cause noted is kept (a failed release after a radio
  fault no longer replaces it), a failed field-off is noted, and a radio that refuses a call of an
  NFC-B, NFC-F or NFC-V poll (`-EINVAL`, `-ENOTSUP`) is a radio error, not "nothing answered".
- Digital backend: an absolute timeout (`K_TIMEOUT_ABS_*`) on an NFC-B, NFC-F or NFC-V exchange
  is the time left until it, as a relative one is. The raw ticks were read, so the wait was the
  radio's longest (about 20 s on the ST25R3916) or, on NFC-V, the caller's limit was ignored.
- `nfcs_rf_listen_start_b()` checks the owner and the state before the Protocol Info length,
  in the order `rf.h` states: a malformed identity on a radio the caller does not own is
  `-EBUSY`, not `-EINVAL`.

## [1.0.0] - 2026-11-25

The first release with a recorded API. The entries below say what changed for
an application, against the state of the repository on 2026-11-24.

### Added

- `NFCS_VERSION_MAJOR`, `NFCS_VERSION_MINOR` and `NFCS_VERSION_PATCH` in
  `<nfc_stack/types.h>`: 1.0.0.

Stack states and errors:

- The stack has one state at a time: stopped, discovering, holding candidates,
  active, listening, card emulation active, fault, stopping. Each call is legal
  in some of them and returns the same code in the others.
- `<nfc_stack/errors.h>` holds the one table of error codes, with what the
  caller does for each, and the order in which every call checks its
  arguments (`-EINVAL`), its calling context (`-EPERM`), its state (`-EBUSY`,
  `-EALREADY`, `-ECANCELED`) and its session (`-ENOTCONN`).
- `-EPERM`: a call made from an interrupt, from a thread other than the pump,
  or `nfcs_stop()` made from inside a card-emulation handler or the frame tap.
- The fault record: `nfcs_last_fault()`, `struct nfcs_fault` and
  `enum nfcs_fault_layer` (`NFCS_FAULT_NONE`, `NFCS_FAULT_CORE`,
  `NFCS_FAULT_BACKEND`, `NFCS_FAULT_NCI`, `NFCS_FAULT_RADIO`). It tells which
  layer first saw a fault behind `-EIO` and why. The next accepted
  `nfcs_start()` clears it.
- `nfcs_set_event_cb()` and `nfcs_event_cb`: a listener that sees every event
  `nfcs_process()` returns.
- `nfcs_set_frame_tap()` and `nfcs_frame_tap`: a trace of the frames of a
  polling session.

Several targets in the field:

- `NFCS_DISCOVERY_SELECT_MANUAL` and the new field `flags` of
  `struct nfcs_discovery_cfg`. With it a poll that finds targets activates
  none and reports `NFCS_EVT_TARGETS_FOUND` (the new field `count` of
  `struct nfcs_event`).
- `nfcs_targets()` lists the candidates (`struct nfcs_candidate`: technology,
  identifier, NFC-A and NFC-B data, the protocols on offer) and
  `nfcs_select()` activates one of them with a protocol it offers.
- `NFCS_RELEASE_FIELD_RESET`: forget the target and switch the field off for at
  least 5.1 ms, so that every card in the field starts again.
- `nfcs_rw_reactivate()`: activate the active NFC-A target again in place, for
  a card that went idle after an error.
- `nfcs_rw_t3t_poll()` with `NFCS_T3T_POLL_RES_LEN` and `NFCS_T3T_POLL_RD`:
  a SENSF_REQ while a Type 3 target is active.
- `NFCS_PROTO_NONE`: a target that offers no protocol above its technology,
  such as a Type B card without ISO-DEP. Exchanges carry its frames as they
  are and the NDEF calls return `-ENOTSUP`.
- `struct nfcs_nfcb_params`, `NFCS_NFCB_SENSB_RES_MAX`,
  `NFCS_NFCB_ATTRIB_RES_MAX` and `nfcs_target_nfcb()`: the NFC-B activation
  data of a target.

Technologies:

- The digital backend polls NFC-B, NFC-F and NFC-V after NFC-A, each when its
  `NFC_STACK_POLL_B`, `NFC_STACK_POLL_F` or `NFC_STACK_POLL_V` is set (off by
  default, as before), and the NCI
  backend polls NFC-B and NFC-V beside NFC-A and NFC-F, with the PN7160 and
  with the emulated controller. An NFC-B device that names a Type 4B Tag
  Platform is an ISO-DEP target; any other is activated with
  `NFCS_PROTO_NONE` on the digital backend.
- ST25R3916: NFC-F passive target mode (`st25r3916_listen_setup_f()`,
  `st25r3916_listen_start_f()`, `st25r3916_listen_send_f()`,
  `st25r3916_listen_tsn_refill()`, `st25r3916_listen_crc_f()`,
  `struct st25r3916_listen_f`, `ST25R3916_LISTEN_ACTIVE_F`,
  `ST25R3916_LISTEN_SLOTS_LOW`), `st25r3916_frame_image()` and
  `ST25R3916_FRAME_IMAGE_SIZE`.
- Card model (`<nfc_stack/test/card_model.h>`): NFC-B and NFC-V cards,
  `struct nfcs_card_model_b`, `struct nfcs_card_model_v`,
  `nfcs_card_model_init_b_frame()`, `nfcs_card_model_init_b_apdu()`,
  `nfcs_card_model_init_v_frame()`, `nfcs_card_model_rf_b()` and
  `nfcs_card_model_rf_v()`.

Power:

- One rule for every radio and backend: a radio is powered only while the
  stack state needs it, and is suspended otherwise in the chip's lowest-power
  state. It takes effect on a radio whose node has runtime device PM
  (`CONFIG_PM_DEVICE_RUNTIME` and `zephyr,pm-device-runtime-auto`, or
  `CONFIG_PM_DEVICE_RUNTIME_DEFAULT_ENABLE`). When `nfcs_stop()` returns the
  radio is suspended. The ST25R3916 goes to Power-down, the PN7160 to VEN low
  and the NFCT is disabled with its crystal request given back.
- `NFC_STACK_PM` and `NFC_STACK_PM_DWELL_MS`.
- PN7160 devicetree properties `nxp,standby-timeout-ms`,
  `nxp,vdd-up-microvolt`, `nxp,rf-dlma-ctrl`, `nxp,rf-dlma-rssi`,
  `nxp,rf-dlma-tx`, `nxp,rf-rext-rssi`, `nxp,rf-rfld`, `nxp,rf-nfcld` and
  `nxp,rf-dpc`.

New Kconfig symbols (each new symbol that can leave a part out defaults to `y`,
so a configuration of the baseline builds what it built before):

- `NFC_STACK_LOG_DEFAULT_LEVEL`: a log level for the modules of the stack. No
  module reads it yet; each module's own level symbol sets its level.
- `NFC_STACK_POLL`: the reader role as a whole.
- `NFC_STACK_POLL_A`: the NFC-A poll activities of the digital backend.
- `NFC_STACK_TARGETS_MAX`: how many targets one discovery holds.
- `NFC_STACK_TAG_T2T_WRITE`, `NFC_STACK_TAG_T2T_DYNAMIC`,
  `NFC_STACK_TAG_T4T_WRITE`, `NFC_STACK_TAG_T5T_WRITE` and
  `NFC_STACK_TAG_T5T_EXTENDED`: parts of the tag layers that can be left out.
- `NFC_STACK_NDEF_BUILD` and `NFC_STACK_NDEF_WKT`: the NDEF builders and the
  Text and URI records.
- `NFC_STACK_CE_T2T`: Type 2 tag emulation.
- `NFC_STACK_DIGITAL_ISODEP_CHAINING` and `NFC_STACK_DIGITAL_BUF_SIZE`.
- `NFC_STACK_NCI_BACKEND_RX_BUF_SIZE` and the hidden `NFC_STACK_NCI_ISODEP`.
- `NFC_STACK_RF_FRAME_MAX`: the largest frame of the ST25R3916 radio.
- `NFC_STACK_ST25R3916_LISTEN`, `NFC_STACK_ST25R3916_LISTEN_F` (off by
  default) and `NFC_STACK_ST25R3916_WAKE_UP`.
- `NFC_STACK_PN7160_TOTAL_DURATION_MS`, `NFC_STACK_PN7160_XTAL_RETRY_NTF` and
  `NFC_STACK_PN7160_XTAL_KICK_BOOST` (on by default).

### Changed

Errors and calling rules:

- `-EBUSY` means that the state does not allow the call, or that another user
  holds the radio. It no longer means that a second thread is inside the
  stack: such a call returns `-EPERM`.
- Every call of `<nfc_stack/stack.h>` and `<nfc_stack/rw.h>` other than
  `nfcs_stop()`, `nfcs_last_fault()`, `nfcs_start()`, `nfcs_set_event_cb()` and
  `nfcs_set_frame_tap()` must come from the pump, the thread that called
  `nfcs_start()`, and returns `-EPERM` from any other thread or from an
  interrupt. `nfcs_start()` records the pump.
- After `-EIO` the stack is in the fault state: only `nfcs_stop()` is legal,
  every other call returns `-EBUSY`, `nfcs_start()` returns `-EALREADY`, and
  `nfcs_stop()` drops any target. `nfcs_rw_release()` failing with `-EIO` no
  longer leaves the target active. This holds on the card-emulation side too.
- `nfcs_stop()` returns `-EIO` also when the radio's release failed; the step
  and its cause are in `nfcs_last_fault()`.
- `nfcs_start()` returns `-EINVAL` for an unknown flag, or a flag given with a
  card to emulate, and `-ENOTSUP` for `NFCS_DISCOVERY_SELECT_MANUAL` on a
  backend that does not offer it.
- `nfcs_rw_ndef_len()`, `nfcs_rw_read_ndef()`, `nfcs_rw_read_ndef_range()`
  and `nfcs_rw_write_ndef()` return `-ENOTSUP` for a Type 2 tag with more than
  48 data bytes or a Lock or Memory Control TLV when
  `NFC_STACK_TAG_T2T_DYNAMIC` is off, and for a Type 5 tag with 2-byte block
  addresses when `NFC_STACK_TAG_T5T_EXTENDED` is off. The writing call returns
  `-ENOTSUP` when the matching `_WRITE` symbol is off.
- `-ENOTCONN` from the NDEF calls means that the stack polls and has found no
  target, or that the target was released.

Headers:

- `enum nfcs_tech`, `NFCS_TECH_BIT()`, `NFCS_TECH_MASK` and
  `enum nfcs_protocol` moved from `<nfc_stack/stack.h>` into
  `<nfc_stack/types.h>`. `<nfc_stack/stack.h>` includes it, so code that
  includes `<nfc_stack/stack.h>` or `<nfc_stack/rf.h>` builds as before.
  `<nfc_stack/rf.h>` no longer includes `<nfc_stack/stack.h>`.
- `<nfc_stack/compat.h>` is internal and is left out of the API.
- `ST25R3916_POLL_V_FRAME_MAX` follows `NFC_STACK_RF_FRAME_MAX`: it is 127 with
  the default of 512.

Card emulation:

- ce: a Type 2 profile has a session (struct nfcs_ce_t2t_data;
  NFCS_CE_T2T_DEFINE defines it beside the profile); the dynamic lock layout is
  read from the image at nfcs_start() and kept until nfcs_stop(). A Type 2
  image whose CC is written by a reader after nfcs_start() has no dynamic lock
  bits for that run.
- `struct nfcs_ce_profile` has a new internal member, `t2t`, for that
  session (the session type is internal too). Profiles defined with
  `NFCS_CE_T2T_DEFINE()` need no change; a Type 2 profile built without it is
  refused by `nfcs_start()` with `-EINVAL`.
- A card-emulation handler and the frame tap must not call `nfcs_stop()`; it
  returns `-EPERM`.

Backends and radios:

- NCI backend: a Type 2 READ or WRITE that times out is sent once more after a
  new activation (NFC Forum Digital 2.3 Req 12.6.1.2). It is not sent again
  when a SECTOR SELECT was sent since the activation.
- NCI backend: manual selection is supported, also with one target. A chip
  with a discovery floor (the PN7160: 25 ms after a deactivation to idle) is
  not asked to discover sooner.
- The NCI backend ends a wait for an event, a reactivation and a Type 3 poll
  at its deadline.
- `nfct_open()` and `skelfe_open()` take no runtime PM reference; the holder
  of the radio takes it. `skelfe_open()` no longer powers the chip up and
  `skelfe_close()` no longer powers it down.
- The ST25R3916 and PN7160 drivers suspend the chip as the power rule says.

Kconfig:

- `NFC_STACK_RW` depends on `NFC_STACK_POLL`.
- `NFC_STACK_DIGITAL` depends on `NFC_STACK_POLL_A`.
- `NFC_STACK_POLL_B`, `NFC_STACK_POLL_F` and `NFC_STACK_POLL_V` depend on
  `NFC_STACK_DIGITAL` where they depended on `NFC_STACK_RF`; the digital
  backend polls them.
- `NFC_STACK_NFCT` selects `NFC_STACK_RF` where it depended on it.
- `NFC_STACK_NFCT_CLOCK_PER_FIELD` is on by default: the crystal is requested
  at each field detection and released at each field loss. Set it to `n` to
  hold the crystal from the start of listening to its end.
- `NFC_STACK_NCI_RX_BUF_SIZE` defaults to 516 without ISO-DEP (1032 with it).
- `NFC_STACK_ST25R3916_LISTEN_TRACE` depends on `NFC_STACK_ST25R3916_LISTEN`.
- `nxp,vdd-up-microvolt` and the PN7160 power configuration: the chip's
  transmitter voltage follows the board's supply when it is declared.

### Removed

- `NFC_STACK_PN7160_STANDBY_OFF`, which kept the PN7160 out of Standby. Use
  `nxp,standby-timeout-ms` to set the time before Standby, and the power rule
  to power the chip down between sessions.
- `NFCS_STACK_RF_DT_NAME()` of `<nfc_stack/stack.h>` (internal, hidden);
  `NFCS_RF_DT_NAME()` is now in `<nfc_stack/types.h>` and is hidden too.
- The member `pump` of the hidden state of card emulation: the pump is recorded
  by `nfcs_start()` in the stack.
- No function, type, enumerator or Kconfig symbol of the API was renamed.

### Deprecated

Nothing.

### Fixed

- PN7160 discovery after Standby or VEN low: a crystal board could retry the
  crystal's start-up kick and leave the field off for whole discovery periods.
  The driver now asks the chip for a higher voltage during the kick
  (`NFC_STACK_PN7160_XTAL_KICK_BOOST`).
- Waits of the NCI backend (discovery, reactivation, Type 3 polling) ended
  late, after their deadline.

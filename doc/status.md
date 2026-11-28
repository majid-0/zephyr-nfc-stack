<!--
Copyright (c) 2026 zephyr-nfc-stack contributors
SPDX-License-Identifier: Apache-2.0
Sources: NXP AN14518 Rev 6.0 sections 3.4.1, 5, 7.2, 7.2.1, Tables 5, 9, 10; NXP RN00185
         Rev 3.0 Table 5; NXP UM11495 Rev 1.8 Tables 98 and 101; NFC Forum Digital Protocol 2.3
         sections 6.10.1 (Table 22) and 14.8.1; ISO/IEC 14443-4:2018 section 5.2
-->

# Status

What was run, on which Zephyr tree, on which board, and what is accepted as a
limit. Bench counts and dates belong here, not in the README, the sample READMEs
or Kconfig help. A cell holds only what was run, else `not run`; `not recorded`
means it was run and the record does not say.

## Supported Zephyr versions

| Tree | Suites on QEMU | Samples build | Hardware: ST25R3916B | Hardware: PN7160 | Hardware: NFCT | Date | Commit |
|---|---|---|---|---|---|---|---|
| Upstream Zephyr 4.5.0-rc2 (the VERSION file of the tree `nfcs` builds with) | every suite, through `nfcs` | built and run in QEMU with the suites, in one Twister call (`scripts/verify.sh`) | not run | not run | not run: the image builds, the flash fails (below) | 2026-11-25 | 85c3475 |
| NCS v3.4.1 (Zephyr 4.4.2) | not run | not run | the baseline rows below (2026-11-17) and the matrix of 2026-11-25 | the 2026-11-24 rows and the matrix of 2026-11-25 | 20 rounds per reader, 0 failed (matrix); a start failed after a raw NFC-A case (finding 1, fixed 2026-11-26) | 2026-11-25 | 85c3475 |

Every footprint number (`doc/footprint.md`) comes from the upstream tree. The
rows of the baseline on hardware come from NCS v3.4.1.

NFCT per tree, 20 rounds each (`nfcbench nfct-ncs --nfct-loop --loop-plan "20:0"`,
`bench_smoke.sh`): NCS v3.4.1, ST25R3916 as reader 0 of 20 rounds failed, PN7160 0 of
20; upstream Zephyr 4.5.0, not run. The image builds with that tree and `west flash`
stops before the board is touched ("runner nrfutil received unknown arguments:
['--skip-rebuild']", run `083915-nfct-z45`); `bench_smoke.sh` is not this
repository's. So the two trees are not compared, and no hardware cell above says
the NFCT is reliable on upstream Zephyr. The earlier failures "now and then" (2026-11-23)
did not recur in these 40 rounds; they are not explained either.

The NFCT after the raw NFC-A case (finding 1 below): fixed on 2026-11-26. The cause was a
listen activated without a field, which no task stops ("NFCT without a field" below); the
runs `051808-nfct-stop` and `051935-nfct-stop-repeat` show it gone.

## Hardware matrix (three radios)

Board of every row: nRF54LM20 DK (`nrf54lm20dk/nrf54lm20b/cpuapp`) with the three radios
stacked and no card or tag on the antenna; the PN7160 is an OM27160 (firmware 12.50.11)
at VBAT 5 V, TOTAL_DURATION 100 ms, CLOCK_SEL_CFG 0x18; Zephyr tree NCS v3.4.1; commit
85c3475 (the board ran it as c7c0807, before the branch was rebased onto main; the files are the
same); date 2026-11-25. Run with `nfcbench ztest` on `tests/hw/three_radios`: the
image with the digital backend (`CONFIG_NFC_STACK_POLL_B=y`) and the image without it
(`CONFIG_NFC_STACK_DIGITAL=n`, `CONFIG_NFC_STACK_ST25R3916_LISTEN_F=y`), each a run of
its own. Each run's console starts with the chip's settings as read from the PN7160
(model, firmware, TO_BEFORE_STDBY_CFG, VDD(UP), TOTAL_DURATION, CLOCK_SEL_CFG and the
seven RF blocks of UM11495 Table 101). The rows are compared with the 5 V rows of
`plans/BASELINE.md`. Pass is the case's own PASS in the run; the case name is in the
Path column.

| Poller | Card presented by | Path (case) | Result |
|---|---|---|---|
| ST25R3916 | NFCT | Type 2 and Type 4: find, read, write, read back, release (`test_st25r_reads_nfct_type2`, `_type4`) | pass, both |
| PN7160 | NFCT | the same (`test_pn7160_reads_nfct_type2`, `_type4`) | pass, both |
| ST25R3916 | NFCT | ISO-DEP card by APDU, raw exchange (`test_apdu_card_of_nfct_read_by_st25r`) | pass; 2026-11-26 at 5129540 with the caller's ATS (TA(1) 80h, 4 historical bytes): the reader reports `75 80 80 02` and the 4 bytes from T0 on, TA(1) and the historical bytes as given (`142329-ats`) |
| PN7160 | NFCT | the same (`test_apdu_card_of_nfct_read_by_pn7160`) | pass; 2026-11-26 at 5129540, the same ATS reported (`142329-ats`) |
| both | NFCT, TA(1) 91h (212 kbit/s both ways offered) | the APDU case of the two rows above, with a local edit of the profile's TA(1) | pass, both: each reader reports TA(1) 91h, activates the card and exchanges at 106 kbit/s (`142450-ats212`); whether a reader sent a PPS is not in the console |
| ST25R3916 | NFCT | frame card, ten READs in a row (`test_frame_card_of_nfct_read_by_st25r`) | pass |
| PN7160 | NFCT | the same (`test_frame_card_of_nfct_read_by_pn7160`) | pass |
| PN7160 | NFCT | raw NFC-A card, nine rounds of find and READ (`test_zzz_raw_a_card_of_nfct_read_by_pn7160`) | pass, 9 of 9 (as on 2026-11-24); 2026-11-27: failed its stop in 4 of 4 runs at 49d5786 and 3c31ae6 and in 6 of 6 at cdfa7fe; passed 9 of 9 in 5 of 5 at fea64ee, the ST25R3916 up ("NFCT without a field") |
| ST25R3916 and PN7160 in turn | NFCT | raw NFC-A card stopped under a polling reader, 200 rounds of 1 s, each stop 0 with no fault and each next start 0 (`test_zzzzzz_nfct_stop_provoked`) | 2026-11-27: void in the 4 failing runs (the case above had left the NFCT stuck); pass, 200 of 200, in the 3 runs with a changed image (`064325-nfct-red`, `064831-nfct-red`, `065816-nfct-red`); pass, 200 of 200, in 5 of 5 runs at fea64ee (`100107-nfct-red` to `101953-nfct-red`), where the ST25R3916 found the raw card in none of its 100 rounds; at bbafe26 pass, 200 of 200, in 4 of 4 runs, the ST25R3916 finding it in each of its rounds ("NFCT raw NFC-A card under the ST25R3916") |
| ST25R3916 and PN7160 | NFCT | raw NFC-A card and frame card with the same answer, SEL_RES 00h and (with `CONFIG_NFC_STACK_NFCT_SELRES_RFU`) 08h, 7-byte NFCID1, and the raw card with a 4-byte NFCID1 under the ST25R3916: three rounds per cell of find within 5 s and ten READs (`test_zzzzzzz_nfct_raw_card_found_by_st25r`) | 2026-11-27: before the fix (b575f17) the raw card under the ST25R3916 was found in 0 of 3 rounds in each of its cells, every other cell 3 of 3 (`112022-nfct-raw`, `112543-nfct-raw-rfu`); at bbafe26 every cell 3 of 3 found and read in 4 of 4 runs (`123051-nfct-raw-proof1`, `123554-nfct-raw-proof2`, `124038-nfct-raw-proof3-rfu`, `124538-nfct-raw-proof4-rfu`) |
| ST25R3916, its radio driven directly (rf.h) | NFCT | raw NFC-A card: READs with a wrong parity bit and a wrong CRC_A, each followed by a good READ; SLP_REQ, then ALL_REQ and selection in the same field, three times (`test_zzzzzzzz_nfct_raw_frames_of_a_direct_st25r`) | 2026-11-27: before the fix every READ answered and every ALL_REQ after SLP_REQ unanswered (`115046-nfct-raw-probe0`); at bbafe26 pass in 4 of 4 runs (the four above) |
| both | NFCT | presence check, Type 2 (`test_presence_type2_*`) and Type 4 on the ST25R3916 (`test_presence_type4_st25r`) | pass: -EAGAIN while the card is there and after it went (rw.h: the backend cannot tell) |
| PN7160 | NFCT | presence check, Type 4 (`test_presence_type4_pn7160`) | fail: -ENOTCONN while the card is there (finding 2); 2026-11-27 (T-44) at a5b2e6c, after the fix of finding 2: pass in 2 of 2 runs (`144621-pair-proof-dig1`, `145113-pair-proof-dig2`) |
| PN7160 | NFCT | presence check of a Type 4 tag three times while it is there, then three times after it has gone, each printed with its return and time (`test_pn7160_presence_there_and_gone`) | 2026-11-27 (T-44): before the fix -128 six times, 2 to 3 ms there, 246 to 247 ms gone (`131757-pair`); at a5b2e6c 0, 0, 0 (2 to 3 ms) then -128, -128, -128 (246 to 247 ms), 2 of 2 runs (`144621-pair-proof-dig1`, `145113-pair-proof-dig2`) |
| both | NFCT | stop from another thread during a run of exchanges (`test_stop_during_exchange_*`) | pass: -ECANCELED after 300 ms and 303 ms |
| ST25R3916 | PN7160 | Type 4 emulation through the controller, the reader's write reaches the emulated message (`test_pn7160_presents_type4_to_st25r`) and an APDU card (`test_apdu_card_of_pn7160_read_by_st25r`) | pass, both; 2026-11-26 at 5129540 the APDU card with TA(1) 80h and 4 historical bytes: the reader reports `78 80 40 00` and the 4 bytes, the historical bytes the profile's (LI_A_HIST_BY) and TA(1) 80h formed by the controller (`142329-ats`, `142450-ats212`) |
| PN7160 | ST25R3916, listening NFC-A | Type 2, Type 4, APDU and frame cards, automatic discovery (`test_st25r_listens_type2_while_pn7160_polls`, `_type4_`, `test_apdu_card_of_st25r_read_by_pn7160`, `test_frame_card_of_st25r_read_by_pn7160`) | fail, 4 of 4 (finding 3): the Type 2 tag is found and its write fails; the other three are not found in 15 s. 2026-11-27 at 358a0eb (T-42), image without the digital backend: pass, 4 of 4, in 2 of 2 runs (`121047-st-card-p3-nodig`, `121215-st-card-p4-nodig`); then read-only, its case expecting the write to fail. 2026-11-28 at b930d92 the chip sends the 4-bit ACK (finding 3) and the case expects the write to pass and the image to hold the new message; not yet rerun |
| PN7160 | ST25R3916, listening NFC-A | a Type 2 tag and a frame card by turns, 24 rounds, a new NFCID1 each, automatic and manual discovery two rounds each in turn; find within 10 s, read (ten READs, or the NDEF message); the tag's write must fail and leave its image (`test_st25r_plain_card_found_every_round`) | 2026-11-27 (T-42): before the fix 0 of 15 and 1 of 24 (`071100-st-card`, `071538-st-card-nodig`), 0 of 24 after a power cycle (`095248-st-card-r7c`); after it 24 of 24 in 4 of 4 runs, two per image (`120048-st-card-p1` at 8ce971e, `120601-st-card-p2`, `121047-st-card-p3-nodig`, `121215-st-card-p4-nodig` at 358a0eb); found in 41 to 105 ms. 2026-11-27 (T-44) at a5b2e6c, digital image, the first run after a power cycle: 23 of 24, round 8 (manual, frame card) failed its READ after `st25r3916b@0: IRQ pin still high after 8 status reads` and `fault: layer 1, cause -5` on the card's side (`144621-pair-proof-dig1`); 24 of 24 in the run after it (`145113-pair-proof-dig2`) and in every T-44 run before: an intermittent, not read |
| PN7160 | ST25R3916 alone, manual discovery | list and choose its Type 4 tag, read, write, read back (`test_pn7160_lists_a_lone_st25r_card`) | pass |
| ST25R3916 | NFCT and PN7160 together | list both (the first list held 2), choose each in turn, read and write each, release to sleep (`test_st25r_lists_nfct_and_pn7160_and_chooses_each`) | pass |
| PN7160 | NFCT and ST25R3916 together | the same (`test_pn7160_lists_nfct_and_st25r_and_chooses_each`); the NCI backend's list holds one card, each chosen in turn | pass; 2026-11-27: fail, no list in 15 s, the backend logging `a target answered and its activation failed` every 120 ms, in 2 of 2 runs at 358a0eb (`121047-st-card-p3-nodig`, `121215-st-card-p4-nodig`) and on main at 267ad3f without T-42 (`main-nodigital`, the orchestrator's run): not caused by T-42, cause not read. 2026-11-27 (T-44): fail in every run, 9 boots at 9f342ac and a5b2e6c (finding 9, open); since the power cycle and T-43 (a5b2e6c) it fails in 6 to 16 s with lists of the ST25R3916's card alone between the `activation failed` lines, the NFCT's card never listed (`145551-pair-proof-nodig1`, `145755-pair-proof-nodig2`). It passed in 4 of 4 runs up to 2026-11-26 (`013858-hw-st25r-listen`, `083200-paths-st25r-listen`, `083455-paths-st25r-listen2`, `083655-paths-st25r-listen3`), before the bench was rewired |
| PN7160 | NFCT and ST25R3916, alone and together | five cells of three rounds, manual discovery unless said: (1) the NFCT's Type 2 tag alone, (2) the ST25R3916's Type 4 tag alone, (3) both, (4) both with automatic discovery, recorded only, (5) both, the kinds swapped; each card listed within 5 s, chosen, read, released to sleep (`test_pn7160_two_cards_cells`) | 2026-11-27 (T-44): `CELLS passed 6 of 12` in every run, 9 boots (finding 9, open): cells 1 and 2 3 of 3; cell 3 0 of 3 (the NFCT's card never listed, the ST25R3916's read); cell 4 the ST25R3916's card only; cell 5 0 of 3 (neither listed); e.g. `131547-pair`, `145551-pair-proof-nodig1`, `145755-pair-proof-nodig2` |
| PN7160 | NFCT | select of a card that left: select() returns 0 and the next exchange -ENOTCONN (`test_pn7160_select_of_a_card_that_left`) | pass, as accepted |
| PN7160 | NFCT | discovery after each sleep mode, 200 cycles each | cited from the section "Discovery after sleep" below, not measured again: VEN low 3 late and 1 absent, Standby 6 late and 7 absent, 0 NDEF timeouts in both |
| PN7160 | two NFC-A cards | restart of discovery between a Type 2 and a Type 4 card, no pause (`test_pn7160_restart_between_two_nfca_cards`) | pass |
| PN7160 | NFCT | warm start: ten stops and starts, each finds and reads (`test_pn7160_starts_after_stop`) | pass, 10 of 10; no NCI initialisation, so no CORE_RESET, between the cycles (the log has none); start call 26 to 27 ms |
| PN7160 | NFCT | VEN pulsed low for 20 ms in a session, then stop and start (`test_pn7160_reset_through_ven_in_a_session`) | pass: the read after the reset gives -EIO after the 5 s credit timeout (layer 3, `no credit back within 5000 ms`), stop returns 0, the restart finds and reads |
| each | n/a | current per state | not possible: no current measurement hands-free |
| PN7160 | ST25R3916 listening NFC-F | the find (`test_pn7160_finds_st25r_listening_nfcf`) | fail (finding 4): the PN7160 reports ten times that a target answered and its activation failed; no find in 15 s |
| ST25R3916 | PN7160 presenting a Type 4 tag over NFC-B | (`test_st25r_reads_pn7160_type4_over_nfcb`) | failed before 2026-11-26 (`115902-nfcb`, `130344-nfcb-final`: nothing found in 15 s, finding 5: the wait); pass on 2026-11-26 at ac3434b, 3 of 3 runs (`164142-nfcb-fix-1`, `164246-nfcb-fix-2`, `164424-nfcb-fix-3`): SENSB_RES `08 11 22 33 5a 6b 7c 8d 80 81 70` (the profile's NFCID0 and Application Data; Protocol Info 80h, FSCI 8, Type 4B, FWI 7, ADC 0, no DID), found in the first poll round, one APDU answered |
| ST25R3916 | PN7160 with an NFC-A APDU profile, polled on NFC-B | the NFCID0 it presents with LB_NFCID0 written back to 00000000h, notes only (`test_st25r_reads_nfcb_nfcid0_of_an_nfca_card`) | 2026-11-26 at ac3434b, the same in each of the 3 runs above: the NFC-A profile is found on NFC-B too and presents NFCID0 `00000000`, twice in one boot; the NFC-B card `08112233`; the NFC-A profile after it `00000000` again. In these readings the PN7160 presented 00000000h as written, not an NFCID0 of its own |
| each reader | NFCT | 20 rounds per tree, failed rounds counted | NCS v3.4.1: 0 of 20 for the ST25R3916 (find 30 to 1128 ms), 0 of 20 for the PN7160 (16 to 17 ms); upstream Zephyr: not run (flash fails, above) |
| NFCT | n/a | starts a card again after the raw NFC-A case (`test_zzzz_nfct_starts_again_after_raw_a`) | fail on 2026-11-25: `nfcs_start()` returns -EIO (finding 1); pass on 2026-11-26 at 6afe06f, 2 of 2 runs (`051808-nfct-stop`, `051935-nfct-stop-repeat`); fail again on 2026-11-26 at 5129540, 2 of 2 runs (`142329-ats`, `142450-ats212`): the raw case's card stop gives `fault: layer 1, cause -5` and every start after it -EIO, as finding 1 |
| NFCT | none | a Type 2 card started and stopped with no reader polling, 20 rounds, every other one stopped after 2 s; no fault recorded (`test_zzzzz_nfct_stops_without_a_field`) | 2026-11-26 at 6afe06f: pass, 20 of 20 in each of the 2 runs above, no `fault: layer 1` line in either console |
| ST25R3916 | the owner's ISO 15693 tag | NFC-V inventory and read | not possible hands-free: no radio on the kit presents NFC-V; left to mimc's final-switch ticket |
| each | NFCT | soak, 60 minutes | not run here: the final verification's |

The caller's TA(1) (ce.h, `NFCS_CE_APDU_A_ATS_DEFINE()`): with a TA(1) that offers 212 kbit/s
both ways (91h) neither reader of the kit, the ST25R3916 with this stack nor the PN7160, lost
the card, so on this bench a TA(1) above 106 kbit/s cost nothing; a reader that sends a PPS for
divisor 2 would get no answer and, if it then sends at 212 kbit/s, no card (ce.h, PPS).

Cold-start cost of the PN7160's seven RF blocks (UM11495 Table 101, read at each full
initialisation; `NFC_STACK_PN7160_POLL_CFG_LOG` lines of the console): from the line of
CLOCK_SEL_CFG to the line of DPC_CONFIG, 56.7 ms (the same in both initialisations of a run).
Of that, DLMA_RSSI (148 octets) took 16.5 ms, DLMA_TX (160 octets) 17.7 ms and DPC_CONFIG
(87 octets) 10.6 ms, 44.8 ms for the three blocks over 32 octets; the other four blocks
(12, 4, 6 and 4 octets) 2.8 to 3.4 ms each. All seven were read whole. A start after a stop
reads none of them (the row above).

### Findings of this run

1. After the raw NFC-A case (`NFCS_CE_RAW_A` on the NFCT, nine rounds read by the PN7160)
   the NFCT stack logs `fault: layer 1, cause -5` (the core, -EIO) as the case ends, and from
   then on every `nfcs_start()` of a card on it returns -EIO with the same record, until the
   board is flashed again. Seen in 5 of 5 runs, whatever ran before; every other kind of card ran
   on the NFCT many times in the same runs. Logs: `082112-paths-digital2` line 255 on;
   `084039-paths-digital-final`, case `test_zzzz_nfct_starts_again_after_raw_a`.
   Cause, found 2026-11-26: an activation of the NFCT without a field stays in RampUp and no
   task takes it out ("NFCT without a field" below). With caller parity every way back to
   idle or sleep re-activates the peripheral, and the PN7160 drops its field between rounds;
   a field that went before an activation left the listener there, and its stop and every
   later open returned -EIO. Fixed in the NFCT driver: no activation without a field. Gone in
   the runs `051808-nfct-stop` and `051935-nfct-stop-repeat` (6afe06f).
   Back on 2026-11-27 with the crystal held, in the images as built and not in the instrumented
   ones. Read through the debug probe without a change to the image: the stop's -EIO is the
   peripheral staying in RampUp for good after an activation in the session. Which activation is
   not read; the suspected one is the way back to idle or sleep with caller parity, which triggered
   TASKS_ACTIVATE right after TASKS_SENSE, and an activation by the FIELDDETECTED_ACTIVATE shortcut
   is not ruled out. Changed in the NFCT driver: the activation at the field is made by that
   shortcut, and that way back triggers no TASKS_ACTIVATE; the case passed in 5 of 5 runs at
   fea64ee ("NFCT without a field" below, where the runs and the remaining limits are).
2. The PN7160's presence check of an NFCT Type 4 card that is there returns -ENOTCONN
   (`NOTE presence pn7160 of a card that is there: -128`); the ST25R3916's returns -EAGAIN for the
   same card, which rw.h allows.
   Cause, found 2026-11-27 (T-44): the PN7160 on firmware 12.50.11 sends in
   RF_ISO_DEP_NAK_PRESENCE_NTF the Status of NCI 2.0 section 8.3.2.5, 00h STATUS_OK when the card
   answered the R(NAK) (2 ms after the command) and 03h STATUS_FAILED once it has gone (246 ms after
   it), while the driver took the Presence octet of UM11495 Table 73, 01h for a card in the field
   (`133543-pair-b-ncitrace`, the six notifications of `test_pn7160_presence_there_and_gone`; the
   card answers each R(NAK), `134046-pair-b-cedbg`). Fixed in the chip description
   (`PN7160_NAK_PRESENCE_OK` 00h) and in the emulated PN7160; on the bench 0 while the card is
   there and -ENOTCONN once it has gone, 2 of 2 runs (`144621-pair-proof-dig1`,
   `145113-pair-proof-dig2`).
3. The PN7160 with automatic discovery does not find the cards the ST25R3916 presents, except
   a Type 2 tag whose write then fails; with manual discovery it lists and reads the Type 4 tag
   of the ST25R3916 (rows above). The baseline had the Type 4 tag found in 20 ms and the
   Type 2 tag not found at all (BASELINE.md, `A:123`), so the Type 4 result is worse than the
   baseline's, and the Type 2 tag is now found but cannot be written.
   Cause, found 2026-11-27 (T-42): the ST25R3916B sends no 4-bit frame in passive target mode
   (DS13541 Table 71: nbtx applies to a bit oriented anticollision frame or to Tx without parity
   bit generation; Table 28: antcl and no_tx_par are for reader modes only, note 1), and the
   driver sent the Type 2 tag's ACK as one (nbtx 4, parity generation on); the PN7160 took it as
   a damaged frame (Status alone, -EBADMSG: the write fails). After it, with automatic and with
   manual discovery alike in the case of T-42, the PN7160 mostly did not find the chip's NFC-A
   cards in the later rounds: in the run after a power cycle none of the 23 rounds after the WRITE
   (`095248-st-card-r7c`). The misses did not always last: within one run they ended once for no
   reason seen (`071538-st-card-nodig`, rounds 16 and 17 found after 15 misses), and two runs found
   their first round although the run before had ended with the chip unseen and no power cycle
   came between (`072306-st-card-stdbg`, `073633-st-card-ncitrace`); three runs missed from their
   first round (`071538-st-card-nodig`, `072942-st-card-sttrace`, `074321-st-card-nowrite`), all
   before the bench was rewired. A power cycle ended them each time it was made. In the
   2026-11-25 run, after the Type 2 tag's failing write, the cards that followed with automatic
   discovery were not found and manual discovery listed and wrote the Type 4 tag (above). Why a
   first card was found in some runs and not in others, and why the misses ended when they did,
   is not read. With no WRITE, after a power cycle: 24 of 24 (`105229-st-card-r8-nowrite`). With no_tx_par set for the ACK (a bench probe,
   `110522-st-card-r9-probe`) the ACK was still a damaged frame (read, round 23); that no round
   was missed is inferred from the case's 2.6 s run time, since the log dropped most lines. Fixed in the
   driver: a partial last byte in passive target mode is refused (-ENOTSUP) and nothing goes out;
   the card engine leaves the frame unanswered and goes on, and a Type 2 WRITE lands only once
   its ACK is sent. What is left: the Type 2 tag of the ST25R3916B is read-only (a WRITE gets no
   answer and does not land, the reader times out), and so are its NACKs (none is sent); why the
   damaged ACK left the chip unseen in later rounds, and why that sometimes ended without a power
   cycle, is not read.
   2026-11-28, by code comparison with an earlier library on the same DK and chip, whose ACKs
   a phone accepted (an NDEF write of pages 4 to 7): it sent the same ACK (ntx 0, nbtx 4,
   parity generation on, Transmit without CRC) but switched the NFC-A automaton off
   (d_106_ac_a) at selection, which this driver did not. The driver now does the same and
   sends the 4-bit answer again (4cd7e91, b930d92). On the bench, 2026-11-28: the PN7160 wrote an
   NTAG215 image to the chip's Type 2 tag, pages 4 to 129 read back the same, and a phone wrote
   an NDEF Text record. The Type 2 tag of this chip is writable; the hardware cases now expect
   the write to pass.
4. NFC-F: the ST25R3916's listen answers the PN7160's polling (the NCI backend logs `a target
   answered and its activation failed`, once per discovery round) but no target is activated.
5. The NCI backend serves an NFC-B ISO-DEP card (`NFCS_CE_APDU_B_DEFINE()`): the PN7160 starts
   it with the profile's NFCID0, Application Data and Protocol Info fields (`nfcs_start` 0, runs
   `112500-nfcb` and `115902-nfcb`, 2026-11-26), and a phone reads it: Android NFC Tools shows an
   NFC-B tag, 7 activations in 5 minutes, no fault (`124312-nfcb-hand2`, the bench aid
   `test_a_pn7160_nfcb_card_for_a_hand_held_reader`). Before that run the PN7160 kept Standby on
   while listening and refused to leave it once a reader activated the card (STATUS_SEMANTIC_ERROR);
   a NACKed read then ended the session (`122222-nfcb-hand`); a listen session now keeps Standby
   off. The ST25R3916 polled NFC-B for 15 s and found nothing (`115902-nfcb`, `121705-nfcb-ncitrace`:
   the PN7160 configured and discovering, no activation, no notification at all), re-starting its
   chip each poll round, and again with Standby kept off (`130344-nfcb-final`): that points to the
   ST25R3916's NFC-B poll, which has never found a card, while a phone reads the PN7160's. In
   `112500-nfcb`
   the ST25R3916 answered IC type 0x00 at boot and did not start at all.
   Cause, found 2026-11-26: the wait. The chip layer loaded the No-response timer with the frame
   wait (FWTB,SENSB, 7680/fc) plus 512/fc, a start detection copied from NFC-A; the chip counts
   an NFC-B answer as started only after its SoS, so the timer ran out first. With the debug log
   (`141538-nfcb-st-dbg`) each of 72 rounds ended on I_nre 8192/fc after the ALLB_REQ, with no
   start of reception, no error and an empty FIFO; with the wait alone lengthened
   (`141806-nfcb-r2-tbpoll`) the first ALLB_REQ was answered and the case passed, and the chip
   reported the start about 630 us after the end of the frame (`142025-nfcb-r3-timing`, an upper
   bound). The modulation, the receiver and the ISO14443B registers were left at their reset
   values in all of these runs. An NFC-B frame now waits the longest SoS, 1824/fc (Digital 2.3
   Table 110), on top of the frame wait: where the chip counts an ISO14443B answer as started is
   a reading of the datasheets ("start of reception, after SOF", stated for the General purpose
   timer only, DS13541 section 4.2.6), not a stated fact.
6. Seen once, not repeated in the five runs after it: the ST25R3916 returned -77 (EBADMSG) 14 ms
   into a run of T2T READs to the NFCT's frame card (`082510-paths-digital3`, the first form of
   the stop case).
7. NFC-F polling of the ST25R3916 has not found a card on hardware either, and its frames still
   get the 512/fc start detection copied from NFC-A (`st25r3916_poll.c`,
   `ST_F_RX_START_DETECT_FC`), which finding 5 showed to be too short for NFC-B. Whether it is too
   short for an NFC-F answer (its preamble comes before the Sync bytes) is not known: no NFC-F card
   was polled on the bench. Not changed.
8. At its reset values the ST25R3916B modulates with the regulator (Auxiliary modulation setting
   dis_reg_am 0) while IO configuration 2 has act_amsink 0, a pair DS13541 Table 79 does not list
   (it pairs dis_reg_am 0 with act_amsink 1 and a 2.2 uF VDD_AM capacitor, dis_reg_am 1 with
   act_amsink 0 and 10 to 50 nF); the chip layer writes neither. The PN7160 heard the NFC-B poll
   at those values (finding 5). Not changed.
7. Warnings seen in the logs and not looked into: `Standby mode not switched off (Status
   0x06)` after the first start of each image; one `CORE_INTERFACE_ERROR_NTF, Status 0xb2,
   not handled` at the end of the raw NFC-A case; and `CORE_SET_CONFIG_CMD writes the controller's
   non-volatile memory`, logged before a full initialisation of the PN7160 three times in one run
   (`083353-paths-digital5`: at 0.093 s, 2.567 s and 11.656 s of uptime), although every value
   the log shows as stored equals the value wanted. Which parameter that command carries was
   not found; whether the EEPROM is written at those starts is not known.
9. Open (T-44, 2026-11-27): the PN7160 does not resolve the NFCT's and the ST25R3916's NFC-A
   cards when both are in its field. It sends no RF_DISCOVER_NTF at all. With the NFCT's Type 2
   tag and the ST25R3916's Type 4 tag it activates the ST25R3916's card by itself at every poll,
   while the NFCT answers SENS_REQ, starts its collision resolution and reports COLLISION, and is
   never selected (`132247-pair-a-ncitrace` line 237 on, `132522-pair-a-nfcttrace` lines 121 to
   183, `132845-pair-a-rfstdbg` lines 145 to 422). With the kinds swapped, and in
   `test_pn7160_lists_nfct_and_st25r_and_chooses_each`, it reports CORE_GENERIC_ERROR_NTF A1h
   (DISCOVERY_TARGET_ACTIVATION_FAILED, NCI 2.0 Table 129) every 120 ms and selects neither
   (`132247-pair-a-ncitrace` line 2196 on). Each card alone is listed and read in every run. Cell 3
   of `test_pn7160_two_cards_cells` failed in 9 of 9 boots, among them one with each suspect taken
   out: the NFCT's activation shortcut (`134549-pair-a-3a`), its clock per field
   (`134755-pair-a-3b`), its driver as before d26652a (`135005-pair-a-3c`) and T-42's ST25R3916
   listen (`135217-pair-a-3d`). The chip's PA_DEVICES_LIMIT reads 02h, its default (UM11495 Table
   14; `145551-pair-proof-nodig1`). The same pair was listed by the PN7160 up to 2026-11-26, before
   the bench was rewired. Not read: whether the NFCID1s of the cards matter (cell 3 and the older
   case differ in them and in their place in the boot), and what fdef4b0, 546ef54, 19311d8,
   ccecfb3 and T-42's other files (ce_engine.c, ce_t2t.c, rf_st25r3916.c) do to it; none of them
   was taken out.

## Timing (measured)

Source: the TIMING lines of `tests/hw/three_radios` on the image with the digital backend,
run `084039-paths-digital-final` (commit 85c3475, NCS v3.4.1, 2026-11-25), and for the
ST25R3916 as the card the image without it, run `083655-paths-st25r-listen3`. Every find is
the time from `nfcs_start()` to the first target, in milliseconds, with the radio stopped
before the start, so asleep in the sense of stack.h (the power rule): every find below followed
a stop.

| Technology | Poll radio | Finds | Least | Median | Largest | Radio had slept |
|---|---|---|---|---|---|---|
| NFC-A | PN7160 | 11 | 24 ms | 27 ms | 51 ms | yes, each time |
| NFC-A, 10 stops and starts | PN7160 | 10 | 43 ms | 44 ms | 44 ms | yes, each time |
| NFC-A | ST25R3916 | 6 | 32 ms | 34.5 ms | 480 ms | yes, each time |
| NFC-B, NFC-F, NFC-V | either | 0 | not measured: nothing was found (NFC-F), presented (NFC-B) or hands-free possible (NFC-V) | | | |

Over the six runs of the day with the digital backend the ST25R3916's largest find was
907 ms (its finds above 200 ms were 247, 253, 468, 472, 480, 697, 893 and 907 ms). No limit of
a standard is claimed for the time to find a card; the suite's find budget is 15 s. The
baseline's finds were 17 to 49 ms (BASELINE.md, rows 31 to 49 ms, `A:121`, `A:122`).

Reply time per emulating radio, from the stack's latency record (ce.h, Latency): the time
from the radio handing the stack the reader's frame to the stack's call to send the answer.
It is the software part only; the radio's own time on either side is not in it. Times in
microseconds; `missed` is the count of answers not sent because their latest start had passed,
0 in every row.

| Emulating radio | Kind | Answers | Least | Median | Largest | Missed |
|---|---|---|---|---|---|---|
| NFCT | APDU card (ISO-DEP) | 3 and 2 | 7 | 8 and 14 | 14 | 0 |
| NFCT | frame card (READ) | 10 | 8 | 8 | 8 | 0 |
| NFCT | Type 2 tag (NDEF read and write) | 10 | 8 | 9 | 9 | 0 |
| NFCT | raw NFC-A (READ, CRC_A and parity by the handler) | 9 | 20 | 21 | 21 | 0 |
| PN7160 | Type 4 tag | 20 | 4 | 4 | 5 | 0 |
| PN7160 | APDU card | 1 | 3 | 3 | 3 | 0 |
| ST25R3916 | Type 4 tag (image without the digital backend) | 22 | 8 | 15 | 32 | 0 |

Limits, cited. An answer after activation must come before the poller's time-out: for an
ISO-DEP card the frame waiting time of its ATS or ATQB, default FWI 4, about 4.8 ms
(ISO/IEC 14443-4:2018 section 5.2; Digital 2.3 section 14.8.1); the answer's first bit also
lies on the grid of Digital 2.3 section 6.10.1 (Table 22, FDT_A,LISTEN, n bd + 20/fc or
84/fc), which the radio keeps and the record does not contain. Every software time above is
under 0.7% of 4.8 ms.

## ST25R3916 and ST25R3916B

Board of the 2026-11-17 runs: nRF54LM20 DK (`nrf54lm20dk/nrf54lm20b/cpuapp`) with an
ST25R3916B (IC type 06h, revision 1) on ST's antenna board MB1749-B, VDD 5 V,
VDD_IO 3.3 V, SPI at 2 MHz. Tags: an NTAG213 card and an ST25TN01K sticker, both NFC
Forum Type 2 with a double-size NFCID1.

| Path | Date | Board | Zephyr tree | Commit | Result |
|---|---|---|---|---|---|
| `tests/hw/st25r3916_check`, runs 1 to 4 of its README | 2026-11-17 | the board above | NCS v3.4.1 | 60949db | Each ran to `complete`. Run 1 (nothing on the antenna) skipped the steps that need a card; runs 2 to 4 (a tag on the antenna, each alone, then both stacked) made 50 of 50 selections through two cascade levels, and the whole of step 9b, the receiver sweep and the mask scan (about 30 s). |
| `samples/tag_scan`, ISO-DEP off | 2026-11-17 | the board above | NCS v3.4.1 | 60949db | 12 minutes, both tags found and read (140 READ commands), no error, no restart. Main stack never used: 3048 of 4096 bytes. |
| `samples/ndef_rw`, ISO-DEP off | 2026-11-17 | the board above | NCS v3.4.1 | 60949db | Read a 131-byte NDEF message (Text, URI, Text) from the NTAG213. Write build: wrote its 61-byte message to the ST25TN01K, read it back equal, a phone read the three records. Main stack never used: 2976 (read build) and 2936 (write build) of 4096. |
| `samples/tag_scan`, default build (ISO-DEP on), both tags side by side | 2026-11-17 | the board above | NCS v3.4.1 | 3dae432 | The ST25TN01K was reported 155 times in about six minutes, every read complete and equal, no error, and the NTAG213 once per placement. Explanation, not seen: the backend of that commit forgot the weaker tag in polls where the chip reported no collision; that the tag missed whole polls is not excluded. The poll that goes on after each tag followed from this run. |
| `tests/hw/st25r3916_check`, both tags side by side | 2026-11-17 | the board above | NCS v3.4.1 | 3dae432 | The chip reported collisions at a later bit than the first one in which the two answers differ, both inside the 32 identifier bits and in the check byte, at its reset collision level. |
| `samples/ndef_rw`, default build | 2026-11-17 | the board above | NCS v3.4.1 | 3dae432 | Read the NTAG213 as in the first run. |
| ISO-DEP and the Type 4 tag layer against a listener emulated by the DK's own NFCT, with `samples/tag_scan` and `samples/ndef_rw` | 2026-11-17 | the board above | NCS v3.4.1 | 3dae432 | Found as ISO-DEP; a 46-byte message read, 61 bytes written and read back equal; a phone read the result. No waiting-time extension, R-block or retransmission occurred. Not a physical tag. |
| `samples/tag_scan` with both tags side by side and stacked | 2026-11-17 | the board above | NCS v3.4.1 | 98b8251 | Each tag reported once at each of two placements and not again while it lay still (about three and four and a half minutes); at the second placement the NTAG213 was reported twice within 0.75 s as the tags were put down. Every read complete and equal, no error, no restart. Main stack never used: 3040 of 4096 bytes. |
| Debug build of the same, two tags side by side | 2026-11-17 | the board above | NCS v3.4.1 | 98b8251 | After a collision the poll sent an SDD_REQ with the split byte at the first bit in which the two identifiers differ, or SEL_REQ after a collision first reported in the check byte; the second tag was found in a later round. The ST25TN01K alone was reported once in about 70 s. The debug output dropped thousands of messages: it does not show every poll. |
| `tests/hw/st25r3916_check`, both tags side by side | 2026-11-17 | the board above | NCS v3.4.1 | 98b8251 | Ran to `complete`. Step 7 got the NTAG213's answer with no collision, 10 of 10, so step 7b was skipped; its option groups were off. |
| ISO-DEP against the emulated listener again, and Type 2 tags emulated by the NFCT | 2026-11-17 | the board above | NCS v3.4.1 | 98b8251 | `samples/tag_scan` reported the listener as ISO-DEP; `samples/ndef_rw` read 46 bytes, wrote 61 and read them back equal. On a Type 2 tag whose capability container grants no write access the write was refused with `-EACCES` and no WRITE was sent; on a writable one it wrote 61 bytes and read them back equal. `samples/ndef_rw` main stack never used: 2600 of 4096 bytes (write build, after writing a Type 4 tag). |
| Bring-up timings of the chip layer (eight resumes, four runs) | 2026-11-17 | the board above | NCS v3.4.1 | not recorded | Oscillator start 517 to 582 us against a timeout of 100 ms; Adjust regulators 1707 to 2010 us and RC calibration 625 to 797 us, each against 10016 us. |
| Receiver and timing values (the 768/fc mask, the 512 carrier periods added to a wait, the receiver defaults) | 2026-11-17 | the board above | NCS v3.4.1 | not recorded | The values and their bench readings are in the comments of `st25r3916_priv.h`, `st25r3916.h`, `rf_st25r3916.c` and `digital_nfca.h`, and in `tests/hw/st25r3916_check/README.md`. |
| ST25R3916B as a listener (`st25r3916_listen.c`), PN7160 as the reader, stacked antennas | 2026-11-24 | nRF54LM20 DK, ST25R3916B and PN7160 on stacked antennas | not recorded | not recorded | With `tx_en` set in target mode the PN7160 found neither the emulated tag nor a real NTAG lying on the stack, and the ST25R3916B saw no field in 10 s (two runs). The code now sets `en` and `rx_en` without `tx_en`; no bench run with that code is recorded. |

Not run on hardware, for the ST25R3916 and ST25R3916B:

- a physical Type 4 tag; ISO-DEP's error recovery (waiting-time extensions, R-blocks,
  retransmission); a card resolved twice in one poll;
- the check application's three option groups and its corrected step 7b;
- a tag above 1 KB and the Type 2 sector selection; a physical locked or read-only tag, and a
  tag that refuses a WRITE; a tag at a distance; two tags of similar strength;
- Zephyr's device PM (`CONFIG_PM_DEVICE`, runtime PM), though the chip layer's suspend and
  resume ran, called directly by the check application;
- the ST25R3916 without the B;
- NFC-F and NFC-V poll, and NFC-V's Sub-carrier stream mode (NFC-B poll ran on 2026-11-26:
  matrix, finding 5);
- the low-power card detection (Wake-up mode);
- listening (card emulation) with the corrected set-up ran on 2026-11-25 (matrix: the PN7160
  reads the ST25R3916's Type 4 tag in manual discovery, not in automatic discovery; the
  NFC-F listen is answered and not activated); the NFC-F passive target mode;
- the initial RF collision avoidance, which the stack does not do (a stated departure).

## PN7160

| Path | Date | Board | Zephyr tree | Commit | Result |
|---|---|---|---|---|---|
| Discovery after VEN low and after Standby, 200 sessions each (below) | 2026-11-24 | nRF54LM20 DK with an OM27160, firmware 12.50.11, VBAT 5 V | not recorded | not recorded | VEN low: 3 late, 1 absent. Standby: 6 late, 7 absent. Accepted as measured. |

Run on hardware since (matrix above, 2026-11-25): card emulation of a Type 4 tag and of an
APDU card on NFC-A, read by the ST25R3916; a start without a reset after a stop, ten of ten;
NFC-F polling, which sees the ST25R3916's answer and does not activate it.

NFC-A card on NFC-B (2026-11-28, mimc DESFire 2app emulated, read by the ST25R3916B): right
after a DK reset the read failed (-5) in 5 of 6 runs, warm runs passed. Cold runs showed one
RF_INTF_ACTIVATED_NTF in mode 81h (NFC-B listen) and then about 86 NFC-A activations, each
ended by RF_DEACTIVATE_NTF with RF link loss and no data. An NFC-A profile now listens and
routes on NFC-A alone (nci_backend.h, Listen); not yet run on hardware since. The
`test_st25r_reads_nfcb_nfcid0_of_an_nfca_card` row above predates this: the NFC-A profile is
no longer found on NFC-B.

Not run on hardware: the SPI transport (it ran on the emulated chip only); NFC-B and NFC-V
polling; firmware download. (NFC-B card emulation: read by a phone and, on 2026-11-26, by the
ST25R3916, matrix and finding 5.)

### Discovery after sleep (accepted limit)

Bench: nRF54LM20 DK with an OM27160 PN7160 board (crystal, 27.12 MHz), PN7160
firmware 12.50.11, VBAT 5 V. The stack's own nRF54 NFCT emulates the Type 2 tag;
nothing else is on the antenna. The PN7160 finds the tag and reads its NDEF
message once per session; the loop runs 80 sessions with 800 ms, 80 with 5 s and
40 with 20 s between them. A find is late above 100 ms and absent when nothing is
found within 3 s.

Chip settings in these runs (read at each start): CLOCK_SEL_CFG 0x18 (crystal,
kick boost; `NFC_STACK_PN7160_XTAL_KICK_BOOST`), TOTAL_DURATION 100 ms,
ENABLE_OTHER_NTF_CFG 0x01, TO_BEFORE_STDBY_CFG 0x03e8 and XTAL_SETTINGS_CFG
`14 00 00 14` (both their defaults, UM11495 Table 98).

| Between sessions | Sessions | Late | Absent | NDEF read timeouts after a find | Largest find | Cold starts |
|---|---|---|---|---|---|---|
| VEN low (runtime device PM) | 200 | 3 (1.5%) | 1 (0.5%) | 0 | 2884 ms | 161 |
| Standby | 200 | 6 (3.0%) | 7 (3.5%) | 0 | 2885 ms | about 115 |

Measured 2026-11-24. Accepted as measured on the same day.

What fails: cold starts, i.e. sessions where the crystal starts from stopped
after VEN low or Standby. Every late or absent session that was checked was a
cold start. On a cold start the chip
reports six crystal start retries (CORE_GENERIC_ERROR_NTF 0xE9, enabled with
`NFC_STACK_PN7160_XTAL_RETRY_NTF`), which is the whole retry budget of firmware
12.50.11 (AN14518 section 7.2), and its RF_DISCOVER_RSP comes about 25 ms later
than a warm start's, about six attempts at the 3 ms maximum start-up time
(AN14518 section 5). In most cold starts the field then comes in the first
discovery loop. In 3% to 11% of them it comes only some loops later, or not
within 3 s: the "missing or deviated NFC polling" of AN14518 section 7.2.1.

Cause, as accepted: the crystal's start-up margin on this board. The one firmware
remedy, the boosted gm during the retries (CLOCK_SEL_CFG b4; AN14518 section 7.2,
RN00185 Table 5), is on and lowered the miss rate but did not remove it. The
remaining remedies are on the board: the crystal (load capacitance 10 to 12 pF,
ESR, AN14518 Tables 9 and 10), the load capacitors CL1 and CL2 (frequency offset
-5 to 0 ppm, AN14518 section 7.2), and the layout. AN14518 section 3.4.1 gives
the negative-resistance check for a crystal that does not start reliably; the
PN7160's gm is the lowest of the controllers listed in its Table 5. Keeping the
crystal running between sessions (Standby off, VEN held high) avoids the cold
start but is not the chosen design.

2026-11-28 (orchestrator's bench, OM27160, CLOCK_SEL_CFG 0x18): an alternating card and
reader soak missed 12 reads in about 640, all with the PN7160 as reader and the chip
idling into Standby after each session (crystal retries, E9h, on the restart); with
TO_BEFORE_STDBY_CFG 65535 ms 100 of 100 with no E9h (24 of 25 before, E9h at the miss). A board may now keep the chip out of
Standby with `nxp,standby-disable` (CORE_SET_POWER_MODE_CMD Mode 0x00 at each
initialisation, UM11495 section 10.6.1); not yet run on the bench.

Not tried: the XTAL_SETTINGS_CFG kick and start times. UM11495 Table 98 names the
fields, but no document gives their range, and the parameter survives a
firmware download.

## NFCT (nRF54 listener)

| Path | Date | Board | Zephyr tree | Commit | Result |
|---|---|---|---|---|---|
| NFCT emulating a Type 2 tag with SEL_RES bits 0, 3 and 4 set (`CONFIG_NFC_STACK_NFCT_SELRES_RFU`), stress and soak run | 2026-11-22 | nRF54LM20 DK | not recorded | not recorded | The peripheral sent SEL_RES 08h, 09h, 18h and 19h written this way, and two readers took them. Bench-verified, not documented by the datasheet. |
| NFCT frame-delay window: the largest window from listen start on | 2026-11-23 | nRF54LM20 DK | not recorded | not recorded | No FRAMEDELAYTIMEOUT came after the SLP_REQ, and the answers after it were not taken by the readers; the driver therefore writes the window at SELECTED and resets it on every way out (`nfct.c`). |
| NFCT emulated tag read by an ST25R3916 reader, `CONFIG_NFC_STACK_NFCT_AUTOCOLRES_ALWAYS_ON=y` | 2026-11-23 | nRF54LM20 DK | not recorded | not recorded | The reader found and read the emulated tag as a Type 2 and as a Type 4 tag (that run requested the crystal oscillator per field and had no activation delay). |
| The same with automatic collision resolution switched off at SELECTED | 2026-11-23 | nRF54LM20 DK | not recorded | not recorded | Did not work: no reader found the emulated tag (one activation in over a hundred field events). The cause is not known for that tag. With caller parity the driver used this setting until 2026-11-27; together with the way back to the sense mode of fea64ee it is why the ST25R3916 found no raw NFC-A card ("NFCT raw NFC-A card under the ST25R3916"). |
| NFCT raw NFC-A card (caller parity) with automatic collision resolution kept on while selected: frames with a wrong parity bit or CRC_A, and SLP_REQ then ALL_REQ in one field, from the ST25R3916 driven directly | 2026-11-27 | nRF54LM20 DK | NCS v3.4.1 | 593dfc4 with the change of bbafe26 as a local edit | No restart of collision resolution: each such READ was answered and the card stayed selected; SLP_REQ took it to SLEEP_A and ALL_REQ woke it, 3 of 3 (`122056-nfct-raw-probe2`, "NFCT raw NFC-A card under the ST25R3916"). |
| NFCT as the listener under the ST25R3916B reader (the 2026-11-17 runs above) and under the PN7160 (2026-11-24, above) | 2026-11-17 and 2026-11-24 | as above | see the rows above | see the rows above | As in those rows: with the ST25R3916B reader a Type 2 tag and an ISO-DEP target found, read and written; with the PN7160 a Type 2 tag found and its NDEF message read. |

Not run on hardware: the activation delay (`CONFIG_NFC_STACK_NFCT_ACTIVATE_DELAY_US`) at 1000
against 0 on a part that `nrf54l_errata_60()` marks as affected; device PM and runtime PM on
the NFCT; a reader other than the ST25R3916 and the PN7160 as the far end; the reliability of
the listener on upstream Zephyr (20 rounds per reader ran on NCS v3.4.1 only, "Supported Zephyr
versions").

### NFCT without a field

nRF54LM20 DK, NCS v3.4.1, 2026-11-26, commit 5943f0b with bench trace lines
(`CONFIG_NFC_STACK_NFCT_TRACE=y`) and readings in `quiet()` that were not kept; one boot per
reading, since a failed stop holds until a reset. A listen was started (TASKS_ACTIVATE at
listen start, as the driver did then) with the PN7160 as the reader: never polling, polling
and stopped before the card's stop, or still polling at it; each with a plain card and a raw
NFC-A card. NFCTAGSTATE values of datasheet section 8.13.14.53.

| Field at the stop | Card | Run | Readings | Stop |
|---|---|---|---|---|
| never seen | plain | `041247-t36-cell1` | 2 (RampUp) right after TASKS_ACTIVATE and before TASKS_DISABLE, EVENTS_READY 0, crystal held; still 2 at 1, 10 and 100 ms after TASKS_DISABLE; every later open 2 again | -EIO |
| never seen | raw | `041459-t36-cell4`, `041808-t36-cell6` (each boot's second listen) | the same | -EIO |
| seen and gone | plain | `041601-t36-cell3` | 0 (sense mode, FIELDLOST shortcut), EVENTS_READY 1; 0 at the first poll | 0 |
| seen and gone | raw | `041459-t36-cell4` | the same | 0 |
| present | plain | `041659-t36-cell5` | 3 (Idle), EVENTS_READY 1; 0 at the first poll | 0 |
| present | raw | `041808-t36-cell6` | the same | 0 |

Also measured, plain card, never seen: TASKS_SENSE then TASKS_DISABLE (`041342-t36-cell1-sense`),
TASKS_SENSE in place of TASKS_DISABLE (`041856-t36-cell1-senseonly`), and TASKS_GOIDLE then
TASKS_DISABLE (`042205-t36-cell1-goidle`): NFCTAGSTATE stayed 2 in each. A field that came took
the peripheral to Idle with EVENTS_READY (`041459-t36-cell4`: 2 at FIELDDETECTED, then 3).
So: activated without a field, the NFCT waits in RampUp for one, and nothing else takes it out;
from Idle and from the sense mode TASKS_DISABLE takes effect at once.

What the driver does since (6afe06f): it never triggers TASKS_ACTIVATE without a field. A listen
starts in the sense mode and is activated at the first FIELDDETECTED; the way back to idle or
sleep with collision resolution off (caller parity until bbafe26, or
`CONFIG_NFC_STACK_NFCT_AUTOCOLRES_ALWAYS_ON=n`) activates again only when FIELDPRESENT, read just
before TASKS_SENSE, showed a field, and otherwise ends in the sense mode. Accepted limits:

- A reader whose field is already on when a listen starts is not seen until it switches the field
  off and on again (the sense mode reports no field present at its start, datasheet section
  8.13.2). The readers of the matrix switch it between polling rounds.
- A field that goes between that FIELDPRESENT read and TASKS_ACTIVATE, a few microseconds of
  register writes, still leaves the peripheral in RampUp until the next field.
- With `CONFIG_NFC_STACK_NFCT_CLOCK_PER_FIELD=y` the crystal start-up (4010 us in the trace of
  `041247-t36-cell1`) comes between FIELDDETECTED and TASKS_ACTIVATE, and a field that goes within
  it has the same effect (the likely cause of the runs below; no failing run could be traced:
  every change to the image made it pass). With it (the default until 6afe06f) the raw NFC-A
  case failed in 3 of 3 runs (`045410-nfct-stop`, `050010-nfct-stop2`, `051038-nfct-stop3`);
  with the crystal held it failed in 0 of 2 (`050901-t36-heldclock`, `051152-t36-heldclock2`)
  and in 0 of 2 at 6afe06f. Held is the default since; the HFXO runs while a listen is armed.

Seen again with the crystal held, 2026-11-27 (nRF54LM20 DK, NCS v3.4.1, the bench of the matrix
with the PN7160 as the reader): at 49d5786 and 3c31ae6 `test_zzz_raw_a_card_of_nfct_read_by_pn7160`
read 9 of 9 and then failed its stop with -5 (`fault: layer 1, cause -5`), and every later NFCT
start returned -5, in 4 of 4 runs (`063902-nfct-red`, `064020-nfct-red`, `064127-nfct-red`,
`070420-nfct-red`). Which window it was is not known: each change to the image made it pass, in
1 of 1 run each, the driver's debug lines (`064325-nfct-red`), the bench trace (`064831-nfct-red`)
and a record in RAM printed only at a failed stop (`065816-nfct-red`), so no failing run printed
the state or the path. In those passing images the new case `test_zzzzzz_nfct_stop_provoked`, 200
rounds of a raw NFC-A listen of 1 s under the ST25R3916 and the PN7160 in turn, passed 200 of 200.

First change (1803683, run on the bench as 2367936 and a13fa1c before a rebase): with the crystal
held and no activation delay, the FIELDDETECTED_ACTIVATE shortcut activates the peripheral at the
field (datasheet section 8.13.1). The shortcut is on only in the sense mode: the interrupt handler
clears it at the activation and arms it again at the field loss. The raw NFC-A case passed in 5 of
5 runs of that image (`080449-nfct-red` to `081008-nfct-red`), all with the ST25R3916 answering IC
type 0x00 at boot, so its cases did not run. That proof does not stand: after two more changes
(cdfa7fe: the shortcut decided last in the handler and again at the end of each way back, and a new
selection kept after a field loss seen late) the image failed again in 6 of 6 runs, with the
ST25R3916 up and down and after its wiring was repaired (`084443-nfct-red`, `085142-nfct-red`,
`085714-nfct-red`, `092853-nfct-red`, `093410-nfct-red`, `094606-nfct-red`), and passed in 2 of 2
with the record in RAM (`085321-nfct-red`, `094125-nfct-red`): it failed and passed by the image.

The reading, without a change to the image: the NFCT registers read through the debug probe about
once a second during the run `094606-nfct-red` (`nrfutil device read --direct`, no halt). From one
second into the raw NFC-A case to its stop, while the PN7160 polled and found nothing for 15 s,
NFCTAGSTATE read 2 (RampUp), FIELDPRESENT 1, SHORTS 0x02 (FIELDLOST_SENSE alone) and INTEN the
driver's; after the stop the same state with SHORTS and INTEN 0, for good. FIELDPRESENT also read 1
with every reader stopped, so it does not show that a field was there. What the reading shows: the
stop's -EIO is `quiet()`'s, with the peripheral in RampUp after an activation in the session; it does
not show which activation. SHORTS 0x02 does not tell them apart: both the way back to idle or sleep
and the handler, after every activation by the shortcut, leave it. Sampled once a second, nothing
shows which activation came last. The suspected way in: on the way back to idle or sleep with
collision resolution off (caller parity), the TASKS_ACTIVATE the driver triggered right after
TASKS_SENSE. Section 8.13.2 gives no time between those two tasks, and NFCTAGSTATE reads Disabled
for "disabled or sense" (section 8.13.14.53), so the driver cannot see when the sense mode is
reached. An activation by the shortcut that stuck in RampUp is not ruled out; if that was it, the
change below leaves that path in place. 7da7723 has the same TASKS_SENSE and TASKS_ACTIVATE in its
way back and passed plain in 6 of 6, so why images pass or fail is not explained. Whether the
failures of the unfixed image above came the same way was not read.

What the driver does since (fea64ee; since bbafe26 only with
`CONFIG_NFC_STACK_NFCT_AUTOCOLRES_ALWAYS_ON=n`, "NFCT raw NFC-A card under the ST25R3916"): with
caller parity and the shortcut, the way back to idle or sleep triggers no TASKS_ACTIVATE. It ends in the sense mode with collision resolution on and the
shortcut armed, is reported as a field loss, and the reader's next field activates the peripheral.
With it, in 5 of 5 runs at fea64ee with the ST25R3916 up (`100107-nfct-red`, `100604-nfct-red`,
`101039-nfct-red`, `101516-nfct-red`, `101953-nfct-red`): the raw NFC-A case 9 of 9 each, the NFCT
started again after it, the no-field case 20 of 20, `test_zzzzzz_nfct_stop_provoked` 200 of 200
each (1000 stops under a polling reader, half of them while it polled), and no NFCT fault. That
is one more plain image that passes, and earlier ones passed and failed by the image, so these runs
do not prove that the change is what stopped the failure. If it still happens, a caller gets -EIO
from the stop and from every later open and start, until a reset: the driver has no way out of
RampUp (no task leaves it, measured in T-36; in the samples a polling reader did not free it in 15 s
before the stop, and a stopped NFCT was not read under a reader). Limits that remain:

- A reader that keeps its field on across the way back (after SLP_REQ, or an answer with
  NFCT_SEND_THEN_*) does not see the card until it switches the field off and on: the sense mode
  reports no field that is present (section 8.13.2). The ST25R3916 with the digital backend keeps
  it on within a poll, from its SLP_REQ to the ALL_REQ of the activation, so it never found a raw
  card this way. Since bbafe26 this way back is taken only with
  `CONFIG_NFC_STACK_NFCT_AUTOCOLRES_ALWAYS_ON=n` ("NFCT raw NFC-A card under the ST25R3916").
- With `CONFIG_NFC_STACK_NFCT_AUTOCOLRES_ALWAYS_ON=n` and no caller parity, the way back still
  triggers TASKS_ACTIVATE after TASKS_SENSE when FIELDPRESENT showed a field, as above; that setting
  is off by default and found no card on the bench (the matrix).
- A field that comes back before the shortcut is armed again, within the interrupt handler's
  microseconds after a FIELDLOST or between TASKS_SENSE and the arming on the way back without a
  field, is not seen until it goes and comes again. The peripheral stays in the sense mode, so the
  stop still works. The handler takes the sense mode from NFCTAGSTATE read at the FIELDLOST, after
  the FIELDLOST_SENSE shortcut (a direct link, datasheet section 8.1.9); no bench run read it there.
- With `CONFIG_NFC_STACK_NFCT_CLOCK_PER_FIELD=y` or an activation delay there is no shortcut: the
  owner thread activates at FIELDDETECTED. With `CONFIG_NFC_STACK_NFCT_AUTOCOLRES_ALWAYS_ON=n` the
  way back with caller parity then still triggers TASKS_ACTIVATE after TASKS_SENSE when
  FIELDPRESENT showed a field, the suspected way in. Since bbafe26, with the default (=y), a raw
  card's way back is GOIDLE or GOSLEEP whatever the clock or delay setting, with no TASKS_SENSE or
  TASKS_ACTIVATE ("NFCT raw NFC-A card under the ST25R3916").
- A late field loss that keeps a new selection drops a frame of that selection received before the
  owner thread woke, and nothing arms the receiver again: the listener is selected and does not
  hear the reader until the next field.

### NFCT raw NFC-A card under the ST25R3916

nRF54LM20 DK, NCS v3.4.1, 2026-11-27, the bench of the matrix. Seen first in another project's
run on 2026-11-27: the ST25R3916B with the digital backend found none of twelve MIFARE Classic
cards that the NFCT presented as raw NFC-A cards, and the PN7160 found the same cards. That run's
commit predates fea64ee; why its reader missed the card there was not read here.

On this branch before the fix (b575f17, the way back of fea64ee), `test_zzzzzzz_nfct_raw_card_found_by_st25r`:
the ST25R3916 found the raw card in no round, with SEL_RES 00h and 08h and with a 7- and a 4-byte
NFCID1; it found the frame card with the same identity and answer in every round, and the PN7160
found and read both (`112022-nfct-raw`, `112543-nfct-raw-rfu`). So the card kind decides it, not
SEL_RES or the NFCID1 length. It failed the same way with each reading on, one per run:
- The reader (`CONFIG_NFC_STACK_DIGITAL_LOG_LEVEL_DBG=y`, `113113-nfct-raw-digdbg`): SENS_REQ
  answered with SENS_RES 44h 00h, SLP_REQ, collision resolution of one device, which it put to
  sleep, then the ALL_REQ of the activation in the same field unanswered (`activate: ALL_REQ failed
  (-116)`), every poll.
- The card (`CONFIG_NFC_STACK_NFCT_TRACE=y`, `113708-nfct-raw-trace`; driver debug lines,
  `114319-nfct-raw-nfctdbg`): the NFCT was selected, received the SLP_REQ, and the way back took
  it to the sense mode in 45 us (TASKS_SENSE, NFCTAGSTATE 0); its next event was the next poll's
  field about 204 ms later. In the sense mode it does not see a field that is already on (datasheet
  section 8.13.2), so it could not answer that ALL_REQ.
- The PN7160 selects the card once per field, sends its frames, and sends SLP_REQ only when it
  releases the card; it never needs the card to answer in the same field after a sleep.

The cause: with caller parity the driver switched automatic collision resolution off at SELECTED,
and since fea64ee that way back ends in the sense mode, deaf until the field goes off and on,
while the digital backend's poll sleeps each card it resolves and wakes it with ALL_REQ in the same
field (Activity 2.3 sections 9.3 and 9.4). In `test_zzzzzz_nfct_stop_provoked` the ST25R3916 found
the raw card in each of its 100 rounds in the images before fea64ee (`064325-nfct-red`,
`094125-nfct-red`) and in none since (`100107-nfct-red`, `112022-nfct-raw`).

The question the driver had left open, run with the change as a local edit and the bench trace
(`122056-nfct-raw-probe2`): with collision resolution kept on and the receive configuration
without parity and CRC checks (caller parity), the ST25R3916 driven directly sent READs with a
wrong parity bit and with a wrong CRC_A. Each was answered, the good READ after each was answered,
and no AUTOCOLRESSTARTED came: such a frame does not restart collision resolution. SLP_REQ took the
NFCT to SLEEP_A (SLEEPSTATE 1) and ALL_REQ woke it and it was selected again, 3 of 3.

What the driver does since (bbafe26): with `CONFIG_NFC_STACK_NFCT_AUTOCOLRES_ALWAYS_ON` (the
default) collision resolution stays on with caller parity too, and the way back is GOIDLE or
GOSLEEP, with no TASKS_SENSE or TASKS_ACTIVATE. The raw kind no longer takes the suspected RampUp
way in of "NFCT without a field", and the sense-mode way back of fea64ee stays only for
`CONFIG_NFC_STACK_NFCT_AUTOCOLRES_ALWAYS_ON=n`. In 4 of 4 runs at bbafe26 (two plain, two with
`CONFIG_NFC_STACK_NFCT_SELRES_RFU=y`; `123051-nfct-raw-proof1`, `123554-nfct-raw-proof2`,
`124038-nfct-raw-proof3-rfu`, `124538-nfct-raw-proof4-rfu`) every cell passed 3 of 3, the direct
case passed, and the other NFCT cases came out as before: the raw NFC-A case 9 of 9, the starts
and stops of the zzzz and zzzzz cases, `test_zzzzzz_nfct_stop_provoked` 200 of 200, both frame
cases, no `fault: layer 1`. Limits:

- Only a wrong parity bit in byte 0 and a wrong CRC_A were sent; a MIFARE Classic exchange, whose
  parity bits are encrypted, was not run.
- With `CONFIG_NFC_STACK_NFCT_AUTOCOLRES_ALWAYS_ON=n` a raw card is still not found by a reader that
  wakes it in the same field.

## Unverified

Claims the README made that no dated comment or commit supports. They are not asserted
anywhere now.

- The README said that on the bench PN7160 firmware 12.50.05 missed or was slow to find a tag
  after Standby (11 of 36 rounds) and 0 of 36 with Standby off, and cited this file. This file
  held no such rows, the firmware is not the one of the measured rows (12.50.11), and the option
  that kept the chip out of Standby was removed in 1.0.0 (`CHANGELOG.md`).
- The README said that the first discovery after a resume starts from a full boot, about 50 ms
  from VEN high to RF_DISCOVER_CMD, and that such starts found the tag at the normal time 4 of 4
  with Standby off. No dated record.
- The commit and the Zephyr tree of the runs of 2026-11-22, 2026-11-23 and 2026-11-24 are not
  recorded in the comments that cite them.
- The stack figures of the README (676 and 652 bytes, 900 bytes, 1092 and 1076 bytes) and of the
  samples (836 and 1252 bytes) came from static analyses; only the never-used figures of the
  runs above were measured on a board.
- The README said that the NFCT, the NCI core, the PN7160 part and card emulation had never run
  on hardware. The rows above show that the NFCT as a listener and the PN7160 as a reader ran
  on 2026-11-22 to 2026-11-24; the statement is replaced by the lists of what has not run.

## Sample bench procedures

What to run and what to send back, moved from the sample READMEs. Builds are in each sample's
README.

### `samples/tag_scan`

One run, from reset, with two different Type 2 tags A and B; keep each step until at least one
summary line has come after it: (1) nothing on the antenna; (2) tag A alone, flat on the
antenna, held still; (3) A and B together; (4) A taken away, B left in place; (5) A put back
next to B. Send the whole console log from the boot banner on, when each step was done (uptimes
or "after the Nth summary line"), which tags A and B are, the board, how the chip is supplied
(VDD, VDD_IO) and the overlay.

Type 4 cards: C is an NFC Forum Type 4 tag of type A, D a second ISO-DEP card of type A (an
access or transit card will do), A one of the Type 2 tags. One run from reset with the debug
lines of `nfcs_l2_digital` on: (1) nothing; (2) C alone, flat and still (expected one `found:`
line with `protocol ISO-DEP`, the `is an ISO-DEP target: activated, no command sent` line and
`release SLEEP: 0 OK`, then only summary lines); (3) C taken away and put back (found again
under a new tag number); (4) D alone, then away; (5) C and A together; (6) a phone holding a
card over the antenna, if one is at hand (a random identifier is likely). Send the whole log,
when each step was done, what C and D (and the phone) are, the board, the supply and the
overlay.

### `samples/ndef_rw`

One run per step, each from reset and with its own log; keep a tag still until a summary line
has come after it: (a) a tag a phone has written, read only, default build; (b) with
`CONFIG_NDEF_RW_WRITE=y`, a blank formatted Type 2 tag, then hold it to a phone with a generic
NFC tool, and repeat with the tag from (a) if its message may be lost; (c) a tag of more than
1 KiB, read only and then with the write option; (d) a read-only tag with the write option: the
write must be refused with `-EACCES` and leave the tag as it was. Send the whole log, the tag
(product name or chip, memory size) and what the phone wrote or showed, the build options, the
board and the overlay.

Type 4 tags, with `CONFIG_NFC_STACK_TAG_T4T_LOG_LEVEL_DBG=y` and
`CONFIG_NFC_STACK_DIGITAL_LOG_LEVEL_DBG=y`. Cards: C a Type 4A tag a phone can write, E a blank
Type 4A tag or one whose message may be lost, D an ISO-DEP card that is not an NDEF tag (steps 1
to 3 only, never with the write option), R a read-only Type 4A tag. Steps: (1) default build,
card C, written by a phone first (expected `read: 0 OK` and the message in hex); (2) default
build, card D (expected `read: -2 ENOENT`, then `release SLEEP: 0 OK`); (3) default build with
`CONFIG_NDEF_RW_MSG_SIZE=16`, card C with a message longer than 16 bytes (expected `-122
EMSGSIZE` with that length); (4) write option, card E (expected `write 61 bytes: 0 OK`, `read
back: 0 OK`, `compare: match`; present it again and its first read shows the sample's message,
then hold it to a phone); (5) write option, card R if there is one (expected `-13 EACCES`, tag
unchanged). With the write option every tag that reads cleanly is overwritten: keep every card
that matters away from the antenna in steps 4 and 5.

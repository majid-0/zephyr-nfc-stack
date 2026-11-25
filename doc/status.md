<!--
Copyright (c) 2026 zephyr-nfc-stack contributors
SPDX-License-Identifier: Apache-2.0
Sources: NXP AN14518 Rev 6.0 sections 3.4.1, 5, 7.2, 7.2.1, Tables 5, 9, 10; NXP RN00185
         Rev 3.0 Table 5; NXP UM11495 Rev 1.8 Table 98
-->

# Status

What was run, on which Zephyr tree, on which board, and what is accepted as a
limit. Bench counts and dates belong here, not in the README, the sample READMEs
or Kconfig help. A cell holds only what was run, else `not run`; `not recorded`
means it was run and the record does not say.

## Supported Zephyr versions

| Tree | Suites on QEMU | Samples build | Hardware: ST25R3916B | Hardware: PN7160 | Hardware: NFCT | Date | Commit |
|---|---|---|---|---|---|---|---|
| Upstream Zephyr 4.5.0-rc2 (the VERSION file of the tree `nfcs` builds with) | every suite, through `nfcs` | built and run in QEMU with the suites, in one Twister call (`scripts/verify.sh`) | not run | not run | not run | 2026-11-24 | not recorded |
| NCS v3.4.1 (Zephyr 4.4.2) | not run | not run | the baseline rows below (2026-11-17) | the 2026-11-24 rows below | the 2026-11-22 to 2026-11-23 rows below | see the rows | see the rows |

Every footprint number (`doc/footprint.md`) comes from the upstream tree. The
rows of the baseline on hardware come from NCS v3.4.1.

Open limit: the NFCT listener failed now and then on the bench, on both trees,
with no proven cause. It is not counted per tree yet; the hardware-matrix work
will count it. Until it has, no hardware cell above says the NFCT is reliable.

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
- NFC-B, NFC-F and NFC-V poll, and NFC-V's Sub-carrier stream mode;
- the low-power card detection (Wake-up mode);
- listening (card emulation) with the corrected set-up, and the NFC-F passive target mode;
- the initial RF collision avoidance, which the stack does not do (a stated departure).

## PN7160

| Path | Date | Board | Zephyr tree | Commit | Result |
|---|---|---|---|---|---|
| Discovery after VEN low and after Standby, 200 sessions each (below) | 2026-11-24 | nRF54LM20 DK with an OM27160, firmware 12.50.11, VBAT 5 V | not recorded | not recorded | VEN low: 3 late, 1 absent. Standby: 6 late, 7 absent. Accepted as measured. |

Not run on hardware: the SPI transport (it ran on the emulated chip only); card emulation
(emulated chip only); a start without a reset after Standby (emulated chip only); NFC-B, NFC-F
and NFC-V polling; firmware download.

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

Not tried: the XTAL_SETTINGS_CFG kick and start times. UM11495 Table 98 names the
fields, but no document gives their range, and the parameter survives a
firmware download.

## NFCT (nRF54 listener)

| Path | Date | Board | Zephyr tree | Commit | Result |
|---|---|---|---|---|---|
| NFCT emulating a Type 2 tag with SEL_RES bits 0, 3 and 4 set (`CONFIG_NFC_STACK_NFCT_SELRES_RFU`), stress and soak run | 2026-11-22 | nRF54LM20 DK | not recorded | not recorded | The peripheral sent SEL_RES 08h, 09h, 18h and 19h written this way, and two readers took them. Bench-verified, not documented by the datasheet. |
| NFCT frame-delay window: the largest window from listen start on | 2026-11-23 | nRF54LM20 DK | not recorded | not recorded | No FRAMEDELAYTIMEOUT came after the SLP_REQ, and the answers after it were not taken by the readers; the driver therefore writes the window at SELECTED and resets it on every way out (`nfct.c`). |
| NFCT emulated tag read by an ST25R3916 reader, `CONFIG_NFC_STACK_NFCT_AUTOCOLRES_ALWAYS_ON=y` | 2026-11-23 | nRF54LM20 DK | not recorded | not recorded | The reader found and read the emulated tag as a Type 2 and as a Type 4 tag (that run requested the crystal oscillator per field and had no activation delay). |
| The same with automatic collision resolution switched off at SELECTED | 2026-11-23 | nRF54LM20 DK | not recorded | not recorded | Did not work: no reader found the emulated tag (one activation in over a hundred field events). The cause is not known. |
| NFCT as the listener under the ST25R3916B reader (the 2026-11-17 runs above) and under the PN7160 (2026-11-24, above) | 2026-11-17 and 2026-11-24 | as above | see the rows above | see the rows above | As in those rows: with the ST25R3916B reader a Type 2 tag and an ISO-DEP target found, read and written; with the PN7160 a Type 2 tag found and its NDEF message read. |

Not run on hardware: the activation delay (`CONFIG_NFC_STACK_NFCT_ACTIVATE_DELAY_US`) at 1000
against 0 on a part that `nrf54l_errata_60()` marks as affected; device PM and runtime PM on
the NFCT; a reader other than the ST25R3916 and the PN7160 as the far end; the reliability of
the listener (the open limit under "Supported Zephyr versions").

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
lines of `nfc_stack_digital` on: (1) nothing; (2) C alone, flat and still (expected one `found:`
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

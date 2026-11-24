<!--
Copyright (c) 2026 zephyr-nfc-stack contributors
SPDX-License-Identifier: Apache-2.0
Sources: NXP AN14518 Rev 6.0 sections 3.4.1, 5, 7.2, 7.2.1, Tables 5, 9, 10; NXP RN00185
         Rev 3.0 Table 5; NXP UM11495 Rev 1.8 Table 98
-->

# Hardware status

What the stack does on real hardware, measured on the bench, and the limits that
are accepted. Bench counts belong here, not in Kconfig help.

## PN7160: discovery after sleep (accepted limit)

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

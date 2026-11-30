<!--
Copyright (c) 2026 zephyr-nfc-stack contributors
SPDX-License-Identifier: Apache-2.0
Sources: ST DS12484 Rev 8 and DS13541 Rev 11 (DS13541 section 4.2.12 and Table 7 for the AWS rows); NFC Forum Digital Protocol 2.3; NFC Forum Activity 2.3; NFC Forum Digital Protocol 1.0 (the Type 2 NACK value)
-->

# st25r3916_check

A one-shot hardware check of the ST25R3916 / ST25R3916B chip layer. It runs
once from `main()`, prints a log, and ends with the line
`st25r3916_check: complete`. It is not a test suite: it passes nothing and
fails nothing. The log is meant to be read by someone who has only the log.

It calls the chip layer's internal interface (`<nfc_stack/drivers/st25r3916.h>`,
`st25r3916_bus.h` and the others in `drivers/nfc/st25r3916/`), as the chip
layer's tests do.

## What the log answers

| Step | What it does | What the log shows |
|---|---|---|
| top | Build facts | Node, compatible, SPI bus and `spi-max-frequency`, IRQ pin, supply mode, system tick rate, hardware cycle rate, device PM configuration, the driver's chosen timeouts, the frame timing used |
| 1 | Device ready, identity | `device_is_ready()`, the IC identity register, type and revision code |
| 2 | Resume, timed | How the build resumes, how long the whole resume took (cycles and µs), the driver's debug line with each wait of the resume next to its timeout, then Operation control, IO configuration 1 and 2, Regulator voltage control, Regulator display, Auxiliary display, Mode definition, the four mask registers |
| 3 | `st25r3916_nfca_setup()` | Mode definition, Bit rate, ISO14443A settings, Auxiliary definition, Mask receive timer, No-response timer 1 and 2, Timer and EMV control; then the `regdump:` lines (below) |
| 4 | Stop all activities alone | Mode definition before and after, with nfc_ar decoded (section 4.4.2 of both datasheets says two different things about this) |
| 5 | Field on | Operation control and Auxiliary display, then the guard time GT_A (5.1 ms); then the `regdump:` lines again |
| 6 | REQA ×20, each after the field was off for tFIELD_OFF (5.1 ms) and on again for GT_A | Return code and answer of each, totals per return code, how many had something on air |
| 7 | One WUPA, then SDD_REQ cascade level 1 ×10 | Return code, answer, `rx_len`, `rx_last_bits`, collision and the position the chip gives for it |
| 7b | Only after a collision in step 7: resolve it under each reading of the position | For each reading: either the SDD_REQ sent, the raw answer, the cascade level joined under two layouts of the split byte and the BCC verdict; or, for a position in the BCC, the SEL_REQ sent with the four bytes received, its answer and whether its cascade bit agrees with the CT; or why it was not tried. Then one verdict line and one line on whether this run told the two readings apart |
| 8 | Select the card ×50, every cascade level, then SLP_REQ | Per round: WUPA, each SEL_REQ with its SEL_RES, SLP_REQ. Odd rounds let the chip check CRC_A; even rounds return the SEL_RES raw with its two CRC_A bytes, and the app computes CRC_A both ways and says which matches. At the end: the complete NFCID1 and the final SEL_RES with its platform bits decoded |
| 9 | Deliberate CRC error | Skipped, and the log says why |
| 9b | Receiver sweep: the same short exchange 20 times under each of 63 settings rows (with the options below up to 73 on the ST25R3916B, 68 on the ST25R3916), then under 13 mask receive times (below) | Every line starts with `rxsweep:`. The chip kind and its datasheet; each receiver register before the step next to its reset value on that chip; for each block a line naming it and a header naming the columns; one fixed-width line per row with its mask receive time (carrier periods and register steps), its no-response wait, the counts, the last bit on air of REQA, SDD_REQ and SEL_REQ, the RSSI, gain reduction and auxiliary display readings and the setting itself; which settings had no collision and clean answers throughout; per command the largest mask with all answers clean and the smallest with none; the registers written back and read again; how long the step took. Also `coldetail:` lines (below) |
| 10 | Field off, suspend | Operation control, PM state, Operation control again (00 is Power-down), Auxiliary display, mask registers; then the main thread's unused stack |

Which state a card is in before each command follows the listener state
machine of NFC Forum Activity 2.3 section 6, and the code says it next to each
command. In short:

- A card that answered REQA is in READY_A, where a second REQA gets no answer
  and sends it back to IDLE. So step 6 switches the field off and on before
  every REQA, which leaves every card in IDLE.
- In READY_A a card answers every SDD_REQ for cascade level 1 and stays
  there. So step 7 sends one WUPA, then the ten SDD_REQs.
- Step 8 selects the card (ACTIVE_A), puts it to sleep with SLP_REQ (SLEEP_A),
  and wakes it with WUPA at the start of the next round (READY_A*). The WUPA
  count shows whether that works.

The later steps run when the step before had something on air, not only a
clean answer: two cards of different kinds give colliding SENS_RES, which
can come back as `-EBADMSG`, and that still counts.

### Where the chip counts a collision from

With two cards on the antenna, the SDD_REQ answers in step 7 collide. The chip
gives a byte count and a bit count for the position of the first collision,
but the datasheets do not say whether it counts from the start of the answer
or from the start of the whole frame (16 bits earlier). Comparing the numbers
cannot decide it, because both readings give plausible counts. Step 7b tries
each reading on air, the way Activity 2.3 section 9.3.4 resolves a collision:
for each reading that puts the collision at one of the 32 NFCID1 bits of the
cascade level, it puts the cards back into READY_A and sends an SDD_REQ with
the bits before the collision plus one bit set to 1. Only the card with a 1
there answers, with the rest of its cascade level. The answer joined to the
bits sent has to pass the BCC check.

An SDD_REQ carries at most 32 NFCID1 bits (Digital Protocol 2.3 section 6.7.1
and Req 6.7.1.5), so a reading that puts the collision in the BCC gets no
SDD_REQ. Every NFCID1 bit came before the collision then, and the BCC is
checked only for an answer without collision (Reqs 6.7.2.10 and 6.7.2.14). As
the stack does in that case, step 7b puts the cards back into READY_A and
sends SEL_REQ for cascade level 1 with the four bytes received and their BCC,
and says whether it was answered ("BCC collision: SEL_REQ answered" or "not
answered"). An answer shows that the four bytes are a card's cascade level; it
does not show where the chip counts from, since the other reading then puts
the collision past the answer and is not tried. A reading that puts the
collision past the BCC or past the bits received is not tried.

The verdict line gives what each reading did. The two readings are told
apart only when an SDD_REQ ran under each and one passed while the other
failed in both layouts; otherwise the next line says the run did not tell
them apart.

The datasheets also do not say where the chip puts the card's part of a byte
that the SDD_REQ split, so the app joins under two layouts: (A) at its own bit
positions in `rx[0]`, (B) shifted down to bit 0. The log prints the raw answer,
`rx_len` and `rx_last_bits` first, so that any other layout can be worked out
by hand, and the verdict line names every combination that passed.

When step 7 had no clean answer but step 7b resolved one (an SDD_REQ that
passed, or a SEL_REQ that was answered), step 8 selects that card.

Seen on the bench, 2026-11-17 (the board in "Five runs" below): with both
tags stacked and the correlator's collision level lowered by a row of step
9b, the Collision display read byte 3, bit 1 in most rounds (rows `col16`,
13 of 20, and `sdd16`, 15 of 20, both in run 4; also `sdd28`, two collision
rounds, one of them at byte 3, bit 1, and the gain row `rg1pm0`, 15
collision rounds, all at byte 3, bit 1), the first bit in which the two CL1 answers differ (88 04 ..
against 88 02 .., least significant bit first), counted from the first bit
of the SDD_REQ sent, whose two bytes are bytes 0 and 1. In the other rounds
it read bytes 5 and 6 (5.3, 5.6, 6.6), each a later bit in which the two
answers differ. None of these could exist if the chip counted from the
answer's first bit, so the chip counts from the start of the whole frame.
At the chip's reset collision level (corr_s<1:0> 11, DS13541 Table 46) no
collision was reported: the NTAG213's NFCID1 came back clean in 50 of 50
selections, and the ST25TN01K never answered on its own in that run. Not
run on a chip: the next SDD_REQ after a collision (the split byte and its
answer).

### The receiver sweep (step 9b)

The chip layer sets up NFC-A with the Mode definition, Bit rate and
ISO14443A settings registers only, so the receiver runs on what the chip
holds after Set default. On the ST25R3916B of the bench run (2026-11-17)
Receiver configuration 1 read 08h (z600k 1) there, where DS13541 Table 40
prints 00h, so the `before:` line compares it with 08h on that chip; on the
ST25R3916 it compares with the 00h of DS12484 Table 40, not seen on a chip. Those depend on the antenna, and no datasheet gives values for one,
so step 9b collects the evidence on the bench. It never chooses a setting.

Each exchange: field off for tFIELD_OFF and on for GT_A (every card in IDLE),
REQA; if anything was on air, SDD_REQ for cascade level 1 with no known bits;
if that came back as five clean bytes with a correct BCC, SEL_REQ with that
cascade level. The SEL_RES comes back raw and the app checks its CRC_A, so a
CRC error is counted apart from other damage. The next exchange's field reset
puts the card back in IDLE.

Every value a row writes is a field setting the datasheets print, and each
op on the row's line names its table. The rows, in order:

| Rows | What they change | Tables |
|---|---|---|
| 1 to 22 | The base row, then one thing at a time: the correlator's collision level (corr_s6, corr_s<1:0>), the AGC (off, first eight pulses, the other ratio), the squelch (off, ratio 6/3, stopped early by the Squelch timer), the correlator's Vref, the manual gain reduction of register 4, one receive channel, AM and PM digitized separately, the mixer as AM demodulator, the fast data slicer, and corr_s6 = 1 with the Vref, the gain reduction and the squelch timer | 40, 41, 43, 46, 56, Operation control |
| 23 to 26 | Correlator configuration 1 per frame type: corr_s6 1 for REQA and SEL_REQ, and for the SDD_REQ alone corr_s6 0 with corr_s<1:0> 00, 01, 10, 11, written just before the SDD_REQ and put back after it | 46 |
| 27 to 37 | Receiver configuration 1: each low-pass setting (lp 001, 010, 100, 101) with the zero bits at 0000, then each zero setting (z600k h200 h80 z12k 0100, 0010, 0001, 0011, 0101, 1000, 1100) with lp 000 | 5, 6, 40 |
| 38 to 40 | Receiver configuration 2: I/Q demodulation (demod_mode 1 with amd_sel 1), the same with corr_s4 0 and corr_s7 0, and agc_alg 1 as a control row | 41, 46 |
| 41 to 49 | Receiver configuration 3: first-stage gain rg1_am = rg1_pm = 0, 1, 2, 3, 4, 5, 7; rg1_am 0 with rg1_pm 6; rg1_pm 0 with rg1_am 6 | 42 |
| 50 | EMD suppression configuration: rx_start_emv 1 | 38 |
| 51 to 56 | No-response timer, named by what it is loaded with: 1472/fc for REQA and SDD_REQ and 1536/fc for SEL_REQ (rows `ld1472e*`, what the chip layer loaded for the digital backend's waits of 1428/fc and 1492/fc before it added the chip's detection delay), 1984/2048 (`ld1984e*`, what it loads for them now) and 2496/2560 (`ld2496e*`), each with rx_start_emv 0 and 1. The chip layer loads the wait it is handed plus 512/fc, rounded up to 64/fc, so the rows hand it 960/1024, 1472/1536 and 1984/2048; the row's line prints both | 38, 49 to 51 |
| options | The rows of the three options below, when switched on | below |
| next 1 | Diagnostic: SDD_REQ 93 20 sent as a standard frame, without the anticollision flag. A collision is then an error the chip layer logs at debug level as "collision in a standard frame", next to the row's `coldetail:` lines: whether I_col appears at all | DS12484 27, DS13541 28 |
| last 6 | Cumulative rows on both chips, each the one before and one step more: (i) rg1_am = rg1_pm = 0; (ii) + z600k 1; (iii) + corr_s6 1; (iv) + demod_mode 1 with amd_sel 1; (v) + rx_start_emv 1; (vi) + corr_s7 0 with corr_s4 1, **a pairing Table 46 does not document**: DS13541 gives corr_s7 1 for summation mode (corr_s4 1) and corr_s7 0 for non-summation mode | 42, 40, 46, 41, 38, 46 |

On the ST25R3916B row `cum2` (+ z600k 1) equals `cum1`, since the chip
already holds z600k 1 after Set default (seen on the bench, 2026-11-17).

**The cumulative rows are there to find a tuned setting on the bench, not
recommended values.** One run shows which step changes the counts.

**Reading the no-response rows.** Timeouts that appear only in `ld1472e*`
mean the chip's detection delay added to the timer is needed: with the timer
loaded as the backend's wait alone, the chip ran out before it detected the
start of an answer that was on time. Timeouts in `ld1984e*` as well mean the
chip detects the start later than four bit durations after the first edge
(for example because the start bit is not one of the four), so the delay
the chip layer adds is too short. Timeouts that go away only with
rx_start_emv 1 point at errors in the first four bits of the answer, which
with rx_start_emv 0 keep the chip from signalling a start (Table 38).
Seen on the bench, 2026-11-17, in each of the three runs with a tag: in the
`ld1472e0` and `ld1472e1` rows no REQA was answered, 20 of 20, so SDD_REQ
and SEL_REQ were never sent and 1536/fc was not tried; in the `ld1984e*`
rows REQA, SDD_REQ and SEL_REQ were answered 20 of 20 each. So the delay is
needed and 512/fc was enough; the run does not tell four bits from five.

Rows numbered after the options shift when an option is on; each line
carries its row number and name. A row that writes a register or bit only
the ST25R3916B has (the AWS registers, act_amsink) is printed as skipped on
the ST25R3916. Settings rows run per chip, with each option alone and with
all three:

| Options | ST25R3916B | ST25R3916 |
|---|---|---|
| none | 63 | 63 |
| `ST25R3916_CHECK_VDD_AM_2U2` | 64 | 63 (1 skipped) |
| `ST25R3916_CHECK_VDD_AM_SMALL` | 67 | 63 (4 skipped) |
| `ST25R3916_CHECK_AAT` | 68 | 68 |
| all three | 73 | 68 (5 skipped) |

The mask scan adds 13 rows to each.

Afterwards every register the step wrote is written back with the value it
had before and read again.

The readings on each line are taken after the setting's last frame: the RSSI
display register (peak level of the last reception per channel), the Gain
reduction state register (the gain reduction the AGC and squelch ended at per
channel) and the Auxiliary display register (which channel the last reception
used). The collision positions are the chip's own byte and bit counts, as
reported, without interpretation (see the previous section).

#### Options for the board's VDD_AM capacitor and antenna tuning

Three Kconfig options of this application add rows that are only safe or
meaningful on a board with the right part. All are off by default. Switch one
on with `-DCONFIG_<name>=y` on the build line.

| Option | Switch it on when | Rows |
|---|---|---|
| `ST25R3916_CHECK_VDD_AM_2U2` | The board has **2.2 µF on VDD_AM** | ST25R3916B only, 1 row: dis_reg_am 0 with act_amsink 1 (DS13541 Tables 21, 79) |
| `ST25R3916_CHECK_VDD_AM_SMALL` | The board has **10 to 50 nF and no 2.2 µF on VDD_AM** | ST25R3916B only, 4 rows: the active wave shaping enable values of DS13541 section 4.2.12 (Auxiliary modulation setting 94h, AWS configuration 1 08h, am_mod Fh, AWS configuration 2 1xh), with act_amsink 0 as DS13541 Tables 21 and 79 pair it with rgs_am 1 and a small VDD_AM capacitor, with AWS time 1, 3, 4 and am_filt as DS13541 Table 7 gives them for slow, medium and fast transients; then medium again with AWS configuration 1 09h |
| `ST25R3916_CHECK_AAT` | The board's **AAT_A and AAT_B pins drive a tuning circuit** | 5 rows: aat_en 1 with Antenna tuning control 1 and 2 both at 00h, 40h, 80h, C0h, FFh (Tables 20/21, 74, 75) |

The chip layer leaves the ST25R3916B with dis_reg_am 0 and act_amsink 0, the
reset pair, which is neither pair DS13541 documents; which option fits says
which pair the board needs.

#### The `regdump:` and `coldetail:` lines

- **`regdump: after setup:`** and **`regdump: after field on:`**, one line
  per register: Receiver configuration 1 to 4, Correlator configuration 1 and
  2, EMD suppression configuration, Auxiliary modulation setting, AWS
  configuration 1 and 2 and AWS time 1 to 5 (ST25R3916B only; "not on the
  ST25R3916" otherwise), IO configuration 2, Antenna tuning control 1 and 2,
  TX driver. They show what the chip runs with before the sweep changes
  anything.
- **`coldetail:`**, for the first 5 SDD_REQs of each row that come back with
  a collision or as damage (`-EBADMSG`): the row and exchange, the return
  code and the collision position; the four interrupt status registers as
  read then (the chip layer has already read, and so cleared, them, so these
  are bits set since; the interrupt word the layer read and no wait took is
  printed beside them); FIFO status 2 with fifo_lb and np_lb; the Collision
  display register with c_byte, c_bit and c_pb; the RSSI display and the Gain
  reduction state, per channel.

With nothing on the antenna the step prints the first setting's line, says
that nothing was on air, and skips the others. A row takes about 0.3 s (20
exchanges of about 15 ms), so with one card the step takes about 23 s with
no option on (76 rows), and about 26 s with all three on an ST25R3916B (86
rows), plus the SPI traffic on a board.

After each row the step waits, at most 2 s, until the log has gone out to
the console, so that no line is dropped from the log buffer; the step's last
line says for how many rows the wait ran out. With clean answers a row logs
about 0.5 KB and the console keeps up. In the worst case, a collision on
every SDD_REQ, a row logs about 3.6 KB (its line, five `coldetail:` lines and
the chip layer's debug lines), about 0.31 s at 115200 baud (about 11.5 KB/s),
so the step takes about 0.33 s a row, about 25 s with no option on and
about 29 s with all three. Seen on the bench, 2026-11-17, with no option
group on: step 9b, the mask scan included, took 30.4 s.

### The mask scan (end of step 9b)

After every frame the chip ignores its receiver for the mask receive time,
counted from the end of the chip's own EoF (DS12484 section 4.2.7, DS13541
section 4.2.6). NFC Forum Digital 2.3 counts the card's answer time from the
end of the poller's last pause (Figure 8, Tables 22 and 23), and neither
datasheet says how far after that pause the chip's EoF ends. If it ends with
the EoF's logic 0 bit, an answer on time starts about 1044 carrier periods
plus the pause length after the timer starts; if it ends one bit duration
later, about 916 plus the pause length. The app masks for 768 carrier
periods (12 steps), below both, and `src/main.c` gives the arithmetic. The
value is tuned on the bench. Seen on the bench, 2026-11-17: with a mask of
960 carrier periods or less the answers to REQA, SDD_REQ and SEL_REQ were
clean, 20 of 20 each. From 1024 on the answer is damaged, not lost: REQA
comes back damaged, the SDD_REQ's answer is reported as a collision at
byte 2, bit 1 (1024 to 1152) and as a parity error (1216, 1280), and no
SEL_REQ was sent in those rows. Inferred, not seen: the first reading is
excluded, since 1024 would then be clean; the second (916 plus the pause,
below 960) fits if a mask that ends a few carrier periods into the answer's
first bit still lets it be received. 768 is kept, 192 below the last clean
value.

The scan runs the base row's settings with mask times from 256 to 1280
carrier periods. Where the answers stop coming back clean is where the
chip's timer starts against the card's answer. Each row prints the last bit
on air of each command (REQA and SDD_REQ end with a 0, SEL_REQ with the
parity bit of its CRC), because Digital 2.3 times the answer from a different
point after a 1 than after a 0; a boundary that differs between the commands
can then be related to it. The scan's last line gives, per command, the
largest mask with all 20 answers clean and the smallest with none. Run 2 (card
A alone, flat on the antenna) is the one whose scan matters.

## The board's devicetree

The app builds for any board with a node of compatible `st,st25r3916` or
`st,st25r3916b` whose status is `okay`, and stops the build with an error
otherwise. No board overlay is included, because the pins depend on how the
chip is wired. Write one for your board, for example `my_board.overlay`
outside this directory. The properties are described in
`dts/bindings/nfc/` and in the repository's `README.md`.

```dts
/* Everything marked FILL IN is yours to choose for your wiring. */

&spi22 {                                  /* FILL IN: the SPI controller the chip is on */
	status = "okay";
	cs-gpios = <&gpio3 2 GPIO_ACTIVE_LOW>; /* FILL IN: the chip's /SS pin */
	/* FILL IN: pinctrl for SCK, MOSI and MISO if the board's default does not fit */

	nfc: st25r3916b@0 {
		compatible = "st,st25r3916b";      /* or "st,st25r3916" */
		reg = <0>;                         /* FILL IN: index into cs-gpios */
		spi-max-frequency = <5000000>;     /* up to 10 MHz with an I/O supply of 3.0 V or more */
		irq-gpios = <&gpio1 10 GPIO_ACTIVE_HIGH>; /* FILL IN: the chip's IRQ pin; needs an edge interrupt */
		st,supply-mode = "3v3";            /* FILL IN: "3v3" for 2.4 V to 3.6 V, "5v" above */
		st,strong-io-drive;                /* FILL IN: keep it for an I/O supply below 3.3 V */
	};
};
```

On the nRF54LM20:

- **The IRQ pin needs a GPIO port with a GPIOTE instance.** In
  `dts/vendor/nordic/nrf54lm20_a_b.dtsi` of the Zephyr tree, `gpio0` has
  `gpiote30` and `gpio1` and `gpio3` have `gpiote20`; `gpio2` has none, so a
  pin on port 2 cannot give the edge interrupt the driver needs.
- **`spi22` is the same peripheral instance as `uart22`** (both at
  `c8000` in that file), so `uart22` must stay disabled. The DK's board file
  (`boards/nordic/nrf54lm20dk/nrf54lm20_a_b_cpuapp_common.dtsi`) says `spi22`
  conflicts with `uart30`, but `uart30` is a different instance (`104000`), is
  not enabled by the board file, and its pins (P0.6 to P0.9) are not the pins
  of `spi22` (P3.0, P3.1, P3.3). Check this against your board revision.

The app builds three ways for device power management; step 2 says which one
it ran:

- **No device PM** (the default): the chip is in Ready mode from boot; step 2
  suspends it with the driver's PM action and times a whole resume.
- **Device PM**: add `-DCONFIG_PM_DEVICE=y`. The same, through
  `pm_device_action_run()`.
- **Runtime device PM**: add `zephyr,pm-device-runtime-auto;` to the node and
  `-DCONFIG_PM_DEVICE=y -DCONFIG_PM_DEVICE_RUNTIME=y` to the build. The chip
  stays in Power-down until step 2's `pm_device_runtime_get()`.

## Build and flash

From the west workspace, with `ZEPHYR_BASE` set:

```bash
west build -p always -b nrf54lm20dk/nrf54lm20b/cpuapp -d build-st25r3916-check \
  /path/to/zephyr-nfc-stack/tests/hw/st25r3916_check \
  -- -DEXTRA_DTC_OVERLAY_FILE=/path/to/my_board.overlay
west flash -d build-st25r3916-check
```

Open the board's console (115200 baud on the DK's virtual COM port) before
flashing or press reset afterwards, so that the log is seen from its first
line. With a card on the antenna the run should take about 25 to 31 seconds:
steps 1 to 9 about 1 to 2 s (1.2 s on `native_sim`, more with the SPI traffic
on a board), step 9b about 23 s with clean answers and no option, up to about
29 s with a collision on every SDD_REQ and all three options. On `native_sim`
the whole run takes 23.8 s. On the bench (2026-11-17, below) a run with a
card took about 32 s, step 9b 30.4 s of it, and the main stack showed 2728
of 4096 bytes never used; the other figures are not measured on a board.

On `mps2/an385` in QEMU the app runs against the emulated chip, on Zephyr's
emulated SPI and GPIO controllers (`boards/mps2_an385.overlay`,
`tests/support/emul_buses.dtsi`), with one scripted card
that follows the Activity state machine, so that steps 6 to 8 run there too.
That run exercises the app, not a chip, and has no collision, so step 7b is
skipped, and every setting of step 9b gives the same clean line. Where the
mask scan stops giving clean lines there shows the emulated chip's model of
the timer, not a chip. The build
uses a 100 us system tick there (`boards/mps2_an385.conf`), as the chip
layer's tests do:

```bash
west build -p always -b mps2/an385 -d build-st25r3916-check-qemu \
  /path/to/zephyr-nfc-stack/tests/hw/st25r3916_check
west build -d build-st25r3916-check-qemu -t run
```

QEMU runs until it is stopped: Ctrl-a, then x.

## Five runs

Runs 1 to 4 below have been made once, seen on the bench on 2026-11-17 at
commit 60949db: `nrf54lm20dk/nrf54lm20b/cpuapp` with an ST25R3916B (IC type
06h, revision 1) on ST's antenna board MB1749-B, VDD 5 V, VDD_IO 3.3 V, SPI
at 2 MHz, cards A and B an NTAG213 card and an ST25TN01K sticker (both Type
2, double-size NFCID1). Each ran to `st25r3916_check: complete`. Run 1,
with nothing on air, skipped steps 7, 7b and 8 and the sweep's other rows, as the app
does then; runs 2 to 4 made 50 of 50 selections through two cascade levels
and the whole of step 9b. Not run yet: run 5 (a card at a distance), two
cards of similar strength, the three option groups, an SDD_REQ after a
collision, step 7b as it now is (at most 32 NFCID1 bits, a SEL_REQ for a
collision in the BCC), Zephyr's device PM (`CONFIG_PM_DEVICE`, runtime PM; step 2 ran
the chip layer's suspend and resume, called directly), and the ST25R3916
(without B). Two later runs of the same day, with both tags side by side
(commits 3dae432 and 98b8251), are in `doc/status.md`.

Run the app five times, with a reset between runs, and keep each log. Use two
different NFC-A cards (ISO/IEC 14443 A, for example Type 2 tags), called A and
B here; different cards have different UIDs.

1. **Nothing on the antenna.** No card, no phone, no metal near it.
2. **Card A alone**, flat on the antenna, held still for the whole run. This
   is the run whose step 9b table and mask scan matter: with one card, every
   collision it reports is the receiver's, not a second card's.
3. **Card B alone**, the same way.
4. **Cards A and B together**, stacked, held still. Their answers collide;
   this is the run step 7b needs.
5. **Card A alone, about 2 cm above the antenna**, held still (a stack of
   paper or a piece of plastic under it keeps the distance). The same table
   with a weaker signal.

## What to send back

For each run:

- the whole console log, from the boot banner to `st25r3916_check: complete`
  (if that line never comes, say so and send what there is);
- what was on the antenna, and which cards (type or name printed on them);
- the board, how the chip is supplied (VDD, VDD_IO), and the overlay used.

What ran on the bench on 2026-11-17 is said under "Five runs" and in
`doc/status.md`; everything
else in this app has only run against the emulated chip (on `native_sim`
until 2026-11-23, on `mps2/an385` in QEMU since).

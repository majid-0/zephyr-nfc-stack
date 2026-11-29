/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: ST DS12484 Rev 8 and DS13541 Rev 11, sections 2.2, 4.1 to 4.5, 5.5, Tables 38 and 72;
 *          NFC Forum Digital Protocol 2.3 (2021-08-03) sections 6.1, 6.3, 6.4 and 6.10 (frames on
 *          air, Figure 8)
 */

/*
 * Emulator of the ST25R3916 and ST25R3916B host interface on an emulated SPI
 * bus, for tests.
 *
 * One call to the io function is one frame: chip select falls before the
 * first byte and rises after the last. The transmit and receive buffer sets
 * are two parallel byte streams; the frame is as long as the longer one. A
 * missing or NULL transmit buffer sends zeros and a missing or NULL receive
 * buffer discards what the chip returns.
 *
 * Modelled: register spaces A and B, the FIFO, the passive target memory
 * loads, the IRQ pin on the node's irq-gpios line of an emulated GPIO
 * controller, the crystal oscillator start-up, the test register writes, the
 * write lock on the Mode definition register while the oscillator is not
 * stable (DS12484 Table 22, DS13541 Table 23, footnote 1), and the direct
 * commands Set default, Stop all activities, Clear FIFO, Adjust regulators
 * and Trigger RC calibration. On the RF side: an NFC-A initiator at fc/128
 * both ways (DS12484 and DS13541 sections 4.2.13, 4.4.2 to 4.4.4, Tables 21
 * to 27/28, 36/37, 48 to 51, 66 to 71): the field and receiver bits, the four
 * transmit commands, the end of transmission, the No-response timer, the Mask
 * receive timer as far as it hides an early answer, and a scripted card whose
 * answer fills the FIFO, its status and the Collision display register and
 * raises the reception and error interrupts, or, in its place, card models
 * registered as listeners whose answers are superposed bit by bit, and a log
 * of the field and the frames with their times. Reset RX gain and Mask receive
 * data are accepted with the effects listed below. Other valid direct
 * commands are only logged.
 *
 * NFC-B, NFC-F and NFC-V readers: the cards of st25r3916_emul_bfv.h answer
 * in ISO14443B, FeliCa and Sub-carrier stream mode (st25r3916_emul_bfv.c).
 *
 * corr_s8 (Correlator configuration register 2, DS12484 and DS13541 Table 47)
 * "must be set to 1 for 424 kHz subcarrier stream mode" and is 0 for "all other
 * standards": a transmit command with it otherwise is a violation.
 *
 * Target mode: the NFC-A passive target and its reader model are in
 * st25r3916_emul_listen.c (st25r3916_emul_listen.h); a transmit command with
 * targ set goes there.
 *
 * Not modelled: other technologies and bit rates, other target modes, the analog
 * side (levels, AGC, squelch, RSSI), the FIFO water level, the external field
 * detector and the NFC field on commands, the General purpose and PPON2
 * timers, the timer commands, the timer running flags of register 24h other
 * than nrt_on, rx_start_emv 1 (Table 38),
 * the measurements (Wake-up mode itself is modelled only as far as
 * st25r3916_emul_wake_up_change() says), direct command chaining other than the space-B
 * prefix and the Test access prefix in front of a register write, test
 * register reads, three-wire SPI and reading the passive target memory. Other
 * technologies and bit rates, target mode and the last four count as a
 * violation when used.
 */

/*
 * Assumptions
 *
 * Where the datasheets are silent or state a behaviour two ways, or where the
 * emulator does not model what they define, it does the following. Each line
 * is an assumption until checked on a chip. Sections are the same in both
 * datasheets unless two are given.
 *
 * - Set default vs Operation control (4.4.1; DS12484 Table 21, DS13541 Table 22,
 *   footnote 1): 02h keeps its value, and the oscillator its state; power-up
 *   resets both.
 * - Clear FIFO vs interrupt status (4.3.1 vs 4.4.3): the interrupt registers stay.
 * - Stop all activities (4.4.2 sets nfc_ar to 01b, yet changes only FIFO status):
 *   the FIFO and the interrupt registers clear; nfc_ar stays. It also ends the
 *   transmission or reception in progress and stops the No-response timer
 *   (unless nrt_emv was set when the frame was sent, 4.2.7/4.2.6) and the Mask
 *   receive timer; tx_en and rx_en stay (4.4.2: the field stays on).
 * - Set default or Stop all activities, alone in its frame, while Adjust regulators
 *   or Trigger RC calibration runs (4.3.3 forbids the frame; Table 13 in DS12484, 14
 *   in DS13541, and 4.4.2 say Stop all activities stops direct command execution;
 *   4.4.1 says Set default performs it): violation, but the command is decoded and
 *   runs; the running command ends without its result and without I_dct.
 * - Set default vs passive target memory (4.4.1): the memory keeps its content;
 *   power-up zeroes it, though no table gives its power-up content.
 * - FIFO, passive target memory or a command without its Operation control bits
 *   (4.3.3, Table 13 in DS12484, 14 in DS13541): violation, nothing is done.
 * - The same before the oscillator is stable, for FIFO, passive target memory and
 *   the commands that need en (4.3.3; what the chip does is not stated): violation,
 *   nothing is done.
 * - Register burst past 3Fh (4.3.3 is silent): violation, the rest is ignored.
 * - FIFO load past 512 bytes (4.3.1, 4.3.3): fifo_ovr set, violation, the rest
 *   of the frame is dropped.
 * - Passive target memory load past its area (4.3.3): violation, nothing is
 *   written past the area.
 * - FIFO read past the end (4.3.1): 00h and fifo_unf; fifo_unf and fifo_ovr
 *   clear only at power-up, Set default, Stop all activities and Clear FIFO.
 * - Oscillator start-up time (DS12484 2.2.8, 4.2.6; DS13541 2.2.7, 4.2.5 give none):
 *   1 ms unless a test chooses another; osc_ok and I_osc are set together when it
 *   ends, I_osc only after en went from 0 to 1. Clearing en stops the oscillator
 *   and clears osc_ok at once.
 * - Adjust regulators (4.4.10): the toggle counts when 2Ch is written with reg_s 1
 *   and later with reg_s 0, in any frames, whatever the other bits and whether the
 *   oscillator runs. Without it, or with reg_s 1, the command is refused and is a
 *   violation. It takes 2 ms unless a test chooses another, then sets the Regulator
 *   display register and I_dct.
 * - Adjust regulators switches the transmitter and receiver on while it runs (4.4.10):
 *   not modelled; nothing checks the field it drives.
 * - Trigger RC calibration (DS13541 4.4.15 gives no duration): 1 ms unless a test
 *   chooses another, then sets the readout in AWS time 6 and I_dct.
 * - Completion interrupt of Adjust regulators (Table 13 in DS12484, 14 in DS13541
 *   say only "Yes"): I_dct, the only "termination of direct command" interrupt.
 * - A frame while Adjust regulators or Trigger RC calibration runs (4.3.3 forbids
 *   bus activity until the interrupt): violation; the frame is not decoded, except
 *   Set default and Stop all activities as above.
 * - A command made never to finish models a broken chip: frames while it hangs are
 *   decoded and are no violation, but are counted apart for the tests; clearing en,
 *   Set default or Stop all activities ends it without an interrupt. The datasheets
 *   give no rule for a chip that never reports.
 * - Results of Adjust regulators and Trigger RC calibration across Power-down (not
 *   stated): kept. Set default clears them (4.4.1), as it resets their registers.
 * - IRQ pin (4.3.1): high while any status bit is set whose mask bit is 0, so
 *   setting a mask bit also lowers it. Its level is updated once a frame has ended
 *   (chip select high), after a timed event and after every back-door change of a
 *   register, an interrupt or the stuck pin, not in the middle of a frame.
 * - RFU bits of the mask registers (4.5, "kept at their reset values"; Tables
 *   58-61): writing one of them 1 is a violation; the value is stored all the same.
 * - Test access (DS12484 4.4.17, DS13541 4.4.16): FCh followed in the same frame by
 *   a register write stores bytes in a 64-entry test register space with
 *   auto-increment. Test registers clear at power-up only; Set default keeps them.
 *   FCh followed by anything else is not modelled; FCh alone is only logged. The
 *   prefix is not counted as a direct command.
 * - Power-on test write: DS12484 Rev 8 section 4.1 (page 23) asks for test register
 *   04h to be written 10h after power-up and after each Set default. The model
 *   counts it when that write arrives. That it must also come before en goes from
 *   0 to 1 is this model's assumption, not stated in 4.1: a write of en that comes
 *   first is counted as a violation (the oscillator starts all the same). DS13541
 *   4.1 asks for no such write.
 * - MISO where the chip leaves it in tristate (4.3.3, Table 10 in DS12484, 11 in
 *   DS13541): reads 00h, whatever miso_pd1 and miso_pd2 say.
 * - Passive target memory read (Table 11 in DS12484, 12 in DS13541): not
 *   modelled; violation.
 * - Direct command chaining, also after the space-B prefix (4.3.3, Table 13 in
 *   DS12484, 14 in DS13541): not modelled; violation, the command does not run.
 * - Three-wire SPI (4.3.3): not modelled; violation.
 *
 * RF, reader side (sections as in DS12484; DS13541 has the timers in 4.2.6):
 *
 * - Mode definition written while the oscillator is not stable (Table 22/23 fn1;
 *   what the chip does is not stated): violation, the write is dropped.
 * - A transmit command that is a violation is not carried out: nothing is sent,
 *   no interrupt follows, no answer is taken from the script.
 * - Transmit with or without CRC with tx_en 0 (Table 13/14 asks only for en;
 *   4.2.13 asks for rx_en and tx_en before any command): violation.
 * - Only ISO14443A initiator mode at fc/128 both ways is modelled. targ, any om
 *   other than 1, and any Bit rate definition other than 00h are a violation;
 *   for codes the chip lacks, Tables 23/24 and 26/27 fn1 say Tx/Rx is disabled.
 * - Stop all activities performs Clear FIFO (4.4.2), so it counts as the Clear
 *   FIFO that Transmit with and without CRC need since the previous frame.
 * - Order for those two (4.4.4): Clear FIFO, then a write of 22h or 23h, then the
 *   FIFO load. A FIFO load after the clear and before the length is a violation
 *   at the command; writing the length again after the load is accepted.
 * - The FIFO must hold ntx bytes, plus one byte for nbtx not 0 (Tables 70/71 say
 *   the nbtx bits follow the last full byte, LSB first; the layout of the partial
 *   byte is not stated): any other count, or no byte at all, is a violation.
 *   nbtx not 0 or no_tx_par with Transmit with CRC is a violation (Table 71 fn2,
 *   Table 27/28 fn of no_tx_par). Transmit REQA or WUPA with antcl set and nbtx
 *   not 0 is a violation (4.4.4). In a target mode a partial last byte with
 *   Transmit without CRC is accepted ("Transmission of short or incomplete
 *   messages only works for ISO-A/B using the command Transmit without CRC",
 *   Table 71 note 2; the 4-bit ACK of a Type 2 tag, sent so on the bench by an
 *   earlier library on this chip); no_tx_par there is a violation (Table 28
 *   note 1).
 * - The bytes leave the FIFO when the transmission starts. A FIFO load during the
 *   transmission (the water level procedure of 4.2.13) is stored, not sent.
 * - Transmission time: 128/fc per bit; 9 bits per whole byte (8 with no_tx_par),
 *   nbtx bits, 18 bits of CRC with Transmit with CRC, 7 bits for REQA and WUPA;
 *   start and end of frame are not counted. Answer time likewise, 9 bits per
 *   whole byte (8 with no_rx_par) plus fifo_lb bits. The datasheets give no
 *   frame times.
 * - no_tx_par and no_rx_par (DS12484 Table 27, DS13541 Table 28): with
 *   no_tx_par the FIFO is the stream on air, ntx bytes and nbtx bits, bit 0
 *   of the first byte first (Table 71), and a listener gets it as it is, with
 *   parity false; with no_rx_par the stream of bit periods received is the
 *   FIFO, parity bits included, and no parity, CRC or np_lb is reported.
 *   no_rx_par with emd_emv set is a violation (Table 38). Both bits in a
 *   target mode are not modelled (the tables' footnote: reader modes only).
 * - From the transmit command to I_txe, a register write other than Operation
 *   control, or a direct command other than Stop all activities, Clear FIFO and
 *   Set default, is a violation (4.4.2-4.4.4 and 4.2.13 name only those and the
 *   FIFO refill), except while the transmission was made never to end.
 * - A transmit command while the previous frame is in progress (until I_rxe or
 *   I_nre, for ever if neither comes) without Stop all activities in between is a
 *   violation (4.2.13 starts every frame with Stop all activities).
 * - Writing 0Fh or 12h while the Mask receive timer runs, or 10h to 12h while the
 *   No-response timer runs, is a violation (4.2.7); the value is stored.
 * - The Mask receive timer runs mrt x 64/fc (x 512/fc with mrt_step) from the end
 *   of the transmission, mrt values 0 to 3 included as they are (not stated). The
 *   datasheets say only that the receiver output is ignored while it runs (4.2.7);
 *   what the chip does with the rest of an answer that started earlier is not
 *   stated. Here such an answer is lost whole: no I_rxs, no bytes, no I_rxe.
 * - The No-response timer runs nrt x 64/fc (x 4096/fc with nrt_step) from the end
 *   of the transmission; nrt 0 does not start it (Table 49). Without nrt_emv an
 *   answer whose start the chip would detect at or after the expiry is not
 *   received; I_nre ends the frame. With nrt_emv, I_nre comes at expiry whatever
 *   the answer, Stop all activities does not stop it, and an answer not started by
 *   then is dropped.
 * - Where the chip detects the start of an answer (4.2.7/4.2.6 stop the timer
 *   there; Table 38 with rx_start_emv 0, the reset value, raises I_rxs only once
 *   the first four bits of the frame are free of errors, ISO-A 106k): four bit
 *   periods, 4 x 128/fc, after the answer's first edge, where I_rxs is raised
 *   and the timer stops. Whether the start bit counts as one of the four is not
 *   in either datasheet; here it does, so the start is detected at the end of
 *   the fourth bit period counted from the first edge (one bit period later if
 *   it does not count). An answer of fewer than four bit periods is detected at
 *   its end (not stated). An error or a collision in the first four bits, after
 *   which Table 38 has no reception start with rx_start_emv 0, is not modelled:
 *   every answer's start is detected. rx_start_emv 1 is not modelled either: the
 *   start is detected the same way whatever its value. An NFC-B answer's start is
 *   detected at the end of its SoS instead (st25r3916_emul_bfv.c, BFV_B_SOS_ETU:
 *   a reading of the datasheets, not stated).
 * - nrt_on in the Bit rate detection display register (Table 72) reads 1 while
 *   the No-response timer runs, by the rules above; the register's other bits
 *   read 0.
 * - CRC check, fixed when the transmit command comes: off with no_crc_rx, antcl
 *   (Table 36/37 fn1) or no_rx_par (Table 27/28: "no parity and CRC detection"),
 *   and after Transmit REQA or WUPA until Transmit with CRC, Mask receive data,
 *   No-response timer expiry or Set default (4.4.4). Mask receive data has no
 *   other effect here: the receiver is not masked.
 * - What the chip reports is the script's: the FIFO bytes (with or without CRC
 *   bytes), fifo_lb, np_lb, the Collision display value, which errors and whether
 *   I_col comes. The emulator only suppresses I_crc while the CRC is not checked
 *   and I_par with no_rx_par. The Collision display register is written only for
 *   a scripted collision and otherwise keeps its value (clearing is not stated).
 * - Reception: I_rxs at the start resets the FIFO and its status (4.3.1); the
 *   bytes go in at once just before I_rxe; the error interrupts and I_col come
 *   with I_rxe, or half-way when the script asks. I_wl is never raised. A
 *   reception made never to end raises nothing after I_rxs but the half-way
 *   errors a script asks for; its bytes never reach the FIFO.
 * - A scripted overflow or underflow flag is set at the end of the reception,
 *   whatever the bytes; the datasheets give these flags no other source on
 *   receive than too many bytes (4.3.1) and a host reading too many.
 * - rx_en 0 at the transmit command: the answer is not received; the No-response
 *   timer runs. Clearing en, tx_en or rx_en during a frame ends it at once with no
 *   further interrupt, and stops both timers (not stated).
 * - Clear FIFO during a reception only empties the FIFO; the reception goes on.
 * - Reset RX gain: no effect here (AGC, squelch and RSSI are not modelled).
 * - I_nre and I_rxe for one frame (4.2.7 says an answer that starts in time stops
 *   the timer, but not what an answer starting as it expires gives): only when a
 *   script asks, and then I_nre comes together with I_rxe.
 * - Stop all activities leaves the Mode definition register alone, although 4.4.2
 *   also says it sets nfc_ar to 01b (see the Stop all activities line above).
 * - Each interrupt status register clears on its own read (4.3.1), although
 *   footnote 1 of the Error and wake-up interrupt register table (Table 64) says
 *   its content is set to 0 after the Main interrupt register has been read.
 * - Not modelled, from DS13541 only: I_crc that may be signalled when the status
 *   is read late (Table 64), and the rule that a polling host must not read the
 *   status between a transmission and I_rxs while the FIFO is empty (4.3.1).
 *
 * RF, listeners (card models in the field; Digital 2.3 sections 6.3 and 6.4 for
 * the frames on air):
 *
 * - The field is on while en and tx_en are both set (4.2.13 names tx_en as the
 *   field; without en the chip is in Power-down). Listeners are told of every
 *   change, however it was made.
 * - A listener receives every frame of a transmit command carried out while the
 *   field is on: REQA as the 7 bits of 26h, WUPA as 52h (Digital 2.3 Tables 8,
 *   7), FIFO frames as ntx bytes and nbtx bits, with CRC_A appended for Transmit
 *   with CRC. A queued scripted answer takes precedence and listeners do not see
 *   that frame.
 * - CRC_A, appended and checked: preset 6363h, no final inversion, low byte first
 *   (Digital 2.3 Req 6.4.1.3), over the reflected polynomial 1021h shifted right,
 *   least significant bit first, as Zephyr's crc16_ccitt() documents its routine
 *   (include/zephyr/sys/crc.h). Neither datasheet gives the polynomial; a card's
 *   CRC_A matched this routine with preset 6363h on the bench
 *   (digital_nfca.h, nfcs_dig_nfca_crc_a()).
 * - Superposition (not stated): answers are aligned at their starts. The reception
 *   starts with the earliest; a later one is shifted by whole bit periods of
 *   128/fc, the rest of its delay dropped. In each bit period listeners that send
 *   the same value give that value and listeners that differ give a collision.
 *   The reception ends at the first bit period in which no listener sends.
 * - Capture (not stated by the datasheets; a test's choice, st25r3916_emul_mix_set()):
 *   the superposition above is the default. A test may instead have the chip show
 *   a contested answer to an anticollision frame (one in which at least two
 *   listener answers differ in a bit period) as the strongest listener's answer
 *   alone (st25r3916_emul_listener_strength(); equal strengths: the one registered
 *   first): with no collision (capture), or with the first collision reported only
 *   at a frame bit the test names, data or parity bit, the bits before it the
 *   strongest one's (late report). A late report ends the reception at that bit:
 *   the FIFO holds the bits before it and nothing after. One step of the script
 *   per contested answer, in order; answers that are not contested, and frames
 *   that are not anticollision frames, are superposed as above and take no step.
 *   Seen on the bench, on an ST25R3916B with two Type 2 tags side by
 *   side (their NFCID1s are not given here; tests use made-up ones, for example
 *   04 3d 95 c3 d4 e5 f6 (A) and 02 05 4a 5d 0e 91 00 (B)), SDD_REQ
 *   93 20: at the chip's reset collision level A's CL1 answer came back clean
 *   with no collision in 6 of 10 exchanges, with a collision at c_byte 6, c_bit
 *   0 (bit 0 of the BCC) and exactly A's four CLn bytes in the FIFO (rx_len 4)
 *   in 3, and with a collision in a parity bit (c_byte 5, c_bit 0, c_pb) once;
 *   with a lower collision level the first differing bit, c_byte 3, c_bit 1, was
 *   reported in 119 of 120. That a late report ends the reception at its bit is
 *   assumed from the BCC case alone; what the FIFO holds after a late report
 *   inside a byte was not seen. Why a chip hides an answer, and which answer it
 *   keeps, the datasheets do not say: the script stands in for it, not a model.
 * - Decoding: the bit periods are taken as 8 data bits and a parity bit, LSB
 *   first (Digital 2.3 6.3.3). After an anticollision frame that ended in a
 *   partial byte (antcl, nbtx not 0), the first 8 - nbtx bit periods complete
 *   that byte and the next one is its parity bit.
 * - Bits of that split byte in the FIFO: at positions nbtx to 7 of the first byte;
 *   the parity bit after them is not checked (both the chip header's assumption
 *   on ST25R3916_NFCA_ANTICOLLISION). The lower bits, undefined there, hold the
 *   complement of the bits the reader sent, so that a reader that uses them sees
 *   wrong bits (chosen). fifo_lb, when not 0, counts bits from bit 0 of the last
 *   byte, also when that is the split byte, so the undefined lower bits count
 *   (as the chip header's sentence on rx_last_bits says).
 * - A collided data bit goes into the FIFO as 1 (not stated), and every bit that
 *   came is in the FIFO, the collided byte and the bytes after it included (not
 *   stated). I_col is raised. Once a collision was seen no parity error is
 *   reported for that frame (not stated).
 * - The Collision display register (Table 68) is written for a collision in an
 *   anticollision frame only, as the table says it is not set in a longer message.
 *   c_byte and c_bit count the data bits before the first collided bit from the
 *   first bit of the frame sent, the bits sent included. That origin is no longer
 *   an assumption: seen on the bench, on an ST25R3916B with two tags
 *   stacked, the chip showed c_byte 3, c_bit 1 in most rounds for an SDD_REQ
 *   93 20 whose CL1 answers first differ there (88 04 .. against 88 02 ..),
 *   with the two bytes sent as bytes 0 and 1, and later differing bits (5.3,
 *   5.6, 6.6) in the rest (see the chip header on collision_bytes). The next SDD_REQ
 *   after a collision, with its split byte and its answer, has not run on a chip,
 *   so the split byte's layout above stays an assumption. c_pb is set,
 *   with the count up to that parity bit, when the first collided bit period is a
 *   parity bit (not seen on a chip). c_byte saturates at 15.
 * - A wrong parity bit raises I_par (unless no_rx_par). A whole last byte with no
 *   bit period after it sets np_lb; a partial last byte sets fifo_lb (Table 67).
 * - With the CRC checked, I_crc comes when the answer has fewer than two whole
 *   bytes, ends in a partial byte, or its last two bytes are not the CRC_A of the
 *   bytes before. The CRC bytes stay in the FIFO (2.2.13 removes parity, not CRC).
 * - A listener answer lasts its bit periods x 128/fc on air.
 * - Where a listener's delay counts from (not stated by the datasheets): the
 *   Mask receive and No-response timers start "at the end of EOF" (4.2.7,
 *   Table 48; DS13541 4.2.6), while a listener's delay_fc is FDT_A,LISTEN,
 *   which Digital 2.3 measures from the end of the poller's last pause (Figure
 *   8, Tables 22 and 23). The datasheets do not say where the chip's EoF ends
 *   relative to that pause. Digital 2.3's Poll->Listen EoF is a logic 0
 *   followed by a pattern Y (Req 6.3.1.2); a last bit 1 is pattern X (pause in
 *   the second half), and the EoF's logic 0 after it pattern Y; after a last
 *   bit 0 the EoF's logic 0 is pattern Z, whose pause is the last one (Req
 *   6.1.1.1). Reading 1: the EoF ends with its logic 0 bit, 128 - pause fc
 *   after the end of the last pause after a last bit of 0 and 192 - pause
 *   after a 1. Reading 2: it ends one bit duration later, with the pattern Y
 *   that closes the EoF in Req 6.3.1.2. A listener's answer starts that much less after the timers'
 *   start than its delay_fc says (0 if less). st25r3916_emul_set_eof() chooses
 *   the reading and the pause; reading 1 and a pause of 32/fc by default
 *   (ST25R3916_EMUL_PAUSE_FC_DEFAULT). The bench excludes reading 1: on the
 *   bench, on an ST25R3916B, answers were clean with a mask of
 *   960/fc and damaged at 1024/fc, which reading 1 would leave clean (inferred;
 *   digital_nfca.h, NFCS_DIG_NFCA_MASK_RX_FC). The default stays 1; the
 *   suites run both.
 *   Digital 2.3 does not give the pause: section 6.1.1 leaves V2 to [ANALOG],
 *   which is not on hand; 32/fc is CHOSEN inside the 27 to 41/fc the review
 *   of the mask times gave. Scripted answers (st25r3916_emul_answer_push())
 *   are the chip's own view and count their delay_fc from the timers' start, as before.
 * - The Mask receive timer (Table 48: the receiver output is ignored while it runs;
 *   what becomes of an answer that started inside it is not stated): each listener
 *   answer that starts before the mask time ends is lost whole, as a scripted one
 *   is; the other answers are superposed without it. A known difference from the
 *   chip: on the bench, an ST25R3916B gave such an answer back
 *   damaged, not lost (REQA damaged, SDD_REQ as a collision or a parity error).
 * - Test faults, not chip behaviour: st25r3916_emul_fail_write() fails on the bus
 *   the next transfers that write a named register of space A (alone or in a burst
 *   from a lower address) with a value that matches a mask, after letting some
 *   through; st25r3916_emul_fail_cmd() does the same for a transfer that is one
 *   named direct command alone; st25r3916_emul_fail_power_down() is the first for
 *   Operation control with en clear, a failed suspend. A failed transfer does not
 *   reach the chip and is not counted as a frame. The RF faults of
 *   st25r3916_emul_rf_faults() (no I_txe, no I_rxe, no I_rxs at a detected start,
 *   a No-response timer that never runs out) model a chip that misbehaves.
 */

#include <errno.h>
#include <limits.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>

#include <zephyr/device.h>
#include <zephyr/drivers/emul.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/spi.h>
#include <zephyr/drivers/spi_emul.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/spinlock.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/util.h>

#ifdef CONFIG_GPIO_EMUL
#include <zephyr/drivers/gpio/gpio_emul.h>
#endif

#include <nfc_stack/compat.h>

#include "st25r3916_emul.h"
#include "st25r3916_emul_bfv.h"
#include "st25r3916_emul_listen.h"
#include "st25r3916_emul_regs.h"
#include "st25r3916_reg.h"

LOG_MODULE_REGISTER(nfcs_l0_st25r3916_emul, CONFIG_NFC_STACK_ST25R3916_LOG_LEVEL);

/* Top two bits of the first byte: the SPI operation mode. DS12484 Table 11; DS13541 Table 12. */
#define EMUL_MODE_MASK (0x3U << 6)

/* The four interrupt status registers clear when read. DS12484 Tables 62-65; DS13541 Tables 62-65.
 */
#define EMUL_IRQ_FIRST ST25R3916_REG_MAIN_INTERRUPT
#define EMUL_IRQ_LAST  ST25R3916_REG_PASSIVE_TARGET_INTERRUPT
#define EMUL_IRQ_REGS  4

/* The four mask registers, in the same order. DS12484 Tables 58-61; DS13541 Tables 58-61. */
#define EMUL_MASK_FIRST ST25R3916_REG_MASK_MAIN_INTERRUPT

/*
 * RFU bits of the four mask registers: bit 0 of 16h and bit 2 of 19h on both
 * chips, and bit 0 of 18h on the ST25R3916B, where the ST25R3916 has M_wcap.
 * DS12484 Tables 58-61; DS13541 Tables 58-61. A devicetree with one kind of
 * chip uses only one of the two tables.
 */
static const uint8_t mask_rfu_st25r3916[EMUL_IRQ_REGS] __maybe_unused = {BIT(0), 0, 0, BIT(2)};
static const uint8_t mask_rfu_st25r3916b[EMUL_IRQ_REGS] __maybe_unused = {BIT(0), 0, BIT(0),
									  BIT(2)};

/* Test register space reached through Test access: 6-bit addresses. DS12484 4.4.17. */
#define EMUL_TEST_REG_COUNT 64

/* Chosen, not specified: no datasheet gives an oscillator start-up time. */
#define EMUL_OSC_DELAY_DEFAULT      K_MSEC(1)
/* Below the 5 ms maximum of DS12484 and DS13541 section 4.4.10. */
#define EMUL_ADJUST_DELAY_DEFAULT   K_MSEC(2)
/* reg = 1001b in the Regulator display register; any value would do. DS12484 Table 91. */
#define EMUL_ADJUST_RESULT_DEFAULT  0x90
/* Chosen, not specified: DS13541 section 4.4.15 gives no duration. */
#define EMUL_RC_CAL_DELAY_DEFAULT   K_MSEC(1)
/* rc_cal_ro = 011b, the centre of the range. DS13541 Table 112. */
#define EMUL_RC_CAL_READOUT_DEFAULT 0x03

/* Which chips have a direct command, and in which modes it is accepted. */
#define CMD_ON_ST25R3916  BIT(0)
#define CMD_ON_ST25R3916B BIT(1)
#define CMD_ON_BOTH_CHIPS (CMD_ON_ST25R3916 | CMD_ON_ST25R3916B)
/* Not accepted while the wu bit is set ("All except wu"). */
#define CMD_NOT_WU        BIT(2)

struct emul_cmd_info {
	uint8_t code;
	/* Operation control bits that must be set. */
	uint8_t needs;
	uint8_t flags;
};

#define CMD_EN    ST25R3916_BIT_EN
#define CMD_EN_TX (ST25R3916_BIT_EN | ST25R3916_BIT_TX_EN)
#define CMD_EN_RX (ST25R3916_BIT_EN | ST25R3916_BIT_RX_EN)

/* Direct commands. DS12484 Table 13; DS13541 Table 14. */
static const struct emul_cmd_info emul_cmds[] = {
	{ST25R3916_CMD_SET_DEFAULT, 0, CMD_ON_BOTH_CHIPS},
	/* C1h is the second code of Set default. */
	{0xC1, 0, CMD_ON_BOTH_CHIPS},
	{ST25R3916_CMD_STOP_ALL_ACTIVITIES, CMD_EN, CMD_ON_BOTH_CHIPS},
	/* C3h is the second code of Stop all activities. */
	{0xC3, CMD_EN, CMD_ON_BOTH_CHIPS},
	{ST25R3916_CMD_TRANSMIT_WITH_CRC, CMD_EN, CMD_ON_BOTH_CHIPS},
	{ST25R3916_CMD_TRANSMIT_WITHOUT_CRC, CMD_EN, CMD_ON_BOTH_CHIPS},
	{ST25R3916_CMD_TRANSMIT_REQA, CMD_EN_TX, CMD_ON_BOTH_CHIPS},
	{ST25R3916_CMD_TRANSMIT_WUPA, CMD_EN_TX, CMD_ON_BOTH_CHIPS},
	{ST25R3916_CMD_NFC_INITIAL_FIELD_ON, CMD_EN, CMD_ON_BOTH_CHIPS},
	{ST25R3916_CMD_NFC_RESPONSE_FIELD_ON, CMD_EN, CMD_ON_BOTH_CHIPS},
	{ST25R3916_CMD_GO_TO_SENSE, CMD_EN_RX, CMD_ON_BOTH_CHIPS},
	{ST25R3916_CMD_GO_TO_SLEEP, CMD_EN_RX, CMD_ON_BOTH_CHIPS},
	{ST25R3916_CMD_MASK_RECEIVE_DATA, 0, CMD_ON_BOTH_CHIPS},
	{ST25R3916_CMD_UNMASK_RECEIVE_DATA, 0, CMD_ON_BOTH_CHIPS},
	{ST25R3916_CMD_CHANGE_AM_MODULATION_STATE, CMD_EN_TX, CMD_ON_BOTH_CHIPS},
	{ST25R3916_CMD_MEASURE_AMPLITUDE, 0, CMD_ON_BOTH_CHIPS},
	{ST25R3916_CMD_RESET_RX_GAIN, CMD_EN, CMD_ON_BOTH_CHIPS},
	{ST25R3916_CMD_ADJUST_REGULATORS, CMD_EN, CMD_ON_BOTH_CHIPS},
	{ST25R3916_CMD_CALIBRATE_DRIVER_TIMING, CMD_EN, CMD_ON_BOTH_CHIPS},
	{ST25R3916_CMD_MEASURE_PHASE, 0, CMD_ON_BOTH_CHIPS},
	{ST25R3916_CMD_CLEAR_RSSI, CMD_EN, CMD_ON_BOTH_CHIPS},
	{ST25R3916_CMD_CLEAR_FIFO, CMD_EN, CMD_ON_BOTH_CHIPS},
	{ST25R3916_CMD_ENTER_TRANSPARENT_MODE, CMD_EN, CMD_ON_BOTH_CHIPS},
	{ST25R3916_CMD_CALIBRATE_CAPACITIVE_SENSOR, 0, CMD_ON_ST25R3916},
	{ST25R3916_CMD_MEASURE_CAPACITANCE, 0, CMD_ON_ST25R3916},
	{ST25R3916_CMD_MEASURE_POWER_SUPPLY, CMD_EN, CMD_ON_BOTH_CHIPS},
	{ST25R3916_CMD_START_GENERAL_PURPOSE_TIMER, CMD_EN, CMD_ON_BOTH_CHIPS},
	{ST25R3916_CMD_START_WAKE_UP_TIMER, 0, CMD_ON_BOTH_CHIPS | CMD_NOT_WU},
	{ST25R3916_CMD_START_MASK_RECEIVE_TIMER, CMD_EN, CMD_ON_BOTH_CHIPS},
	{ST25R3916_CMD_START_NO_RESPONSE_TIMER, CMD_EN, CMD_ON_BOTH_CHIPS},
	{ST25R3916_CMD_START_PPON2_TIMER, CMD_EN, CMD_ON_BOTH_CHIPS},
	{ST25R3916_CMD_STOP_NO_RESPONSE_TIMER, CMD_EN, CMD_ON_BOTH_CHIPS},
	{ST25R3916_CMD_TRIGGER_RC_CALIBRATION, CMD_EN, CMD_ON_ST25R3916B},
	{ST25R3916_CMD_TEST_ACCESS, 0, CMD_ON_BOTH_CHIPS},
};

struct st25r3916_emul_cfg {
	/* Register table of this chip, from st25r3916_emul_regs.h. */
	const struct st25r3916_emul_reg (*regs)[ST25R3916_REG_COUNT];
	/* RFU bits of the four mask registers. */
	const uint8_t *mask_rfu;
	/* The node's IRQ line. */
	struct gpio_dt_spec irq;
	/* CMD_ON_ST25R3916 or CMD_ON_ST25R3916B. */
	uint8_t chip;
};

struct st25r3916_emul_frame {
	uint16_t len;
	/* The oscillator was running and stable when the frame started. */
	bool osc_stable;
	uint8_t bytes[ST25R3916_EMUL_FRAME_LOG_BYTES];
};

enum emul_osc {
	EMUL_OSC_OFF,
	EMUL_OSC_STARTING,
	EMUL_OSC_STABLE,
};

/* Where the frame on air is. */
enum emul_rf_state {
	RF_IDLE,
	/* From a transmit command to I_txe. */
	RF_TX,
	/* After I_txe, waiting for the answer to start or the No-response timer to expire. */
	RF_WAIT,
	/* From I_rxs to I_rxe. */
	RF_RX,
};

/* What the next RF timer expiry does while an answer is received. */
enum emul_rx_stage {
	RX_STAGE_ERRORS,
	RX_STAGE_END,
	/* Made never to end. */
	RX_STAGE_HUNG,
};

/*
 * Preparation of Transmit with or without CRC since the previous transmit
 * command: Clear FIFO, then the number of bytes, then the FIFO data. DS12484
 * and DS13541 section 4.4.4.
 */
enum emul_tx_prep {
	PREP_NONE,
	PREP_CLEARED,
	PREP_LENGTH,
	PREP_LOADED,
	/* FIFO data came after the clear but before the number of bytes. */
	PREP_DATA_BEFORE_LENGTH,
};

struct emul_answer {
	uint32_t delay_fc;
	/* Taken with no_rx_par: the FIFO bytes are the stream on air, 8 bit periods each. */
	bool raw;
	/* Time on air in carrier periods; 0 to compute it from the length. */
	uint32_t air_fc;
	/*
	 * From the first edge to the start the chip detects, carrier periods; 0
	 * for four bit periods (answer_start_fc()).
	 */
	uint32_t start_fc;
	uint16_t len;
	uint8_t last_bits;
	uint8_t collision_display;
	uint32_t flags;
	uint8_t data[ST25R3916_EMUL_ANSWER_MAX_LEN];
};

/* Progress of the reg_s toggle that Adjust regulators needs. DS12484 4.4.10; DS13541 4.4.10. */
enum emul_reg_s_toggle {
	EMUL_TOGGLE_NONE,
	/* reg_s was written 1. */
	EMUL_TOGGLE_SET,
	/* reg_s was written 1, then 0. */
	EMUL_TOGGLE_DONE,
};

struct st25r3916_emul_data {
	/* These are set up once and survive st25r3916_emul_reset(). */
	const struct emul *target;
	/* Where the chip's EoF ends (st25r3916_emul_set_eof()): reading 1 or 2. */
	uint8_t eof_reading;
	/* The poller's pause length, in carrier periods. */
	uint8_t pause_fc;
	struct k_spinlock lock;
	struct k_timer osc_timer;
	struct k_timer cmd_timer;
	/* End of transmission, start and end of the answer. */
	struct k_timer rf_timer;
	/* Expiry of the No-response timer. */
	struct k_timer nrt_timer;

	/* Everything from here on is cleared by st25r3916_emul_reset(). */
	uint8_t regs[2][ST25R3916_REG_COUNT];

	/* Ring buffer: fifo_count bytes from fifo_head on. */
	uint8_t fifo[ST25R3916_FIFO_SIZE];
	uint16_t fifo_head;
	uint16_t fifo_count;
	bool fifo_ovr;
	bool fifo_unf;
	/* fifo_lb and np_lb of the last reception. */
	uint8_t fifo_lb;
	bool np_lb;

	enum emul_rf_state rf_state;
	enum emul_rx_stage rx_stage;
	enum emul_tx_prep tx_prep;
	uint32_t rf_faults;
	/* The transmission in progress was made never to end. */
	bool tx_hangs;
	/* Stop all activities came since the previous transmit command. */
	bool stop_since_frame;
	/* Transmit REQA or WUPA switched the CRC check off (4.4.4). */
	bool crc_auto_off;
	bool nrt_running;
	/* nrt_emv as it was when the running No-response timer started. */
	bool nrt_emv;
	/* Uptime in ticks until which the Mask receive timer runs. */
	int64_t mrt_end;
	/* The answer to the frame in progress, if there is one. */
	bool answer_valid;
	struct emul_answer answer;
	struct emul_answer answers[ST25R3916_EMUL_ANSWER_QUEUE_DEPTH];
	uint8_t answer_head;
	uint8_t answer_count;
	struct st25r3916_emul_rf_frame rf_frames[ST25R3916_EMUL_RF_LOG_DEPTH];
	uint32_t rf_frame_count;

	uint8_t pt_memory[ST25R3916_PT_MEMORY_SIZE];

	uint8_t test_regs[EMUL_TEST_REG_COUNT];
	bool power_on_test_write_done;
	/* Wake-up mode: wu set and en clear in Operation control (DS12484 4.2.5, Table 21). */
	bool wu_active;
	/* Times Wake-up mode was entered. */
	uint32_t wu_entries;
	/* A change near the antenna that the next wake-up measurement sees. */
	bool wu_change;

	enum emul_osc osc;
	enum emul_reg_s_toggle reg_s_toggle;
	/* The long direct command that runs, or 0. */
	uint8_t running_cmd;
	/* It was made never to finish. */
	bool cmd_hangs;
	/* Frames received while a command that never finishes ran. */
	uint32_t hung_frames;

	/* Interrupt word of bits to set right after their register is read. */
	uint32_t irq_after_read;
	/* Interrupt word of bits set again after each read, and the reads left for that. */
	uint32_t irq_reassert;
	uint32_t irq_reassert_reads;
	bool pin_stuck;
	bool pin_level;

	k_timeout_t osc_delay;
	k_timeout_t adjust_delay;
	k_timeout_t rc_cal_delay;
	uint8_t adjust_result;
	uint8_t rc_cal_readout;

	uint8_t cmd_log[ST25R3916_EMUL_CMD_LOG_DEPTH];
	uint32_t cmd_count;

	struct st25r3916_emul_frame frames[ST25R3916_EMUL_FRAME_LOG_DEPTH];
	uint32_t frame_count;

	uint32_t violations;
	const char *reason;

	uint32_t fail_skip;
	uint32_t fail_count;
	int fail_err;

	/* Listeners and the field they see. */
	struct st25r3916_emul_listener listeners[ST25R3916_EMUL_LISTENERS_MAX];
	uint8_t listener_count;
	bool field;
	/* The frame on air for the listeners, CRC_A included. */
	uint8_t air_tx[ST25R3916_FIFO_SIZE + 2];
	struct st25r3916_emul_listen_frame air_rx[ST25R3916_EMUL_LISTENERS_MAX];
	/* The superposed answer, one AIR_ value per bit period. */
	uint8_t air_slots[2 * ST25R3916_EMUL_LISTEN_SLOTS_MAX];
	/* Strength of each listener (st25r3916_emul_listener_strength()). */
	uint8_t strength[ST25R3916_EMUL_LISTENERS_MAX];
	/* The mix script (st25r3916_emul_mix_set()), its length, the next step, looping. */
	struct st25r3916_emul_mix mix[ST25R3916_EMUL_MIX_SCRIPT_MAX];
	uint8_t mix_count;
	uint8_t mix_next;
	bool mix_loop;
	/* Contested anticollision answers since the last reset or mix_set. */
	uint32_t mix_contested;

	struct st25r3916_emul_air_event air_log[ST25R3916_EMUL_AIR_LOG_DEPTH];
	uint32_t air_count;
	/* The last frame logged has not ended yet. */
	bool air_open;

	/* Test faults aimed at one register write or one direct command. */
	struct {
		uint8_t reg;
		uint8_t mask;
		uint8_t match;
		uint32_t skip;
		uint32_t count;
	} fail_write;
	struct {
		uint8_t cmd;
		uint32_t skip;
		uint32_t count;
	} fail_cmd;
};

/* What the frame being received is doing. */
enum emul_phase {
	PHASE_MODE,
	PHASE_SPACE_B,
	PHASE_TEST_ACCESS,
	PHASE_REG_WRITE,
	PHASE_REG_READ,
	PHASE_TEST_WRITE,
	PHASE_FIFO_LOAD,
	PHASE_FIFO_READ,
	PHASE_PT_LOAD,
	PHASE_CMD,
	/* A violation happened; the rest of the frame is not interpreted. */
	PHASE_IGNORE,
};

struct emul_frame_state {
	enum emul_phase phase;
	/* Register space: 0 for A, 1 for B. */
	uint8_t space;
	/* Next register address; may run past the last one. */
	unsigned int addr;
	/* Next passive target memory location and the end of the area. */
	unsigned int pt_pos;
	unsigned int pt_end;
	/* Bytes after the mode byte. */
	size_t data_bytes;
	/* Direct command to run when the frame ends. */
	uint8_t cmd;
};

/* One direction of a frame, walked one byte at a time. */
struct emul_cursor {
	const struct spi_buf *buf;
	size_t bufs_left;
	size_t off;
};

static void note_violation(struct st25r3916_emul_data *data, struct emul_frame_state *f,
			   const char *reason)
{
	data->violations++;
	data->reason = reason;
	if (f != NULL) {
		f->phase = PHASE_IGNORE;
	}
	LOG_WRN("violation: %s", reason);
}

static const struct st25r3916_emul_reg *reg_info(const struct st25r3916_emul_cfg *cfg,
						 uint8_t space, unsigned int addr)
{
	return &cfg->regs[space][addr];
}

static bool osc_stable(const struct st25r3916_emul_data *data)
{
	return (data->regs[0][ST25R3916_REG_OPERATION_CONTROL] & ST25R3916_BIT_EN) != 0 &&
	       data->osc == EMUL_OSC_STABLE;
}

/*
 * The IRQ pin is high while a status bit is set that is not masked. DS12484
 * section 4.3.1; DS13541 4.3.1. The emulated GPIO line only takes a level once
 * the driver has made it an input.
 */
static void pin_update(const struct st25r3916_emul_cfg *cfg, struct st25r3916_emul_data *data)
{
	bool level = data->pin_stuck;
#ifdef CONFIG_GPIO_EMUL
	gpio_flags_t flags = 0;
#endif

	for (unsigned int i = 0; i < EMUL_IRQ_REGS; i++) {
		uint8_t unmasked =
			data->regs[0][EMUL_IRQ_FIRST + i] & ~data->regs[0][EMUL_MASK_FIRST + i];

		if (unmasked != 0) {
			level = true;
		}
	}
	data->pin_level = level;

#ifdef CONFIG_GPIO_EMUL
	if (cfg->irq.port == NULL || !device_is_ready(cfg->irq.port)) {
		return;
	}
	if (gpio_emul_flags_get(cfg->irq.port, cfg->irq.pin, &flags) != 0 ||
	    (flags & GPIO_INPUT) == 0) {
		return;
	}
	(void)gpio_emul_input_set(cfg->irq.port, cfg->irq.pin, level ? 1 : 0);
#else
	ARG_UNUSED(cfg);
#endif
}

/* Write the FIFO state into the FIFO status registers. DS12484 Tables 66-67; DS13541 66-67. */
static void fifo_sync_status(struct st25r3916_emul_data *data)
{
	uint8_t status2 = FIELD_PREP(ST25R3916_FIELD_FIFO_B_9_8, data->fifo_count >> 8);

	if (data->fifo_unf) {
		status2 |= ST25R3916_BIT_FIFO_UNF;
	}
	if (data->fifo_ovr) {
		status2 |= ST25R3916_BIT_FIFO_OVR;
	}
	status2 |= FIELD_PREP(ST25R3916_FIELD_FIFO_LB, data->fifo_lb);
	if (data->np_lb) {
		status2 |= ST25R3916_BIT_NP_LB;
	}

	data->regs[0][ST25R3916_REG_FIFO_STATUS_1] = data->fifo_count & 0xFF;
	data->regs[0][ST25R3916_REG_FIFO_STATUS_2] = status2;
}

static void fifo_clear(struct st25r3916_emul_data *data)
{
	data->fifo_head = 0;
	data->fifo_count = 0;
	data->fifo_ovr = false;
	data->fifo_unf = false;
	data->fifo_lb = 0;
	data->np_lb = false;
	fifo_sync_status(data);
}

static bool fifo_push(struct st25r3916_emul_data *data, uint8_t byte)
{
	if (data->fifo_count == ST25R3916_FIFO_SIZE) {
		data->fifo_ovr = true;
		fifo_sync_status(data);
		return false;
	}

	data->fifo[(data->fifo_head + data->fifo_count) % ST25R3916_FIFO_SIZE] = byte;
	data->fifo_count++;
	fifo_sync_status(data);

	return true;
}

/* An empty FIFO reads 0 and sets the underflow flag. DS12484 section 4.3.1; DS13541 4.3.1. */
static uint8_t fifo_pop(struct st25r3916_emul_data *data)
{
	uint8_t byte;

	if (data->fifo_count == 0) {
		data->fifo_unf = true;
		fifo_sync_status(data);
		return 0;
	}

	byte = data->fifo[data->fifo_head];
	data->fifo_head = (data->fifo_head + 1) % ST25R3916_FIFO_SIZE;
	data->fifo_count--;
	fifo_sync_status(data);

	return byte;
}

/*
 * Registers back to their reset values, FIFO empty: power-up. DS12484 section
 * 4.4.1; DS13541 4.4.1. The Set default command keeps Operation control; see
 * frame_end().
 */
static void regs_reset(const struct st25r3916_emul_cfg *cfg, struct st25r3916_emul_data *data)
{
	for (unsigned int space = 0; space < 2; space++) {
		for (unsigned int addr = 0; addr < ST25R3916_REG_COUNT; addr++) {
			data->regs[space][addr] = cfg->regs[space][addr].reset;
		}
	}
	fifo_clear(data);
}

/* osc_ok shows a stable oscillator. DS12484 Table 98; DS13541 Table 98. */
static void osc_sync_status(struct st25r3916_emul_data *data)
{
	uint8_t *aux = &data->regs[0][ST25R3916_REG_AUXILIARY_DISPLAY];

	if (osc_stable(data)) {
		*aux |= ST25R3916_BIT_OSC_OK;
	} else {
		*aux &= ~ST25R3916_BIT_OSC_OK;
	}
}

/* The start-up is over: osc_ok and I_osc. DS12484 4.2.6, Table 62; DS13541 4.2.5, Table 62. */
static void osc_now_stable(struct st25r3916_emul_data *data)
{
	data->osc = EMUL_OSC_STABLE;
	osc_sync_status(data);
	data->regs[0][ST25R3916_REG_MAIN_INTERRUPT] |= ST25R3916_BIT_I_OSC;
}

/* en went from 0 to 1. DS12484 section 4.2.6; DS13541 section 4.2.5. */
static void osc_start(struct st25r3916_emul_data *data)
{
	if (data->osc != EMUL_OSC_OFF) {
		return;
	}
	if (K_TIMEOUT_EQ(data->osc_delay, K_NO_WAIT)) {
		osc_now_stable(data);
		return;
	}
	data->osc = EMUL_OSC_STARTING;
	if (!K_TIMEOUT_EQ(data->osc_delay, K_FOREVER)) {
		k_timer_start(&data->osc_timer, data->osc_delay, K_NO_WAIT);
	}
}

/* A command that hangs ends without an interrupt; one that runs keeps running. */
static void cmd_abort_hung(struct st25r3916_emul_data *data)
{
	if (data->running_cmd != 0 && data->cmd_hangs) {
		data->running_cmd = 0;
		data->cmd_hangs = false;
	}
}

/*
 * Stop all activities stops direct command execution (DS12484 Table 13 and
 * 4.4.2; DS13541 Table 14 and 4.4.2): a running command ends without its
 * result and without an interrupt.
 */
static void cmd_stop(struct st25r3916_emul_data *data)
{
	k_timer_stop(&data->cmd_timer);
	data->running_cmd = 0;
	data->cmd_hangs = false;
}

/* en went from 1 to 0: Power-down. DS12484 section 4.2.11; DS13541 section 4.2.10. */
static void osc_stop(struct st25r3916_emul_data *data)
{
	k_timer_stop(&data->osc_timer);
	data->osc = EMUL_OSC_OFF;
	osc_sync_status(data);
	cmd_abort_hung(data);
}

/* A long command ends: its result, then I_dct. DS12484 4.4.10; DS13541 4.4.10, 4.4.15. */
static void cmd_finish(struct st25r3916_emul_data *data, uint8_t cmd)
{
	if (cmd == ST25R3916_CMD_ADJUST_REGULATORS) {
		/* Regulator display register. DS12484 Table 91; DS13541 Table 91. */
		data->regs[1][ST25R3916_REG_REGULATOR_DISPLAY & ST25R3916_SPI_ADDR_MASK] =
			data->adjust_result;
	} else {
		/* AWS time 6 register. DS13541 Table 112. */
		data->regs[1][ST25R3916_REG_AWS_TIME_6 & ST25R3916_SPI_ADDR_MASK] =
			data->rc_cal_readout & ST25R3916_FIELD_RC_CAL_RO;
	}
	data->regs[0][ST25R3916_REG_TIMER_AND_NFC_INTERRUPT] |= ST25R3916_BIT_I_DCT;
	data->running_cmd = 0;
	data->cmd_hangs = false;
}

static void cmd_start(struct st25r3916_emul_data *data, uint8_t cmd, k_timeout_t delay)
{
	if (K_TIMEOUT_EQ(delay, K_NO_WAIT)) {
		cmd_finish(data, cmd);
		return;
	}
	data->running_cmd = cmd;
	data->cmd_hangs = K_TIMEOUT_EQ(delay, K_FOREVER);
	if (!data->cmd_hangs) {
		k_timer_start(&data->cmd_timer, delay, K_NO_WAIT);
	}
}

static void osc_timer_expired(struct k_timer *timer)
{
	struct st25r3916_emul_data *data =
		CONTAINER_OF(timer, struct st25r3916_emul_data, osc_timer);
	const struct st25r3916_emul_cfg *cfg = data->target->cfg;
	k_spinlock_key_t key = k_spin_lock(&data->lock);

	if (data->osc == EMUL_OSC_STARTING) {
		osc_now_stable(data);
		pin_update(cfg, data);
	}

	k_spin_unlock(&data->lock, key);
}

static void cmd_timer_expired(struct k_timer *timer)
{
	struct st25r3916_emul_data *data =
		CONTAINER_OF(timer, struct st25r3916_emul_data, cmd_timer);
	const struct st25r3916_emul_cfg *cfg = data->target->cfg;
	k_spinlock_key_t key = k_spin_lock(&data->lock);

	if (data->running_cmd != 0 && !data->cmd_hangs) {
		cmd_finish(data, data->running_cmd);
		pin_update(cfg, data);
	}

	k_spin_unlock(&data->lock, key);
}

/*
 * The RF side, as a reader. See the assumptions at the top for what the
 * datasheets leave open.
 */

/* Carrier periods per bit at fc/128, the only bit rate modelled. DS12484 Table 26; DS13541 27. */
#define EMUL_BIT_FC 128

/*
 * Bit periods from the answer's first edge to the start the chip detects:
 * four, with rx_start_emv 0. DS12484 and DS13541 Table 38 (assumptions at the
 * top for where they are counted from).
 */
#define EMUL_RX_START_BITS 4

/* Mask receive timer step without and with mrt_step. DS12484 Tables 48, 51; DS13541 48, 51. */
#define EMUL_MRT_STEP_FC      64
#define EMUL_MRT_STEP_LONG_FC 512

/* Bits of a byte on air: 8 data bits and the parity bit. DS12484 Table 27; DS13541 Table 28. */
#define EMUL_BYTE_BITS        9
#define EMUL_BYTE_BITS_NO_PAR 8

/* REQA and WUPA are 7-bit short frames, and a CRC is two bytes: the chip's public header. */
#define EMUL_SHORT_FRAME_BITS 7
#define EMUL_CRC_BYTES        2

/*
 * Initiator operation modes the chip has: om values with targ = 0. DS12484
 * Table 23; DS13541 Table 24.
 */
static const uint8_t emul_initiator_modes[] = {0, 1, 2, 3, 4, 14, 15};

/* om of Sub-carrier stream mode (DS12484 Table 23; DS13541 Table 24). */
#define EMUL_OM_SUBC_STREAM 14U

/* The time of @p fc carrier periods, rounded up to a microsecond, and never zero. */
static k_timeout_t fc_timeout(uint64_t fc)
{
	int64_t us = (int64_t)DIV_ROUND_UP(fc * USEC_PER_SEC, ST25R3916_FC_HZ);

	return K_USEC(MAX(us, 1));
}

static struct st25r3916_emul_rf_frame *rf_last(struct st25r3916_emul_data *data)
{
	return &data->rf_frames[(data->rf_frame_count - 1) % ST25R3916_EMUL_RF_LOG_DEPTH];
}

static bool mrt_running(const struct st25r3916_emul_data *data)
{
	return data->mrt_end != 0 && k_uptime_ticks() < data->mrt_end;
}

static void nrt_stop(struct st25r3916_emul_data *data)
{
	k_timer_stop(&data->nrt_timer);
	data->nrt_running = false;
}

/*
 * Listeners and the air log. See the assumptions at the top for what the
 * datasheets leave open.
 */

/* A listener-made collision: I_col without the Collision display (a longer message, Table 68). */
#define EMUL_ANSWER_NO_DISPLAY BIT(31)

/* Superposed bit period values. */
#define AIR_NONE 0
#define AIR_0    1
#define AIR_1    2
#define AIR_X    3

/* CRC_A preset, no final inversion. NFC Forum Digital 2.3 Req 6.4.1.3. */
#define EMUL_CRC_A_PRESET         0x6363U
/* 1021h reflected, for a register shifted right (Zephyr include/zephyr/sys/crc.h). */
#define EMUL_CRC_A_POLY_REFLECTED 0x8408U

/* REQA and WUPA on air: 26h and 52h. NFC Forum Digital 2.3 Tables 8 and 7. */
#define EMUL_SENS_REQ 0x26U
#define EMUL_ALL_REQ  0x52U

static uint16_t emul_crc_a(const uint8_t *buf, size_t len)
{
	uint16_t crc = EMUL_CRC_A_PRESET;

	for (size_t i = 0; i < len; i++) {
		crc ^= buf[i];
		for (unsigned int b = 0; b < 8; b++) {
			crc = (crc & 1U) != 0 ? (crc >> 1) ^ EMUL_CRC_A_POLY_REFLECTED : crc >> 1;
		}
	}

	return crc;
}

static int64_t air_now_us(void)
{
	return (int64_t)k_cyc_to_us_floor64(k_cycle_get_64());
}

static struct st25r3916_emul_air_event *air_log_next(struct st25r3916_emul_data *data, uint8_t kind)
{
	struct st25r3916_emul_air_event *ev =
		&data->air_log[data->air_count % ST25R3916_EMUL_AIR_LOG_DEPTH];

	(void)memset(ev, 0, sizeof(*ev));
	ev->kind = kind;
	ev->start_us = air_now_us();
	data->air_count++;

	return ev;
}

static struct st25r3916_emul_air_event *air_log_last(struct st25r3916_emul_data *data)
{
	return &data->air_log[(data->air_count - 1) % ST25R3916_EMUL_AIR_LOG_DEPTH];
}

static void air_frame_begin(struct st25r3916_emul_data *data,
			    const struct st25r3916_emul_rf_frame *rec)
{
	struct st25r3916_emul_air_event *ev = air_log_next(data, ST25R3916_EMUL_AIR_FRAME);

	ev->cmd = rec->cmd;
	ev->len = rec->len;
	ev->last_bits = rec->last_bits;
	ev->tx_crc = rec->tx_crc;
	ev->antcl = rec->antcl;
	ev->nrt_fc = rec->nrt_fc;
	ev->mrt_fc = rec->mrt_fc;
	(void)memcpy(ev->bytes, rec->bytes, MIN(rec->len, sizeof(ev->bytes)));
	data->air_open = true;
}

static void air_frame_end(struct st25r3916_emul_data *data, uint8_t outcome)
{
	struct st25r3916_emul_air_event *ev;

	if (!data->air_open) {
		return;
	}
	ev = air_log_last(data);
	ev->outcome = outcome;
	ev->end_us = air_now_us();
	data->air_open = false;
}

/* The field is the transmitter, which needs Ready mode: en and tx_en. DS12484 4.2.13. */
static void field_sync(struct st25r3916_emul_data *data)
{
	uint8_t op = data->regs[0][ST25R3916_REG_OPERATION_CONTROL];
	bool on = (op & ST25R3916_BIT_EN) != 0 && (op & ST25R3916_BIT_TX_EN) != 0;

	/* A passive target makes no field of its own (st25r3916_emul_listen.c). */
	on = on && (data->regs[0][ST25R3916_REG_MODE_DEFINITION] & ST25R3916_BIT_TARG) == 0;
	if (on == data->field) {
		return;
	}
	data->field = on;
	(void)air_log_next(data, on ? ST25R3916_EMUL_AIR_FIELD_ON : ST25R3916_EMUL_AIR_FIELD_OFF);
	for (size_t i = 0; i < data->listener_count; i++) {
		data->listeners[i].field(data->listeners[i].ctx, on);
	}
	st25r3916_emul_bfv_field(data->target, on);
}

/* The frame of a transmit command as it goes on air; returns its data bits. */
static uint16_t air_poll_frame(struct st25r3916_emul_data *data,
			       const struct st25r3916_emul_rf_frame *rec)
{
	uint16_t crc;

	if (rec->cmd == ST25R3916_CMD_TRANSMIT_REQA || rec->cmd == ST25R3916_CMD_TRANSMIT_WUPA) {
		data->air_tx[0] =
			rec->cmd == ST25R3916_CMD_TRANSMIT_REQA ? EMUL_SENS_REQ : EMUL_ALL_REQ;
		return EMUL_SHORT_FRAME_BITS;
	}
	(void)memcpy(data->air_tx, rec->bytes, rec->len);
	if (!rec->tx_crc) {
		return rec->ntx * 8U + rec->last_bits;
	}
	crc = emul_crc_a(rec->bytes, rec->ntx);
	data->air_tx[rec->ntx] = crc & 0xFF;
	data->air_tx[rec->ntx + 1] = crc >> 8;

	return (rec->ntx + EMUL_CRC_BYTES) * 8U;
}

/*
 * The last bit the frame put on air before EoF, as Digital 2.3 Figure 8
 * counts it: b7 of REQA and WUPA (section 6.3.2); the last data bit of a
 * frame that ends inside a byte or carries no parity; else the odd parity bit
 * (Req 6.3.3.1) of the last byte, CRC_A2 with Transmit with CRC.
 */
static uint8_t air_last_bit(const struct st25r3916_emul_data *data,
			    const struct st25r3916_emul_rf_frame *rec, uint16_t bits)
{
	uint8_t last;

	if (bits % 8U != 0U || rec->no_tx_par) {
		return (data->air_tx[(bits - 1U) / 8U] >> ((bits - 1U) % 8U)) & 1U;
	}
	last = data->air_tx[bits / 8U - 1U];

	return (POPCOUNT(last) % 2U) == 0U ? 1U : 0U;
}

/*
 * Carrier periods from the end of the poller's last pause, where Digital 2.3
 * measures FDT_A,LISTEN (Figure 8), to the end of the chip's EoF, where its
 * timers start (see the assumptions at the top): (128 or 192) - pause after
 * a last bit of 0 or 1 under reading 1, one bit duration more under reading 2.
 */
static uint32_t eof_offset_fc(const struct st25r3916_emul_data *data, uint8_t last)
{
	uint32_t end = (last != 0U ? EMUL_BIT_FC + EMUL_BIT_FC / 2U : EMUL_BIT_FC) - data->pause_fc;

	return data->eof_reading == 2U ? end + EMUL_BIT_FC : end;
}

/*
 * Superposes the answers in air_rx[] marked in @p answered into air_slots[];
 * returns the number of bit periods and sets @p delay_fc to the earliest
 * start.
 */
static size_t air_superpose(struct st25r3916_emul_data *data, uint8_t answered, uint32_t *delay_fc)
{
	uint32_t first = UINT32_MAX;
	size_t total = 0;

	for (size_t i = 0; i < data->listener_count; i++) {
		if ((answered & BIT(i)) != 0) {
			first = MIN(first, data->air_rx[i].delay_fc);
		}
	}
	(void)memset(data->air_slots, AIR_NONE, sizeof(data->air_slots));
	for (size_t i = 0; i < data->listener_count; i++) {
		const struct st25r3916_emul_listen_frame *a = &data->air_rx[i];
		size_t shift;

		if ((answered & BIT(i)) == 0) {
			continue;
		}
		shift = (a->delay_fc - first) / EMUL_BIT_FC;
		for (size_t t = 0; t < a->slots && shift + t < sizeof(data->air_slots); t++) {
			uint8_t v = (a->sym[t / 8] & BIT(t % 8)) != 0 ? AIR_1 : AIR_0;
			uint8_t *slot = &data->air_slots[shift + t];

			*slot = *slot == AIR_NONE || *slot == v ? v : AIR_X;
		}
		total = MAX(total, MIN(shift + a->slots, sizeof(data->air_slots)));
	}
	*delay_fc = first;

	return total;
}

static bool odd_parity_ok(uint8_t byte, bool parity)
{
	return ((POPCOUNT(byte) + (parity ? 1 : 0)) & 1) == 1;
}

/*
 * A collision the mix script makes the chip report (st25r3916_emul_mix_set()):
 * at frame bit @c at, a data bit or (with @c parity) the parity bit after
 * @c at data bits; @c cut ends the reception there. @c at UINT_MAX for none.
 */
struct air_inject {
	unsigned int at;
	bool parity;
	bool cut;
};

static const struct air_inject air_no_inject = {.at = UINT_MAX};

/*
 * What the chip makes of the superposed bit periods: the FIFO bytes, fifo_lb,
 * np_lb, and which errors and collision it reports. DS12484 2.2.13, 4.2.13,
 * Tables 62, 64, 67, 68; DS13541 the same.
 */
/*
 * air_decode() with no_rx_par: the bit periods go into the FIFO as they came,
 * parity bits included, bit 0 of the first byte first; no parity or CRC is
 * judged (DS12484 Table 27; DS13541 Table 28). A collided bit period goes in
 * as 1 and raises I_col without the Collision display (Table 68: not set
 * outside anticollision frames; whether I_col comes with no_rx_par is not
 * stated, assumed as in any frame).
 */
static void air_decode_raw(struct st25r3916_emul_data *data, size_t total)
{
	struct emul_answer *a = &data->answer;
	const uint8_t *s = data->air_slots;
	size_t pos = 0;
	bool col = false;

	(void)memset(a->data, 0, sizeof(a->data));
	a->flags = 0;
	a->collision_display = 0;
	while (pos < total && s[pos] != AIR_NONE && pos / 8U < sizeof(a->data)) {
		uint8_t v = s[pos];

		if (v == AIR_X) {
			col = true;
			v = AIR_1;
		}
		if (v == AIR_1) {
			a->data[pos / 8U] |= BIT(pos % 8U);
		}
		pos++;
	}
	a->len = DIV_ROUND_UP(pos, 8U);
	a->last_bits = pos % 8U;
	a->air_fc = total * EMUL_BIT_FC;
	if (col) {
		a->flags |= ST25R3916_EMUL_ANSWER_COLLISION | EMUL_ANSWER_NO_DISPLAY;
	}
}

static void air_decode(struct st25r3916_emul_data *data, const struct st25r3916_emul_rf_frame *rec,
		       size_t total, const struct air_inject *inj)
{
	struct emul_answer *a = &data->answer;
	const uint8_t *s = data->air_slots;
	unsigned int split = rec->antcl ? rec->last_bits : 0;
	bool fifo_cmd = rec->cmd == ST25R3916_CMD_TRANSMIT_WITH_CRC ||
			rec->cmd == ST25R3916_CMD_TRANSMIT_WITHOUT_CRC;
	unsigned int tx_bits = fifo_cmd ? rec->ntx * 8U + rec->last_bits : EMUL_SHORT_FRAME_BITS;
	unsigned int rx_bits = 0;
	unsigned int bit = split;
	size_t byte = 0;
	size_t pos = 0;
	bool col = false;
	bool col_in_byte = false;

	if (rec->no_rx_par) {
		air_decode_raw(data, total);
		return;
	}

	(void)memset(a->data, 0, sizeof(a->data));
	a->flags = 0;
	a->collision_display = 0;
	if (split != 0) {
		a->data[0] = ~rec->bytes[rec->len - 1] & BIT_MASK(split);
	}

	while (pos < total && s[pos] != AIR_NONE && byte < sizeof(a->data)) {
		uint8_t v = s[pos++];

		if (!inj->parity && tx_bits + rx_bits == inj->at) {
			v = AIR_X;
		}
		if (v == AIR_X) {
			if (!col) {
				unsigned int p = tx_bits + rx_bits;

				a->collision_display =
					FIELD_PREP(ST25R3916_FIELD_C_BYTE, MIN(p / 8U, 15U)) |
					FIELD_PREP(ST25R3916_FIELD_C_BIT, p % 8U);
			}
			col = true;
			col_in_byte = true;
			if (inj->cut) {
				/* The collided bit and what follows do not reach the FIFO. */
				break;
			}
			v = AIR_1;
		}
		if (v == AIR_1) {
			a->data[byte] |= BIT(bit);
		}
		bit++;
		rx_bits++;
		if (bit < 8) {
			continue;
		}

		/* A whole byte: its parity bit follows, or the frame ends without it. */
		if (pos >= total || s[pos] == AIR_NONE) {
			a->flags |= ST25R3916_EMUL_ANSWER_NO_PARITY_LAST;
			byte++;
			bit = 0;
			break;
		}
		v = s[pos++];
		if (inj->parity && tx_bits + rx_bits == inj->at) {
			v = AIR_X;
		}
		if (byte != 0 || split == 0) {
			if (v == AIR_X && !col) {
				unsigned int p = tx_bits + rx_bits;

				col = true;
				a->collision_display =
					FIELD_PREP(ST25R3916_FIELD_C_BYTE, MIN(p / 8U, 15U)) |
					FIELD_PREP(ST25R3916_FIELD_C_BIT, p % 8U) |
					ST25R3916_BIT_C_PB;
			} else if (!col && !col_in_byte &&
				   !odd_parity_ok(a->data[byte], v == AIR_1)) {
				a->flags |= ST25R3916_EMUL_ANSWER_PARITY_ERROR;
			}
		}
		byte++;
		bit = 0;
		col_in_byte = false;
		if (col && inj->cut) {
			break;
		}
	}

	a->len = byte + (bit != 0 ? 1 : 0);
	a->last_bits = bit;
	a->air_fc = total * EMUL_BIT_FC;
	if (col) {
		a->flags |=
			ST25R3916_EMUL_ANSWER_COLLISION | (rec->antcl ? 0 : EMUL_ANSWER_NO_DISPLAY);
		a->flags &= ~ST25R3916_EMUL_ANSWER_PARITY_ERROR;
	}
	if (a->last_bits != 0 || a->len < EMUL_CRC_BYTES ||
	    emul_crc_a(a->data, a->len - EMUL_CRC_BYTES) !=
		    (a->data[a->len - 2] | ((uint16_t)a->data[a->len - 1] << 8))) {
		a->flags |= ST25R3916_EMUL_ANSWER_CRC_ERROR;
	}
}

/* Whether the superposed answer has a bit period in which the listeners differ. */
static bool air_contested(const struct st25r3916_emul_data *data, size_t total)
{
	for (size_t t = 0; t < total; t++) {
		if (data->air_slots[t] == AIR_X) {
			return true;
		}
	}

	return false;
}

/* The strongest of the listeners in @p answered: highest strength, then first registered. */
static size_t air_strongest(const struct st25r3916_emul_data *data, uint8_t answered)
{
	size_t best = 0;
	bool found = false;

	for (size_t i = 0; i < data->listener_count; i++) {
		if ((answered & BIT(i)) == 0) {
			continue;
		}
		if (!found || data->strength[i] > data->strength[best]) {
			best = i;
			found = true;
		}
	}

	return best;
}

/*
 * A contested answer to an anticollision frame, as the mix script's next
 * step has the chip show it (assumptions at the top, "Capture").
 */
static void air_mix(struct st25r3916_emul_data *data, const struct st25r3916_emul_rf_frame *rec,
		    uint8_t answered)
{
	struct st25r3916_emul_mix step = {.kind = ST25R3916_EMUL_MIX_COLLIDE};
	struct air_inject inj = air_no_inject;
	size_t strong;
	size_t total;

	data->mix_contested++;
	if (data->mix_next < data->mix_count) {
		step = data->mix[data->mix_next++];
		if (data->mix_loop && data->mix_next == data->mix_count) {
			data->mix_next = 0;
		}
	}
	if (step.kind == ST25R3916_EMUL_MIX_COLLIDE) {
		total = air_superpose(data, answered, &data->answer.delay_fc);
		air_decode(data, rec, total, &air_no_inject);
		return;
	}

	/* The strongest answer alone, with its own start. */
	strong = air_strongest(data, answered);
	total = air_superpose(data, BIT(strong), &data->answer.delay_fc);
	if (step.flip != 0U) {
		/* The bit period of frame bit @c flip, counted as air_decode() counts. */
		unsigned int bit = rec->last_bits;
		unsigned int d = rec->ntx * 8U + rec->last_bits;

		for (size_t slot = 0; slot < total; slot++) {
			if (bit == 8U) {
				/* The parity bit after a whole byte. */
				bit = 0;
				continue;
			}
			if (d == step.flip) {
				data->air_slots[slot] =
					data->air_slots[slot] == AIR_1 ? AIR_0 : AIR_1;
				break;
			}
			d++;
			bit++;
		}
	}
	if (step.kind == ST25R3916_EMUL_MIX_LATE || step.kind == ST25R3916_EMUL_MIX_LATE_PARITY) {
		inj.at = step.at;
		inj.parity = step.kind == ST25R3916_EMUL_MIX_LATE_PARITY;
		inj.cut = true;
	}
	air_decode(data, rec, total, &inj);
}

/* The frame goes to every listener; their answers become the answer to this frame. */
static void air_listen(struct st25r3916_emul_data *data, const struct st25r3916_emul_rf_frame *rec)
{
	struct st25r3916_emul_poll_frame frame = {
		.data = data->air_tx,
		.parity = !rec->no_tx_par,
	};
	uint8_t answered = 0;
	uint32_t offset;
	size_t total;

	frame.bits = air_poll_frame(data, rec);
	offset = eof_offset_fc(data, air_last_bit(data, rec, frame.bits));
	for (size_t i = 0; i < data->listener_count; i++) {
		struct st25r3916_emul_listen_frame *a = &data->air_rx[i];
		bool sent;

		(void)memset(a, 0, sizeof(*a));
		sent = data->listeners[i].frame(data->listeners[i].ctx, &frame, a);
		/* From the end of the last pause to the timers' start at the end of EoF. */
		a->delay_fc = a->delay_fc > offset ? a->delay_fc - offset : 0U;
		/* An answer that starts while the Mask receive timer runs is lost whole. */
		if (sent && a->slots > 0 && a->delay_fc >= rec->mrt_fc) {
			a->slots = MIN(a->slots, ST25R3916_EMUL_LISTEN_SLOTS_MAX);
			answered |= BIT(i);
		}
	}
	air_log_last(data)->answered = answered;
	if (answered == 0) {
		return;
	}
	total = air_superpose(data, answered, &data->answer.delay_fc);
	if (rec->antcl && POPCOUNT(answered) > 1 && air_contested(data, total)) {
		air_mix(data, rec, answered);
	} else {
		air_decode(data, rec, total, &air_no_inject);
	}
	data->answer.start_fc = 0U;
	data->answer_valid = true;
}

/* A frame in a B, F or V reader mode goes to the cards of st25r3916_emul_bfv.h. */
static void air_bfv(struct st25r3916_emul_data *data, const struct st25r3916_emul_rf_frame *rec)
{
	struct st25r3916_emul_bfv_answer out = {.data = data->answer.data};
	size_t bits = (size_t)rec->ntx * 8U + rec->last_bits;

	if (!st25r3916_emul_bfv_frame(data->target, data->regs[0], rec->cmd, rec->bytes, bits,
				      &out)) {
		return;
	}
	data->answer.delay_fc = out.delay_fc;
	data->answer.air_fc = out.air_fc;
	data->answer.start_fc = out.start_fc;
	data->answer.len = out.len;
	data->answer.last_bits = out.last_bits;
	data->answer.flags = out.flags;
	data->answer.collision_display = 0;
	data->answer_valid = true;
}

/*
 * Ends the frame in progress at once, with no further interrupt. With
 * @p keep_emv_nrt a No-response timer started in EMV mode keeps running, as
 * Stop all activities leaves it (DS12484 4.2.7; DS13541 4.2.6).
 */
static void rf_end(struct st25r3916_emul_data *data, bool keep_emv_nrt)
{
	air_frame_end(data, ST25R3916_EMUL_AIR_ENDED);
	k_timer_stop(&data->rf_timer);
	data->rf_state = RF_IDLE;
	data->tx_hangs = false;
	data->answer_valid = false;
	data->mrt_end = 0;
	if (!keep_emv_nrt || !data->nrt_emv) {
		nrt_stop(data);
	}
}

/* Carrier periods the scripted answer lasts on air. */
static uint64_t answer_fc(const struct emul_answer *a)
{
	uint64_t whole = a->last_bits != 0 ? a->len - 1 : a->len;

	if (a->air_fc != 0) {
		return a->air_fc;
	}

	return (whole * (a->raw ? EMUL_BYTE_BITS_NO_PAR : EMUL_BYTE_BITS) + a->last_bits) *
	       EMUL_BIT_FC;
}

/*
 * Carrier periods from the answer's first edge to the start the chip
 * detects: four bit periods, or the whole answer if it is shorter (Table 38;
 * assumptions at the top); an NFC-B answer's own value (start_fc,
 * st25r3916_emul_bfv.c: the end of its SoS).
 */
static uint64_t answer_start_fc(const struct emul_answer *a)
{
	if (a->start_fc != 0U) {
		return MIN(answer_fc(a), (uint64_t)a->start_fc);
	}
	return MIN(answer_fc(a), (uint64_t)EMUL_RX_START_BITS * EMUL_BIT_FC);
}

/*
 * End of transmission: I_txe; the Mask receive and No-response timers start
 * (DS12484 4.2.7, Tables 48-51; DS13541 4.2.6, Tables 48-51). The answer is
 * received if the receiver is on, its first edge comes after the mask time
 * and the chip detects its start (Table 38) before the No-response time.
 */
static void rf_tx_end(struct st25r3916_emul_data *data)
{
	const struct st25r3916_emul_rf_frame *rec = rf_last(data);
	bool nrt_hangs = (data->rf_faults & ST25R3916_EMUL_RF_NRT_HANGS) != 0;
	uint64_t start_fc = 0;
	bool received;

	data->regs[0][ST25R3916_REG_MAIN_INTERRUPT] |= ST25R3916_BIT_I_TXE;
	if (rec->targ) {
		/* In passive target the No-response timer is not started (DS12484 4.2.7). */
		data->rf_state = RF_IDLE;
		air_frame_end(data, ST25R3916_EMUL_AIR_ENDED);
		st25r3916_emul_lt_tx_end(data->target);
		return;
	}
	data->rf_state = RF_WAIT;
	if (rec->mrt_fc > 0) {
		data->mrt_end = k_uptime_ticks() + fc_timeout(rec->mrt_fc).ticks;
	}

	if (data->answer_valid) {
		start_fc = (uint64_t)data->answer.delay_fc + answer_start_fc(&data->answer);
	}
	received = data->answer_valid && rec->rx_en && data->answer.delay_fc >= rec->mrt_fc &&
		   (rec->nrt == 0 || nrt_hangs || start_fc < rec->nrt_fc);

	if (rec->nrt != 0) {
		data->nrt_running = true;
		data->nrt_emv = rec->nrt_emv;
		/*
		 * Without EMV mode, a detected start stops the timer. A timer made
		 * never to run out is not started and stays running; a detected
		 * start does not stop it either.
		 */
		if ((!received || rec->nrt_emv) && !nrt_hangs) {
			k_timer_start(&data->nrt_timer, fc_timeout(rec->nrt_fc), K_NO_WAIT);
		}
	}

	if (received) {
		k_timer_start(&data->rf_timer, fc_timeout(start_fc), K_NO_WAIT);
	} else {
		data->answer_valid = false;
	}
}

/*
 * The chip detects the start of the answer, four bit periods after its first
 * edge (Table 38): I_rxs, and the FIFO and its status are reset (DS12484
 * 4.3.1; DS13541 4.3.1). Without EMV mode the No-response timer stops. What
 * is left of the answer follows.
 */
static void rf_answer_start(struct st25r3916_emul_data *data)
{
	uint64_t len_fc = answer_fc(&data->answer) - answer_start_fc(&data->answer);

	if ((data->rf_faults & ST25R3916_EMUL_RF_NO_RXS) == 0) {
		data->regs[0][ST25R3916_REG_MAIN_INTERRUPT] |= ST25R3916_BIT_I_RXS;
	}
	fifo_clear(data);
	if (!data->nrt_emv && (data->rf_faults & ST25R3916_EMUL_RF_NRT_HANGS) == 0) {
		nrt_stop(data);
	}
	data->rf_state = RF_RX;

	if ((data->answer.flags & ST25R3916_EMUL_ANSWER_ERRORS_FIRST) != 0) {
		data->rx_stage = RX_STAGE_ERRORS;
		k_timer_start(&data->rf_timer, fc_timeout(len_fc / 2), K_NO_WAIT);
	} else {
		data->rx_stage = RX_STAGE_END;
		k_timer_start(&data->rf_timer, fc_timeout(len_fc), K_NO_WAIT);
	}
}

/*
 * The error interrupts and the collision the script names. No I_crc while
 * the chip does not check the CRC (DS12484 4.4.4, Tables 27, 36; DS13541
 * 4.4.4, Tables 28, 37), no I_par with no_rx_par (same Table 27/28).
 */
static void rf_answer_errors(struct st25r3916_emul_data *data)
{
	const struct emul_answer *a = &data->answer;
	const struct st25r3916_emul_rf_frame *rec = rf_last(data);
	uint8_t err = 0;

	if ((a->flags & ST25R3916_EMUL_ANSWER_CRC_ERROR) != 0 && rec->crc_check) {
		err |= ST25R3916_BIT_I_CRC;
	}
	if ((a->flags & ST25R3916_EMUL_ANSWER_PARITY_ERROR) != 0 && !rec->no_rx_par) {
		err |= ST25R3916_BIT_I_PAR;
	}
	if ((a->flags & ST25R3916_EMUL_ANSWER_SOFT_ERROR) != 0) {
		err |= ST25R3916_BIT_I_ERR2;
	}
	if ((a->flags & ST25R3916_EMUL_ANSWER_HARD_ERROR) != 0) {
		err |= ST25R3916_BIT_I_ERR1;
	}
	data->regs[0][ST25R3916_REG_ERROR_AND_WAKE_UP_INTERRUPT] |= err;

	if ((a->flags & ST25R3916_EMUL_ANSWER_COLLISION) != 0) {
		if ((a->flags & EMUL_ANSWER_NO_DISPLAY) == 0) {
			data->regs[0][ST25R3916_REG_COLLISION_DISPLAY] = a->collision_display;
		}
		data->regs[0][ST25R3916_REG_MAIN_INTERRUPT] |= ST25R3916_BIT_I_COL;
	}
}

/*
 * The answer ends: its bytes in the FIFO, fifo_lb and np_lb in FIFO status 2
 * (DS12484 Table 67; DS13541 Table 67), the errors, then I_rxe.
 */
static void rf_answer_end(struct st25r3916_emul_data *data)
{
	const struct emul_answer *a = &data->answer;

	for (size_t i = 0; i < a->len; i++) {
		(void)fifo_push(data, a->data[i]);
	}
	data->fifo_lb = a->last_bits;
	data->np_lb = (a->flags & ST25R3916_EMUL_ANSWER_NO_PARITY_LAST) != 0;
	if ((a->flags & ST25R3916_EMUL_ANSWER_FIFO_OVERFLOW) != 0) {
		data->fifo_ovr = true;
	}
	if ((a->flags & ST25R3916_EMUL_ANSWER_FIFO_UNDERFLOW) != 0) {
		data->fifo_unf = true;
	}
	fifo_sync_status(data);

	if ((a->flags & ST25R3916_EMUL_ANSWER_ERRORS_FIRST) == 0) {
		rf_answer_errors(data);
	}
	data->regs[0][ST25R3916_REG_MAIN_INTERRUPT] |= ST25R3916_BIT_I_RXE;
	if ((a->flags & ST25R3916_EMUL_ANSWER_WITH_NRE) != 0) {
		data->regs[0][ST25R3916_REG_TIMER_AND_NFC_INTERRUPT] |= ST25R3916_BIT_I_NRE;
	}
	data->rf_state = RF_IDLE;
	data->answer_valid = false;
	air_frame_end(data, ST25R3916_EMUL_AIR_RX);
}

static void rf_timer_expired(struct k_timer *timer)
{
	struct st25r3916_emul_data *data =
		CONTAINER_OF(timer, struct st25r3916_emul_data, rf_timer);
	const struct st25r3916_emul_cfg *cfg = data->target->cfg;
	k_spinlock_key_t key = k_spin_lock(&data->lock);

	switch (data->rf_state) {
	case RF_TX:
		rf_tx_end(data);
		break;
	case RF_WAIT:
		if (data->answer_valid) {
			rf_answer_start(data);
		}
		break;
	case RF_RX:
		if (data->rx_stage == RX_STAGE_ERRORS) {
			uint64_t len_fc = answer_fc(&data->answer) - answer_start_fc(&data->answer);

			rf_answer_errors(data);
			if ((data->rf_faults & ST25R3916_EMUL_RF_NO_RXE) != 0) {
				data->rx_stage = RX_STAGE_HUNG;
			} else {
				data->rx_stage = RX_STAGE_END;
				k_timer_start(&data->rf_timer, fc_timeout(len_fc - len_fc / 2),
					      K_NO_WAIT);
			}
		} else if (data->rx_stage == RX_STAGE_END) {
			if ((data->rf_faults & ST25R3916_EMUL_RF_NO_RXE) != 0) {
				data->rx_stage = RX_STAGE_HUNG;
			} else {
				rf_answer_end(data);
			}
		}
		break;
	default:
		break;
	}
	pin_update(cfg, data);

	k_spin_unlock(&data->lock, key);
}

/*
 * The No-response timer expires: I_nre; an answer that has not started is
 * not received, and the CRC check switched off by REQA or WUPA is on again
 * (DS12484 4.2.7, 4.4.4; DS13541 4.2.6, 4.4.4).
 */
static void nrt_timer_expired(struct k_timer *timer)
{
	struct st25r3916_emul_data *data =
		CONTAINER_OF(timer, struct st25r3916_emul_data, nrt_timer);
	const struct st25r3916_emul_cfg *cfg = data->target->cfg;
	k_spinlock_key_t key = k_spin_lock(&data->lock);

	if (data->nrt_running) {
		data->nrt_running = false;
		data->regs[0][ST25R3916_REG_TIMER_AND_NFC_INTERRUPT] |= ST25R3916_BIT_I_NRE;
		data->crc_auto_off = false;
		if (data->rf_state == RF_WAIT) {
			k_timer_stop(&data->rf_timer);
			data->rf_state = RF_IDLE;
			data->answer_valid = false;
		}
		air_frame_end(data, ST25R3916_EMUL_AIR_NRE);
		pin_update(cfg, data);
	}

	k_spin_unlock(&data->lock, key);
}

/* Why the mode and bit rate do not allow a transmit command, or NULL. */
static const char *rf_check_mode(const struct st25r3916_emul_data *data, uint8_t cmd)
{
	uint8_t mode = data->regs[0][ST25R3916_REG_MODE_DEFINITION];
	unsigned int om = FIELD_GET(ST25R3916_FIELD_OM, mode);
	bool known = false;
	bool stream = ((mode & ST25R3916_BIT_TARG) == 0) && (om == EMUL_OM_SUBC_STREAM);
	bool corr_s8 =
		(data->regs[1][ST25R3916_REG_CORRELATOR_CONFIGURATION_2 & ST25R3916_SPI_ADDR_MASK] &
		 ST25R3916_BIT_CORR_S8) != 0;

	/* corr_s8: 1 for 424 kHz sub-carrier stream mode, 0 for all other standards (Table 47). */
	if (stream && !corr_s8) {
		return "Sub-carrier stream mode at 424 kHz without corr_s8";
	}
	if (!stream && corr_s8) {
		return "corr_s8 set outside 424 kHz sub-carrier stream mode";
	}
	if ((mode & ST25R3916_BIT_TARG) != 0) {
		return st25r3916_emul_lt_mode_check(data->regs[0]);
	}
	if (om != ST25R3916_OM_ISO14443A) {
		for (size_t i = 0; i < ARRAY_SIZE(emul_initiator_modes); i++) {
			known = known || emul_initiator_modes[i] == om;
		}
		if (!known) {
			return "transmit command in an operation mode the chip does not have";
		}
		if (cmd == ST25R3916_CMD_TRANSMIT_REQA || cmd == ST25R3916_CMD_TRANSMIT_WUPA) {
			return "Transmit REQA or WUPA outside ISO14443A mode";
		}
		return st25r3916_emul_bfv_mode_check(data->regs[0]);
	}
	if (data->regs[0][ST25R3916_REG_BIT_RATE_DEFINITION] !=
	    (FIELD_PREP(ST25R3916_FIELD_TX_RATE, ST25R3916_RATE_FC_128) |
	     FIELD_PREP(ST25R3916_FIELD_RX_RATE, ST25R3916_RATE_FC_128))) {
		return "bit rate other than fc/128 both ways is not modelled";
	}

	return NULL;
}

/*
 * Why Transmit with or without CRC may not start, or NULL. DS12484 4.4.4,
 * Tables 27, 70, 71; DS13541 4.4.4, Tables 28, 70, 71.
 */
static const char *rf_check_fifo_frame(const struct st25r3916_emul_data *data, uint8_t cmd,
				       unsigned int ntx, unsigned int nbtx)
{
	bool no_tx_par = (data->regs[0][ST25R3916_REG_ISO14443A_AND_NFC_106KB_S_SETTINGS] &
			  ST25R3916_BIT_NO_TX_PAR) != 0;

	switch (data->tx_prep) {
	case PREP_NONE:
		return "Transmit with or without CRC without Clear FIFO since the previous frame";
	case PREP_CLEARED:
		return "Transmit with or without CRC without the number of bytes written after "
		       "Clear FIFO";
	case PREP_LENGTH:
		return "Transmit with or without CRC with no FIFO load after the number of bytes";
	case PREP_DATA_BEFORE_LENGTH:
		return "FIFO loaded before the number of transmitted bytes was written";
	default:
		break;
	}
	if (ntx == 0 && nbtx == 0) {
		return "Transmit with or without CRC of no bits";
	}
	if (cmd == ST25R3916_CMD_TRANSMIT_WITH_CRC && nbtx != 0) {
		return "partial last byte with Transmit with CRC";
	}
	if (cmd == ST25R3916_CMD_TRANSMIT_WITH_CRC && no_tx_par) {
		return "no_tx_par with Transmit with CRC";
	}
	if ((data->regs[0][ST25R3916_REG_MODE_DEFINITION] & ST25R3916_BIT_TARG) != 0 && no_tx_par) {
		/* DS13541 Table 28: no_tx_par "not supported in card emulation modes" (note 1). */
		return "no_tx_par in passive target mode";
	}
	if (data->fifo_count != ntx + (nbtx != 0 ? 1 : 0)) {
		return "FIFO holds another number of bytes than ntx and nbtx announce";
	}

	return NULL;
}

/* A transmit command was accepted on the bus. */
static void rf_transmit(struct st25r3916_emul_data *data, struct emul_frame_state *f, uint8_t cmd)
{
	const uint8_t *regs = data->regs[0];
	uint8_t op = regs[ST25R3916_REG_OPERATION_CONTROL];
	uint8_t iso = regs[ST25R3916_REG_ISO14443A_AND_NFC_106KB_S_SETTINGS];
	uint8_t aux = regs[ST25R3916_REG_AUXILIARY_DEFINITION];
	uint8_t tmr = regs[ST25R3916_REG_TIMER_AND_EMV_CONTROL];
	unsigned int ntx =
		((unsigned int)regs[ST25R3916_REG_NUMBER_OF_TRANSMITTED_BYTES_1] << 5) |
		FIELD_GET(ST25R3916_FIELD_NTX, regs[ST25R3916_REG_NUMBER_OF_TRANSMITTED_BYTES_2]);
	unsigned int nbtx =
		FIELD_GET(ST25R3916_FIELD_NBTX, regs[ST25R3916_REG_NUMBER_OF_TRANSMITTED_BYTES_2]);
	bool fifo_cmd =
		cmd == ST25R3916_CMD_TRANSMIT_WITH_CRC || cmd == ST25R3916_CMD_TRANSMIT_WITHOUT_CRC;
	struct st25r3916_emul_rf_frame *rec;
	const char *bad = NULL;
	uint64_t bits;

	if (data->rf_state != RF_IDLE) {
		bad = "transmit command while the previous frame is in progress";
	} else if (fifo_cmd && (op & ST25R3916_BIT_TX_EN) == 0 &&
		   (regs[ST25R3916_REG_MODE_DEFINITION] & ST25R3916_BIT_TARG) == 0) {
		/* A passive target answers by load modulation, without tx_en (emul_listen.c). */
		bad = "Transmit with or without CRC while tx_en is 0";
	} else {
		bad = rf_check_mode(data, cmd);
	}
	if (bad == NULL && fifo_cmd) {
		bad = rf_check_fifo_frame(data, cmd, ntx, nbtx);
	}
	if (bad == NULL && (iso & ST25R3916_BIT_NO_RX_PAR) != 0 &&
	    (data->regs[1][ST25R3916_REG_EMD_SUPPRESSION_CONFIGURATION & ST25R3916_SPI_ADDR_MASK] &
	     ST25R3916_BIT_EMD_EMV) != 0) {
		/* DS12484 and DS13541 Table 38: no_rx_par must be 0 with emd_emv. */
		bad = "no_rx_par with EMD suppression on";
	}
	if (bad == NULL && !fifo_cmd && (iso & ST25R3916_BIT_ANTCL) != 0 && nbtx != 0) {
		bad = "Transmit REQA or WUPA with antcl set and nbtx not 0";
	}
	if (bad != NULL) {
		note_violation(data, f, bad);
		return;
	}

	rec = &data->rf_frames[data->rf_frame_count % ST25R3916_EMUL_RF_LOG_DEPTH];
	data->rf_frame_count++;
	(void)memset(rec, 0, sizeof(*rec));
	rec->cmd = cmd;
	rec->tx_crc = cmd == ST25R3916_CMD_TRANSMIT_WITH_CRC;
	rec->antcl = (iso & ST25R3916_BIT_ANTCL) != 0;
	rec->no_tx_par = (iso & ST25R3916_BIT_NO_TX_PAR) != 0;
	rec->no_rx_par = (iso & ST25R3916_BIT_NO_RX_PAR) != 0;
	rec->no_crc_rx = (aux & ST25R3916_BIT_NO_CRC_RX) != 0;
	if (cmd == ST25R3916_CMD_TRANSMIT_WITH_CRC) {
		data->crc_auto_off = false;
	} else if (!fifo_cmd) {
		data->crc_auto_off = true;
	}
	rec->crc_check = !rec->no_crc_rx && !rec->antcl && !rec->no_rx_par && !data->crc_auto_off;
	rec->rx_en = (op & ST25R3916_BIT_RX_EN) != 0;
	rec->nrt_step = (tmr & ST25R3916_BIT_NRT_STEP) != 0;
	rec->nrt_emv = (tmr & ST25R3916_BIT_NRT_EMV) != 0;
	rec->nrt = sys_get_be16(&regs[ST25R3916_REG_NO_RESPONSE_TIMER_1]);
	rec->nrt_fc =
		rec->nrt * (rec->nrt_step ? ST25R3916_NRT_STEP_LONG_FC : ST25R3916_NRT_STEP_FC);
	rec->mrt = regs[ST25R3916_REG_MASK_RECEIVE_TIMER];
	rec->mrt_fc = rec->mrt * ((tmr & ST25R3916_BIT_MRT_STEP) != 0 ? EMUL_MRT_STEP_LONG_FC
								      : EMUL_MRT_STEP_FC);
	rec->stop_before = data->stop_since_frame;

	if (fifo_cmd) {
		rec->ntx = ntx;
		rec->last_bits = nbtx;
		rec->len = data->fifo_count;
		for (size_t i = 0; i < rec->len; i++) {
			rec->bytes[i] = fifo_pop(data);
		}
		bits = (uint64_t)ntx * (rec->no_tx_par ? EMUL_BYTE_BITS_NO_PAR : EMUL_BYTE_BITS) +
		       nbtx + (rec->tx_crc ? EMUL_CRC_BYTES * EMUL_BYTE_BITS : 0);
	} else {
		bits = EMUL_SHORT_FRAME_BITS;
	}

	data->stop_since_frame = false;
	data->tx_prep = PREP_NONE;
	air_frame_begin(data, rec);
	rec->targ = (regs[ST25R3916_REG_MODE_DEFINITION] & ST25R3916_BIT_TARG) != 0;
	data->answer_valid = !rec->targ && data->answer_count > 0;
	if (rec->targ) {
		/* The passive target's answer goes to the reader model (st25r3916_emul_listen.c).
		 */
		st25r3916_emul_lt_sent(data->target, rec);
	} else if (data->answer_valid) {
		data->answer = data->answers[data->answer_head];
		data->answer.raw = rec->no_rx_par;
		data->answer_head = (data->answer_head + 1) % ST25R3916_EMUL_ANSWER_QUEUE_DEPTH;
		data->answer_count--;
	} else if (data->field && fifo_cmd &&
		   FIELD_GET(ST25R3916_FIELD_OM, regs[ST25R3916_REG_MODE_DEFINITION]) !=
			   ST25R3916_OM_ISO14443A) {
		air_bfv(data, rec);
	} else if (data->field && data->listener_count > 0) {
		air_listen(data, rec);
	}

	data->rf_state = RF_TX;
	data->tx_hangs = (data->rf_faults & ST25R3916_EMUL_RF_NO_TXE) != 0;
	if (!data->tx_hangs) {
		k_timer_start(&data->rf_timer, fc_timeout(bits * EMUL_BIT_FC), K_NO_WAIT);
	}
}

/*
 * Checks a register write against the frame in progress, before it is
 * stored: no writes while the chip transmits but to Operation control, and
 * no timer register writes while the timer runs (DS12484 4.2.7; DS13541
 * 4.2.6).
 */
static void rf_reg_write_check(struct st25r3916_emul_data *data, uint8_t space, unsigned int addr)
{
	if (data->rf_state == RF_TX && !data->tx_hangs &&
	    (space != 0 || addr != ST25R3916_REG_OPERATION_CONTROL)) {
		note_violation(data, NULL, "register write during a transmission");
	}
	if (space != 0) {
		return;
	}
	if ((addr == ST25R3916_REG_MASK_RECEIVE_TIMER ||
	     addr == ST25R3916_REG_TIMER_AND_EMV_CONTROL) &&
	    mrt_running(data)) {
		note_violation(data, NULL, "Mask receive timer register written while it runs");
	}
	if ((addr == ST25R3916_REG_NO_RESPONSE_TIMER_1 ||
	     addr == ST25R3916_REG_NO_RESPONSE_TIMER_2 ||
	     addr == ST25R3916_REG_TIMER_AND_EMV_CONTROL) &&
	    data->nrt_running) {
		note_violation(data, NULL, "No-response timer register written while it runs");
	}
}

/* A register write that was stored, as it touches the RF side. */
static void rf_reg_written(struct st25r3916_emul_data *data, unsigned int addr, uint8_t old,
			   uint8_t val)
{
	const uint8_t rf_bits = ST25R3916_BIT_EN | ST25R3916_BIT_TX_EN | ST25R3916_BIT_RX_EN;

	if (addr == ST25R3916_REG_NUMBER_OF_TRANSMITTED_BYTES_1 ||
	    addr == ST25R3916_REG_NUMBER_OF_TRANSMITTED_BYTES_2) {
		if (data->tx_prep == PREP_CLEARED) {
			data->tx_prep = PREP_LENGTH;
		}
	} else if (addr == ST25R3916_REG_OPERATION_CONTROL && (old & ~val & rf_bits) != 0 &&
		   (data->rf_state != RF_IDLE || data->nrt_running)) {
		/* Power-down, field off or receiver off ends the frame. */
		rf_end(data, false);
	}
}

/* A FIFO load frame was accepted. */
static void rf_fifo_loaded(struct st25r3916_emul_data *data)
{
	if (data->tx_prep == PREP_CLEARED) {
		data->tx_prep = PREP_DATA_BEFORE_LENGTH;
	} else if (data->tx_prep == PREP_LENGTH) {
		data->tx_prep = PREP_LOADED;
	}
}

/* Registers 32h to 3Dh: Wake-up mode configuration and display (DS12484 section 4.2.5). */
#define EMUL_WU_REG_FIRST ST25R3916_REG_WAKE_UP_TIMER_CONTROL
#define EMUL_WU_REG_LAST  0x3D

/*
 * Wake-up mode, as far as it is modelled: the measurements the Wake-up timer
 * control register enables (DS12484 Table 103) see a change scripted with
 * st25r3916_emul_wake_up_change() at once, not at the next timeout, and
 * report it with I_wam, I_wph and, on the ST25R3916, I_wcap (Table 64). The
 * values the chip measures, its references and auto-averaging are not
 * modelled. With no measurement enabled a change is not seen and stays
 * pending.
 */
static void wake_up_sync(const struct st25r3916_emul_cfg *cfg, struct st25r3916_emul_data *data)
{
	uint8_t op = data->regs[0][ST25R3916_REG_OPERATION_CONTROL];
	uint8_t ctrl = data->regs[0][ST25R3916_REG_WAKE_UP_TIMER_CONTROL];
	bool in_wu = ((op & ST25R3916_BIT_WU) != 0) && ((op & ST25R3916_BIT_EN) == 0);
	uint8_t irqs = 0;

	if (in_wu && !data->wu_active) {
		data->wu_entries++;
	}
	data->wu_active = in_wu;
	if (!in_wu || !data->wu_change) {
		return;
	}
	if ((ctrl & ST25R3916_BIT_WAM) != 0) {
		irqs |= ST25R3916_BIT_I_WAM;
	}
	if ((ctrl & ST25R3916_BIT_WPH) != 0) {
		irqs |= ST25R3916_BIT_I_WPH;
	}
	if ((ctrl & ST25R3916_BIT_WCAP) != 0 && cfg->chip == CMD_ON_ST25R3916) {
		irqs |= ST25R3916_BIT_I_WCAP;
	}
	if (irqs != 0) {
		data->regs[0][ST25R3916_REG_ERROR_AND_WAKE_UP_INTERRUPT] |= irqs;
		data->wu_change = false;
	}
}

/*
 * A register write over the bus. Writes to a register that is read-only or
 * missing are dropped (DS12484 section 4.3.3; DS13541 4.3.3). Setting en
 * starts the oscillator and clearing it stops it (DS12484 section 4.2.6;
 * DS13541 section 4.2.5). On the ST25R3916, setting en before the power-on
 * test write is a violation (DS12484 section 4.1). The writes of reg_s are
 * followed for Adjust regulators (DS12484 and DS13541 section 4.4.10). A write
 * of the Mode definition register before the oscillator is stable is dropped,
 * and writes are checked against the RF frame in progress.
 */
static void bus_reg_write(const struct st25r3916_emul_cfg *cfg, struct st25r3916_emul_data *data,
			  uint8_t space, unsigned int addr, uint8_t val)
{
	const struct st25r3916_emul_reg *info = reg_info(cfg, space, addr);
	uint8_t old;

	if ((info->flags & ST25R3916_EMUL_REG_WRITABLE) == 0) {
		return;
	}

	/* Only with the crystal clock stable. DS12484 Table 22 fn1; DS13541 Table 23 fn1. */
	if (space == 0 && addr == ST25R3916_REG_MODE_DEFINITION && !osc_stable(data)) {
		note_violation(data, NULL,
			       "Mode definition written before the oscillator is stable");
		return;
	}
	rf_reg_write_check(data, space, addr);
	/* DS12484 section 4.2.5: configured before Wake-up mode is entered, never during it. */
	if (space == 0 && data->wu_active && addr >= EMUL_WU_REG_FIRST &&
	    addr <= EMUL_WU_REG_LAST) {
		note_violation(data, NULL, "Wake-up mode configuration written in Wake-up mode");
	}
	if (space == 0) {
		st25r3916_emul_lt_reg_write(data->target, addr, val);
	}

	old = data->regs[space][addr];
	data->regs[space][addr] = val;

	if (space != 0) {
		return;
	}

	rf_reg_written(data, addr, old, val);

	if (addr >= EMUL_MASK_FIRST && addr < EMUL_MASK_FIRST + EMUL_IRQ_REGS &&
	    (val & cfg->mask_rfu[addr - EMUL_MASK_FIRST]) != 0) {
		note_violation(data, NULL, "RFU bit of a mask register written 1");
	}

	if (addr == ST25R3916_REG_REGULATOR_VOLTAGE_CONTROL) {
		if ((val & ST25R3916_BIT_REG_S) != 0) {
			data->reg_s_toggle = EMUL_TOGGLE_SET;
		} else if (data->reg_s_toggle == EMUL_TOGGLE_SET) {
			data->reg_s_toggle = EMUL_TOGGLE_DONE;
		}
	}

	if (addr == ST25R3916_REG_OPERATION_CONTROL) {
		bool was_on = (old & ST25R3916_BIT_EN) != 0;
		bool is_on = (val & ST25R3916_BIT_EN) != 0;

		if (is_on && !was_on) {
			if (cfg->chip == CMD_ON_ST25R3916 && !data->power_on_test_write_done) {
				note_violation(data, NULL,
					       "en set before the power-on test register write");
			}
			osc_start(data);
		} else if (!is_on && was_on) {
			osc_stop(data);
		}
		osc_sync_status(data);
		field_sync(data);
		wake_up_sync(cfg, data);
	}
	if (addr == ST25R3916_REG_MODE_DEFINITION) {
		field_sync(data);
	}
	st25r3916_emul_lt_regs_changed(data->target);
}

/*
 * A register read over the bus. A missing register reads 0 (DS12484 section
 * 4.3.3; DS13541 4.3.3). An interrupt status register clears once read
 * (DS12484 section 4.3.1; DS13541 4.3.1); bits a test armed with
 * st25r3916_emul_irq_raise_after_read() are set right after.
 */
static uint8_t bus_reg_read(const struct st25r3916_emul_cfg *cfg, struct st25r3916_emul_data *data,
			    uint8_t space, unsigned int addr)
{
	const struct st25r3916_emul_reg *info = reg_info(cfg, space, addr);
	uint8_t val;

	if ((info->flags & ST25R3916_EMUL_REG_EXISTS) == 0) {
		return 0;
	}

	val = data->regs[space][addr];
	/* nrt_on: the No-response timer runs. DS12484 and DS13541 Table 72. */
	if (space == 0 && addr == ST25R3916_REG_BIT_RATE_DETECTION_DISPLAY && data->nrt_running) {
		val |= ST25R3916_BIT_NRT_ON;
	}
	if (space == 0 && addr >= EMUL_IRQ_FIRST && addr <= EMUL_IRQ_LAST) {
		unsigned int shift = 8 * (addr - EMUL_IRQ_FIRST);
		uint8_t late = (data->irq_after_read >> shift) & 0xFF;

		if (data->irq_reassert_reads > 0U) {
			late |= (uint8_t)((data->irq_reassert >> shift) & 0xFF);
			if (addr == EMUL_IRQ_LAST) {
				data->irq_reassert_reads--;
			}
		}
		data->regs[space][addr] = late;
		data->irq_after_read &=
			~((uint32_t)((data->irq_after_read >> shift) & 0xFF) << shift);
	}

	return val;
}

/* A test register write after Test access. DS12484 4.1 (page 23), 4.4.17; DS13541 4.4.16. */
static void bus_test_write(struct st25r3916_emul_data *data, unsigned int addr, uint8_t val)
{
	data->test_regs[addr] = val;
	if (addr == ST25R3916_TEST_POWER_ON_ADDR && val == ST25R3916_TEST_POWER_ON_VALUE) {
		data->power_on_test_write_done = true;
	}
}

static const struct emul_cmd_info *cmd_lookup(uint8_t chip, uint8_t code)
{
	for (size_t i = 0; i < ARRAY_SIZE(emul_cmds); i++) {
		if (emul_cmds[i].code == code) {
			return (emul_cmds[i].flags & chip) != 0 ? &emul_cmds[i] : NULL;
		}
	}

	return NULL;
}

/* The first byte of a frame, or the byte after a space-B prefix. */
static void decode_mode(const struct st25r3916_emul_cfg *cfg, struct st25r3916_emul_data *data,
			struct emul_frame_state *f, uint8_t byte)
{
	uint8_t op = data->regs[0][ST25R3916_REG_OPERATION_CONTROL];
	const struct emul_cmd_info *cmd;

	switch (byte & EMUL_MODE_MASK) {
	case ST25R3916_SPI_REG_WRITE:
		f->phase = PHASE_REG_WRITE;
		f->addr = byte & ST25R3916_SPI_ADDR_MASK;
		return;
	case ST25R3916_SPI_REG_READ:
		f->phase = PHASE_REG_READ;
		f->addr = byte & ST25R3916_SPI_ADDR_MASK;
		return;
	case ST25R3916_SPI_CMD:
		break;
	default:
		switch (byte) {
		case ST25R3916_SPI_FIFO_LOAD:
			f->phase = PHASE_FIFO_LOAD;
			break;
		case ST25R3916_SPI_FIFO_READ:
			f->phase = PHASE_FIFO_READ;
			break;
		case ST25R3916_SPI_PT_MEMORY_LOAD_A_CONFIG:
			f->phase = PHASE_PT_LOAD;
			f->pt_pos = ST25R3916_PT_MEMORY_A_CONFIG_START;
			f->pt_end = ST25R3916_PT_MEMORY_A_CONFIG_START +
				    ST25R3916_PT_MEMORY_A_CONFIG_LEN;
			break;
		case ST25R3916_SPI_PT_MEMORY_LOAD_F_CONFIG:
			f->phase = PHASE_PT_LOAD;
			f->pt_pos = ST25R3916_PT_MEMORY_F_CONFIG_START;
			f->pt_end = ST25R3916_PT_MEMORY_F_CONFIG_START +
				    ST25R3916_PT_MEMORY_F_CONFIG_LEN;
			break;
		case ST25R3916_SPI_PT_MEMORY_LOAD_TSN:
			f->phase = PHASE_PT_LOAD;
			f->pt_pos = ST25R3916_PT_MEMORY_TSN_START;
			f->pt_end = ST25R3916_PT_MEMORY_TSN_START + ST25R3916_PT_MEMORY_TSN_LEN;
			break;
		case ST25R3916_SPI_PT_MEMORY_READ:
			note_violation(data, f, "passive target memory read is not modelled");
			return;
		default:
			note_violation(data, f, "unknown mode byte");
			return;
		}
		/*
		 * FIFO and passive target memory need en and a stable oscillator.
		 * DS12484 4.3.3; DS13541 4.3.3.
		 */
		if ((op & ST25R3916_BIT_EN) == 0) {
			note_violation(data, f,
				       "FIFO or passive target memory access while en is 0");
		} else if (!osc_stable(data)) {
			note_violation(data, f,
				       "FIFO or passive target memory access before the "
				       "oscillator is stable");
		} else if (f->phase == PHASE_FIFO_LOAD) {
			rf_fifo_loaded(data);
		}
		return;
	}

	cmd = cmd_lookup(cfg->chip, byte);
	if (cmd == NULL) {
		note_violation(data, f, "direct command the chip does not have");
		return;
	}
	if ((op & cmd->needs) != cmd->needs) {
		note_violation(data, f,
			       "direct command needs operation control bits that are clear");
		return;
	}
	/* Commands that need en also need a stable oscillator. DS12484 4.3.3; DS13541 4.3.3. */
	if ((cmd->needs & ST25R3916_BIT_EN) != 0 && !osc_stable(data)) {
		note_violation(data, f,
			       "direct command that needs en sent before the oscillator is stable");
		return;
	}
	if ((cmd->flags & CMD_NOT_WU) != 0 && (op & ST25R3916_BIT_WU) != 0) {
		note_violation(data, f, "direct command not accepted while wu is set");
		return;
	}
	f->phase = PHASE_CMD;
	f->cmd = byte;
}

/* One byte of the frame: takes the MOSI byte and returns the MISO byte. */
static uint8_t frame_step(const struct st25r3916_emul_cfg *cfg, struct st25r3916_emul_data *data,
			  struct emul_frame_state *f, uint8_t in)
{
	uint8_t out = 0;

	switch (f->phase) {
	case PHASE_MODE:
		if (in == ST25R3916_CMD_REGISTER_SPACE_B_ACCESS) {
			f->phase = PHASE_SPACE_B;
			f->space = 1;
		} else if (in == ST25R3916_CMD_TEST_ACCESS) {
			f->phase = PHASE_TEST_ACCESS;
		} else {
			decode_mode(cfg, data, f, in);
		}
		return 0;
	case PHASE_SPACE_B:
		/*
		 * The prefix applies to register accesses (DS12484 4.3.3; DS13541
		 * 4.3.3). As a direct command it may be chained with other modes
		 * (DS12484 Table 13; DS13541 Table 14), which is not modelled.
		 */
		if ((in & EMUL_MODE_MASK) == ST25R3916_SPI_REG_WRITE ||
		    (in & EMUL_MODE_MASK) == ST25R3916_SPI_REG_READ) {
			decode_mode(cfg, data, f, in);
		} else {
			note_violation(
				data, f,
				"space-B prefix chained with another access is not modelled");
		}
		return 0;
	case PHASE_TEST_ACCESS:
		/* Test access, then a register write. DS12484 4.4.17; DS13541 4.4.16. */
		if ((in & EMUL_MODE_MASK) == ST25R3916_SPI_REG_WRITE) {
			f->phase = PHASE_TEST_WRITE;
			f->addr = in & ST25R3916_SPI_ADDR_MASK;
		} else {
			note_violation(data, f,
				       "Test access chained with anything but a register write is "
				       "not modelled");
		}
		return 0;
	case PHASE_REG_WRITE:
	case PHASE_REG_READ:
	case PHASE_TEST_WRITE:
		/* The datasheets do not say whether a burst wraps. DS12484 4.3.3; DS13541 4.3.3. */
		if (f->addr >= ST25R3916_REG_COUNT) {
			note_violation(data, f, "register burst past address 3Fh is undefined");
			return 0;
		}
		if (f->phase == PHASE_REG_WRITE) {
			bus_reg_write(cfg, data, f->space, f->addr, in);
		} else if (f->phase == PHASE_TEST_WRITE) {
			bus_test_write(data, f->addr, in);
		} else {
			out = bus_reg_read(cfg, data, f->space, f->addr);
		}
		f->addr++;
		break;
	case PHASE_FIFO_LOAD:
		if (!fifo_push(data, in)) {
			note_violation(data, f, "FIFO load past 512 bytes");
			return 0;
		}
		break;
	case PHASE_FIFO_READ:
		out = fifo_pop(data);
		break;
	case PHASE_PT_LOAD:
		/* An area must not be overrun. DS12484 4.3.3; DS13541 4.3.3. */
		if (f->pt_pos >= f->pt_end) {
			note_violation(data, f, "passive target memory load past its area");
			return 0;
		}
		data->pt_memory[f->pt_pos++] = in;
		break;
	case PHASE_CMD:
		/*
		 * Chaining is allowed for some commands (DS12484 section 4.3.3 and
		 * Table 13; DS13541 section 4.3.3 and Table 14), but not modelled.
		 */
		note_violation(data, f, "direct command chaining is not modelled");
		return 0;
	case PHASE_IGNORE:
		return 0;
	}

	f->data_bytes++;
	return out;
}

/*
 * Adjust regulators is refused with reg_s 1, and needs reg_s toggled 1 then 0
 * first. DS12484 section 4.4.10; DS13541 section 4.4.10.
 */
static bool adjust_regulators_accepted(struct st25r3916_emul_data *data, struct emul_frame_state *f)
{
	if ((data->regs[0][ST25R3916_REG_REGULATOR_VOLTAGE_CONTROL] & ST25R3916_BIT_REG_S) != 0) {
		note_violation(data, f, "Adjust regulators while reg_s is 1");
		return false;
	}
	if (data->reg_s_toggle != EMUL_TOGGLE_DONE) {
		note_violation(data, f,
			       "Adjust regulators without reg_s toggled 1 then 0 since the last "
			       "adjustment, power-up or Set default");
		return false;
	}
	data->reg_s_toggle = EMUL_TOGGLE_NONE;

	return true;
}

/* Chip select rises. DS12484 section 4.3.3; DS13541 4.3.3. */
static void frame_end(const struct st25r3916_emul_cfg *cfg, struct st25r3916_emul_data *data,
		      struct emul_frame_state *f)
{
	switch (f->phase) {
	case PHASE_SPACE_B:
		/* The prefix on its own is the direct command itself. */
		f->cmd = ST25R3916_CMD_REGISTER_SPACE_B_ACCESS;
		break;
	case PHASE_TEST_ACCESS:
		f->cmd = ST25R3916_CMD_TEST_ACCESS;
		break;
	case PHASE_CMD:
		break;
	case PHASE_REG_WRITE:
	case PHASE_REG_READ:
	case PHASE_TEST_WRITE:
	case PHASE_FIFO_LOAD:
	case PHASE_FIFO_READ:
	case PHASE_PT_LOAD:
		if (f->data_bytes == 0) {
			note_violation(data, f, "mode byte without data");
		}
		return;
	default:
		return;
	}

	if (f->cmd == ST25R3916_CMD_ADJUST_REGULATORS && !adjust_regulators_accepted(data, f)) {
		return;
	}

	data->cmd_log[data->cmd_count % ST25R3916_EMUL_CMD_LOG_DEPTH] = f->cmd;
	data->cmd_count++;
	LOG_DBG("direct command %02x", f->cmd);

	/* What may come while the chip transmits: see the assumptions at the top. */
	if (data->rf_state == RF_TX && !data->tx_hangs &&
	    (f->cmd < ST25R3916_CMD_TRANSMIT_WITH_CRC || f->cmd > ST25R3916_CMD_TRANSMIT_WUPA) &&
	    f->cmd != ST25R3916_CMD_STOP_ALL_ACTIVITIES &&
	    f->cmd != ST25R3916_CMD_STOP_ALL_ACTIVITIES + 1 && f->cmd != ST25R3916_CMD_CLEAR_FIFO &&
	    f->cmd != ST25R3916_CMD_SET_DEFAULT && f->cmd != ST25R3916_CMD_SET_DEFAULT + 1) {
		note_violation(data, f, "direct command during a transmission");
	}

	switch (f->cmd) {
	case ST25R3916_CMD_SET_DEFAULT:
	case ST25R3916_CMD_SET_DEFAULT + 1U: {
		/*
		 * Section 4.4.1 of both datasheets says Set default resets all
		 * registers, but footnote 1 of the Operation control register
		 * table (DS12484 Table 21; DS13541 Table 22) says its default
		 * applies at power-up only. The emulator follows the footnote, the
		 * more specific statement: Operation control keeps its value and
		 * the oscillator its state. This is an assumption until checked on
		 * a chip. Power-up (st25r3916_emul_reset()) still resets it. The
		 * power-on test write is due again (DS12484 section 4.1), and the
		 * results of earlier adjustments are lost (section 4.4.1).
		 */
		uint8_t op = data->regs[0][ST25R3916_REG_OPERATION_CONTROL];

		regs_reset(cfg, data);
		data->regs[0][ST25R3916_REG_OPERATION_CONTROL] = op;
		osc_sync_status(data);
		data->power_on_test_write_done = false;
		data->reg_s_toggle = EMUL_TOGGLE_NONE;
		/* Set default performs Stop all activities (section 4.4.1). */
		cmd_stop(data);
		rf_end(data, false);
		data->tx_prep = PREP_NONE;
		data->crc_auto_off = false;
		data->stop_since_frame = true;
		break;
	}
	case ST25R3916_CMD_STOP_ALL_ACTIVITIES:
	case ST25R3916_CMD_STOP_ALL_ACTIVITIES + 1:
		/*
		 * Stops a running command, clears the FIFO and the interrupt
		 * status. DS12484 Table 13, 4.4.2; DS13541 Table 14, 4.4.2.
		 */
		cmd_stop(data);
		fifo_clear(data);
		for (unsigned int addr = EMUL_IRQ_FIRST; addr <= EMUL_IRQ_LAST; addr++) {
			data->regs[0][addr] = 0;
		}
		/* Also transmission, reception and the timers. */
		rf_end(data, true);
		data->tx_prep = PREP_CLEARED;
		data->stop_since_frame = true;
		break;
	case ST25R3916_CMD_CLEAR_FIFO:
		/*
		 * Clears the FIFO only. Section 4.3.1 of both datasheets lists Clear
		 * FIFO among the events that clear the IRQ line and the interrupt
		 * status; section 4.4.3 says it does not. The emulator follows 4.4.3
		 * and leaves the interrupt registers alone. This is an assumption
		 * until checked on a chip. During a transmission it aborts it
		 * (section 4.4.3).
		 */
		fifo_clear(data);
		if (data->rf_state == RF_TX) {
			rf_end(data, false);
		}
		data->tx_prep = PREP_CLEARED;
		break;
	case ST25R3916_CMD_TRANSMIT_WITH_CRC:
	case ST25R3916_CMD_TRANSMIT_WITHOUT_CRC:
	case ST25R3916_CMD_TRANSMIT_REQA:
	case ST25R3916_CMD_TRANSMIT_WUPA:
		rf_transmit(data, f, f->cmd);
		break;
	case ST25R3916_CMD_MASK_RECEIVE_DATA:
		/* Switches the CRC check on again after REQA or WUPA (section 4.4.4). */
		data->crc_auto_off = false;
		break;
	case ST25R3916_CMD_ADJUST_REGULATORS:
		cmd_start(data, f->cmd, data->adjust_delay);
		break;
	case ST25R3916_CMD_TRIGGER_RC_CALIBRATION:
		cmd_start(data, f->cmd, data->rc_cal_delay);
		break;
	default:
		break;
	}
	st25r3916_emul_lt_cmd(data->target, f->cmd);
}

/*
 * The chip takes 8-bit words, MSB first, CPOL 0, CPHA 1, an active-low
 * select held for the whole frame, and a clock up to 10 MHz. DS12484 sections
 * 4.3.3, 5.5; DS13541 sections 4.3.3, 5.5. Three-wire SPI, with MOSI and MISO
 * shorted (same sections), is allowed by the chip but not modelled.
 */
static const char *check_config(const struct spi_config *config)
{
	spi_operation_t op = config->operation;

	if (SPI_OP_MODE_GET(op) != SPI_OP_MODE_CONTROLLER) {
		return "SPI controller is not in controller mode";
	}
	if (SPI_WORD_SIZE_GET(op) != 8) {
		return "SPI word size is not 8 bits";
	}
	if ((op & SPI_TRANSFER_LSB) != 0) {
		return "SPI bit order is not MSB first";
	}
	if (SPI_MODE_GET(op) != SPI_MODE_CPHA) {
		return "SPI mode is not CPOL 0, CPHA 1";
	}
	if ((op & SPI_LINES_MASK) != SPI_LINES_SINGLE) {
		return "SPI is not on single lines";
	}
	if ((op & SPI_CS_ACTIVE_HIGH) != 0) {
		return "SPI chip select is active high";
	}
	if ((op & SPI_HOLD_ON_CS) != 0) {
		return "chip select held across transfers is not modelled";
	}
	if ((op & SPI_HALF_DUPLEX) != 0) {
		return "half-duplex (three-wire) SPI is not modelled";
	}
	if ((op & SPI_FRAME_FORMAT_TI) != 0) {
		return "SPI frame format is not Motorola";
	}
	if (config->frequency > ST25R3916_SPI_MAX_HZ) {
		return "SPI clock above 10 MHz";
	}

	return NULL;
}

static size_t frame_byte_count(const struct spi_buf_set *set)
{
	size_t len = 0;

	if (set == NULL || set->buffers == NULL) {
		return 0;
	}
	for (size_t i = 0; i < set->count; i++) {
		len += set->buffers[i].len;
	}

	return len;
}

static void cursor_init(struct emul_cursor *c, const struct spi_buf_set *set)
{
	if (set == NULL || set->buffers == NULL) {
		c->buf = NULL;
		c->bufs_left = 0;
	} else {
		c->buf = set->buffers;
		c->bufs_left = set->count;
	}
	c->off = 0;
}

/* Moves to the buffer that holds the next byte; false if there is none. */
static bool cursor_settle(struct emul_cursor *c)
{
	while (c->bufs_left > 0 && c->off >= c->buf->len) {
		c->buf++;
		c->bufs_left--;
		c->off = 0;
	}

	return c->bufs_left > 0;
}

static uint8_t cursor_take(struct emul_cursor *c)
{
	uint8_t byte = 0;

	if (cursor_settle(c)) {
		if (c->buf->buf != NULL) {
			byte = ((const uint8_t *)c->buf->buf)[c->off];
		}
		c->off++;
	}

	return byte;
}

static void cursor_give(struct emul_cursor *c, uint8_t byte)
{
	if (cursor_settle(c)) {
		if (c->buf->buf != NULL) {
			((uint8_t *)c->buf->buf)[c->off] = byte;
		}
		c->off++;
	}
}

/*
 * Whether a frame is Set default or Stop all activities alone, the two
 * commands that stop a running one (DS12484 4.4.1, 4.4.2; DS13541 4.4.1,
 * 4.4.2).
 */
static bool frame_stops_commands(const struct spi_buf_set *tx_bufs, size_t len)
{
	struct emul_cursor c;
	uint8_t byte;

	if (len != 1) {
		return false;
	}
	cursor_init(&c, tx_bufs);
	byte = cursor_take(&c);

	return byte == ST25R3916_CMD_SET_DEFAULT || byte == ST25R3916_CMD_SET_DEFAULT + 1 ||
	       byte == ST25R3916_CMD_STOP_ALL_ACTIVITIES ||
	       byte == ST25R3916_CMD_STOP_ALL_ACTIVITIES + 1;
}

static void frame_run(const struct st25r3916_emul_cfg *cfg, struct st25r3916_emul_data *data,
		      const struct spi_config *config, const struct spi_buf_set *tx_bufs,
		      const struct spi_buf_set *rx_bufs)
{
	size_t len = MAX(frame_byte_count(tx_bufs), frame_byte_count(rx_bufs));
	struct emul_frame_state f = {.phase = PHASE_MODE};
	struct st25r3916_emul_frame *rec;
	struct emul_cursor tx;
	struct emul_cursor rx;
	const char *bad_config;

	rec = &data->frames[data->frame_count % ST25R3916_EMUL_FRAME_LOG_DEPTH];
	rec->len = MIN(len, UINT16_MAX);
	rec->osc_stable = osc_stable(data);
	data->frame_count++;

	cursor_init(&tx, tx_bufs);
	cursor_init(&rx, rx_bufs);

	if (len == 0) {
		note_violation(data, &f, "empty frame");
		return;
	}

	/* With the wrong bus settings the chip would see noise: decode nothing. */
	bad_config = check_config(config);
	if (bad_config != NULL) {
		note_violation(data, &f, bad_config);
	}

	/*
	 * No bus activity until a long command reports (DS12484 4.3.3; DS13541
	 * 4.3.3). Set default and Stop all activities still take effect; see
	 * the assumptions above. A chip whose command hangs is broken: talking
	 * to it is no violation, but is counted.
	 */
	if (data->running_cmd != 0 && data->cmd_hangs) {
		data->hung_frames++;
	} else if (f.phase != PHASE_IGNORE && data->running_cmd != 0) {
		note_violation(data, frame_stops_commands(tx_bufs, len) ? NULL : &f,
			       "SPI frame while a direct command runs");
	}

	for (size_t i = 0; i < len; i++) {
		uint8_t in = cursor_take(&tx);

		if (i < ST25R3916_EMUL_FRAME_LOG_BYTES) {
			rec->bytes[i] = in;
		}
		cursor_give(&rx, frame_step(cfg, data, &f, in));
	}

	frame_end(cfg, data, &f);
}

/*
 * Whether a frame writes register @p reg of space A, alone or in a burst that
 * starts at a lower address; @p val gets the value written to it.
 */
static bool frame_writes(const struct spi_buf_set *tx_bufs, uint8_t reg, uint8_t *val)
{
	struct emul_cursor c;
	uint8_t mode;

	if (frame_byte_count(tx_bufs) < 2) {
		return false;
	}
	cursor_init(&c, tx_bufs);
	mode = cursor_take(&c);
	if ((mode & EMUL_MODE_MASK) != ST25R3916_SPI_REG_WRITE ||
	    (mode & ST25R3916_SPI_ADDR_MASK) > reg) {
		return false;
	}
	for (unsigned int a = mode & ST25R3916_SPI_ADDR_MASK; a < reg; a++) {
		(void)cursor_take(&c);
	}
	if (!cursor_settle(&c)) {
		return false;
	}
	*val = cursor_take(&c);

	return true;
}

/* Whether an armed test fault takes this transfer. */
static bool fault_takes(struct st25r3916_emul_data *data, const struct spi_buf_set *tx_bufs)
{
	uint8_t val;

	if (data->fail_write.count > 0 && frame_writes(tx_bufs, data->fail_write.reg, &val) &&
	    (val & data->fail_write.mask) == data->fail_write.match) {
		if (data->fail_write.skip > 0) {
			data->fail_write.skip--;
			return false;
		}
		data->fail_write.count--;
		return true;
	}
	if (data->fail_cmd.count > 0 && frame_byte_count(tx_bufs) == 1) {
		struct emul_cursor c;

		cursor_init(&c, tx_bufs);
		if (cursor_take(&c) != data->fail_cmd.cmd) {
			return false;
		}
		if (data->fail_cmd.skip > 0) {
			data->fail_cmd.skip--;
			return false;
		}
		data->fail_cmd.count--;
		return true;
	}

	return false;
}

static int st25r3916_emul_io(const struct emul *target, const struct spi_config *config,
			     const struct spi_buf_set *tx_bufs, const struct spi_buf_set *rx_bufs)
{
	const struct st25r3916_emul_cfg *cfg = target->cfg;
	struct st25r3916_emul_data *data = target->data;
	k_spinlock_key_t key = k_spin_lock(&data->lock);

	if (fault_takes(data, tx_bufs)) {
		k_spin_unlock(&data->lock, key);
		return -EIO;
	}
	if (data->fail_skip > 0) {
		data->fail_skip--;
	} else if (data->fail_count > 0) {
		int err = data->fail_err;

		data->fail_count--;
		k_spin_unlock(&data->lock, key);
		return err;
	}

	frame_run(cfg, data, config, tx_bufs, rx_bufs);
	pin_update(cfg, data);

	k_spin_unlock(&data->lock, key);

	return 0;
}

static const struct spi_emul_api st25r3916_emul_spi_api = {
	.io = st25r3916_emul_io,
};

void st25r3916_emul_reset(const struct emul *target)
{
	const struct st25r3916_emul_cfg *cfg = target->cfg;
	struct st25r3916_emul_data *data = target->data;
	k_spinlock_key_t key = k_spin_lock(&data->lock);

	k_timer_stop(&data->osc_timer);
	k_timer_stop(&data->cmd_timer);
	k_timer_stop(&data->rf_timer);
	k_timer_stop(&data->nrt_timer);
	(void)memset(&data->regs, 0, sizeof(*data) - offsetof(struct st25r3916_emul_data, regs));
	data->reason = "none";
	data->osc_delay = EMUL_OSC_DELAY_DEFAULT;
	data->adjust_delay = EMUL_ADJUST_DELAY_DEFAULT;
	data->adjust_result = EMUL_ADJUST_RESULT_DEFAULT;
	data->rc_cal_delay = EMUL_RC_CAL_DELAY_DEFAULT;
	data->rc_cal_readout = EMUL_RC_CAL_READOUT_DEFAULT;
	regs_reset(cfg, data);
	pin_update(cfg, data);

	k_spin_unlock(&data->lock, key);
	st25r3916_emul_bfv_reset(target);
	st25r3916_emul_lt_reset(target);
}

/* Splits a register identifier into space and address; false if it is not one. */
static bool reg_split(uint16_t reg, uint8_t *space, unsigned int *addr)
{
	if ((reg & ~(ST25R3916_RS_B | ST25R3916_SPI_ADDR_MASK)) != 0) {
		return false;
	}
	*space = (reg & ST25R3916_RS_B) != 0 ? 1 : 0;
	*addr = reg & ST25R3916_SPI_ADDR_MASK;

	return true;
}

int st25r3916_emul_reg_get(const struct emul *target, uint16_t reg, uint8_t *val)
{
	struct st25r3916_emul_data *data = target->data;
	unsigned int addr;
	uint8_t space;
	k_spinlock_key_t key;

	if (!reg_split(reg, &space, &addr)) {
		return -EINVAL;
	}
	key = k_spin_lock(&data->lock);
	*val = data->regs[space][addr];
	k_spin_unlock(&data->lock, key);

	return 0;
}

int st25r3916_emul_reg_set(const struct emul *target, uint16_t reg, uint8_t val)
{
	struct st25r3916_emul_data *data = target->data;
	unsigned int addr;
	uint8_t space;
	k_spinlock_key_t key;

	if (!reg_split(reg, &space, &addr)) {
		return -EINVAL;
	}
	key = k_spin_lock(&data->lock);
	data->regs[space][addr] = val;
	field_sync(data);
	pin_update(target->cfg, data);
	k_spin_unlock(&data->lock, key);

	return 0;
}

size_t st25r3916_emul_fifo_fill(const struct emul *target, const uint8_t *buf, size_t len)
{
	struct st25r3916_emul_data *data = target->data;
	k_spinlock_key_t key = k_spin_lock(&data->lock);
	size_t stored = 0;

	for (size_t i = 0; i < len; i++) {
		if (fifo_push(data, buf[i])) {
			stored++;
		}
	}
	k_spin_unlock(&data->lock, key);

	return stored;
}

size_t st25r3916_emul_fifo_peek(const struct emul *target, uint8_t *buf, size_t size)
{
	struct st25r3916_emul_data *data = target->data;
	k_spinlock_key_t key = k_spin_lock(&data->lock);
	size_t count = data->fifo_count;

	for (size_t i = 0; i < MIN(size, count); i++) {
		buf[i] = data->fifo[(data->fifo_head + i) % ST25R3916_FIFO_SIZE];
	}
	k_spin_unlock(&data->lock, key);

	return count;
}

void st25r3916_emul_pt_memory_get(const struct emul *target, uint8_t *buf)
{
	struct st25r3916_emul_data *data = target->data;
	k_spinlock_key_t key = k_spin_lock(&data->lock);

	(void)memcpy(buf, data->pt_memory, sizeof(data->pt_memory));
	k_spin_unlock(&data->lock, key);
}

uint32_t st25r3916_emul_cmd_count(const struct emul *target)
{
	struct st25r3916_emul_data *data = target->data;

	return data->cmd_count;
}

int st25r3916_emul_cmd_get(const struct emul *target, size_t back, uint8_t *cmd)
{
	struct st25r3916_emul_data *data = target->data;

	if (back >= MIN(data->cmd_count, ST25R3916_EMUL_CMD_LOG_DEPTH)) {
		return -ENOENT;
	}
	*cmd = data->cmd_log[(data->cmd_count - 1 - back) % ST25R3916_EMUL_CMD_LOG_DEPTH];

	return 0;
}

uint32_t st25r3916_emul_frame_count(const struct emul *target)
{
	struct st25r3916_emul_data *data = target->data;

	return data->frame_count;
}

static const struct st25r3916_emul_frame *frame_rec(const struct st25r3916_emul_data *data,
						    size_t back)
{
	if (back >= MIN(data->frame_count, ST25R3916_EMUL_FRAME_LOG_DEPTH)) {
		return NULL;
	}

	return &data->frames[(data->frame_count - 1 - back) % ST25R3916_EMUL_FRAME_LOG_DEPTH];
}

int st25r3916_emul_frame_get(const struct emul *target, size_t back, uint8_t *buf, size_t size)
{
	struct st25r3916_emul_data *data = target->data;
	const struct st25r3916_emul_frame *rec = frame_rec(data, back);

	if (rec == NULL) {
		return -ENOENT;
	}
	(void)memcpy(buf, rec->bytes, MIN(size, MIN(rec->len, sizeof(rec->bytes))));

	return rec->len;
}

int st25r3916_emul_frame_osc_stable(const struct emul *target, size_t back)
{
	struct st25r3916_emul_data *data = target->data;
	const struct st25r3916_emul_frame *rec = frame_rec(data, back);

	if (rec == NULL) {
		return -ENOENT;
	}

	return rec->osc_stable ? 1 : 0;
}

uint32_t st25r3916_emul_violations(const struct emul *target)
{
	struct st25r3916_emul_data *data = target->data;

	return data->violations;
}

const char *st25r3916_emul_violation_reason(const struct emul *target)
{
	struct st25r3916_emul_data *data = target->data;

	return data->reason;
}

void st25r3916_emul_fail(const struct emul *target, uint32_t skip, uint32_t count, int err)
{
	struct st25r3916_emul_data *data = target->data;
	k_spinlock_key_t key = k_spin_lock(&data->lock);

	data->fail_skip = skip;
	data->fail_count = count;
	data->fail_err = err;
	k_spin_unlock(&data->lock, key);
}

void st25r3916_emul_fail_write(const struct emul *target, uint8_t reg, uint8_t mask, uint8_t match,
			       uint32_t skip, uint32_t count)
{
	struct st25r3916_emul_data *data = target->data;
	k_spinlock_key_t key = k_spin_lock(&data->lock);

	data->fail_write.reg = reg & ST25R3916_SPI_ADDR_MASK;
	data->fail_write.mask = mask;
	data->fail_write.match = match;
	data->fail_write.skip = skip;
	data->fail_write.count = count;
	k_spin_unlock(&data->lock, key);
}

void st25r3916_emul_fail_cmd(const struct emul *target, uint8_t cmd, uint32_t skip, uint32_t count)
{
	struct st25r3916_emul_data *data = target->data;
	k_spinlock_key_t key = k_spin_lock(&data->lock);

	data->fail_cmd.cmd = cmd;
	data->fail_cmd.skip = skip;
	data->fail_cmd.count = count;
	k_spin_unlock(&data->lock, key);
}

void st25r3916_emul_fail_power_down(const struct emul *target, uint32_t count)
{
	st25r3916_emul_fail_write(target, ST25R3916_REG_OPERATION_CONTROL, ST25R3916_BIT_EN, 0, 0,
				  count);
}

void st25r3916_emul_make_ready(const struct emul *target)
{
	const struct st25r3916_emul_cfg *cfg = target->cfg;
	struct st25r3916_emul_data *data = target->data;
	k_spinlock_key_t key = k_spin_lock(&data->lock);

	k_timer_stop(&data->osc_timer);
	data->regs[0][ST25R3916_REG_OPERATION_CONTROL] |= ST25R3916_BIT_EN;
	data->osc = EMUL_OSC_STABLE;
	osc_sync_status(data);
	field_sync(data);
	pin_update(cfg, data);
	k_spin_unlock(&data->lock, key);
}

void st25r3916_emul_set_osc_delay(const struct emul *target, k_timeout_t delay)
{
	struct st25r3916_emul_data *data = target->data;
	k_spinlock_key_t key = k_spin_lock(&data->lock);

	data->osc_delay = delay;
	k_spin_unlock(&data->lock, key);
}

void st25r3916_emul_set_adjust_regulators(const struct emul *target, k_timeout_t delay,
					  uint8_t display)
{
	struct st25r3916_emul_data *data = target->data;
	k_spinlock_key_t key = k_spin_lock(&data->lock);

	data->adjust_delay = delay;
	data->adjust_result = display;
	k_spin_unlock(&data->lock, key);
}

void st25r3916_emul_set_rc_calibration(const struct emul *target, k_timeout_t delay,
				       uint8_t readout)
{
	struct st25r3916_emul_data *data = target->data;
	k_spinlock_key_t key = k_spin_lock(&data->lock);

	data->rc_cal_delay = delay;
	data->rc_cal_readout = readout;
	k_spin_unlock(&data->lock, key);
}

bool st25r3916_emul_cmd_running(const struct emul *target)
{
	struct st25r3916_emul_data *data = target->data;

	return data->running_cmd != 0;
}

uint32_t st25r3916_emul_hung_frame_count(const struct emul *target)
{
	struct st25r3916_emul_data *data = target->data;

	return data->hung_frames;
}

void st25r3916_emul_irq_raise(const struct emul *target, uint32_t irqs)
{
	const struct st25r3916_emul_cfg *cfg = target->cfg;
	struct st25r3916_emul_data *data = target->data;
	k_spinlock_key_t key = k_spin_lock(&data->lock);

	for (unsigned int i = 0; i < EMUL_IRQ_REGS; i++) {
		data->regs[0][EMUL_IRQ_FIRST + i] |= (irqs >> (8 * i)) & 0xFF;
	}
	pin_update(cfg, data);
	k_spin_unlock(&data->lock, key);
}

void st25r3916_emul_irq_raise_after_read(const struct emul *target, uint32_t irqs)
{
	struct st25r3916_emul_data *data = target->data;
	k_spinlock_key_t key = k_spin_lock(&data->lock);

	data->irq_after_read |= irqs;
	k_spin_unlock(&data->lock, key);
}

void st25r3916_emul_irq_reassert(const struct emul *target, uint32_t irqs, uint32_t reads)
{
	struct st25r3916_emul_data *data = target->data;
	k_spinlock_key_t key = k_spin_lock(&data->lock);

	data->irq_reassert = irqs;
	data->irq_reassert_reads = reads;
	k_spin_unlock(&data->lock, key);
}

void st25r3916_emul_irq_pin_stuck(const struct emul *target, bool stuck)
{
	const struct st25r3916_emul_cfg *cfg = target->cfg;
	struct st25r3916_emul_data *data = target->data;
	k_spinlock_key_t key = k_spin_lock(&data->lock);

	data->pin_stuck = stuck;
	pin_update(cfg, data);
	k_spin_unlock(&data->lock, key);
}

int st25r3916_emul_irq_pin_get(const struct emul *target)
{
	struct st25r3916_emul_data *data = target->data;

	return data->pin_level ? 1 : 0;
}

int st25r3916_emul_test_reg_get(const struct emul *target, uint8_t addr, uint8_t *val)
{
	struct st25r3916_emul_data *data = target->data;

	if (addr >= EMUL_TEST_REG_COUNT) {
		return -EINVAL;
	}
	*val = data->test_regs[addr];

	return 0;
}

bool st25r3916_emul_power_on_test_write_done(const struct emul *target)
{
	struct st25r3916_emul_data *data = target->data;

	return data->power_on_test_write_done;
}

int st25r3916_emul_answer_push(const struct emul *target,
			       const struct st25r3916_emul_answer *answer)
{
	struct st25r3916_emul_data *data = target->data;
	struct emul_answer *slot;
	k_spinlock_key_t key;

	if (answer->len > ST25R3916_EMUL_ANSWER_MAX_LEN || answer->last_bits > 7 ||
	    (answer->len > 0 && answer->data == NULL) || (answer->len == 0 && answer->last_bits)) {
		return -EINVAL;
	}

	key = k_spin_lock(&data->lock);
	if (data->answer_count == ST25R3916_EMUL_ANSWER_QUEUE_DEPTH) {
		k_spin_unlock(&data->lock, key);
		return -ENOMEM;
	}
	slot = &data->answers[(data->answer_head + data->answer_count) %
			      ST25R3916_EMUL_ANSWER_QUEUE_DEPTH];
	slot->delay_fc = answer->delay_fc;
	slot->start_fc = 0U;
	slot->len = answer->len;
	slot->last_bits = answer->last_bits;
	slot->flags = answer->flags;
	slot->collision_display = answer->collision_display;
	if (answer->len > 0) {
		(void)memcpy(slot->data, answer->data, answer->len);
	}
	data->answer_count++;
	k_spin_unlock(&data->lock, key);

	return 0;
}

void st25r3916_emul_answer_clear(const struct emul *target)
{
	struct st25r3916_emul_data *data = target->data;
	k_spinlock_key_t key = k_spin_lock(&data->lock);

	data->answer_head = 0;
	data->answer_count = 0;
	k_spin_unlock(&data->lock, key);
}

size_t st25r3916_emul_answers_queued(const struct emul *target)
{
	struct st25r3916_emul_data *data = target->data;

	return data->answer_count;
}

uint32_t st25r3916_emul_rf_frame_count(const struct emul *target)
{
	struct st25r3916_emul_data *data = target->data;

	return data->rf_frame_count;
}

int st25r3916_emul_rf_frame_get(const struct emul *target, size_t back,
				struct st25r3916_emul_rf_frame *frame)
{
	struct st25r3916_emul_data *data = target->data;
	k_spinlock_key_t key;

	if (back >= MIN(data->rf_frame_count, ST25R3916_EMUL_RF_LOG_DEPTH)) {
		return -ENOENT;
	}
	key = k_spin_lock(&data->lock);
	*frame = data->rf_frames[(data->rf_frame_count - 1 - back) % ST25R3916_EMUL_RF_LOG_DEPTH];
	k_spin_unlock(&data->lock, key);

	return 0;
}

void st25r3916_emul_rf_faults(const struct emul *target, uint32_t faults)
{
	struct st25r3916_emul_data *data = target->data;
	k_spinlock_key_t key = k_spin_lock(&data->lock);

	data->rf_faults = faults;
	k_spin_unlock(&data->lock, key);
}

bool st25r3916_emul_rf_busy(const struct emul *target)
{
	struct st25r3916_emul_data *data = target->data;

	return data->rf_state != RF_IDLE || data->nrt_running;
}

int st25r3916_emul_listener_add(const struct emul *target,
				const struct st25r3916_emul_listener *listener)
{
	struct st25r3916_emul_data *data = target->data;
	k_spinlock_key_t key;

	if (listener->field == NULL || listener->frame == NULL) {
		return -EINVAL;
	}
	key = k_spin_lock(&data->lock);
	if (data->listener_count == ST25R3916_EMUL_LISTENERS_MAX) {
		k_spin_unlock(&data->lock, key);
		return -ENOMEM;
	}
	data->strength[data->listener_count] = 0;
	data->listeners[data->listener_count++] = *listener;
	listener->field(listener->ctx, data->field);
	k_spin_unlock(&data->lock, key);

	return 0;
}

int st25r3916_emul_listener_strength(const struct emul *target, const void *ctx, uint8_t strength)
{
	struct st25r3916_emul_data *data = target->data;
	k_spinlock_key_t key = k_spin_lock(&data->lock);
	int ret = -ENOENT;

	for (size_t i = 0; i < data->listener_count; i++) {
		if (data->listeners[i].ctx == ctx) {
			data->strength[i] = strength;
			ret = 0;
			break;
		}
	}
	k_spin_unlock(&data->lock, key);

	return ret;
}

int st25r3916_emul_mix_set(const struct emul *target, const struct st25r3916_emul_mix *steps,
			   size_t count, bool loop)
{
	struct st25r3916_emul_data *data = target->data;
	k_spinlock_key_t key;

	if (count > ST25R3916_EMUL_MIX_SCRIPT_MAX || (count > 0 && steps == NULL)) {
		return -EINVAL;
	}
	for (size_t i = 0; i < count; i++) {
		if (steps[i].kind > ST25R3916_EMUL_MIX_LATE_PARITY) {
			return -EINVAL;
		}
	}
	key = k_spin_lock(&data->lock);
	if (count > 0) {
		(void)memcpy(data->mix, steps, count * sizeof(steps[0]));
	}
	data->mix_count = count;
	data->mix_next = 0;
	data->mix_loop = loop;
	data->mix_contested = 0;
	k_spin_unlock(&data->lock, key);

	return 0;
}

uint32_t st25r3916_emul_mix_contested(const struct emul *target)
{
	struct st25r3916_emul_data *data = target->data;
	k_spinlock_key_t key = k_spin_lock(&data->lock);
	uint32_t n = data->mix_contested;

	k_spin_unlock(&data->lock, key);

	return n;
}

int st25r3916_emul_set_eof(const struct emul *target, uint8_t reading, uint8_t pause_fc)
{
	struct st25r3916_emul_data *data = target->data;
	k_spinlock_key_t key;

	if ((reading != 1U && reading != 2U) || pause_fc == 0U || pause_fc >= EMUL_BIT_FC / 2U) {
		return -EINVAL;
	}
	key = k_spin_lock(&data->lock);
	data->eof_reading = reading;
	data->pause_fc = pause_fc;
	k_spin_unlock(&data->lock, key);

	return 0;
}

uint32_t st25r3916_emul_eof_offset_fc(const struct emul *target, uint8_t last_bit)
{
	const struct st25r3916_emul_data *data = target->data;

	return eof_offset_fc(data, last_bit);
}

void st25r3916_emul_listeners_clear(const struct emul *target)
{
	struct st25r3916_emul_data *data = target->data;
	k_spinlock_key_t key = k_spin_lock(&data->lock);

	data->listener_count = 0;
	data->mix_count = 0;
	data->mix_next = 0;
	data->mix_loop = false;
	data->mix_contested = 0;
	k_spin_unlock(&data->lock, key);
}

void st25r3916_emul_listeners_run(const struct emul *target, void (*fn)(void *arg), void *arg)
{
	struct st25r3916_emul_data *data = target->data;
	k_spinlock_key_t key = k_spin_lock(&data->lock);

	fn(arg);
	k_spin_unlock(&data->lock, key);
}

void st25r3916_emul_wake_up_change(const struct emul *target)
{
	const struct st25r3916_emul_cfg *cfg = target->cfg;
	struct st25r3916_emul_data *data = target->data;
	k_spinlock_key_t key = k_spin_lock(&data->lock);

	data->wu_change = true;
	wake_up_sync(cfg, data);
	pin_update(cfg, data);
	k_spin_unlock(&data->lock, key);
}

bool st25r3916_emul_wake_up_active(const struct emul *target)
{
	struct st25r3916_emul_data *data = target->data;

	return data->wu_active;
}

uint32_t st25r3916_emul_wake_up_entries(const struct emul *target)
{
	struct st25r3916_emul_data *data = target->data;

	return data->wu_entries;
}

bool st25r3916_emul_field_is_on(const struct emul *target)
{
	struct st25r3916_emul_data *data = target->data;

	return data->field;
}

uint32_t st25r3916_emul_air_count(const struct emul *target)
{
	struct st25r3916_emul_data *data = target->data;

	return data->air_count;
}

int st25r3916_emul_air_get(const struct emul *target, uint32_t index,
			   struct st25r3916_emul_air_event *event)
{
	struct st25r3916_emul_data *data = target->data;
	k_spinlock_key_t key = k_spin_lock(&data->lock);
	int ret = 0;

	if (index >= data->air_count || data->air_count - index > ST25R3916_EMUL_AIR_LOG_DEPTH) {
		ret = -ENOENT;
	} else {
		*event = data->air_log[index % ST25R3916_EMUL_AIR_LOG_DEPTH];
	}
	k_spin_unlock(&data->lock, key);

	return ret;
}

void st25r3916_emul_air_clear(const struct emul *target)
{
	struct st25r3916_emul_data *data = target->data;
	k_spinlock_key_t key = k_spin_lock(&data->lock);

	data->air_count = 0;
	data->air_open = false;
	k_spin_unlock(&data->lock, key);
}

static int st25r3916_emul_init(const struct emul *target, const struct device *parent)
{
	struct st25r3916_emul_data *data = target->data;

	ARG_UNUSED(parent);

	data->target = target;
	data->eof_reading = ST25R3916_EMUL_EOF_READING_DEFAULT;
	data->pause_fc = ST25R3916_EMUL_PAUSE_FC_DEFAULT;
	k_timer_init(&data->osc_timer, osc_timer_expired, NULL);
	k_timer_init(&data->cmd_timer, cmd_timer_expired, NULL);
	k_timer_init(&data->rf_timer, rf_timer_expired, NULL);
	k_timer_init(&data->nrt_timer, nrt_timer_expired, NULL);
	st25r3916_emul_reset(target);

	return 0;
}

#define ST25R3916_EMUL_DEFINE(inst, chip_name, table, rfu, chip_flag)                              \
	static struct st25r3916_emul_data st25r3916_emul_data_##chip_name##_##inst;                \
	static const struct st25r3916_emul_cfg st25r3916_emul_cfg_##chip_name##_##inst = {         \
		.regs = table,                                                                     \
		.mask_rfu = rfu,                                                                   \
		.irq = GPIO_DT_SPEC_INST_GET(inst, irq_gpios),                                     \
		.chip = chip_flag,                                                                 \
	};                                                                                         \
	EMUL_DT_INST_DEFINE(inst, st25r3916_emul_init, &st25r3916_emul_data_##chip_name##_##inst,  \
			    &st25r3916_emul_cfg_##chip_name##_##inst, &st25r3916_emul_spi_api,     \
			    NULL)

#define DT_DRV_COMPAT st_st25r3916
#define ST25R3916_EMUL_DEFINE_ST25R3916(inst)                                                      \
	ST25R3916_EMUL_DEFINE(inst, st25r3916, st25r3916_emul_regs, mask_rfu_st25r3916,            \
			      CMD_ON_ST25R3916)
DT_INST_FOREACH_STATUS_OKAY(ST25R3916_EMUL_DEFINE_ST25R3916)
#undef DT_DRV_COMPAT

#define DT_DRV_COMPAT st_st25r3916b
#define ST25R3916_EMUL_DEFINE_ST25R3916B(inst)                                                     \
	ST25R3916_EMUL_DEFINE(inst, st25r3916b, st25r3916b_emul_regs, mask_rfu_st25r3916b,         \
			      CMD_ON_ST25R3916B)
DT_INST_FOREACH_STATUS_OKAY(ST25R3916_EMUL_DEFINE_ST25R3916B)
#undef DT_DRV_COMPAT

/* Services for st25r3916_emul_listen.c (st25r3916_emul_listen.h). */

k_spinlock_key_t st25r3916_emul_lt_lock(const struct emul *target)
{
	struct st25r3916_emul_data *data = target->data;

	return k_spin_lock(&data->lock);
}

void st25r3916_emul_lt_unlock(const struct emul *target, k_spinlock_key_t key)
{
	struct st25r3916_emul_data *data = target->data;

	pin_update(target->cfg, data);
	k_spin_unlock(&data->lock, key);
}

uint8_t *st25r3916_emul_lt_regs(const struct emul *target)
{
	struct st25r3916_emul_data *data = target->data;

	return data->regs[0];
}

const uint8_t *st25r3916_emul_lt_pt_memory(const struct emul *target)
{
	struct st25r3916_emul_data *data = target->data;

	return data->pt_memory;
}

void st25r3916_emul_lt_rx(const struct emul *target, const uint8_t *bytes, size_t len,
			  uint8_t last_bits)
{
	struct st25r3916_emul_data *data = target->data;

	fifo_clear(data);
	for (size_t i = 0; i < len; i++) {
		(void)fifo_push(data, bytes[i]);
	}
	data->fifo_lb = last_bits;
	fifo_sync_status(data);
}

void st25r3916_emul_lt_violation(const struct emul *target, const char *reason)
{
	note_violation(target->data, NULL, reason);
}

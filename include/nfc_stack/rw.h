/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Type 2 Tag Operation 1.1 (2011-05-31) sections 2 (sector of 1024 bytes),
 *          2.1.2 and 2.2.2 (lock bits), 2.3 (L field formats, RQ_T2T_MEM_014),
 *          2.3.4 (NDEF Message TLV), 2.3.6 (Terminator TLV), 5.1, 5.2,
 *          5.4 (READ, WRITE, ACK and NACK), 5.3 (SECTOR SELECT, sector 0 after power-up),
 *          6.1 (CC2, CC3), 6.3, 6.4.1 to 6.4.3; NFC Forum Digital Protocol 2.3 (2021-08-03)
 *          Reqs 12.3.1.1 and 12.4.1.1 (4-bit ACK), section 12.6
 *          (retry and recovery), section 14.8.1 and Table 114 (FWT), Req 16.2.5.2;
 *          NFC Forum Digital Protocol 1.0 (2010-11-17) Table 55 (ACK value), Reqs 9.8.3.3, 9.9.1.3
 *          and Appendix A.5 Table 118 (Type 2 waits);
 *          NFC Forum Type 4 Tag Operation 3.0 (2014-01-23) sections 4.2.1 (length fields,
 *          RQ_T4T_CSE_003), 5.1.1 and Table 5 (mapping version), 5.1.2.1 (access conditions,
 *          maximum NDEF file size), 5.1.2.3, 5.2 and Table 8 (NLEN), 5.3, 5.4.3 (READ-ONLY),
 *          5.5.1 to 5.5.7, Tables 17 and 25 (offset 7FFFh), Tables 18 and 26 (offset data
 *          object);
 *          ST DS13541 Rev 11 Table 38 (the chip's 512/fc start-detection delay) only as
 *          include/nfc_stack/drivers/st25r3916.h states it (ST25R3916_NFCA_RX_START_DETECT_FC)
 */

/**
 * @file
 * @brief Reader/writer calls on the active target.
 *
 * Valid between @ref NFCS_EVT_TARGET_FOUND and nfcs_rw_release(). Every call
 * is made from the pump, the thread that called nfcs_start() and calls
 * nfcs_process(); from another thread, or from an interrupt, it returns
 * @c -EPERM. Error codes are listed in errors.h.
 *
 * Every call checks, in this order: its arguments (@c -EINVAL), its calling
 * context (@c -EPERM), the state of the stack (@c -EBUSY when it is not
 * started, is in FAULT or emulates a card, nothing was done; @c -ECANCELED
 * once a stop is under way), then the session (@c -ENOTCONN when the stack
 * is polling and no target is active).
 *
 * A target that has left the field shows as @c -ETIMEDOUT or @c -ENOTCONN from
 * these calls. It stays the active target until it is released.
 *
 * NDEF calls. nfcs_rw_ndef_len(), nfcs_rw_read_ndef(), nfcs_rw_read_ndef_range()
 * and nfcs_rw_write_ndef() check, in this
 * order: their arguments (@c -EINVAL), the context and the state as above,
 * then that a target is active
 * (@c -ENOTCONN), then that the target's protocol has a tag layer in this
 * build (@c -ENOTSUP), then, for an ISO-DEP target, that its @c max_xfer is
 * at least 260 bytes, the longest command of the Type 4 layer (@c -ENOTSUP).
 * Only then is anything sent. (CHOSEN: the two calls added for the length and
 * a part of the message apply the same @c max_xfer rule, although their own
 * commands are shorter, so that one target passes this check for every NDEF
 * call or for none.) One @c -EINVAL comes after that: an @p offset of
 * nfcs_rw_read_ndef_range() past the end of the message, which only the
 * tag's detection can tell.
 *
 * What the Type 4 tag layer reads and writes. Tags of mapping version 2.x,
 * as NFC Forum Type 4 Tag Operation 3.0 specifies them (section 5.1.1). Its
 * limits under that document:
 * - Mapping version 3.x is not implemented: no Extended NDEF File Control
 *   TLV (section 5.1.2.3), no Extended NDEF file and its 4-byte length
 *   ENLEN (section 5.3), no command with an offset data object (Tables 18,
 *   26). A tag of mapping 3.x is refused with @c -ENOTSUP, as Table 5 case 3
 *   prescribes for a reader that implements mapping 2.x only.
 * - Only short length fields are sent, a known departure from
 *   RQ_T4T_CSE_003 (section 4.2.1), which asks for extended ones as well.
 * - Chosen: a message is read and written in pieces of at most 255 bytes
 *   (fewer when the tag's MLe or MLc is smaller), and since a ReadBinary or
 *   UpdateBinary offset ends at 7FFFh (Tables 17, 25) the longest message is
 *   32895 bytes; a longer one is @c -ENOTSUP.
 * - A tag whose NDEF file read access is not 00h holds no NDEF data for this
 *   layer (@c -ENOENT, for a write too), as the detection procedure says
 *   (section 5.5.1 item 6); the second NOTE of section 5.1.2.1, which would
 *   have such a tag written when its write access is 00h, is not followed.
 * - A tag whose read access is 00h and whose write access is not 00h (FFh,
 *   RFU or proprietary alike) is read and never written (@c -EACCES); with a
 *   message on it, that is the READ-ONLY state (section 5.4.3).
 *
 * What the Type 5 tag layer reads and writes, on an NFC-V target. Tags of
 * mapping version 1.x, NFC Forum Type 5 Tag 1.0, block sizes of 4 to 32
 * bytes, 1-byte and 2-byte block addresses (CC magic E1h and E2h). Every
 * command is sent in addressed mode with the target's UID (struct
 * nfcs_target, @c id). Its limits under that document:
 * - Below block 256 the 1-byte commands are used, also on an E2h tag; at
 *   and above it the EXTENDED_ ones; no READ_MULTIPLE spans blocks 255
 *   and 256. READ_MULTIPLE only where the CC's MBREAD bit allows it.
 * - On an E1h tag the area ends at block 255 at the latest.
 * - A tag that needs the Special Frame for writes (CC byte 3, b4) is read
 *   and not written (@c -ENOTSUP).
 * - A write never changes a TLV after the NDEF Message TLV (Req 14.4): the
 *   room ends there (@c -ENOSPC). Type 2 differs (below).
 * - @c -ENOENT: CC byte 0 is neither magic number, CC byte 1 does not grant
 *   read access, or (read) the message is shorter than 4 bytes, an empty
 *   NDEF message. @c -EACCES (write): CC byte 1 does not grant write
 *   access, or the tag refused a write command with an error flag.
 * - The INITIALIZED and READ-ONLY transitions of Req 43 are not
 *   implemented: no LOCK, SELECT or SLPV_REQ is sent.
 * - nfcs_rw_ndef_len() and nfcs_rw_read_ndef_range() are not implemented
 *   for Type 5 (@c -ENOTSUP).
 * - Refused before anything is sent (@c -ENOTSUP): an NFC-V target whose
 *   identifier is not 8 bytes long or whose @c max_xfer is below 44 bytes.
 *
 * What the Type 2 tag layer reads and writes. Tags of mapping version 1.x
 * (Type 2 Tag Operation 1.1 section 6.1), static and dynamic, in every sector
 * their data can lie in: a capability container states at most 2040 data
 * bytes and each of at most 4 lock or reserved areas adds at most 256, so
 * every NDEF byte lies in the first 3080 bytes, sectors 0 to 3 (chosen as
 * the smallest limit that covers what the capability container can state;
 * the specification sets none). Bytes beyond the first 1024 are reached with
 * SECTOR SELECT (section 5.3); a tag whose data lie in its first 1024 bytes
 * is never sent one. The transition to READ-ONLY is not implemented. A
 * write may overwrite TLVs stored after the NDEF Message TLV: its room runs
 * to the end of the data area, as the NDEF write procedure allows (Type 2
 * Tag Operation 1.1 section 6.4.3, NOTE), unlike Type 5, where it ends at the
 * next TLV.
 *
 * Sectors, on a Type 2 tag. An NDEF call takes the tag to be in sector 0
 * when it starts, and before it returns it selects sector 0 again, unless it
 * returns @c -EIO, @c -ECANCELED or @c -ENOTCONN; when that last selection
 * fails, the call returns its code instead of its own result, and the
 * out-parameters and the buffer keep what the call had written before it
 * (so *len, and *msg_len of nfcs_rw_read_ndef_range(), may hold values
 * although an error is returned). An
 * application that selects another sector with nfcs_rw_exchange() selects
 * sector 0 again before its next NDEF call. After a Type 2 NDEF call that
 * returned @c -EBADMSG or @c -EPROTO, release the target before the next
 * NDEF call: the tag may have been left listening in another sector, where
 * the next call would read a capability container that is not one. A
 * failed return to sector 0 can end so: a damaged answer is @c -EBADMSG,
 * and a first SECTOR SELECT packet answered on every try with a whole byte,
 * or with more than one byte, is @c -EPROTO with no new activation, the tag
 * still active in its sector. After an error of a
 * SECTOR SELECT packet the layer does not take the tag to be in any sector
 * and selects again before the next block it needs, sector 0 included.
 * KNOWN LIMIT: the layer takes a newly activated tag to be in sector 0.
 * Type 2 Tag Operation 1.1 (RQ_T2T_CSE_017) gives sector 0 only after
 * power-up and after a protocol infringement, which it does not define; a
 * tag that kept its sector through SLP_REQ and a new activation would be
 * read in the wrong sector after a call that failed to return to sector 0.
 * Not verified on hardware.
 *
 * How long an NDEF call takes, on a Type 2 tag. With B the last block of
 * the tag's data area (4 to 769) a read makes at most 69 exchanges and a
 * write at most 339 (84 READs and 255 WRITEs) when B is below 256, and
 * otherwise a read at most 225 (201 READs and 24 SECTOR SELECT packets) and
 * a write at most 1051 (216 READs, 769 WRITEs and 66 SECTOR SELECT
 * packets). Each is given a timeout of 100 ms, the wait for each answer,
 * except SECTOR SELECT packet 2, given 21 ms, during which its silence is
 * awaited: a chosen departure from Digital Protocol 1.0 Req 9.8.3.3, which
 * counts silence for PAT_T2T,SL,MAX (1.00 ms, its Table 118) as success, so
 * an answer between 1 ms and the end of that wait is taken as a refusal.
 * Zephyr rounds a timeout up to whole system ticks: 100 ms is whole ticks
 * at 100 Hz, 1 kHz and 10 kHz, while 21 ms becomes 30 ms at 100 Hz, so the
 * wait after packet 2 is at least 21 ms, and the digital backend may add
 * up to one tick to it (below). How long one
 * exchange lasts in all is bounded by the backend. With the digital backend
 * (its headers digital_backend.h and digital_t2t.h, with fc = 13.56 MHz):
 * - The wait for an answer is also capped by the protocol, at
 *   FDT_T2T,x,MAX + Delta T_POLL less a 1 ms margin: 325440 fc = 24.0 ms for
 *   a READ, 393240 fc (393280 fc after the chip's rounding) = 29.0 ms for a
 *   WRITE, 271200 fc = 20.0 ms for SECTOR SELECT packet 1. 100 ms is
 *   longer, so these waits are never cut short.
 * - One exchange: the command; if its answer is damaged, the command once
 *   more (Digital Protocol 2.3 Req 12.6.1.1); if it is refused or not
 *   answered, the tag is activated again, one ALL_REQ and one SEL_REQ per
 *   cascade level, at most 3 (Req 12.6.1.2), and the command, with its
 *   possible repeat, is sent once more. If a SECTOR SELECT packet 1 has gone
 *   out since the tag was last activated, the backend first selects again
 *   (packet 1, packet 2) the sector the last acknowledged packet 2 named,
 *   and when no packet 2 has been acknowledged since the last packet 1, or
 *   that selection fails, it sends nothing more and returns the first error
 *   (see nfcs_rw_exchange()). A SECTOR SELECT that fails is not sent again
 *   by the backend; the tag layer tries a selection at most three times. A tag
 *   that does not answer is sent ALL_REQ after the first wait; if nothing
 *   answers that, the exchange ends with @c -ETIMEDOUT about 0.7 ms later;
 *   if the tag answers the activation and then stays silent, it ends after
 *   a second wait.
 * - Worst case, from the bound digital_backend.h states for one exchange:
 *   four frames of the command, four of the activation and one of each
 *   SECTOR SELECT packet. A frame of the command, with the timeout of 100 ms
 *   and n command bytes, takes at most 100 ms + 0.5 ms + (n + 2) x 2048 fc +
 *   Td + 64 fc + 1048576 fc + 20 ms + 7 system ticks + SPI transfers, with
 *   Td the chip's start-detection delay, which the chip layer adds to every
 *   wait it loads into the chip's timer, 512 fc on the ST25R3916: 198.48 ms
 *   for a READ or a packet 1 (n = 2) and 199.08 ms for a WRITE (n = 6),
 *   rounded up. A packet 2 (n = 4) takes at most 118.78 ms when the backend
 *   sends it with its wait of 271200 fc (20 ms, whole ticks at 100 Hz, 1 kHz
 *   and 10 kHz), 119.78 ms when the tag layer sends it with its 21 ms, and
 *   128.78 ms at a 100 Hz tick, where that timeout is 30 ms. At a tick rate
 *   at which 100 ms or 20 ms is not whole ticks, add up to one tick per
 *   frame for that rounding. A frame of the activation, at most a SEL_REQ of 7
 *   bytes with a no-response time of 1492 fc, takes at most 0.5 ms + 9 x
 *   2048 fc + 1492 fc + Td + 64 fc + 1048576 fc + 20 ms + 6 ticks + SPI
 *   transfers: 99.35 ms. So when B is below 256 one exchange takes at most
 *   4 x 198.48 + 4 x 99.35 = 1191.4 ms for a READ and 4 x 199.08 + 4 x
 *   99.35 = 1193.8 ms for a WRITE, plus 4 x 7 + 4 x 6 = 52 system ticks
 *   and the SPI transfers of 8 frames, and a call at most 69 x 1191.4 ms =
 *   82.2 s plus 69 x 52 = 3588 ticks for a read and 84 x 1191.4 ms + 255 x
 *   1193.8 ms = 404.5 s plus 339 x 52 = 17628 ticks for a write. Otherwise a
 *   READ takes at most 1191.4 + 198.48 +
 *   118.78 = 1508.6 ms and a WRITE 1511.0 ms, plus 66 ticks and the SPI
 *   transfers of 10 frames; a packet 1 at most 198.48 + 4 x 99.35 =
 *   595.9 ms and a packet 2 at most 128.78 + 4 x 99.35 = 526.2 ms (517.2 ms
 *   at 1 kHz or 10 kHz), plus 31 ticks and the SPI transfers of 5 frames; a
 *   call at most 201 x 1508.6 ms + 12 x (595.9 + 526.2) ms = 316.7 s plus
 *   201 x 66 + 24 x 31 = 14010 ticks for a read and 216 x 1508.6 ms + 769 x
 *   1511.0 ms + 33 x (595.9 + 526.2) ms = 1524.8 s plus 985 x 66 + 66 x 31 =
 *   67056 ticks for a write; at 1 kHz or 10 kHz 9 ms less per packet 2 of
 *   the tag layer, 316.6 s and 1524.5 s plus the same ticks. Every call total
 *   adds the SPI transfers of its frames. Worked out at a 100 Hz tick (10 ms):
 *   82.2 + 35.9 = 118.1 s and 404.5 + 176.3 = 580.8 s (about 9.7 min) below
 *   block 256, 316.7 + 140.1 = 456.8 s (about 7.6 min) and 1524.8 + 670.6 =
 *   2195.4 s (about 36.6 min) otherwise. At a 1 kHz tick (1 ms): 82.2 + 3.6 =
 *   85.8 s and 404.5 + 17.6 = 422.1 s (about 7.0 min), 316.6 + 14.0 =
 *   330.6 s (about 5.5 min) and 1524.5 + 67.1 = 1591.6 s (about 26.5 min).
 *   These are software bounds of the chip layer (the
 *   longest answer the chip's FIFO holds and fixed margins), not times on
 *   air.
 * - Ordinary case, a tag that answers in time: each exchange is a 0.5 ms
 *   busy wait, the command, at most FDT_T2T,READ,MAX = 5 ms or
 *   FDT_T2T,WRITE,MAX = 10 ms until the answer, and the answer, plus the SPI
 *   transfers; a damaged answer costs one more 0.5 ms and frame. The write
 *   of T2TOP Appendix C.4 (1 READ, 3 WRITEs) thus waits at most 4 x 0.5 ms +
 *   5 ms + 3 x 10 ms = 37 ms, plus the time the frames are on air and the
 *   SPI transfers. A change of sector costs 0.5 ms + at most
 *   FDT_T2T,SL,MAX = 1 ms for the ACK of packet 1, and 0.5 ms + at least
 *   21 ms of silence after packet 2: at least about 23 ms, up to one tick
 *   more; at a 100 Hz tick, where the 21 ms become 30 ms and the backend
 *   may add up to 10 ms, about 32 to 42 ms.
 *
 * How long an NDEF call takes, on a Type 4 tag. With n the message length,
 * a read makes at most 5 + ceil(n / MIN(MLe, 255)) exchanges, 2190 at most,
 * and a write at most 7 + ceil(n / MIN(MLc, 255)), 16390 at most (MLe and
 * MLc from the tag's capability container). Each is given a timeout of
 * 5000 ms, the budget for its whole answer including any extra time the tag
 * asks for, checked between blocks; a wait for a block already begun runs
 * to its end. How long one exchange lasts in all is bounded by the backend.
 * With the digital backend (its header digital_isodep.h, with fc =
 * 13.56 MHz):
 * - 5000 ms is longer than the longest frame waiting time the protocol
 *   allows (FWI 14, FWT = 4096 x 2^14 fc = 4.95 s; Digital Protocol 2.3
 *   section 14.8.1, Req 14.6.2.23, Table 114), so a tag that answers within its own waiting
 *   time is never cut. A waiting-time extension the tag asks for before the
 *   5000 ms are up is answered and waited for in full. After that, the first
 *   extension the tag asks for after each block the reader sends is still
 *   answered and waited for in full, as Digital Protocol 2.3 Req 16.2.5.2
 *   requires; a further one, asked for right after the reader's answer to an
 *   extension, is not answered, the exchange returns @c -ETIMEDOUT and the
 *   ISO-DEP session is over (digital_isodep.h).
 * - Worst case, from the bound digital_isodep.h states with the timeout of
 *   5000 ms, blocks of at most n = 254 bytes and the longest wait W =
 *   67366840 fc for the block sent last before the 5000 ms end and for the
 *   one extension answered after them, and Td the chip's start-detection
 *   delay (512 fc on the ST25R3916, as for Type 2 above): 5000 ms + 1
 *   system tick + (0.5 ms + (n + 2) x 2048 fc + W + Td + 4096 fc +
 *   1048576 fc + 20 ms + 6 ticks) + (0.5 ms + (2 + 2) x 2048 fc + W + Td +
 *   4096 fc + 1048576 fc + 20 ms + 6 ticks) + SPI transfers = 5000 ms +
 *   5104.9 ms + 5066.9 ms, so one
 *   exchange can run about 10.2 s past its 5000 ms, about 15.2 s in all plus
 *   13 ticks and the SPI transfers of two frames. For a call that is about
 *   2190 x 15.2 s = 9.2 h for a read and 16390 x 15.2 s = 69 h for a write,
 *   plus 13 ticks and those SPI transfers per exchange. These are software
 *   bounds (the longest waits the protocol allows and the chip layer's fixed
 *   margins), not times on air.
 * - Only nfcs_stop() from another thread ends a call early: the frame
 *   already handed to the chip runs to its end, the exchange under way ends
 *   before its next block, and no further exchange is sent (@c -ECANCELED
 *   below).
 *
 * A failed NDEF call on a Type 4 tag. When the call returns @c -ETIMEDOUT,
 * @c -EBADMSG or @c -EPROTO, an exchange of it may have failed on air, and
 * after such a failure the ISO-DEP session with the tag is over: the call
 * sends nothing more, and every later exchange, and so every later NDEF call
 * on that target, fails with @c -EPROTO without sending anything. Release the
 * target with nfcs_rw_release() before another call can succeed; it is
 * found again by a later nfcs_process() while it stays in the field (with
 * @ref NFCS_RELEASE_DROP; with @ref NFCS_RELEASE_SLEEP once it has left the
 * field and come back). What the failed call left on the tag is said for
 * each code below. An @c -EPROTO that the tag layer raises itself (a refused
 * command, an answer of the wrong length) leaves the session usable, but the
 * caller cannot tell it from the other and releases the target either way.
 *
 * The length of the message, and a part of it. nfcs_rw_ndef_len() gives the
 * length of the NDEF message without reading it; nfcs_rw_read_ndef_range()
 * reads a byte range of it (CHOSEN names: "len" as everywhere in this file
 * for the message, since a Type 4 tag's "maximum NDEF file size" is its
 * capacity, not the message). Both run the tag's NDEF detection, as
 * nfcs_rw_read_ndef() does, and both find the length where that call finds
 * it: in the L field of the first NDEF Message TLV on a Type 2 tag (Type 2
 * Tag Operation 1.1 sections 2.3, 2.3.4, 6.4.1), in NLEN on a Type 4 tag
 * (Type 4 Tag Operation 3.0 Table 8, section 5.5.1 item 7). Mapping 3.x, and
 * so ENLEN, stays unimplemented (@c -ENOTSUP, as above). Limits, by tag type:
 * - Type 2: a message is at most 2036 bytes (a data area of at most 2040
 *   bytes, section 6.1 item 3, less the T byte and a 3-byte L field), and
 *   every byte of it can be read by either call.
 * - Type 4: NLEN can be up to 65532 (maximum NDEF file size FFFEh, section
 *   5.1.2.1, less the 2 bytes of NLEN: NLEN <= maximum NDEF file size - 2,
 *   section 5.5.1 item 7). nfcs_rw_ndef_len() gives it whatever it is
 *   (CHOSEN), also when nfcs_rw_read_ndef() would refuse the message with
 *   @c -ENOTSUP. nfcs_rw_read_ndef_range() reads a range in ReadBinary
 *   commands of pr = MIN(MLe, 255) bytes at file offsets 2 + offset,
 *   2 + offset + pr, and so on; the range can be read when the last of them
 *   starts at or below 7FFFh (Tables 17 and 25 give no higher offset without
 *   an offset data object, which needs mapping 3.x, Table 18), otherwise the
 *   call is @c -ENOTSUP before any of them is sent. Whether a range can be
 *   read so depends on where it starts: one of at most pr bytes that starts
 *   at or below message byte 32765 always can, one that starts above it never
 *   can. So message byte i can be read when 2 + i <= 7FFFh + pr - 1 by a
 *   range that starts close enough to it: the first 32765 + pr bytes (33020
 *   with pr = 255), more than the 32895 bytes nfcs_rw_read_ndef() reaches
 *   with pieces laid from offset 2. A caller that reads a longer message in
 *   chunks of c bytes from offset 0 gets every chunk at an offset o with
 *   o + (ceil(c / pr) - 1) x pr <= 32765, and then @c -ENOTSUP, so how far
 *   it gets depends on MLe: with c = 64, the first 32768 bytes when pr is
 *   64 or more, but the first 32704 when pr is 63 or 21.
 * CHOSEN: nothing is kept between calls. Every call runs the detection again
 * and reads the length again, so a call never uses what an earlier one found.
 * The stack cannot tell that the message changed between two calls: no tag
 * type it implements marks a change (the documents give no counter or flag).
 * What a caller sees of a change, in a later nfcs_rw_read_ndef_range():
 * - a new length: in *msg_len, which the caller compares with the length it
 *   had; a range that now starts past the end returns @c -EINVAL, with
 *   *msg_len written all the same, and one that starts at the end reads 0
 *   bytes;
 * - no message any more (length 0, or no NDEF data): @c -ENOENT;
 * - a change that keeps the length: nothing at all, and a message read in
 *   several ranges may then mix old and new bytes.
 * The tag
 * can change only by a write: an nfcs_rw_write_ndef() or nfcs_rw_exchange()
 * of the application between the calls, or another interface of a tag that
 * has one. A tag taken away and another put in its place between calls is
 * not a change of the message but of the target, and the calls do not check
 * for it: a target stays active until nfcs_rw_release(), and a tag that left
 * the field shows as @c -ETIMEDOUT or @c -ENOTCONN (above). Through the
 * digital backend a Type 2 tag that stops answering is activated again by
 * the identifier it was found with (one SEL_REQ per cascade level, no new
 * collision resolution; digital_backend.h, exchange()), so another tag
 * answers only if it has the same identifier; an ISO-DEP session does not
 * go on with another card (the exchange fails, "A failed NDEF call on a
 * Type 4 tag" above). A tag that shares the identifier is not told apart.
 * For a copy of the whole message taken in one detection, use
 * nfcs_rw_read_ndef().
 */

#ifndef NFC_STACK_RW_H_
#define NFC_STACK_RW_H_

#include <stddef.h>
#include <stdint.h>

#include <nfc_stack/stack.h>
#include <nfc_stack/xfer.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @defgroup nfc_stack_rw Reader/writer
 * @ingroup nfc_stack
 * @brief Exchanges, NDEF reads and writes, and release of the active target.
 * @{
 */

/**
 * @brief Exchange one command with the active target.
 *
 * A Type 2 tag through the digital backend. A READ or WRITE that is refused
 * or not answered is followed by an activation of the tag and is then sent
 * once more, and the result of that is returned (Digital Protocol 2.3 Req
 * 12.6.1.2). The backend takes the tag to be in sector 0 after that
 * activation; it does not know it. When no SECTOR SELECT has been sent since
 * the tag was last activated, that is where the command was meant to go.
 * When a SECTOR SELECT packet 1 has been sent since then, the backend first
 * selects again, with both packets, the sector that the
 * last packet 2 named whose silence acknowledged it; when a packet 1 has
 * been sent since that packet 2 without being followed by an acknowledged
 * packet 2, or the selection fails, nothing is sent again and the first
 * error is returned. A SECTOR SELECT packet 1 or 2 is never sent again
 * after its own error; the caller repeats the selection from packet 1.
 * Packet 2 is taken as packet 2 only right after a packet 1 that got its
 * ACK; its silence is its acknowledgement and comes back as @c -ETIMEDOUT
 * at the end of @c xfer->timeout, and any answer to it as @c -EPROTO after
 * an activation. After an activation that followed an error of a SECTOR
 * SELECT packet the tag's sector is not known: the documents give sector 0
 * only after power-up or after a protocol infringement they do not define
 * (Type 2 Tag Operation 1.1 RQ_T2T_CSE_017), and its Appendix D keeps a tag
 * that refused packet 2 in its old sector. Select a sector again before the
 * next READ or WRITE. Before an NDEF call, select sector 0 again ("Sectors,
 * on a Type 2 tag" above).
 *
 * A target on a controller's vendor interface (@ref NFCS_PROTO_VENDOR):
 * the command and the answer are the interface's raw exchange as the chip's
 * driver header states it; nfcs_rw_vendor() says how a request left
 * unanswered blocks the target until it is released.
 *
 * Thread only: the pump thread, never an interrupt. Blocks for one exchange
 * of the backend, within the bound its header states (digital backend:
 * digital_backend.h, exchange(), Bound); on a Type 2 tag one call can hold
 * the command sent up to four times, an activation and a two-packet
 * selection of a sector ("How long an NDEF call takes, on a Type 2 tag"
 * above gives the times).
 *
 * @param stack The stack.
 * @param xfer  The exchange; see struct nfcs_xfer.
 *
 * @retval 0           The answer is in @p xfer.
 * @retval -EINVAL     An argument is wrong.
 * @retval -ENOTCONN   There is no active target.
 * @retval -ETIMEDOUT  The target did not answer in time.
 * @retval -EBADMSG    The answer was damaged on air.
 * @retval -EPROTO     The answer breaks the protocol, or, on an ISO-DEP
 *                     target, an earlier exchange failed and the target has
 *                     not been released since (struct nfcs_xfer); on a
 *                     vendor interface, an earlier request is still
 *                     unanswered (nfcs_rw_vendor()).
 * @retval -EMSGSIZE   The command is longer than the target's @c max_xfer,
 *                     or the answer does not fit @c rx_cap.
 * @retval -EPERM      Called from an interrupt, or from a thread other than the
 *                     pump.
 * @retval -EBUSY      The state does not allow the call: the stack is not
 *                     started, is in FAULT or emulates a card. Nothing was
 *                     done.
 * @retval -ECANCELED  nfcs_stop() was called.
 * @retval -EIO        The chip did not behave. The stack is in FAULT
 *                     (stack.h, "After -EIO"); nfcs_last_fault() says why.
 */
int nfcs_rw_exchange(struct nfcs_stack *stack, struct nfcs_xfer *xfer);

/**
 * @brief Read the NDEF message from the active target.
 *
 * Runs the tag's NDEF detection and then reads the message. Each exchange
 * is checked as nfcs_rw_exchange() checks it and enters and leaves the
 * backend on its own, but a stop is decided before the exchange rather than
 * after it, so a call to nfcs_stop() refuses the exchanges that follow it.
 * The message
 * content is not parsed. Two kinds of target have a tag layer: a Type 2 tag
 * (@ref NFCS_PROTO_T2T), in builds with CONFIG_NFC_STACK_TAG_T2T, and an
 * ISO-DEP target (@ref NFCS_PROTO_ISO_DEP), read as a Type 4 tag of mapping
 * version 2.x, in builds with CONFIG_NFC_STACK_TAG_T4T. A Type 2 tag whose
 * capability container marks its write access as reserved or proprietary
 * is still read, although the specification's tag states would have it
 * ignored. A Type 4 tag whose NDEF file write access is not 00h is read
 * (see "What the Type 4 tag layer reads and writes" above).
 *
 * Thread only: the pump thread, never an interrupt. Blocks for its
 * exchanges, one after another: on a Type 2 tag at most 69, or 225 when its
 * data go beyond its first 1024 bytes, each sending its command at most
 * four times, with one activation and at most one selection of a sector
 * between, and waiting at most 100 ms for each answer (at least 21 ms for
 * SECTOR SELECT packet 2, 30 ms at a 100 Hz tick), up to one system tick
 * more each; on a Type 4 tag at most 2190, each given 5000 ms; see
 * "How long an NDEF call takes" above.
 *
 * @param stack The stack.
 * @param msg   Where to store the message. Borrowed for the call. It is
 *              written only once the length is known and fits, in order
 *              from the message's first byte; an error while the message is
 *              being read leaves the bytes read so far in it, any other
 *              error leaves it unchanged.
 * @param cap   Bytes available at @p msg.
 * @param len   Where to store the message length; written on 0 and on
 *              @c -EMSGSIZE only.
 *
 * @retval 0           @p msg holds the message, *len its length.
 * @retval -EINVAL     @p stack, @p msg or @p len is NULL, or @p cap is 0.
 * @retval -ENOTCONN   There was no active target when the call was made (the
 *                     stack polls and has found none, or the target was
 *                     released), or the backend lost the target during the
 *                     call. The
 *                     backend's @c -ENOTCONN is returned as it is, also when
 *                     nfcs_stop() is called during that exchange.
 * @retval -ENOTSUP    The active target's protocol has no tag layer in this
 *                     build (Type 2 needs CONFIG_NFC_STACK_TAG_T2T, Type 4
 *                     CONFIG_NFC_STACK_TAG_T4T, Type 5
 *                     CONFIG_NFC_STACK_TAG_T5T; the Type 5 paragraph above
 *                     gives what Type 5 refuses). Type 2: its mapping major
 *                     version is not 1, or it describes more than 4 lock or
 *                     reserved areas, or, without
 *                     CONFIG_NFC_STACK_TAG_T2T_DYNAMIC, it has more than the 48
 *                     data bytes of the static memory structure or a Lock or
 *                     Memory Control TLV. Type 5: without
 *                     CONFIG_NFC_STACK_TAG_T5T_EXTENDED, its magic number is
 *                     the one of 2-byte block addresses. Type 4: the ISO-DEP target's @c max_xfer
 *                     is below 260 bytes (nothing is sent), its mapping major
 *                     version is not 2 (mapping 3.x included), or the message
 *                     would need a ReadBinary offset above 7FFFh with pieces
 *                     of at most 255 bytes.
 * @retval -ENOENT     The tag holds no NDEF message. Type 2: no magic number,
 *                     read access not granted, or length 0. Type 4: no NDEF
 *                     Tag Application of mapping 2.x, NDEF file read access
 *                     not 00h, or NLEN 0.
 * @retval -EMSGSIZE   The message is longer than @p cap; *len holds its
 *                     length and @p msg is unchanged.
 * @retval -EPROTO     The answer to an exchange breaks the protocol. Type 2:
 *                     the tag refused a READ or answered one with something
 *                     other than 16 bytes, its memory structure breaks
 *                     Type 2 Tag Operation 1.1, or it refused or answered a
 *                     SECTOR SELECT on the last of its tries (a
 *                     NACK to packet 1 says it holds no more than 1024
 *                     bytes although its data go beyond them); release the
 *                     target before the next NDEF call ("Sectors, on a Type
 *                     2 tag" above). Type 4:
 *                     the tag refused a file select or a ReadBinary, an
 *                     answer had the wrong
 *                     length or ended in a partial byte, an answer was
 *                     longer than the layer's buffer for it (a command too
 *                     long for the target cannot occur: that is @c -ENOTSUP
 *                     before anything is sent), or the
 *                     capability container or NLEN breaks Type 4 Tag
 *                     Operation 3.0, or the ISO-DEP session had ended
 *                     ("A failed NDEF call on a Type 4 tag" above).
 * @retval -ETIMEDOUT  The target did not answer in time.
 * @retval -EBADMSG    An answer was damaged on air. Type 2: release the
 *                     target before the next NDEF call ("Sectors, on a Type
 *                     2 tag" above).
 * @retval -EPERM      Called from an interrupt, or from a thread other than the
 *                     pump.
 * @retval -EBUSY      The state does not allow the call: the stack is not
 *                     started, is in FAULT or emulates a card. Nothing was
 *                     done.
 * @retval -ECANCELED  nfcs_stop() was called during the call, or was still
 *                     running when the call was made, and an exchange the
 *                     call still needed was therefore not sent (the stop is
 *                     decided before each exchange, while it runs or after
 *                     it has finished), or the backend ended an exchange
 *                     because of it with @c -ECANCELED. An exchange under way
 *                     when the stop is called returns the backend's own
 *                     result; a backend that reports the target lost gives
 *                     @c -ENOTCONN. On a Type 2
 *                     tag through the digital backend a frame already
 *                     handed to the chip runs to its end: a stop that comes
 *                     during the last exchange leaves its result as it is
 *                     when that frame's answer is good, but when the answer
 *                     is damaged, refused or missing, the retry or the
 *                     activation that would follow is not sent and the call
 *                     returns @c -ECANCELED. On a Type 4 tag whether a stop
 *                     ends the exchange under way is the backend's to say.
 * @retval -EIO        The chip did not behave. The stack is in FAULT
 *                     (stack.h, "After -EIO"); nfcs_last_fault() says why.
 */
int nfcs_rw_read_ndef(struct nfcs_stack *stack, uint8_t *msg, size_t cap, size_t *len);

/**
 * @brief Give the length of the NDEF message on the active target, without reading it.
 *
 * Runs the tag's NDEF detection, as nfcs_rw_read_ndef() does, and stops
 * there: no command for the message itself is sent, and nothing is written
 * to the tag. The length is the one nfcs_rw_read_ndef() would find at the
 * same moment; see "The length of the message, and a part of it" above for
 * the limits per tag type and for what a later call may find. The same two
 * kinds of target as for nfcs_rw_read_ndef() have a tag layer, and the same
 * rules for sectors (Type 2) and for a failed call (Type 4) apply.
 *
 * CHOSEN: a message of length 0 (an empty NDEF Message TLV, or NLEN 0000h)
 * is @c -ENOENT, as for nfcs_rw_read_ndef(), so that a length given by this
 * call is always at least 1 and always the length of a message that call
 * would read.
 *
 * Thread only: the pump thread, never an interrupt. Blocks for the exchanges
 * of the detection, one after another, each made as for nfcs_rw_read_ndef()
 * (CHOSEN: the bounds below are that call's, no new ones):
 * on a Type 2 tag no more than nfcs_rw_read_ndef() makes on the same tag
 * with a buffer that holds the message (at most 69, or 225 when its data go
 * beyond its first 1024 bytes), on a Type 4
 * tag 5, each given 5000 ms; see "How long an NDEF call takes" above.
 *
 * @param stack The stack.
 * @param len   Where to store the message length in bytes; written on 0
 *              only (on a Type 2 tag, see also "Sectors, on a Type 2 tag").
 *
 * @retval 0           *len holds the message length, at least 1.
 * @retval -EINVAL     @p stack or @p len is NULL. Nothing was sent.
 * @retval -ENOTCONN   As for nfcs_rw_read_ndef().
 * @retval -ENOTSUP    The active target's protocol has no tag layer in this
 *                     build, or, as for nfcs_rw_read_ndef(), the Type 2
 *                     mapping major version is not 1 or there are more than 4
 *                     lock or reserved areas, or the ISO-DEP target's
 *                     @c max_xfer is below 260 bytes (nothing is sent) or its
 *                     mapping major version is not 2 (mapping 3.x included).
 *                     Not for a Type 4 message too long for
 *                     nfcs_rw_read_ndef(): its length is given (CHOSEN).
 * @retval -ENOENT     The tag holds no NDEF message, as for
 *                     nfcs_rw_read_ndef(), length 0 included.
 * @retval -EPROTO     As for nfcs_rw_read_ndef(), for the exchanges of the
 *                     detection.
 * @retval -ETIMEDOUT  The target did not answer in time.
 * @retval -EBADMSG    An answer was damaged on air. Type 2: release the
 *                     target before the next NDEF call ("Sectors, on a Type
 *                     2 tag" above).
 * @retval -EPERM      Called from an interrupt, or from a thread other than the
 *                     pump.
 * @retval -EBUSY      The state does not allow the call: the stack is not
 *                     started, is in FAULT or emulates a card. Nothing was
 *                     done.
 * @retval -ECANCELED  As for nfcs_rw_read_ndef().
 * @retval -EIO        The chip did not behave. The stack is in FAULT
 *                     (stack.h, "After -EIO"); nfcs_last_fault() says why.
 */
int nfcs_rw_ndef_len(struct nfcs_stack *stack, size_t *len);

/**
 * @brief Read a byte range of the NDEF message on the active target.
 *
 * Runs the tag's NDEF detection, as nfcs_rw_read_ndef() does, and then reads
 * the message bytes from @p offset on, as many as are left and fit @p cap:
 * MIN(@p cap, n - @p offset) bytes, n being the message length detection
 * found. Each call stands alone: it reads the length again and reads only
 * what it returns (see "The length of the message, and a part of it" above
 * for the limits per tag type and for a tag that changes between calls). The
 * message content is not parsed. The same two kinds of target as for
 * nfcs_rw_read_ndef() have a tag layer, and the same rules for sectors (Type
 * 2) and for a failed call (Type 4) apply. Nothing is written to the tag.
 *
 * How it relates to nfcs_rw_read_ndef(). CHOSEN: with @p offset 0 and @p cap
 * at least n, on the same tag, this call sends the same commands, gives the
 * same bytes and returns the same code, *len then being n. With @p cap below
 * n, nfcs_rw_read_ndef() returns @c -EMSGSIZE and reads nothing of the
 * message, while this call reads the first @p cap bytes. On a Type 4 tag a
 * range of a message too long for nfcs_rw_read_ndef() can still be read
 * when its last ReadBinary starts at or below 7FFFh.
 *
 * Edges; nfcs_ndef_payload_copy() has the same for a payload except the one
 * marked:
 * - @p offset equal to n: 0, *len 0, *msg_len n, @p buf unchanged, no
 *   command for the message is sent.
 * - @p offset past n: @c -EINVAL after the detection, *msg_len n, *len and
 *   @p buf unchanged, no command for the message is sent.
 * - @p offset + @p cap above n: a short read, *len n - @p offset.
 * - @p cap 0: @c -EINVAL, nothing sent (payload copy: allowed;
 *   nfcs_rw_ndef_len() gives the length alone).
 * So a caller that walks a message by offset, adding *len to it, may stop
 * on a read with *len below @p cap, or go on until a read gives *len 0.
 *
 * Thread only: the pump thread, never an interrupt. Blocks for its
 * exchanges, one after another, each made as for nfcs_rw_read_ndef() (CHOSEN:
 * the bounds below are that call's, no new ones): on a Type 2 tag no more
 * than nfcs_rw_read_ndef() makes on the same tag with a buffer that holds the
 * message (at most 69, or 225 when its data go beyond its first 1024 bytes);
 * on a Type 4 tag 5 + ceil(m / MIN(MLe, 255)) with m the bytes read, 2190 at
 * most, each given 5000 ms; see "How long an NDEF call takes" above.
 *
 * @param stack   The stack.
 * @param offset  First message byte to read, 0 for the first.
 * @param buf     Where to store the bytes. Borrowed for the call. Written only
 *                once the range is known to be readable, in order from the
 *                byte at @p offset; an error while the bytes are being read
 *                leaves the bytes read so far in it, any other error leaves it
 *                unchanged.
 * @param cap     Bytes available at @p buf, at least 1.
 * @param len     Where to store the number of bytes read; written on 0 only
 *                (on a Type 2 tag, see also "Sectors, on a Type 2 tag").
 * @param msg_len Where to store n, the message length detection found, or
 *                NULL when the caller does not need it; written on 0 and on
 *                the @c -EINVAL of an @p offset past n only (on a Type 2
 *                tag, see also "Sectors, on a Type 2 tag"). A caller
 *                that reads a message in several ranges compares it across
 *                calls; one that does not need it saves a call of
 *                nfcs_rw_ndef_len() per range.
 *
 * @retval 0           *len bytes from @p offset are at @p buf, and *msg_len,
 *                     when given, holds n; *len is 0 when @p offset is n.
 * @retval -EINVAL     @p stack, @p buf or @p len is NULL, or @p cap is 0;
 *                     nothing was sent. Or, after the detection, @p offset
 *                     is past n; *msg_len, when given, holds n, and no
 *                     command for the message was sent.
 * @retval -ENOTCONN   As for nfcs_rw_read_ndef().
 * @retval -ENOTSUP    As for nfcs_rw_ndef_len(). Type 4: also the range would
 *                     need a ReadBinary offset above 7FFFh: with m =
 *                     MIN(@p cap, n - @p offset) and pr = MIN(MLe, 255), its
 *                     last ReadBinary, at file offset 2 + @p offset +
 *                     (ceil(m / pr) - 1) x pr, would start above it. No
 *                     command for the message was sent.
 * @retval -ENOENT     The tag holds no NDEF message, as for
 *                     nfcs_rw_read_ndef(), length 0 included, whatever
 *                     @p offset.
 * @retval -EPROTO     As for nfcs_rw_read_ndef(), for every exchange of the
 *                     call.
 * @retval -ETIMEDOUT  The target did not answer in time.
 * @retval -EBADMSG    An answer was damaged on air. Type 2: release the
 *                     target before the next NDEF call ("Sectors, on a Type
 *                     2 tag" above).
 * @retval -EPERM      Called from an interrupt, or from a thread other than the
 *                     pump.
 * @retval -EBUSY      The state does not allow the call: the stack is not
 *                     started, is in FAULT or emulates a card. Nothing was
 *                     done.
 * @retval -ECANCELED  As for nfcs_rw_read_ndef().
 * @retval -EIO        The chip did not behave. The stack is in FAULT
 *                     (stack.h, "After -EIO"); nfcs_last_fault() says why.
 */
int nfcs_rw_read_ndef_range(struct nfcs_stack *stack, size_t offset, uint8_t *buf, size_t cap,
			    size_t *len, size_t *msg_len);

/**
 * @brief Write an NDEF message to the active target.
 *
 * Runs the tag's NDEF detection and then replaces its NDEF message, its
 * exchanges made as for nfcs_rw_read_ndef(). The length is set to 0
 * first and to its final value by the last command, so until that command
 * is acknowledged the tag shows no message. On a Type 2 tag the message in
 * the first NDEF Message TLV is replaced, the last command is a WRITE, and
 * the tag shows an empty NDEF Message TLV in between; the byte after the new
 * message becomes a Terminator TLV when the tag has room for one, and the
 * bytes after that keep their old content. On a Type 4 tag NLEN is set to
 * 0000h by an UpdateBinary, the message written, and NLEN set by the last
 * UpdateBinary; there is no Terminator, and the bytes of the NDEF file after
 * the message keep their old content. The message content is not judged.
 * The same two kinds of target as for nfcs_rw_read_ndef() have a tag layer.
 *
 * What a failed call leaves on the tag. Every code below says whether the
 * tag may have been changed. Where it may: if the failure came before the
 * first WRITE or UpdateBinary, nothing was written; otherwise the old
 * message may be gone and the tag shows no message (Type 2: an empty NDEF
 * Message TLV; Type 4: NLEN 0000h), unless the failed exchange was the last
 * WRITE or UpdateBinary and the tag carried it out without its
 * acknowledgement arriving, in which case it holds the new message.
 *
 * Thread only: the pump thread, never an interrupt. Blocks for its
 * exchanges, one after another: on a Type 2 tag at most 339, or 1051 when
 * its data go beyond its first 1024 bytes, each sending its command at most
 * four times, with one activation and at most one selection of a sector
 * between, and waiting at most 100 ms for each answer (at least 21 ms for
 * SECTOR SELECT packet 2, 30 ms at a 100 Hz tick), up to one system tick
 * more each; on a Type 4 tag at most 16390, each given 5000 ms; see
 * "How long an NDEF call takes" above.
 *
 * @param stack The stack.
 * @param msg   The message. Borrowed for the call.
 * @param len   Its length in bytes, at least 1.
 *
 * @retval 0           The tag holds the message.
 * @retval -EINVAL     @p stack or @p msg is NULL, or @p len is 0. The tag is
 *                     unchanged.
 * @retval -ENOTCONN   There was no active target when the call was made (the
 *                     stack polls and has found none, or the target was
 *                     released): the tag is unchanged. Or the backend lost the target during
 *                     the call, also when nfcs_stop() is called during that
 *                     exchange (the backend's code is returned as it is): the
 *                     tag may have been changed.
 * @retval -ENOTSUP    The active target's protocol has no tag layer in this
 *                     build that writes (Type 2 needs CONFIG_NFC_STACK_TAG_T2T
 *                     and CONFIG_NFC_STACK_TAG_T2T_WRITE, Type 4
 *                     CONFIG_NFC_STACK_TAG_T4T and _T4T_WRITE, Type 5
 *                     CONFIG_NFC_STACK_TAG_T5T and _T5T_WRITE; the Type 5
 *                     paragraph above gives what Type 5 refuses). Type 2: its
 *                     mapping major version is not 1, or it describes more
 *                     than 4 lock or reserved areas, or, without
 *                     CONFIG_NFC_STACK_TAG_T2T_DYNAMIC, it has more than the 48
 *                     data bytes of the static memory structure or a Lock or
 *                     Memory Control TLV. Type 5: without
 *                     CONFIG_NFC_STACK_TAG_T5T_EXTENDED, its magic number is
 *                     the one of 2-byte block addresses. Type 4: the ISO-DEP
 *                     target's
 *                     @c max_xfer is below 260 bytes, its mapping major
 *                     version is not 2 (mapping 3.x included), its MLc is 1,
 *                     or the message would need an UpdateBinary offset above
 *                     7FFFh with pieces of at most 255 bytes. The tag is
 *                     unchanged.
 * @retval -ENOENT     Not an NDEF tag. Type 2: no magic number, or read
 *                     access not granted. Type 4: no NDEF Tag Application of
 *                     mapping 2.x, or NDEF file read access not 00h. The tag
 *                     is unchanged.
 * @retval -ENOSPC     The message does not fit the tag. The tag is
 *                     unchanged.
 * @retval -EACCES     Type 2: CC3 is not 00h (read-only, or reserved or
 *                     proprietary write access): the tag is unchanged. Or the
 *                     tag refused a WRITE (through the digital backend, also any 4-bit
 *                     answer other than ACK): if that was the first WRITE the
 *                     tag is unchanged, otherwise the old message is gone and
 *                     the tag shows an empty NDEF Message TLV. Lock bits
 *                     are not read before a write: the write procedure of
 *                     Type 2 Tag Operation 1.1 (RQ_T2T_NDA_022) has no such
 *                     step, and sections 2.1.2 and 2.2.2 define only all
 *                     lock bits 0 and all lock bits 1. On a tag whose CC
 *                     grants write access but some of whose lock bits are
 *                     set, the first WRITE goes to the block that holds the
 *                     length: if that block is locked, it is refused and
 *                     the tag is unchanged; if a later block is locked, the
 *                     length was already set to 00h, and the tag shows an
 *                     empty NDEF Message TLV.
 *                     Type 4: the NDEF file's write access is not 00h
 *                     (read-only, RFU or proprietary): the tag is unchanged.
 *                     Or the tag answered an UpdateBinary with a status
 *                     other than 9000h: if that was the first UpdateBinary
 *                     the tag is assumed unchanged, otherwise the old message
 *                     is gone and the tag is assumed to show NLEN 0000h (the
 *                     specification does not say what a tag does with a
 *                     refused command; the layer assumes it wrote nothing).
 * @retval -EPROTO     Type 2: the tag refused a READ or answered one with
 *                     something other than 16 bytes, answered a WRITE with
 *                     one whole byte, its memory structure breaks Type 2
 *                     Tag Operation 1.1, or it refused or answered a SECTOR
 *                     SELECT (as for nfcs_rw_read_ndef()). The tag may have
 *                     been changed. Release the target before the next NDEF
 *                     call ("Sectors, on a Type 2 tag" above).
 *                     Type 4: during detection, as for nfcs_rw_read_ndef():
 *                     the tag is unchanged. Or an UpdateBinary answer was
 *                     shorter than its status or ended in a partial byte, or
 *                     the backend gave -EPROTO for an UpdateBinary: the tag
 *                     may have been changed. Or the ISO-DEP session had
 *                     ended before the call ("A failed NDEF call on a Type
 *                     4 tag" above): nothing was sent, the tag is
 *                     unchanged.
 * @retval -EMSGSIZE   A WRITE command is longer than the target's
 *                     @c max_xfer, or the answer to a WRITE was longer than
 *                     1 byte or to an UpdateBinary longer than 2 bytes. The
 *                     tag may have been changed. An UpdateBinary too long
 *                     for the target is @c -ENOTSUP before anything is sent.
 * @retval -ETIMEDOUT  The target did not answer in time. The tag may have
 *                     been changed.
 * @retval -EBADMSG    An answer was damaged on air. The tag may have been
 *                     changed. Type 2: release the target before the next
 *                     NDEF call ("Sectors, on a Type 2 tag" above).
 * @retval -EBUSY      The state does not allow the call (rw.h, top of file):
 *                     the stack is not started, is in FAULT or emulates a
 *                     card. Nothing was sent and the tag is unchanged.
 * @retval -EPERM      Called from an interrupt, or from a thread other than the
 *                     pump. Nothing was sent.
 * @retval -ECANCELED  nfcs_stop() was called during the call, or was still
 *                     running when the call was made, and an exchange the
 *                     call still needed was therefore not sent (the stop is
 *                     decided before each exchange, while it runs or after
 *                     it has finished), or the backend ended an exchange
 *                     because of it with @c -ECANCELED. An exchange under way
 *                     when the stop is called returns the backend's own
 *                     result; a backend that reports the target lost gives
 *                     @c -ENOTCONN. The tag may
 *                     have been changed. A stop that comes during
 *                     the last WRITE of a Type 2 tag, through the digital
 *                     backend: if that WRITE had not been handed to the
 *                     chip, it is not sent and the call returns
 *                     -ECANCELED with the tag showing an empty NDEF Message
 *                     TLV; if it had been, it runs to its end, and with its
 *                     ACK the call returns 0 with the write complete; if its
 *                     answer was damaged, refused or missing, the retry or
 *                     the activation that would follow is not sent and the
 *                     call returns -ECANCELED, and the tag either holds the
 *                     new message (it carried out the WRITE but its ACK was
 *                     lost) or shows an empty NDEF Message TLV. A backend
 *                     that can end a frame already sent may also return
 *                     -ECANCELED after the tag carried out the last WRITE or
 *                     UpdateBinary.
 * @retval -EIO        The chip did not behave. The stack is in FAULT
 *                     (stack.h, "After -EIO"); nfcs_last_fault() says why.
 *                     The tag may have been changed.
 */
int nfcs_rw_write_ndef(struct nfcs_stack *stack, const uint8_t *msg, size_t len);

/**
 * @brief Run one vendor primitive on the active target.
 *
 * For a target activated on a controller's vendor interface
 * (@ref NFCS_PROTO_VENDOR): a request that interface defines besides its
 * raw exchange, which the controller carries out itself. The chip's driver
 * header (include/nfc_stack/drivers/) lists the primitives by number, with
 * the bytes each takes at @p in, what it gives back at @p out, and what its
 * refusal is. The stack passes the bytes through; it neither reads nor keeps
 * them.
 *
 * The raw exchange of the same interface is nfcs_rw_exchange(): one command
 * and its answer, wrapped and unwrapped by the chip part as its driver
 * header states; @ref NFCS_XFER_NO_RX is @c -EINVAL there, since the
 * interface answers every request.
 *
 * One request at a time. A vendor interface answers each request before it
 * takes the next. When an exchange or a primitive got no answer within its
 * timeout (@c -ETIMEDOUT reported by the stack, not by the chip), the
 * answer is still owed: every later exchange and primitive on the target
 * returns @c -EPROTO and sends nothing, until the target is released.
 *
 * Checks, in this order: the arguments (@c -EINVAL), an active target
 * (@c -ENOTCONN), a target on a vendor interface of a backend that has one
 * (@c -ENOTSUP), then the primitive and its bytes in the chip part
 * (@c -ENOTSUP for a number it does not know, @c -EINVAL for bytes its
 * header does not allow). Only then is anything sent.
 *
 * Thread only: the pump thread. Blocks for one request and its answer: the
 * backend's bound for a data message, then @p timeout.
 *
 * @param stack   The stack.
 * @param op      Number of the primitive, from the chip's driver header.
 * @param in      Its bytes; may be NULL when @p in_len is 0.
 * @param in_len  Number of bytes at @p in.
 * @param out     Where its answer bytes go; may be NULL when @p out_cap is 0.
 * @param out_cap Bytes available at @p out.
 * @param out_len Out: bytes written at @p out, on success only.
 * @param timeout How long to wait for the answer. K_NO_WAIT and K_FOREVER
 *                are not accepted.
 *
 * @retval 0           The controller carried the primitive out.
 * @retval -EINVAL     @p stack or @p out_len is NULL, @p in is NULL with a
 *                     length, @p out is NULL with a capacity, @p timeout is
 *                     K_NO_WAIT or K_FOREVER, or the chip part does not allow
 *                     the bytes. Nothing was sent.
 * @retval -ENOTCONN   There is no active target, or the backend lost it.
 * @retval -ENOTSUP    The target is not on a vendor interface, the backend
 *                     has no vendor interface, or the chip part does not know
 *                     @p op. Nothing was sent.
 * @retval -EACCES     The controller refused the primitive (its driver header
 *                     says when).
 * @retval -ETIMEDOUT  No answer in time; see "One request at a time".
 * @retval -EBADMSG    The controller reported an answer damaged on air.
 * @retval -EPROTO     The controller reported a protocol error, or an
 *                     earlier request is still unanswered.
 * @retval -EMSGSIZE   The request is too long for one data message, or the
 *                     answer does not fit @p out_cap.
 * @retval -EPERM      Called from an interrupt, or from a thread other than the
 *                     pump.
 * @retval -EBUSY      The state does not allow the call: the stack is not
 *                     started, is in FAULT or emulates a card. Nothing was
 *                     done.
 * @retval -ECANCELED  nfcs_stop() was called.
 * @retval -EIO        The chip did not behave: an answer its driver header
 *                     does not define. The stack is in FAULT (stack.h, "After
 *                     -EIO"); nfcs_last_fault() says why.
 */
int nfcs_rw_vendor(struct nfcs_stack *stack, uint32_t op, const void *in, size_t in_len, void *out,
		   size_t out_cap, size_t *out_len, k_timeout_t timeout);

/**
 * @brief Check whether the active target is still there.
 *
 * Thread only: the pump thread, never an interrupt. Blocks for the backend's
 * presence check, within the bound its header states.
 *
 * @param stack The stack.
 *
 * @retval 0          The target answered.
 * @retval -ENOTCONN  There is no active target, or it is gone.
 * @retval -EAGAIN    The backend cannot tell without disturbing the session.
 * @retval -EINVAL    @p stack is NULL.
 * @retval -EPERM     Called from an interrupt, or from a thread other than the
 *                    pump.
 * @retval -EBUSY     The state does not allow the call: the stack is not
 *                    started, is in FAULT or emulates a card. Nothing was done.
 * @retval -ECANCELED nfcs_stop() was called.
 */
int nfcs_rw_presence(struct nfcs_stack *stack);

/**
 * @brief Activate the active target again, in place.
 *
 * For a target that stopped answering after an error (a refused or
 * unanswered command that sent it back to its idle state, a failed
 * authentication, an ISO-DEP session that failed): the field stays on, no
 * new discovery runs, and only the target with the identifier it was found
 * with is selected. On the digital backend (Activity 2.3 section 9.4,
 * Device Activation): for an ISO-DEP target first an S(DESELECT), whose
 * answer is not needed (Digital 2.3 section 16.2.7); then ALL_REQ, which
 * wakes a card in its idle or sleep state, a SEL_REQ for each cascade level
 * of its NFCID1, and for an ISO-DEP target RATS (Digital 2.3 sections
 * 6.6.2, 6.8, 14.6). On an NCI controller: RF_DEACTIVATE_CMD to Sleep Mode,
 * then RF_DISCOVER_SELECT_CMD with the target's RF Discovery ID, RF
 * Protocol and RF Interface (NCI 2.0 sections 5.2.5, 5.2.4, 7.2), after an
 * SLP_REQ from the host on the Frame RF Interface (section 8.2.3.3).
 *
 * The target handle stays valid and keeps its identifier; its activation
 * data is that of the new activation (a new RATS Response). On a Type 2 tag
 * the tag is taken to be in sector 0 again ("Sectors, on a Type 2 tag"
 * above). An ISO-DEP target whose exchanges returned @c -EPROTO since an
 * earlier failure (struct nfcs_xfer) takes exchanges again. NFC-A only: a
 * target of NFC-B, NFC-F or NFC-V gets @c -ENOTSUP and stays active
 * (NFC-F has no sleep state to wake from, Digital 2.3 section 8; NCI 2.0
 * section 5.2.4 NOTE). Thread only; blocks for the frames above, each with
 * the waits of its activity.
 *
 * @param stack The stack.
 *
 * @retval 0           Active again.
 * @retval -EINVAL     @p stack is NULL.
 * @retval -ENOTCONN   There is no active target; or the card did not come
 *                     back, and the target is released: discovery resumes
 *                     as after nfcs_rw_release() with
 *                     @ref NFCS_RELEASE_DROP.
 * @retval -ENOTSUP    The target is not NFC-A, or the backend cannot
 *                     activate a target again.
 * @retval -EPERM      Called from an interrupt, or from a thread other than the
 *                     pump.
 * @retval -EBUSY      The state does not allow the call: the stack is not
 *                     started, is in FAULT or emulates a card. Nothing was
 *                     done.
 * @retval -ECANCELED  nfcs_stop() was called.
 * @retval -EIO        The chip did not behave. The stack is in FAULT: only
 *                     nfcs_stop() is legal, and it drops the target (stack.h,
 *                     "After -EIO"). nfcs_last_fault() says why.
 */
int nfcs_rw_reactivate(struct nfcs_stack *stack);

/**
 * Bytes of one response of nfcs_rw_t3t_poll(): bytes 2 to 19 of a SENSF_RES
 * (NFC Forum Digital Protocol 2.3 section 8.6.2, Table 45): NFCID2 (8),
 * PAD0 (2), PAD1 (3), MRTICHECK, MRTIUPDATE, PAD2, RD (2). The record of
 * NCI 2.0 Table 93 without its length octet, at its longest.
 */
#define NFCS_T3T_POLL_RES_LEN 18U

/** Offset of RD in a response of nfcs_rw_t3t_poll(). */
#define NFCS_T3T_POLL_RD 16U

/**
 * @brief Poll the NFC-F field for a System Code while a Type 3 target is active.
 *
 * Sends one SENSF_REQ with @p system_code, @p request_code and
 * @p time_slots (Digital 2.3 section 8.6.1, Tables 42 to 44) and collects
 * the SENSF_RES Responses that come back in its time slots (section 8.7.1).
 * On the digital backend the backend sends it at the active technology's
 * bit rate and waits until the last slot has ended; on an NCI controller it
 * is RF_T3T_POLLING_CMD and its RF_T3T_POLLING_NTF (NCI 2.0 section
 * 8.2.2.2, Table 93), the only way a host reaches SENSF_REQ on the Frame RF
 * Interface. A card holding several systems answers for the one named; SC
 * FFFFh asks every card. The active target stays active and is not
 * changed; a card that answers is not activated.
 *
 * Each response is stored as @ref NFCS_T3T_POLL_RES_LEN bytes at
 * @p res, the first at @p res, in the order they came: bytes 2 to 19 of the
 * SENSF_RES. A SENSF_RES without RD (16 bytes, Table 45; always for RC 00h,
 * Req 8.6.2.15) has FFh FFh at @ref NFCS_T3T_POLL_RD, a value no RD of RC
 * 01h (a System Code, Req 8.6.2.17; FFFFh is the wildcard, Req 8.6.1.5) or
 * RC 02h (Table 47: byte 18 RFU 0) holds. A response that is damaged on
 * air, or not a valid SENSF_RES (section 8.6.2, Req 8.6.2.14), is dropped.
 * Responses beyond @p res_cap are dropped.
 *
 * KNOWN LIMIT, digital backend: the radio returns the first answer of a
 * frame only (rf.h, nfcs_rf_transceive()), so at most one response comes
 * back; of two cards in the same earliest slot neither (a collision).
 *
 * Thread only; blocks for TDELAY + (TSN + 1) slots and the frame (digital
 * backend), or for the controller's response and notification (NCI).
 *
 * @param stack        The stack.
 * @param system_code  SC, sent most significant byte first (Req 8.6.2.17
 *                     sends RD the same way).
 * @param request_code RC: 00h, 01h (System Code as RD) or 02h (advanced
 *                     protocol features). Table 43.
 * @param time_slots   The TSN byte: 00h, 01h, 03h, 07h or 0Fh for 1, 2, 4,
 *                     8 or 16 time slots. Table 44.
 * @param res          Room for @p res_cap responses of
 *                     @ref NFCS_T3T_POLL_RES_LEN bytes.
 * @param res_cap      Responses @p res holds, at least 1.
 * @param res_count    Out: responses stored, 0 when none answered.
 *
 * @retval 0           Done; @p res_count says how many answered.
 * @retval -EINVAL     A NULL pointer, @p res_cap 0, an RC or TSN Tables 43
 *                     and 44 do not define.
 * @retval -ENOTCONN   There is no active target.
 * @retval -ENOTSUP    The active target is not an NFC-F Type 3 target, or
 *                     the backend has no Type 3 polling.
 * @retval -EPERM      Called from an interrupt, or from a thread other than the
 *                     pump.
 * @retval -EBUSY      The state does not allow the call: the stack is not
 *                     started, is in FAULT or emulates a card. Nothing was
 *                     done.
 * @retval -ECANCELED  nfcs_stop() was called.
 * @retval -EIO        The chip did not behave. The stack is in FAULT
 *                     (stack.h, "After -EIO"); nfcs_last_fault() says why.
 */
int nfcs_rw_t3t_poll(struct nfcs_stack *stack, uint16_t system_code, uint8_t request_code,
		     uint8_t time_slots, uint8_t *res, size_t res_cap, size_t *res_count);

/**
 * @brief Release the active target.
 *
 * Thread only: the pump thread, never an interrupt. Blocks while the backend
 * deactivates the target, within the bound its header states; discovery then
 * resumes.
 *
 * @param stack The stack.
 * @param mode  What to do with the target.
 *
 * @retval 0           The target is released and discovery has resumed.
 * @retval -EINVAL     An argument is wrong.
 * @retval -ENOTCONN   There is no active target.
 * @retval -EPERM      Called from an interrupt, or from a thread other than the
 *                     pump.
 * @retval -EBUSY      The state does not allow the call: the stack is not
 *                     started, is in FAULT or emulates a card. Nothing was
 *                     done.
 * @retval -ECANCELED  nfcs_stop() was called.
 * @retval -EIO        The chip did not behave. The stack is in FAULT: only
 *                     nfcs_stop() is legal, and it drops the target (stack.h,
 *                     "After -EIO"). nfcs_last_fault() says why.
 */
int nfcs_rw_release(struct nfcs_stack *stack, enum nfcs_release mode);

/** @} */

#ifdef __cplusplus
}
#endif

#endif /* NFC_STACK_RW_H_ */

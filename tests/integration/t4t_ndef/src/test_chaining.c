/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 6.4, 14.6 and 16.2.3
 *          (Tables 56, 59, 60, 75); NFC Forum Type 4 Tag Operation 3.0 (T4TOP, 2014-01-23)
 *          Tables 4, 10, 16, 17, 24 and 25; include/nfc_stack/rw.h and xfer.h
 */

/*
 * Commands and answers longer than one ISO-DEP block: xfer.h has the backend
 * carry one whole command APDU and one whole response APDU, with chaining
 * below the structure. The reader's FSD is 256 bytes (Digital 2.3 Table 56,
 * the RATS it sends, digital_isodep.h), the card's FSC comes from FSCI in its
 * ATS (Table 60); both count PCB and CRC_A (Reqs 14.6.1.4, 14.6.2.9 count
 * the data bytes of a frame, section 6.4 counts CRC_A among them).
 */

#include <string.h>

#include "itest.h"

/* FSCI 8h: FSC 256; FSCI 0h: FSC 16. Digital 2.3 Table 60. */
#define FSCI_256 8U
#define FSCI_16  0U

/* MLe and MLc of 255: one ReadBinary or UpdateBinary moves up to 255 bytes. T4TOP Tables 17, 25. */
#define ML_255 0x00FFU

/* Card log entries (isodep_card.h) since the last clear: I-blocks with chaining, by sender. */
static void chained_blocks(uint32_t *reader, uint32_t *card)
{
	const struct isodep_card *c = &it_card.iso;
	uint32_t n = MIN(c->log_count, ISODEP_CARD_LOG_DEPTH);

	zassert_true(c->log_count <= ISODEP_CARD_LOG_DEPTH, "card log overrun: %u frames",
		     c->log_count);
	*reader = 0;
	*card = 0;
	for (uint32_t back = 0; back < n; back++) {
		const struct isodep_card_log_entry *e = isodep_card_log(c, back);

		zassert_not_null(e);
		if (e->len < 1U || (e->bytes[0] & DOC_PCB_TYPE) != DOC_PCB_I ||
		    (e->bytes[0] & DOC_PCB_CHAIN) == 0U) {
			continue;
		}
		if (e->tx) {
			(*card)++;
		} else {
			(*reader)++;
		}
	}
}

/*
 * FSC 256 and MLe = MLc = 255, a 600-byte message. An UpdateBinary of 255
 * data bytes is 260 bytes (T4TOP Tables 24, 25), more than the 253 INF bytes
 * of one block of FSC 256, so the reader chains it (Digital 2.3 Req
 * 16.2.3.2, each chaining block of length FSC; the card counts any other).
 * A ReadBinary answer of 255 bytes and the SW is 257 bytes, more than one
 * block of FSD 256 holds, so the card chains it and the reader acknowledges
 * each block (Req 16.2.3.1). Both ways the tag sees whole APDUs and the
 * message reads back.
 */
ZTEST(it_chain, test_chaining_both_ways)
{
	struct t4t_cc_spec spec = it_spec_b_size(0x0400U);
	static uint8_t msg[600];
	uint32_t reader_ch;
	uint32_t card_ch;

	spec.mle = ML_255;
	spec.mlc = ML_255;
	it_msg_fill(12, msg, sizeof(msg));
	it_tag_setup(&spec, NULL, 0);
	it_icfg.ats.fsci = FSCI_256;
	it_card_add();

	it_start();
	(void)it_find();
	it_air_begin();
	zassert_ok(nfcs_rw_write_ndef(&it_stack, msg, sizeof(msg)));
	(void)it_check_air();
	(void)it_check_updates(msg, sizeof(msg), spec.mlc);
	it_expect_file(msg, sizeof(msg));
	chained_blocks(&reader_ch, &card_ch);
	zassert_true(reader_ch >= 2U, "%u chaining reader blocks for two 260-byte commands",
		     reader_ch);
	zassert_equal(card_ch, 0, "the card chained a 2-byte answer");
	zassert_true(it_card.iso.stats.longest_rx <= 256U, "a reader frame of %u bytes",
		     it_card.iso.stats.longest_rx);

	it_air_begin();
	it_read_expect(msg, sizeof(msg));
	(void)it_check_air();
	(void)it_check_reads(sizeof(msg), spec.mle);
	chained_blocks(&reader_ch, &card_ch);
	zassert_true(card_ch >= 2U, "%u chaining card blocks for two 257-byte answers", card_ch);
	zassert_equal(reader_ch, 0, "the reader chained a 5-byte command");
	zassert_true(it_card.iso.stats.r_ack >= card_ch, "%u R(ACK) for %u chaining blocks",
		     it_card.iso.stats.r_ack, card_ch);
	it_stop_idle();
}

/*
 * The smallest FSC, 16 bytes (FSCI 0h): 13 INF bytes per block. Every
 * command but the 13-byte application select (T4TOP Table 10) is longer
 * than one block, and the UpdateBinary commands of MLc 52 take five blocks
 * each: the write and the read back still give the tag whole commands.
 */
ZTEST(it_chain, test_chaining_small_fsc)
{
	const struct t4t_cc_spec spec = it_spec_b_size(0x0400U);
	uint8_t msg[120];
	uint32_t reader_ch;
	uint32_t card_ch;

	it_msg_fill(13, msg, sizeof(msg));
	it_tag_setup(&spec, NULL, 0);
	it_icfg.ats.fsci = FSCI_16;
	it_card_add();

	it_start();
	(void)it_find();
	it_air_begin();
	zassert_ok(nfcs_rw_write_ndef(&it_stack, msg, sizeof(msg)));
	(void)it_check_air();
	(void)it_check_updates(msg, sizeof(msg), spec.mlc);
	it_expect_file(msg, sizeof(msg));
	zassert_true(it_card.iso.stats.longest_rx <= 16U, "a reader frame of %u bytes",
		     it_card.iso.stats.longest_rx);
	chained_blocks(&reader_ch, &card_ch);
	zassert_true(reader_ch > 0U, "no chaining reader block");

	it_air_begin();
	it_read_expect(msg, sizeof(msg));
	(void)it_check_air();
	(void)it_check_reads(sizeof(msg), spec.mle);
	it_stop_idle();
}

ZTEST_SUITE(it_chain, NULL, NULL, it_before, it_after, NULL);

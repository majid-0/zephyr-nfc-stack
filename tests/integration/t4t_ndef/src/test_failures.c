/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) section 16.2.6 (Reqs 16.2.6.1 and
 *          16.2.6.5); NFC Forum Type 4 Tag Operation 3.0 (T4TOP, 2014-01-23) sections 5.1.1
 *          and 5.1.2.1, Tables 4 to 6; include/nfc_stack/stack.h
 *          ("ISO-DEP targets") and rw.h ("A failed NDEF call on a Type 4 tag")
 */

/*
 * Failures through the whole stack: the code the application gets, what the
 * tag holds afterwards, and what the stack does with the target next, as
 * rw.h and stack.h state them.
 */

#include <string.h>

#include "itest.h"

/* A byte the messages below never hold at the position checked, for "not written". */
#define UNTOUCHED 0xEEU

/* Card answers (I-blocks, R-blocks, S(WTX)) that get the silence: all that follow. */
#define SILENT_COUNT 1000U

/*
 * The card stops answering in the middle of a read: from its answer to the
 * second message ReadBinary on, silence (a card that left or broke). The
 * reader's R(NAK)s get no answer either, so the read ends with -ETIMEDOUT
 * (Digital 2.3 Req 16.2.6.5; rw.h). rw.h: the buffer holds the bytes read so
 * far, in order from the first, and nothing after them.
 *
 * rw.h "A failed NDEF call on a Type 4 tag" and stack.h "ISO-DEP targets":
 * after -ETIMEDOUT every later NDEF call and exchange on that target fails
 * with -EPROTO and sends nothing, until it has been released and found
 * again. Then a read works and the tag is unchanged.
 */
ZTEST(it_fail, test_silent_mid_read)
{
	const struct t4t_cc_spec spec = it_spec_b_size(0x0400U);
	/* Five detection answers and the first message ReadBinary pass. t4t.h, rw.h exchange count.
	 */
	const struct isodep_card_fault silent = {
		.flags = ISODEP_CARD_F_SILENT,
		.on = ISODEP_CARD_ON_BLOCK,
		.skip = 6,
		.count = SILENT_COUNT,
	};
	const struct isodep_card_fault none = {0};
	static const uint8_t cmd[] = {0x00, 0xB0, 0x00, 0x00, 0x02};
	uint8_t msg[150];
	uint8_t buf[sizeof(msg)];
	uint8_t rx[16];
	struct nfcs_xfer xfer = {
		.tx = cmd,
		.tx_len = sizeof(cmd),
		.rx = rx,
		.rx_cap = sizeof(rx),
		.timeout = K_MSEC(200),
	};
	size_t len = 0;
	size_t k = 0;
	uint32_t card_frames;
	unsigned int tag_xchg;

	it_msg_fill(20, msg, sizeof(msg));
	it_tag_setup(&spec, msg, sizeof(msg));
	it_card_add();

	it_start();
	(void)it_find();
	it_air_begin();
	isodep_card_emul_set_fault(it_emul, &it_card, &silent);
	memset(buf, UNTOUCHED, sizeof(buf));
	zassert_equal(nfcs_rw_read_ndef(&it_stack, buf, sizeof(buf), &len), -ETIMEDOUT);
	while (k < sizeof(msg) && buf[k] == msg[k]) {
		k++;
	}
	zassert_true(k >= 1U && k < sizeof(msg), "%zu bytes read before the silence", k);
	for (size_t i = k; i < sizeof(buf); i++) {
		zassert_equal(buf[i], UNTOUCHED, "byte %zu written out of order", i);
	}

	/* The session is over: -EPROTO, nothing on air, nothing to the card or the tag. */
	st25r3916_emul_air_clear(it_emul);
	card_frames = it_card.iso.log_count;
	tag_xchg = it_tag.exchanges;
	memset(buf, UNTOUCHED, sizeof(buf));
	zassert_equal(nfcs_rw_read_ndef(&it_stack, buf, sizeof(buf), &len), -EPROTO);
	zassert_equal(buf[0], UNTOUCHED, "a refused read wrote the buffer");
	zassert_equal(nfcs_rw_write_ndef(&it_stack, msg, 10), -EPROTO);
	zassert_equal(nfcs_rw_exchange(&it_stack, &xfer), -EPROTO);
	zassert_equal(nfcs_rw_read_ndef(&it_stack, buf, sizeof(buf), &len), -EPROTO);
	zassert_equal(it_air_frames(), 0, "%u frames sent on an ended session", it_air_frames());
	zassert_equal(it_card.iso.log_count, card_frames, "the card received a frame");
	zassert_equal(it_tag.exchanges, tag_xchg, "the tag received a command");
	it_expect_unchanged();

	/* The card answers again; release, find it again, and it reads. */
	isodep_card_emul_set_fault(it_emul, &it_card, &none);
	zassert_ok(nfcs_rw_release(&it_stack, NFCS_RELEASE_DROP));
	(void)it_find();
	it_air_begin();
	it_read_expect(msg, sizeof(msg));
	(void)it_check_air();
	(void)it_check_reads(sizeof(msg), spec.mle);
	it_expect_unchanged();
	it_stop_idle();
}

/*
 * Read and write on a tag whose CC is wrong, expecting @p ret from both with
 * the tag unchanged and no UpdateBinary sent. An error the tag layer raises
 * itself leaves the ISO-DEP session usable (rw.h), so the write after the
 * read runs its own detection and reaches the tag.
 */
static void expect_bad_cc(const struct t4t_cc_spec *spec, int ret)
{
	uint8_t old[10];
	uint8_t msg[10];
	uint8_t buf[32];
	size_t len = 0;
	unsigned int after_read;

	it_msg_fill(21, old, sizeof(old));
	it_msg_fill(22, msg, sizeof(msg));
	it_tag_setup(spec, old, sizeof(old));
	it_card_add();

	it_start();
	(void)it_find();
	it_air_begin();
	zassert_equal(nfcs_rw_read_ndef(&it_stack, buf, sizeof(buf), &len), ret);
	after_read = it_tag.exchanges;
	zassert_true(after_read > 0U, "the read sent nothing");
	zassert_equal(nfcs_rw_write_ndef(&it_stack, msg, sizeof(msg)), ret);
	zassert_true(it_tag.exchanges > after_read, "the write after the read sent nothing");
	(void)it_check_air();
	zassert_equal(it_tag.updates, 0, "%u UpdateBinary commands", it_tag.updates);
	it_expect_unchanged();
	it_stop_idle();
}

/* CCLEN 000Eh, below the 000Fh T4TOP Table 4 allows: rw.h -EPROTO (the CC breaks T4TOP). */
ZTEST(it_fail, test_cc_cclen_short)
{
	struct t4t_cc_spec spec = t4t_spec_b;

	spec.cclen = 0x000EU;
	expect_bad_cc(&spec, -EPROTO);
}

/* MLe 000Eh, below the 000Fh of T4TOP Table 4: rw.h -EPROTO. */
ZTEST(it_fail, test_cc_mle_short)
{
	struct t4t_cc_spec spec = t4t_spec_b;

	spec.mle = 0x000EU;
	expect_bad_cc(&spec, -EPROTO);
}

/* NDEF File Control TLV with T 05h, not 04h (T4TOP Table 6, section 5.1.2.1): rw.h -EPROTO. */
ZTEST(it_fail, test_cc_tlv_type)
{
	struct t4t_cc_spec spec = t4t_spec_b;

	spec.t = 0x05U;
	expect_bad_cc(&spec, -EPROTO);
}

/*
 * Mapping version 3.0 (30h, T4TOP 3.0 section 5.1.1): the stack reads and
 * writes mapping 2.x only (rw.h), and Table 5 case 3 has such a reader
 * reject the tag. rw.h: -ENOTSUP for read and write.
 */
ZTEST(it_fail, test_cc_major_3)
{
	struct t4t_cc_spec spec = t4t_spec_b;

	spec.version = 0x30U;
	expect_bad_cc(&spec, -ENOTSUP);
}

ZTEST_SUITE(it_fail, NULL, NULL, it_before, it_after, NULL);

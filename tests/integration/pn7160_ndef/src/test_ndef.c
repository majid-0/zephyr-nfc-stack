/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Type 2 Tag Operation 1.1 (T2TOP, 2011-05-31) Table 3 (READ);
 *          NFC Forum Type 4 Tag Operation 3.0 (T4TOP, 2014-01-23) Table 10; NFC Forum NCI 2.0
 *          Table 74, section 8.2.1.1; NXP UM11495 Rev 1.8 section 7.4; NFC Forum Type 5 Tag 1.0
 *          Table 15;
 *          include/nfc_stack/stack.h and rw.h (the contract under test)
 */

/* The public calls through the core and the tag layers to the emulated PN7160. */

#include <string.h>

#include "itest.h"

/* NDEF Tag Application Select. T4TOP Table 10. */
static const uint8_t select_app[] = {0x00, 0xA4, 0x04, 0x00, 0x07, 0xD2, 0x76,
				     0x00, 0x00, 0x85, 0x01, 0x01, 0x00};

/* stack.h struct nfcs_target and rw.h nfcs_rw_read_ndef(): a Type 2 tag's message. */
ZTEST(pn7160_ndef, test_t2t_read)
{
	uint8_t msg[40];
	const struct nfcs_target *t;

	it_msg_fill(1, msg, sizeof(msg));
	it_t2t_add(64U, msg, sizeof(msg));
	it_start();
	t = it_find();
	zassert_equal(t->tech, NFCS_TECH_A);
	zassert_equal(t->protocol, NFCS_PROTO_T2T);
	zassert_equal(t->id_len, sizeof(it_id_t2t));
	zassert_mem_equal(t->id, it_id_t2t, sizeof(it_id_t2t));
	it_read_expect(msg, sizeof(msg));
	zassert_ok(nfcs_rw_release(&it_stack, NFCS_RELEASE_DROP));
	zassert_ok(nfcs_stop(&it_stack));
}

/* rw.h nfcs_rw_write_ndef(): the tag holds the new message; read back, also after release. */
ZTEST(pn7160_ndef, test_t2t_write_read_back)
{
	uint8_t old[10];
	uint8_t msg[100];

	it_msg_fill(2, old, sizeof(old));
	it_msg_fill(3, msg, sizeof(msg));
	it_t2t_add(128U, old, sizeof(old));
	it_start();
	(void)it_find();
	zassert_ok(nfcs_rw_write_ndef(&it_stack, msg, sizeof(msg)));
	it_read_expect(msg, sizeof(msg));
	zassert_ok(nfcs_rw_release(&it_stack, NFCS_RELEASE_DROP));
	(void)it_find();
	it_read_expect(msg, sizeof(msg));
	/* The model holds it: TLV 03h, length, the message. */
	zassert_equal(it_t2t.mem[16], 0x03U);
	zassert_equal(it_t2t.mem[17], sizeof(msg));
	zassert_mem_equal(&it_t2t.mem[18], msg, sizeof(msg));
}

/* rw.h: a Type 4 tag through the ISO-DEP RF Interface. */
ZTEST(pn7160_ndef, test_t4t_read)
{
	uint8_t msg[300];
	const struct nfcs_target *t;

	it_msg_fill(4, msg, sizeof(msg));
	it_t4t_add(0x0400U, msg, sizeof(msg));
	it_start();
	t = it_find();
	zassert_equal(t->protocol, NFCS_PROTO_ISO_DEP);
	zassert_mem_equal(t->id, it_id_t4t, sizeof(it_id_t4t));
	zassert_true(t->max_xfer >= 260U);
	it_read_expect(msg, sizeof(msg));
}

ZTEST(pn7160_ndef, test_t4t_write_read_back)
{
	uint8_t old[20];
	uint8_t msg[600];

	it_msg_fill(5, old, sizeof(old));
	it_msg_fill(6, msg, sizeof(msg));
	it_t4t_add(0x0400U, old, sizeof(old));
	it_start();
	(void)it_find();
	it_read_expect(old, sizeof(old));
	zassert_ok(nfcs_rw_write_ndef(&it_stack, msg, sizeof(msg)));
	it_read_expect(msg, sizeof(msg));
	zassert_equal(t4t_tag_nlen(&it_t4t), sizeof(msg));
}

/*
 * rw.h: a Type 5 tag through the Frame RF Interface of the emulated PN7160, found
 * with NFC-V (NCI 2.0 Table 74; UM11495 section 7.4): its UID is the identifier,
 * its message is read, and every request the tag saw had the High Data Rate flag
 * set and the Single Subcarrier flag clear (NCI 2.0 section 8.2.1.1).
 */
ZTEST(pn7160_ndef, test_t5t_read)
{
	uint8_t msg[40];
	const struct nfcs_target *t;

	it_msg_fill(7, msg, sizeof(msg));
	it_t5t_add(msg, sizeof(msg));
	it_start_techs(NFCS_TECH_BIT(NFCS_TECH_V));
	t = it_find();
	zassert_equal(t->tech, NFCS_TECH_V);
	zassert_equal(t->protocol, NFCS_PROTO_T5T);
	zassert_equal(t->id_len, sizeof(it_id_t5t));
	zassert_mem_equal(t->id, it_id_t5t, sizeof(it_id_t5t));
	it_read_expect(msg, sizeof(msg));
	zassert_true(it_t5t.exchanges > 0U);
	for (unsigned int i = 0U; (i < it_t5t.exchanges) && (i < T5T_TAG_LOG_MAX); i++) {
		zassert_equal(it_t5t.log[i].tx[0] & (T5T_TAG_RQ_SUBCARRIER | T5T_TAG_RQ_HIGH_RATE),
			      T5T_TAG_RQ_HIGH_RATE, "request %u: flags 0x%02x", i,
			      it_t5t.log[i].tx[0]);
	}
	zassert_ok(nfcs_rw_release(&it_stack, NFCS_RELEASE_DROP));
	zassert_ok(nfcs_stop(&it_stack));
}

/* nfcs_rw_exchange() and nfcs_rw_presence() on each kind of target. */
ZTEST(pn7160_ndef, test_exchange_and_presence)
{
	uint8_t msg[12];
	uint8_t rx[64];
	static const uint8_t read0[] = {0x30, 0x00};
	struct nfcs_xfer x = {
		.tx = read0,
		.tx_len = sizeof(read0),
		.rx = rx,
		.rx_cap = sizeof(rx),
		.timeout = K_MSEC(100),
	};
	const struct nfcs_target *t;

	it_msg_fill(7, msg, sizeof(msg));
	it_t2t_add(48U, msg, sizeof(msg));
	it_start();
	t = it_find();
	zassert_equal(t->protocol, NFCS_PROTO_T2T);
	zassert_ok(nfcs_rw_exchange(&it_stack, &x));
	zassert_equal(x.rx_len, 16U);
	zassert_mem_equal(rx, it_t2t.mem, 16U);
	zassert_equal(nfcs_rw_presence(&it_stack), -EAGAIN);
	zassert_ok(nfcs_stop(&it_stack));

	nfcs_nci_emul_rf_remove(it_nci(), 0);
	it_t4t_add(0x0100U, msg, sizeof(msg));
	it_start();
	t = it_find();
	zassert_equal(t->protocol, NFCS_PROTO_ISO_DEP);
	x.tx = select_app;
	x.tx_len = sizeof(select_app);
	zassert_ok(nfcs_rw_exchange(&it_stack, &x));
	zassert_equal(x.rx_len, 2U);
	zassert_equal(rx[0], 0x90U);
	zassert_equal(rx[1], 0x00U);
	zassert_ok(nfcs_rw_presence(&it_stack));
	nfcs_nci_emul_rf_remove(it_nci(), 1);
	zassert_equal(nfcs_rw_presence(&it_stack), -ENOTCONN);
	zassert_ok(nfcs_rw_release(&it_stack, NFCS_RELEASE_SLEEP));
}

/*
 * Two tags at once: each found once, each its own message; released with
 * SLEEP, neither is reported again while it stays (stack.h).
 */
ZTEST(pn7160_ndef, test_two_tags)
{
	uint8_t m2[30];
	uint8_t m4[200];
	bool seen2 = false;
	bool seen4 = false;
	struct nfcs_event evt;

	it_msg_fill(8, m2, sizeof(m2));
	it_msg_fill(9, m4, sizeof(m4));
	it_t2t_add(64U, m2, sizeof(m2));
	it_t4t_add(0x0400U, m4, sizeof(m4));
	it_start();
	for (int round = 0; round < 2; round++) {
		const struct nfcs_target *t = it_find();

		if (t->protocol == NFCS_PROTO_T2T) {
			zassert_false(seen2, "Type 2 tag reported twice");
			seen2 = true;
			it_read_expect(m2, sizeof(m2));
		} else {
			zassert_false(seen4, "Type 4 tag reported twice");
			seen4 = true;
			it_read_expect(m4, sizeof(m4));
		}
		zassert_ok(nfcs_rw_release(&it_stack, NFCS_RELEASE_SLEEP));
	}
	zassert_true(seen2 && seen4);
	zassert_equal(nfcs_process(&it_stack, &evt, K_MSEC(300)), -EAGAIN);
	zassert_equal(it_t2t.writes + it_t4t.updates, 0U);
}

/*
 * stack.h, NFCS_DISCOVERY_SELECT_MANUAL, on the NCI backend: both tags are listed,
 * the application chooses the Type 4 tag, reads its message, writes a new one and
 * releases it with SLEEP; the next poll lists the Type 2 tag alone (one candidate
 * is listed too), which is chosen and read. Nothing is activated before the choice.
 */
ZTEST(pn7160_ndef, test_manual_choose_second_then_first)
{
	const struct nfcs_discovery_cfg cfg = {.poll_techs = NFCS_TECH_BIT(NFCS_TECH_A),
					       .flags = NFCS_DISCOVERY_SELECT_MANUAL};
	struct nfcs_candidate cands[2] = {0};
	const struct nfcs_target *t = NULL;
	struct nfcs_event evt = {0};
	uint8_t m2[30];
	uint8_t m4[200];
	uint8_t fresh[60];
	size_t count = 0;
	size_t second = 0;

	it_msg_fill(10, m2, sizeof(m2));
	it_msg_fill(11, m4, sizeof(m4));
	it_msg_fill(12, fresh, sizeof(fresh));
	it_t2t_add(64U, m2, sizeof(m2));
	it_t4t_add(0x0400U, m4, sizeof(m4));

	zassert_ok(nfcs_start(&it_stack, &cfg));
	zassert_ok(nfcs_process(&it_stack, &evt, IT_FIND_TIMEOUT));
	zassert_equal(evt.type, NFCS_EVT_TARGETS_FOUND);
	zassert_equal(evt.count, 2);
	zassert_ok(nfcs_targets(&it_stack, cands, ARRAY_SIZE(cands), &count));
	zassert_equal(count, 2);
	for (size_t i = 0; i < count; i++) {
		if (cands[i].id_len == sizeof(it_id_t4t)) {
			second = i;
			zassert_equal(cands[i].protocols, BIT(NFCS_PROTO_ISO_DEP));
		} else {
			zassert_equal(cands[i].protocols, BIT(NFCS_PROTO_T2T));
		}
	}
	zassert_mem_equal(cands[second].id, it_id_t4t, sizeof(it_id_t4t), "Type 4 tag not listed");

	zassert_ok(
		nfcs_select(&it_stack, (uint8_t)second, NFCS_PROTO_ISO_DEP, IT_FIND_TIMEOUT, &t));
	zassert_mem_equal(t->id, it_id_t4t, sizeof(it_id_t4t));
	it_read_expect(m4, sizeof(m4));
	zassert_ok(nfcs_rw_write_ndef(&it_stack, fresh, sizeof(fresh)));
	it_read_expect(fresh, sizeof(fresh));
	zassert_equal(it_t2t.writes, 0U, "the Type 2 tag was written");
	zassert_ok(nfcs_rw_release(&it_stack, NFCS_RELEASE_SLEEP));

	zassert_ok(nfcs_process(&it_stack, &evt, IT_FIND_TIMEOUT));
	zassert_equal(evt.type, NFCS_EVT_TARGETS_FOUND);
	zassert_equal(evt.count, 1, "the released tag is not listed again");
	zassert_ok(nfcs_targets(&it_stack, cands, ARRAY_SIZE(cands), &count));
	zassert_equal(count, 1);
	zassert_mem_equal(cands[0].id, it_id_t2t, sizeof(it_id_t2t));
	zassert_ok(nfcs_select(&it_stack, 0, NFCS_PROTO_T2T, IT_FIND_TIMEOUT, &t));
	zassert_mem_equal(t->id, it_id_t2t, sizeof(it_id_t2t));
	it_read_expect(m2, sizeof(m2));
	zassert_ok(nfcs_stop(&it_stack));
}

ZTEST_SUITE(pn7160_ndef, NULL, NULL, it_before, it_after, NULL);

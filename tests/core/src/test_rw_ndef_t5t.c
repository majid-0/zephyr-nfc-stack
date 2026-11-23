/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Type 5 Tag 1.0 (2018) sections 4.1, 4.3, Tables 3 and 10;
 *          NFC Forum Digital Protocol 2.3 (2021-08-03) sections 9.5.2 (Figure 34) and 9.6.2;
 *          include/nfc_stack/rw.h, include/nfc_stack/stack.h (the codes of the calls)
 */

/*
 * nfcs_rw_read_ndef() and nfcs_rw_write_ndef() on an NFC-V target: the
 * fake backend serves the exchanges from the Type 5 tag model. Built with
 * and without CONFIG_NFC_STACK_TAG_T5T.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include "t5t_tag.h"
#include "test_common.h"

/* The UID as INVENTORY_RES carries it: least significant byte first, E0h last (Figure 34). */
static const uint8_t uid[8] = {0x31, 0x32, 0x33, 0x34, 0x35, 0x36, 0x04, 0xE0};

/* Room for the longest Type 5 command (t5t.h, NFCS_T5T_CMD_MAX = 44). */
#define V_MAX_XFER 64U

static struct t5t_tag t5;
static uint8_t buf[64];

static void start_v(enum nfcs_tech tech, uint8_t id_len, uint16_t max_xfer)
{
	static struct nfcs_backend_event evt[1];
	struct nfcs_event event;

	evt[0] = test_evt_activated[0];
	evt[0].target.tech = tech;
	evt[0].target.protocol = NFCS_PROTO_T5T;
	evt[0].target.max_xfer = max_xfer;
	memcpy(evt[0].target.id, uid, sizeof(uid));
	evt[0].target.id_len = id_len;
	test_fake->events = evt;
	test_fake->event_count = 1U;
	test_fake->exchange_fn = t5t_tag_exchange;
	test_fake->exchange_ctx = &t5;
	zassert_equal(nfcs_start(&test_stack, &test_poll_a), 0);
	zassert_equal(nfcs_process(&test_stack, &event, K_MSEC(10)), 0);
	zassert_equal(event.type, NFCS_EVT_TARGET_FOUND);
}

/*
 * 64 blocks of 4 bytes, a 4-byte CC E1h 40h 10h 00h (version 1.0, access
 * always; MLEN 10h: 128 bytes, Table 3), then the NDEF Message TLV of a
 * 5-byte message (a length of at least 4, Req 41) and the Terminator FEh
 * (Table 10).
 */
static void load_tag(void)
{
	static const uint8_t tlvs[] = {0x03, 0x05, 0xD1, 0x01, 0x01, 0x54, 0x00, 0xFE};

	t5t_tag_init(&t5, 64U, 4U, uid);
	t5t_tag_cc4(&t5, 0xE1, 0x40, 0x10, 0x00);
	t5t_tag_put(&t5, 4U, tlvs, sizeof(tlvs));
}

#ifdef CONFIG_NFC_STACK_TAG_T5T

ZTEST(rw_ndef_t5t, test_read_and_write_back)
{
	static const uint8_t msg[] = {0xD1, 0x01, 0x02, 0x54, 0x02, 0x65};
	size_t len = 0U;

	load_tag();
	start_v(NFCS_TECH_V, 8U, V_MAX_XFER);
	int ret = nfcs_rw_read_ndef(&test_stack, buf, sizeof(buf), &len);

	zassert_ok(ret, "read %d after %u exchanges, %u bad", ret, t5.exchanges, t5.uid_mismatch);
	zassert_equal(len, 5U);
	zassert_mem_equal(buf, ((uint8_t[]){0xD1, 0x01, 0x01, 0x54, 0x00}), 5);
	/* Every command carried the target's identifier unchanged as its UID. */
	zassert_true(t5.exchanges > 0U);
	zassert_equal(t5.uid_mismatch, 0U);

	zassert_ok(nfcs_rw_write_ndef(&test_stack, msg, sizeof(msg)));
	zassert_ok(nfcs_rw_read_ndef(&test_stack, buf, sizeof(buf), &len));
	zassert_equal(len, sizeof(msg));
	zassert_mem_equal(buf, msg, sizeof(msg));
	zassert_equal(t5.uid_mismatch, 0U);
}

/* Refused before anything is sent (rw.h, Type 5 paragraph; stack.h, -ENOTSUP). */
ZTEST(rw_ndef_t5t, test_unfit_targets_refused)
{
	static const struct {
		enum nfcs_tech tech;
		uint8_t id_len;
		uint16_t max_xfer;
	} rows[] = {
		{NFCS_TECH_V, 7U, V_MAX_XFER},
		{NFCS_TECH_V, 0U, V_MAX_XFER},
		{NFCS_TECH_V, 8U, 43U},
		{NFCS_TECH_A, 8U, V_MAX_XFER},
	};
	size_t len = 0U;

	for (size_t i = 0; i < ARRAY_SIZE(rows); i++) {
		load_tag();
		(void)nfcs_stop(&test_stack);
		fake_backend_reset(test_fake);
		start_v(rows[i].tech, rows[i].id_len, rows[i].max_xfer);
		zassert_equal(nfcs_rw_read_ndef(&test_stack, buf, sizeof(buf), &len), -ENOTSUP,
			      "row %u", i);
		zassert_equal(nfcs_rw_write_ndef(&test_stack, buf, 4U), -ENOTSUP, "row %u", i);
		zassert_equal(t5.exchanges, 0U, "row %u", i);
	}
}

/* No length or range call for Type 5 (rw.h). */
ZTEST(rw_ndef_t5t, test_length_and_range_not_supported)
{
	size_t len = 0U;
	size_t got = 0U;

	load_tag();
	start_v(NFCS_TECH_V, 8U, V_MAX_XFER);
	zassert_equal(nfcs_rw_ndef_len(&test_stack, &len), -ENOTSUP);
	zassert_equal(nfcs_rw_read_ndef_range(&test_stack, 0U, buf, sizeof(buf), &got, &len),
		      -ENOTSUP);
	zassert_equal(t5.exchanges, 0U);
}

#else

ZTEST(rw_ndef_t5t, test_without_the_layer)
{
	size_t len = 0U;

	load_tag();
	start_v(NFCS_TECH_V, 8U, V_MAX_XFER);
	zassert_equal(nfcs_rw_read_ndef(&test_stack, buf, sizeof(buf), &len), -ENOTSUP);
	zassert_equal(nfcs_rw_write_ndef(&test_stack, buf, 4U), -ENOTSUP);
	zassert_equal(t5.exchanges, 0U);
}

#endif

ZTEST_SUITE(rw_ndef_t5t, NULL, NULL, test_before, NULL, NULL);

/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 16.2.6 and 16.2.7 (Table 77)
 */

/*
 * An ISO-DEP card through the public API on the digital backend, as
 * test_stack.c does for Type 2: nfcs_start(), nfcs_process(),
 * nfcs_rw_exchange(), nfcs_rw_release(), nfcs_stop().
 */

#include <string.h>

#include <zephyr/kernel.h>

#include <nfc_stack/rw.h>
#include <nfc_stack/stack.h>

#include "isodep_fixture.h"

/* A stack on the backend of node "nfc" (stack.h, NFCS_STACK_DEFINE()). */
NFCS_STACK_DEFINE(iso_stack, &test_be);

static const struct nfcs_discovery_cfg cfg = {.poll_techs = NFCS_TECH_BIT(NFCS_TECH_A)};

static void stack_after(void *f)
{
	(void)nfcs_stop(&iso_stack);
	iso_after(f);
}

ZTEST_SUITE(digital_isodep_stack, NULL, NULL, iso_before, stack_after, NULL);

/* Found, a command exchanged (chained both ways), released with SLEEP, stopped. */
DTEST(digital_isodep_stack, test_stack_isodep_card)
{
	static const uint8_t id[] = {0x04, 0x81, 0x82, 0x83, 0x84, 0x85, 0x86};
	static uint8_t cmd[300];
	static uint8_t rx[400];
	struct nfcs_event event;
	struct nfcs_xfer xfer = {
		.tx = cmd,
		.tx_len = sizeof(cmd),
		.rx = rx,
		.rx_cap = sizeof(rx),
		.timeout = K_SECONDS(2),
	};
	uint32_t mark;

	for (size_t i = 0; i < sizeof(cmd); i++) {
		cmd[i] = (uint8_t)(i * 5U + 1U);
	}
	iso_card_add(0, id, sizeof(id), DOC_SEL_RES_T4A);
	iso_cfg[0].ats.fsci = 5;
	iso_apps[0].len = 350;
	zassert_ok(nfcs_start(&iso_stack, &cfg));
	zassert_ok(nfcs_process(&iso_stack, &event, TEST_EVENT_TIMEOUT));
	zassert_equal(event.type, NFCS_EVT_TARGET_FOUND);
	zassert_equal(event.target->tech, NFCS_TECH_A);
	zassert_equal(event.target->protocol, NFCS_PROTO_ISO_DEP);
	zassert_equal(event.target->max_xfer, 512);
	zassert_equal(event.target->id_len, sizeof(id));
	zassert_mem_equal(event.target->id, id, sizeof(id));
	zassert_ok(nfcs_rw_exchange(&iso_stack, &xfer));
	zassert_equal(xfer.rx_len, 350);
	for (size_t i = 0; i < 350; i++) {
		zassert_equal(rx[i], iso_pattern(0, i));
	}
	zassert_equal(iso_apps[0].cmd_len, sizeof(cmd));
	zassert_mem_equal(iso_apps[0].cmd, cmd, sizeof(cmd));

	/* Arguments: longer than max_xfer, and no byte at all, refused before the backend. */
	mark = test_air_count();
	{
		static uint8_t big[513];
		struct nfcs_xfer x = {.tx = big,
				      .tx_len = sizeof(big),
				      .rx = rx,
				      .rx_cap = 4,
				      .timeout = K_MSEC(50)};

		zassert_equal(nfcs_rw_exchange(&iso_stack, &x), -EMSGSIZE);
		x.tx_len = 0;
		zassert_equal(nfcs_rw_exchange(&iso_stack, &x), -EINVAL);
		/* The other refusals of nfcs_xfer_check(): no answer buffer, a flag, K_NO_WAIT. */
		x.tx_len = 1;
		x.rx = NULL;
		zassert_equal(nfcs_rw_exchange(&iso_stack, &x), -EINVAL);
		x.rx = rx;
		x.flags = BIT(7);
		zassert_equal(nfcs_rw_exchange(&iso_stack, &x), -EINVAL);
		x.flags = 0;
		x.timeout = K_NO_WAIT;
		zassert_equal(nfcs_rw_exchange(&iso_stack, &x), -EINVAL);
		x.timeout = K_MSEC(50);
		x.flags = NFCS_XFER_NO_RX;
		zassert_equal(nfcs_rw_exchange(&iso_stack, &x), -EINVAL, "NO_RX, digital_isodep.h");
	}
	zassert_equal(iso_air_frames(mark), 0, "a frame for a refused exchange");
	/* Refused before any frame went out: the session goes on (digital_isodep.h, Session). */
	xfer.tx_len = 1;
	zassert_ok(nfcs_rw_exchange(&iso_stack, &xfer), "the session ended on a refusal");
	zassert_equal(xfer.rx_len, 350);

	zassert_equal(nfcs_rw_presence(&iso_stack), -EAGAIN);
	zassert_ok(nfcs_rw_release(&iso_stack, NFCS_RELEASE_SLEEP));
	zassert_equal(iso_stats(0)->deselects, 1, "S(DESELECT) on release");
	zassert_equal(nfcs_process(&iso_stack, &event, K_MSEC(2 * TEST_PERIOD_MS)), -EAGAIN);
	zassert_ok(nfcs_stop(&iso_stack));
	test_expect_idle_power();
}

/*
 * Through the public API, a failed exchange ends the session
 * (digital_isodep.h, Session; digital_backend.h, exchange()): the card's
 * answer lost four times gives -ETIMEDOUT (Req 16.2.6.5; three R(NAK)s), the next
 * nfcs_rw_exchange() is -EPROTO with nothing on air, and nfcs_rw_release()
 * with SLEEP still sends S(DESELECT) once.
 */
DTEST(digital_isodep_stack, test_stack_failed_exchange_ends_session)
{
	static const uint8_t id[] = {0x95, 0x96, 0x97, 0x98};
	const struct isodep_card_fault lost = {
		.on = ISODEP_CARD_ON_BLOCK, .flags = ISODEP_CARD_F_SILENT, .count = 4};
	uint8_t cmd[1] = {0x42};
	uint8_t rx[8];
	struct nfcs_event event;
	struct nfcs_xfer xfer = {
		.tx = cmd, .tx_len = 1, .rx = rx, .rx_cap = sizeof(rx), .timeout = K_SECONDS(1)};
	uint32_t mark;

	iso_card_add(0, id, sizeof(id), DOC_SEL_RES_T4A);
	iso_cfg[0].check_bn = true;
	zassert_ok(nfcs_start(&iso_stack, &cfg));
	zassert_ok(nfcs_process(&iso_stack, &event, TEST_EVENT_TIMEOUT));
	zassert_equal(event.type, NFCS_EVT_TARGET_FOUND);
	iso_fault(0, &lost);
	zassert_equal(nfcs_rw_exchange(&iso_stack, &xfer), -ETIMEDOUT);
	mark = test_air_count();
	cmd[0] = 0x43;
	zassert_equal(nfcs_rw_exchange(&iso_stack, &xfer), -EPROTO);
	zassert_equal(nfcs_rw_exchange(&iso_stack, &xfer), -EPROTO);
	zassert_equal(iso_air_frames(mark), 0, "a frame on an ended session");
	zassert_ok(nfcs_rw_release(&iso_stack, NFCS_RELEASE_SLEEP));
	zassert_equal(iso_deselects_on_air(mark), 1, "S(DESELECT) once");
	zassert_equal(iso_air_frames(mark), 1);
	zassert_equal(iso_stats(0)->deselects, 1);
	zassert_ok(nfcs_stop(&iso_stack));
	test_expect_idle_power();
}

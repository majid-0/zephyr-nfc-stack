/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 6.3, 6.6 to 6.9 (Tables 7, 8,
 *          10, 12, 18, 20, 21); NFC Forum Type 2 Tag Operation 1.1 (2011-05-31) Table 3 (READ)
 */

/*
 * The digital backend over the fake radio provider, in a build with no chip
 * layer: the host provider runs over any radio of <nfc_stack/rf.h>. The far
 * end is one Type 2 tag with a single-size NFCID1, played answer by answer
 * through the fake's queue; the frames the backend sends are read back from
 * the fake's record.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include <nfc_stack/rf.h>
#include <nfc_stack/rw.h>
#include <nfc_stack/stack.h>

#include "digital_backend.h"
#include "digital_nfca.h"
#include "rf_fake.h"
#include "rf_provider.h"

BUILD_ASSERT(!IS_ENABLED(CONFIG_NFC_STACK_ST25R3916), "the point is a build with no chip layer");
BUILD_ASSERT(!IS_ENABLED(CONFIG_NFC_STACK_NFCT), "the point is a build with no chip layer");

/* A radio that polls NFC-A at the RF tier and nothing else: the fake's own choice. */
static const struct nfcs_rf_caps caps = {
	.tiers = {[NFCS_RF_ROLE_POLL] = {[NFCS_TECH_A] = NFCS_TIER_RF}},
	.features = BIT(NFCS_RF_FEAT_DIRECT_CLAIM) | BIT(NFCS_RF_FEAT_COLLISION_POS),
	.max_frame = {[NFCS_TECH_A] = FAKE_RF_FRAME_MAX},
	.transport_ms = 5U,
	.fwt_fc_max = 1U << 28,
	.bitrates = {[NFCS_RF_ROLE_POLL] = {[NFCS_TECH_A] = BIT(NFCS_BITRATE_106)}},
};

static struct fake_rf fake;
FAKE_RF_DEFINE(radio, &fake, &caps, &fake_rf_api_all);

NFCS_DIGITAL_DEFINE(be, &radio);
NFCS_STACK_DEFINE(stack, &be);

/* The tag: NFCID1 12 34 56 78, SENS_RES 04 00 (single size, Table 10), SEL_RES 00h (Type 2). */
static const uint8_t uid[4] = {0x12, 0x34, 0x56, 0x78};
#define BCC        (0x12 ^ 0x34 ^ 0x56 ^ 0x78)
#define SEL_RES_T2 0x00U

static const struct nfcs_discovery_cfg cfg_a = {.poll_techs = NFCS_TECH_BIT(NFCS_TECH_A)};

static void ok(const uint8_t *data, size_t len)
{
	struct fake_rf_answer a = {.kind = FAKE_RF_ANS_OK, .bits = 8U * len};

	memcpy(a.data, data, len);
	fake_rf_push_answer(&fake, &a);
}

static void none(void)
{
	fake_rf_push_answer(&fake, &(struct fake_rf_answer){.kind = FAKE_RF_ANS_NONE});
}

static void sens_res(void)
{
	ok((const uint8_t[]){0x04, 0x00}, 2);
}

static void sel_res(void)
{
	ok((const uint8_t[]){SEL_RES_T2}, 1);
}

/*
 * One poll that finds the tag and activates it (digital_backend.h, the
 * poll): SENS_REQ and SLP_REQ of detection, ALL_REQ, SDD_REQ, SEL_REQ, then
 * SLP_REQ and a SENS_REQ no one answers, then ALL_REQ and SEL_REQ of the
 * activation.
 */
static void script_one_tag(void)
{
	sens_res();
	none();
	sens_res();
	ok((const uint8_t[]){0x12, 0x34, 0x56, 0x78, BCC}, 5);
	sel_res();
	none();
	none();
	sens_res();
	sel_res();
}

static void expect_sent(size_t i, uint32_t flags, size_t bits, const uint8_t *tx)
{
	const struct fake_rf_sent *s = fake_rf_sent_frame(&fake, i);

	zassert_not_null(s, "frame %u not recorded", (unsigned int)i);
	zassert_false(s->listen);
	zassert_equal(s->flags, flags, "frame %u: flags 0x%x", (unsigned int)i, s->flags);
	zassert_equal(s->tx_bits, bits, "frame %u: %u bits", (unsigned int)i,
		      (unsigned int)s->tx_bits);
	zassert_mem_equal(s->tx, tx, DIV_ROUND_UP(bits, 8U), "frame %u", (unsigned int)i);
	zassert_equal(s->role, NFCS_RF_ROLE_POLL);
	zassert_equal(s->tech, NFCS_TECH_A);
	zassert_equal(s->tx_rate, NFCS_BITRATE_106);
}

static void before(void *f)
{
	ARG_UNUSED(f);
	(void)nfcs_stop(&stack);
	(void)be.api->stop(&be);
	(void)nfcs_rf_release(&radio);
	fake_rf_reset_all(&fake);
}

ZTEST_SUITE(digital_fake, NULL, NULL, before, NULL, NULL);

/* The frames of a poll go out through rf.h, as the commands of Digital 2.3 section 6. */
ZTEST(digital_fake, test_poll_activates_over_the_fake)
{
	static const uint8_t sens_req = 0x26;
	static const uint8_t all_req = 0x52;
	static const uint8_t sdd_req[] = {0x93, 0x20};
	static const uint8_t sel_req[] = {0x93, 0x70, 0x12, 0x34, 0x56, 0x78, BCC};
	static const uint8_t slp_req[] = {0x50, 0x00};
	struct nfcs_backend_event evt = {0};

	script_one_tag();
	zassert_ok(be.api->discovery_start(&be, &cfg_a));
	zassert_ok(be.api->wait_event(&be, &evt, K_SECONDS(2)));
	zassert_equal(evt.type, NFCS_BE_EVT_ACTIVATED);
	zassert_equal(evt.target.tech, NFCS_TECH_A);
	zassert_equal(evt.target.protocol, NFCS_PROTO_T2T);
	zassert_equal(evt.target.id_len, 4);
	zassert_mem_equal(evt.target.id, uid, 4);
	zassert_equal(evt.nfca.sel_res, SEL_RES_T2);

	expect_sent(0, NFCS_RF_SHORT_FRAME, 7, &sens_req);
	expect_sent(1, NFCS_RF_TX_CRC, 16, slp_req);
	expect_sent(2, NFCS_RF_SHORT_FRAME, 7, &all_req);
	expect_sent(3, NFCS_RF_SDD_FRAME, 16, sdd_req);
	expect_sent(4, NFCS_RF_TX_CRC | NFCS_RF_RX_CRC, 56, sel_req);
	expect_sent(5, NFCS_RF_TX_CRC, 16, slp_req);
	expect_sent(6, NFCS_RF_SHORT_FRAME, 7, &sens_req);
	expect_sent(7, NFCS_RF_SHORT_FRAME, 7, &all_req);
	expect_sent(8, NFCS_RF_TX_CRC | NFCS_RF_RX_CRC, 56, sel_req);
	zassert_equal(fake.sent_total, 9);
	/* FDT_A,LISTEN,MIN of the last bit plus the margin (digital_nfca.h). */
	zassert_true(fake_rf_sent_frame(&fake, 3)->fwt_fc >= 1172U + 256U);

	zassert_ok(be.api->stop(&be));
	zassert_false(fake.claimed, "stop gives the radio back");
	zassert_false(fake.field_on);
	zassert_equal(fake.wrong_thread, 0);
	zassert_equal(fake.aborted_at_entry, 0);
	zassert_equal(fake.dispatch_breaks, 0);
}

/* Between polls the radio is released; from start to stop direct claims are kept out. */
ZTEST(digital_fake, test_attach_keeps_direct_claims_out)
{
	struct nfcs_backend_event evt;

	zassert_ok(be.api->discovery_start(&be, &cfg_a));
	zassert_equal(nfcs_rf_claim(&radio), -EBUSY, "the stack is started on the radio");
	/* Nothing answers: the poll finds nothing and gives the radio back. */
	zassert_equal(be.api->wait_event(&be, &evt, K_MSEC(50)), -EAGAIN);
	zassert_false(fake.claimed, "released between polls");
	zassert_false(fake.field_on);
	zassert_equal(nfcs_rf_claim(&radio), -EBUSY, "still kept out between polls");
	zassert_ok(be.api->stop(&be));
	zassert_ok(nfcs_rf_claim(&radio));
	zassert_equal(be.api->discovery_start(&be, &cfg_a), -EBUSY, "the radio is claimed");
	zassert_ok(nfcs_rf_release(&radio));
}

/* A radio that cannot poll NFC-A at the RF tier is refused at the start. */
static const struct nfcs_rf_caps listen_caps = {
	.tiers = {[NFCS_RF_ROLE_LISTEN] = {[NFCS_TECH_A] = NFCS_TIER_RF}},
	.features = BIT(NFCS_RF_FEAT_DIRECT_CLAIM) | BIT(NFCS_RF_FEAT_LISTEN_AUTO_SDD),
	.max_frame = {[NFCS_TECH_A] = FAKE_RF_FRAME_MAX},
	.nfcid1_max = 4U,
	.transport_ms = 5U,
	.bitrates = {[NFCS_RF_ROLE_LISTEN] = {[NFCS_TECH_A] = BIT(NFCS_BITRATE_106)}},
};
static struct fake_rf fake_listen;
FAKE_RF_DEFINE(radio_listen, &fake_listen, &listen_caps, &fake_rf_api_all);
NFCS_DIGITAL_DEFINE(be_listen, &radio_listen);

ZTEST(digital_fake, test_listen_only_radio_is_enotsup)
{
	zassert_equal(be_listen.api->discovery_start(&be_listen, &cfg_a), -ENOTSUP);
	zassert_equal(fake_listen.calls_total, 0);
}

/* The whole stack: discovery, the target found, a Type 2 READ through rw.h, stop. */
ZTEST(digital_fake, test_stack_reads_a_tag_over_the_fake)
{
	static const uint8_t read[] = {0x30, 0x04};
	uint8_t page[16 + 2];
	uint16_t crc;
	uint8_t rx[16];
	struct nfcs_event evt = {0};
	struct nfcs_xfer x = {
		.tx = read,
		.tx_len = sizeof(read),
		.rx = rx,
		.rx_cap = sizeof(rx),
		.timeout = K_MSEC(100),
	};

	for (size_t i = 0; i < 16U; i++) {
		page[i] = (uint8_t)(0xA0 + i);
	}
	/* A Type 2 answer comes with its CRC_A, which the backend checks (digital_t2t.h). */
	crc = nfcs_dig_nfca_crc_a(page, 16);
	page[16] = (uint8_t)(crc & 0xFFU);
	page[17] = (uint8_t)(crc >> 8);
	script_one_tag();
	ok(page, sizeof(page));
	zassert_ok(nfcs_start(&stack, &cfg_a));
	zassert_ok(nfcs_process(&stack, &evt, K_SECONDS(2)));
	zassert_equal(evt.type, NFCS_EVT_TARGET_FOUND);
	zassert_mem_equal(evt.target->id, uid, 4);
	zassert_ok(nfcs_rw_exchange(&stack, &x));
	zassert_equal(x.rx_len, 16);
	zassert_mem_equal(rx, page, 16);
	/* The READ went out with CRC_A added by the radio. */
	zassert_equal(fake_rf_sent_frame(&fake, 9)->flags, NFCS_RF_TX_CRC);
	zassert_ok(nfcs_stop(&stack));
	zassert_false(fake.claimed);
	zassert_ok(nfcs_rf_claim(&radio), "stopped: the radio is free again");
	zassert_ok(nfcs_rf_release(&radio));
}

/*
 * A radio fault and a clean-up that fails after it: fault() hands on the
 * first cause, the one that showed the -EIO, not the failed release that
 * followed (errors.h: the layer that first saw it). Findings item 21: the
 * later note replaced the first.
 */
ZTEST(digital_fake, test_fault_keeps_the_first_cause)
{
	struct nfcs_backend_event evt;
	struct nfcs_fault f = {0};

	zassert_ok(be.api->discovery_start(&be, &cfg_a));
	fake_rf_fail_next(&fake, FAKE_RF_OP_SET_MODE, -EFAULT);
	fake_rf_fail_next(&fake, FAKE_RF_OP_RELEASE, -ETIMEDOUT);
	zassert_equal(be.api->wait_event(&be, &evt, K_MSEC(50)), -EIO);
	zassert_ok(be.api->fault(&be, &f));
	zassert_equal(f.layer, NFCS_FAULT_RADIO);
	zassert_equal(f.cause, -EFAULT, "cause %d", f.cause);
	(void)be.api->stop(&be);
}

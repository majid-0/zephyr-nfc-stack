/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none
 */

/*
 * The whole stack on the digital backend, as README.md shows it:
 * NFCS_STACK_DT_DEFINE(), nfcs_start(), nfcs_process(), nfcs_rw_exchange(),
 * nfcs_rw_release(), nfcs_stop().
 */

#include <string.h>

#include <zephyr/kernel.h>

#include <nfc_stack/rw.h>
#include <nfc_stack/stack.h>

#include "common.h"
#include "st25r3916_reg.h"

/* The public way to get a stack (stack.h, "Getting a stack"). */
NFCS_STACK_DT_DEFINE(stack, DT_NODELABEL(nfc));

static const struct nfcs_discovery_cfg cfg = {.poll_techs = NFCS_TECH_BIT(NFCS_TECH_A)};

static void stack_after(void *f)
{
	(void)nfcs_stop(&stack);
	test_after(f);
}

ZTEST_SUITE(digital_stack, NULL, NULL, test_before, stack_after, NULL);

static int read_block(uint8_t block, uint8_t *rx)
{
	const uint8_t cmd[] = {NFCS_DIG_T2T_READ, block};
	struct nfcs_xfer xfer = {
		.tx = cmd,
		.tx_len = sizeof(cmd),
		.rx = rx,
		.rx_cap = 16,
		.timeout = K_MSEC(100),
	};
	int ret = nfcs_rw_exchange(&stack, &xfer);

	if (ret == 0) {
		zassert_equal(xfer.rx_len, 16);
	}

	return ret;
}

/* One tag: found, read, released with SLEEP, not found again while it stays; stop. */
ZTEST(digital_stack, test_stack_one_tag)
{
	static const uint8_t id[] = {0x04, 0xA1, 0xB2, 0xC3, 0xD4, 0xE5, 0xF6};
	struct nfcs_event event;
	uint8_t rx[16];

	test_card_add(0, id, 7, NFCA_CARD_SEL_RES_T2T);
	zassert_ok(nfcs_start(&stack, &cfg));
	zassert_ok(nfcs_process(&stack, &event, TEST_EVENT_TIMEOUT));
	zassert_equal(event.type, NFCS_EVT_TARGET_FOUND);
	zassert_equal(event.target->tech, NFCS_TECH_A);
	zassert_equal(event.target->protocol, NFCS_PROTO_T2T);
	zassert_equal(event.target->id_len, 7);
	zassert_mem_equal(event.target->id, id, 7);
	zassert_ok(read_block(3, rx));
	zassert_mem_equal(rx, &test_memory[0][12], 16);
	zassert_equal(nfcs_rw_presence(&stack), -EAGAIN);
	zassert_ok(nfcs_rw_release(&stack, NFCS_RELEASE_SLEEP));
	zassert_equal(nfcs_process(&stack, &event, K_MSEC(2 * TEST_PERIOD_MS)), -EAGAIN);
	zassert_ok(nfcs_stop(&stack));
	test_expect_idle_power();
	test_check_violations();
}

/* Two tags: the stack takes the first candidate, and the exchange reaches that tag. */
ZTEST(digital_stack, test_stack_two_tags)
{
	static const uint8_t a[] = {0x11, 0x22, 0x33, 0x45};
	static const uint8_t b[] = {0x11, 0x22, 0x33, 0x44};
	struct nfcs_event event;
	uint8_t rx[16];

	test_card_add(0, b, 4, NFCA_CARD_SEL_RES_T2T);
	test_card_add(1, a, 4, NFCA_CARD_SEL_RES_T2T);
	zassert_ok(nfcs_start(&stack, &cfg));
	zassert_ok(nfcs_process(&stack, &event, TEST_EVENT_TIMEOUT));
	/* a has 1 where b has 0: found first, index 0 (activity_nfca.h). */
	zassert_mem_equal(event.target->id, a, 4);
	zassert_ok(read_block(0, rx));
	zassert_mem_equal(rx, test_memory[1], 16);
	zassert_ok(nfcs_rw_release(&stack, NFCS_RELEASE_DROP));
	zassert_ok(nfcs_process(&stack, &event, TEST_EVENT_TIMEOUT));
	zassert_mem_equal(event.target->id, a, 4, "DROP: found again");
	zassert_ok(nfcs_stop(&stack));
	test_expect_idle_power();
	test_check_violations();
}

static const struct nfcs_discovery_cfg cfg_manual = {
	.poll_techs = NFCS_TECH_BIT(NFCS_TECH_A),
	.flags = NFCS_DISCOVERY_SELECT_MANUAL,
};

/* The index of the card whose NFCID1 is @p id (4 bytes) among the first @p n. */
static size_t card_of(const uint8_t *id, size_t n)
{
	for (size_t i = 0; i < n; i++) {
		if (memcmp(test_cfgs[i].nfcid1, id, 4) == 0) {
			return i;
		}
	}
	zassert_unreachable("no card with id %02x%02x%02x%02x", id[0], id[1], id[2], id[3]);

	return 0;
}

/*
 * Manual discovery, three tags: TARGETS_FOUND with 3, nfcs_targets() lists them
 * (stack.h), the third is chosen with its protocol and read, released with SLEEP;
 * the next poll lists the other two.
 */
ZTEST(digital_stack, test_stack_manual_three_tags)
{
	struct nfcs_candidate cands[3] = {0};
	const struct nfcs_target *target = NULL;
	struct nfcs_event event;
	uint8_t chosen_id[4];
	size_t count = 0U;
	uint8_t rx[16];
	size_t card;

	test_card_add(0, (const uint8_t[]){0x11, 0x22, 0x33, 0x44}, 4, NFCA_CARD_SEL_RES_T2T);
	test_card_add(1, (const uint8_t[]){0x11, 0x22, 0x33, 0x45}, 4, NFCA_CARD_SEL_RES_T2T);
	test_card_add(2, (const uint8_t[]){0x11, 0x22, 0x33, 0x47}, 4, NFCA_CARD_SEL_RES_T2T);
	zassert_ok(nfcs_start(&stack, &cfg_manual));
	zassert_ok(nfcs_process(&stack, &event, TEST_EVENT_TIMEOUT));
	zassert_equal(event.type, NFCS_EVT_TARGETS_FOUND);
	zassert_equal(event.count, 3);
	zassert_ok(nfcs_targets(&stack, cands, ARRAY_SIZE(cands), &count));
	zassert_equal(count, 3);
	for (size_t i = 0; i < count; i++) {
		zassert_equal(cands[i].tech, NFCS_TECH_A);
		zassert_equal(cands[i].id_len, 4);
		zassert_equal(cands[i].protocols, BIT(NFCS_PROTO_T2T));
		zassert_equal(cands[i].nfca.sel_res, NFCA_CARD_SEL_RES_T2T);
		(void)card_of(cands[i].id, ARRAY_SIZE(cands));
	}

	memcpy(chosen_id, cands[2].id, sizeof(chosen_id));
	card = card_of(chosen_id, ARRAY_SIZE(cands));
	zassert_ok(nfcs_select(&stack, 2, NFCS_PROTO_T2T, TEST_EVENT_TIMEOUT, &target));
	zassert_mem_equal(target->id, chosen_id, sizeof(chosen_id));
	zassert_ok(read_block(0, rx));
	zassert_mem_equal(rx, test_memory[card], 16);
	zassert_ok(nfcs_rw_release(&stack, NFCS_RELEASE_SLEEP));

	zassert_ok(nfcs_process(&stack, &event, TEST_EVENT_TIMEOUT));
	zassert_equal(event.type, NFCS_EVT_TARGETS_FOUND);
	zassert_equal(event.count, 2, "the released tag is not listed");
	zassert_ok(nfcs_targets(&stack, cands, ARRAY_SIZE(cands), &count));
	zassert_equal(count, 2);
	for (size_t i = 0; i < count; i++) {
		zassert_not_equal(memcmp(cands[i].id, chosen_id, sizeof(chosen_id)), 0,
				  "candidate %u is the released tag", i);
	}
	zassert_ok(nfcs_stop(&stack));
	test_expect_idle_power();
	test_check_violations();
}

/* Manual discovery, one tag: TARGETS_FOUND with 1, not TARGET_FOUND; selecting it activates it. */
ZTEST(digital_stack, test_stack_manual_one_tag)
{
	static const uint8_t id[] = {0x12, 0x34, 0x56, 0x78};
	const struct nfcs_target *target = NULL;
	struct nfcs_event event;
	uint8_t rx[16];

	test_card_add(0, id, 4, NFCA_CARD_SEL_RES_T2T);
	zassert_ok(nfcs_start(&stack, &cfg_manual));
	zassert_ok(nfcs_process(&stack, &event, TEST_EVENT_TIMEOUT));
	zassert_equal(event.type, NFCS_EVT_TARGETS_FOUND);
	zassert_equal(event.count, 1);
	zassert_ok(nfcs_select(&stack, 0, NFCS_PROTO_T2T, TEST_EVENT_TIMEOUT, &target));
	zassert_mem_equal(target->id, id, sizeof(id));
	zassert_ok(read_block(0, rx));
	zassert_mem_equal(rx, test_memory[0], 16);
	zassert_ok(nfcs_stop(&stack));
	test_check_violations();
}

/*
 * The public path end to end, and stack.h's promise that bytes of id after
 * id_len are 0: a triple-size tag, then a single-size one, through the
 * stack's own target.
 */
ZTEST(digital_stack, test_stack_dt_target_id_tail_zero)
{
	static const uint8_t id10[] = {0x05, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x99, 0xAA};
	static const uint8_t id4[] = {0x12, 0x34, 0x56, 0x78};
	struct nfcs_event event;
	uint8_t rx[16];

	test_card_add(0, id10, 10, NFCA_CARD_SEL_RES_T2T);
	zassert_ok(nfcs_start(&stack, &cfg));
	zassert_ok(nfcs_process(&stack, &event, TEST_EVENT_TIMEOUT));
	zassert_equal(event.target->id_len, 10);
	zassert_mem_equal(event.target->id, id10, 10);
	zassert_ok(read_block(0, rx));
	zassert_mem_equal(rx, test_memory[0], 16);
	zassert_ok(nfcs_rw_release(&stack, NFCS_RELEASE_DROP));
	test_card_present(0, false);
	test_card_add(1, id4, 4, NFCA_CARD_SEL_RES_T2T);
	zassert_ok(nfcs_process(&stack, &event, TEST_EVENT_TIMEOUT));
	zassert_equal(event.target->id_len, 4);
	zassert_mem_equal(event.target->id, id4, 4);
	for (size_t i = 4; i < NFCS_TARGET_ID_MAX; i++) {
		zassert_equal(event.target->id[i], 0, "id[%u] = %02x", i, event.target->id[i]);
	}
	zassert_ok(nfcs_stop(&stack));
	test_check_violations();
}

static K_THREAD_STACK_DEFINE(stopper_stack, 2048);
static struct k_thread stopper;
static int stopper_ret;

static void stopper_fn(void *a, void *b, void *c)
{
	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);
	k_sleep(K_MSEC(TEST_PERIOD_MS + TEST_PERIOD_MS / 2));
	stopper_ret = nfcs_stop(&stack);
}

/* nfcs_stop() from another thread ends nfcs_process(K_FOREVER) with -ECANCELED. */
ZTEST(digital_stack, test_stack_stop_from_thread)
{
	struct nfcs_event event;

	stopper_ret = -1;
	zassert_ok(nfcs_start(&stack, &cfg));
	k_thread_create(&stopper, stopper_stack, K_THREAD_STACK_SIZEOF(stopper_stack), stopper_fn,
			NULL, NULL, NULL, CONFIG_ZTEST_THREAD_PRIORITY - 1, 0, K_NO_WAIT);
	zassert_equal(nfcs_process(&stack, &event, K_FOREVER), -ECANCELED);
	zassert_ok(k_thread_join(&stopper, K_SECONDS(5)));
	zassert_ok(stopper_ret);
	test_expect_idle_power();
	test_check_violations();
}

/*
 * After -EIO, per call (stack.h): nfcs_process(), nfcs_rw_exchange() and
 * nfcs_rw_release() leave the stack in FAULT, where only nfcs_stop() is
 * legal and nfcs_start() then works; nfcs_stop() stops all the same and
 * nfcs_start() may follow. Each followed by what the header says to call.
 */
ZTEST(digital_stack, test_stack_after_eio)
{
	static const uint8_t id[] = {0x12, 0x34, 0x56, 0x78};
	struct nfcs_event event;
	uint8_t rx[16];

	test_card_add(0, id, 4, NFCA_CARD_SEL_RES_T2T);
	zassert_ok(nfcs_start(&stack, &cfg));

	/* nfcs_process(): the field-on fails. */
	st25r3916_emul_fail_write(test_emul, ST25R3916_REG_OPERATION_CONTROL, ST25R3916_BIT_TX_EN,
				  ST25R3916_BIT_TX_EN, 0, 1);
	zassert_equal(nfcs_process(&stack, &event, TEST_EVENT_TIMEOUT), -EIO);
	zassert_equal(nfcs_start(&stack, &cfg), -EALREADY, "not started after -EIO");
	zassert_equal(nfcs_rw_presence(&stack), -EBUSY, "refused in FAULT");
	zassert_ok(nfcs_stop(&stack));
	zassert_ok(nfcs_start(&stack, &cfg));
	zassert_ok(nfcs_process(&stack, &event, TEST_EVENT_TIMEOUT));

	/* nfcs_rw_exchange(): the chip fails on the frame. */
	st25r3916_emul_fail_cmd(test_emul, ST25R3916_CMD_TRANSMIT_WITH_CRC, 0, 1);
	zassert_equal(read_block(0, rx), -EIO);
	zassert_equal(nfcs_rw_presence(&stack), -EBUSY, "refused in FAULT");
	zassert_equal(nfcs_process(&stack, &event, K_NO_WAIT), -EBUSY);
	zassert_ok(nfcs_stop(&stack));
	zassert_ok(nfcs_start(&stack, &cfg));
	zassert_ok(nfcs_process(&stack, &event, TEST_EVENT_TIMEOUT));

	/* nfcs_rw_release(): the field-off fails. */
	st25r3916_emul_fail_write(test_emul, ST25R3916_REG_OPERATION_CONTROL,
				  ST25R3916_BIT_EN | ST25R3916_BIT_TX_EN, ST25R3916_BIT_EN, 0, 1);
	zassert_equal(nfcs_rw_release(&stack, NFCS_RELEASE_DROP), -EIO);
	zassert_equal(nfcs_rw_presence(&stack), -EBUSY, "refused in FAULT");
	zassert_ok(nfcs_stop(&stack));
	zassert_ok(nfcs_start(&stack, &cfg));
	zassert_ok(nfcs_process(&stack, &event, TEST_EVENT_TIMEOUT));

	/* nfcs_stop(): the field-off fails; stopped all the same, start may follow. */
	st25r3916_emul_fail_write(test_emul, ST25R3916_REG_OPERATION_CONTROL,
				  ST25R3916_BIT_EN | ST25R3916_BIT_TX_EN, ST25R3916_BIT_EN, 0, 1);
	zassert_equal(nfcs_stop(&stack), -EIO);
	zassert_equal(nfcs_process(&stack, &event, K_NO_WAIT), -EBUSY, "not stopped");
	zassert_ok(nfcs_start(&stack, &cfg));
	zassert_ok(nfcs_process(&stack, &event, TEST_EVENT_TIMEOUT));
	zassert_ok(nfcs_stop(&stack));
	test_expect_idle_power();
	test_check_violations();
}

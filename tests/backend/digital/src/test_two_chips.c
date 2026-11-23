/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none
 */

/*
 * Two backend instances side by side: the one of node "nfc" (st,st25r3916b)
 * and the one of node "nfc2" (st,st25r3916). digital_backend.h, "Instances":
 * one backend, with its own config, data and wake semaphore, for every
 * enabled node of either compatible. Each emulated chip has its own antenna:
 * a card attached to one emulator is not in the other's field.
 */

#include <string.h>

#include <zephyr/kernel.h>

#include "common.h"

ZTEST_SUITE(digital_two_chips, NULL, NULL, test_before, test_after, NULL);

static const uint8_t id_a[] = {0x12, 0x34, 0x56, 0x78};
static const uint8_t id_b[] = {0x04, 0xA1, 0xB2, 0xC3, 0xD4, 0xE5, 0xF6};

static struct nfca_card cards2[2];
static struct nfca_card_config cfgs2[2];
static uint8_t memory2[2][64];

#define BE2_API (test_be2.api)

/* A card in the second chip's field. */
static void card2_add(size_t i, const uint8_t *id, uint8_t len)
{
	memset(&cfgs2[i], 0, sizeof(cfgs2[i]));
	memcpy(cfgs2[i].nfcid1, id, len);
	cfgs2[i].nfcid1_len = len;
	cfgs2[i].sens_res[0] = len == 4 ? TEST_SENS_RES_4 : TEST_SENS_RES_7;
	cfgs2[i].sel_res = NFCA_CARD_SEL_RES_T2T;
	cfgs2[i].memory = memory2[i];
	cfgs2[i].memory_size = sizeof(memory2[i]);
	for (size_t b = 0; b < sizeof(memory2[i]); b++) {
		memory2[i][b] = (uint8_t)(0xA0 + b + i);
	}
	nfca_card_init(&cards2[i], &cfgs2[i]);
	zassert_ok(nfca_card_emul_attach(test_emul2, &cards2[i]));
}

static void start2(void)
{
	const struct nfcs_discovery_cfg cfg = {.poll_techs = NFCS_TECH_BIT(NFCS_TECH_A)};

	zassert_ok(BE2_API->discovery_start(&test_be2, &cfg));
}

static struct nfcs_backend_event wait2(k_timeout_t timeout, int expect)
{
	struct nfcs_backend_event evt = {0};
	int ret = BE2_API->wait_event(&test_be2, &evt, timeout);

	zassert_equal(ret, expect, "second instance: wait_event() returned %d", ret);

	return evt;
}

static int read2(uint8_t block, uint8_t *out)
{
	const uint8_t cmd[] = {NFCS_DIG_T2T_READ, block};
	struct nfcs_xfer xfer = {
		.tx = cmd, .tx_len = 2, .rx = out, .rx_cap = 16, .timeout = K_MSEC(100)};

	return BE2_API->exchange(&test_be2, &xfer);
}

/* Two instances, two configs, two data objects, two semaphores, two chips. */
ZTEST(digital_two_chips, test_instances_apart)
{
	const struct nfcs_digital_config *c1 = test_be.config;
	const struct nfcs_digital_config *c2 = test_be2.config;

	zassert_not_equal(test_be.data, test_be2.data, "one data object for two instances");
	zassert_not_equal(c1, c2);
	zassert_not_equal(c1->wake, c2->wake, "one wake semaphore for two instances");
	zassert_equal(c1->chip, test_chip);
	zassert_equal(c2->chip, test_chip2);
	zassert_true(device_is_ready(test_chip2));
	zassert_equal(test_be2.api, test_be.api);
}

/*
 * Discovery on both: each instance finds the card on its own antenna and
 * reports only that one; each READ reaches its own card's memory.
 */
ZTEST(digital_two_chips, test_each_its_own_card)
{
	struct nfcs_backend_event evt;
	uint8_t rx[16];

	test_card_add(0, id_a, 4, NFCA_CARD_SEL_RES_T2T);
	card2_add(0, id_b, 7);
	test_start();
	start2();
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	test_expect_activated(&evt, id_a, 4);
	evt = wait2(TEST_EVENT_TIMEOUT, 0);
	test_expect_activated(&evt, id_b, 7);
	zassert_ok(test_read(1, rx, K_MSEC(100)));
	zassert_mem_equal(rx, &test_memory[0][4], 16);
	zassert_ok(read2(1, rx));
	zassert_mem_equal(rx, &memory2[0][4], 16);
	zassert_true(st25r3916_emul_air_count(test_emul2) > 0, "nothing on the second antenna");
	test_stop();
	zassert_ok(BE2_API->stop(&test_be2));
	test_check_violations();
}

/*
 * One active while the other is stopped and started: the first stays ACTIVE
 * with its field on and its target answering.
 */
ZTEST(digital_two_chips, test_one_active_other_restarted)
{
	struct nfcs_backend_event evt;
	uint8_t rx[16];

	test_card_add(0, id_a, 4, NFCA_CARD_SEL_RES_T2T);
	card2_add(0, id_b, 7);
	test_start();
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	test_expect_activated(&evt, id_a, 4);
	for (int k = 0; k < 2; k++) {
		start2();
		evt = wait2(TEST_EVENT_TIMEOUT, 0);
		test_expect_activated(&evt, id_b, 7);
		zassert_ok(BE2_API->stop(&test_be2));
		zassert_false(st25r3916_emul_field_is_on(test_emul2));
		zassert_equal(BE_API->presence(&test_be), -EAGAIN, "the first left ACTIVE");
		zassert_true(st25r3916_emul_field_is_on(test_emul), "the first field went off");
		zassert_ok(test_read(0, rx, K_MSEC(100)));
		zassert_mem_equal(rx, test_memory[0], 16);
	}
	test_stop();
	test_check_violations();
}

/*
 * The sleep lists are apart: the same NFCID1 on both antennas, released with
 * SLEEP on the first; the first does not report it again, the second does.
 */
ZTEST(digital_two_chips, test_sleep_lists_apart)
{
	struct nfcs_backend_event evt;

	test_card_add(0, id_a, 4, NFCA_CARD_SEL_RES_T2T);
	card2_add(0, id_a, 4);
	test_start();
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	test_expect_activated(&evt, id_a, 4);
	zassert_ok(BE_API->deactivate(&test_be, NFCS_RELEASE_SLEEP));
	start2();
	evt = wait2(TEST_EVENT_TIMEOUT, 0);
	test_expect_activated(&evt, id_a, 4);
	zassert_equal(((struct nfcs_digital_data *)test_be2.data)->slept_count, 0);
	zassert_ok(BE2_API->deactivate(&test_be2, NFCS_RELEASE_DROP));
	test_wait(K_MSEC(2 * TEST_PERIOD_MS + TEST_PERIOD_MS / 2), -EAGAIN);
	evt = wait2(TEST_EVENT_TIMEOUT, 0);
	test_expect_activated(&evt, id_a, 4);
	test_stop();
	zassert_ok(BE2_API->stop(&test_be2));
	test_check_violations();
}

static K_THREAD_STACK_DEFINE(aborter_stack, 2048);
static struct k_thread aborter;

static void aborter_fn(void *a, void *b, void *c)
{
	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);
	k_sleep(K_MSEC(TEST_PERIOD_MS / 2));
	BE_API->abort(&test_be);
}

/*
 * abort() of one instance does not wake the other's wait: the second waits
 * its whole timeout and returns -EAGAIN, the first is cancelled.
 */
ZTEST(digital_two_chips, test_abort_one_only)
{
	const int64_t timeout_ms = 2 * TEST_PERIOD_MS;
	struct nfcs_backend_event evt;
	int64_t t0;

	test_start();
	start2();
	k_thread_create(&aborter, aborter_stack, K_THREAD_STACK_SIZEOF(aborter_stack), aborter_fn,
			NULL, NULL, NULL, CONFIG_ZTEST_THREAD_PRIORITY - 1, 0, K_NO_WAIT);
	t0 = k_uptime_get();
	wait2(K_MSEC(timeout_ms), -EAGAIN);
	zassert_true(k_uptime_get() - t0 >= timeout_ms, "the second wait ended early");
	zassert_ok(k_thread_join(&aborter, K_SECONDS(5)));
	zassert_equal(BE_API->wait_event(&test_be, &evt, K_NO_WAIT), -ECANCELED);
	zassert_equal(BE2_API->wait_event(&test_be2, &evt, K_NO_WAIT), -EAGAIN,
		      "the second instance was cancelled");
	test_stop();
	zassert_ok(BE2_API->stop(&test_be2));
	test_check_violations();
}

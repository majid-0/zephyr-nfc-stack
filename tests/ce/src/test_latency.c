/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none
 */

/*
 * The latency record (ce.h, Latency): one sample per answer sent, a count of
 * answers that were late, the sample buffer, and attach and detach. Times
 * are checked as lower bounds only: the board's clock under emulation says
 * nothing about a radio.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include "common.h"

static uint32_t busy_us;
static uint32_t advance_us;

static enum nfcs_ce_action handler(void *user, const uint8_t *cmd, size_t cmd_len, uint8_t *rsp,
				   size_t rsp_cap, size_t *rsp_bits)
{
	ARG_UNUSED(user);
	ARG_UNUSED(cmd);
	ARG_UNUSED(cmd_len);
	ARG_UNUSED(rsp_cap);
	rsp[0] = 0x90;
	rsp[1] = 0x00;
	*rsp_bits = 16U;
	if (busy_us != 0U) {
		k_busy_wait(busy_us);
	}
	if (advance_us != 0U) {
		fake_rf_advance_us(&ce_fake, advance_us);
	}
	return NFCS_CE_SEND;
}

NFCS_CE_FRAME_A_DEFINE(lat_card, &ce_id_t2t, handler, NULL);

static const struct nfcs_discovery_cfg cfg = {.listen = &lat_card};
static const uint8_t cmd[2] = {0x00, 0x01};
static uint32_t samples[3];
static struct nfcs_ce_latency lat;

static void before(void *f)
{
	ce_before(f);
	busy_us = 0U;
	advance_us = 0U;
	memset(samples, 0, sizeof(samples));
	memset(&lat, 0xA5, sizeof(lat));
	lat.samples = samples;
	lat.samples_cap = ARRAY_SIZE(samples);
}

static void after(void *f)
{
	(void)nfcs_stop(&ce_stack);
	zassert_equal(nfcs_ce_latency_attach(&ce_stack, NULL), 0);
	ce_after(f);
}

static void frames(unsigned int n)
{
	bool left;

	for (unsigned int i = 0U; i < n; i++) {
		(void)ce_frame(&ce_stack, cmd, 16U, &left);
		zassert_false(left);
	}
}

ZTEST(ce_latency, test_attach_checks_its_arguments_and_clears_the_counters)
{
	struct nfcs_ce_latency bad = {.samples = NULL, .samples_cap = 2U};

	zassert_equal(nfcs_ce_latency_attach(NULL, &lat), -EINVAL);
	zassert_equal(nfcs_ce_latency_attach(&ce_stack, &bad), -EINVAL);
	zassert_equal(nfcs_ce_latency_attach(&ce_stack, &lat), 0);
	zassert_equal(lat.count, 0U);
	zassert_equal(lat.missed, 0U);
	zassert_equal(lat.sum_us, 0U);
	zassert_equal(lat.max_us, 0U);
	zassert_equal_ptr(lat.samples, samples, "the buffer was not kept");
	zassert_equal(lat.samples_cap, ARRAY_SIZE(samples));
}

ZTEST(ce_latency, test_each_answer_sent_is_one_sample)
{
	zassert_equal(nfcs_ce_latency_attach(&ce_stack, &lat), 0);
	zassert_equal(nfcs_start(&ce_stack, &cfg), 0);
	ce_activate(&ce_stack);
	frames(2U);
	zassert_equal(lat.count, 2U);
	zassert_equal(lat.missed, 0U);
	zassert_true(lat.min_us <= lat.max_us);
	zassert_equal(lat.sum_us, (uint64_t)samples[0] + samples[1]);
	zassert_equal(lat.last_us, samples[1]);
}

ZTEST(ce_latency, test_the_handler_time_is_in_the_sample)
{
	busy_us = 1000U;
	zassert_equal(nfcs_ce_latency_attach(&ce_stack, &lat), 0);
	zassert_equal(nfcs_start(&ce_stack, &cfg), 0);
	ce_activate(&ce_stack);
	frames(1U);
	zassert_equal(lat.count, 1U);
	zassert_true(lat.last_us >= 1000U, "%u us for a handler of 1000 us", lat.last_us);
}

ZTEST(ce_latency, test_the_buffer_keeps_the_last_samples)
{
	zassert_equal(nfcs_ce_latency_attach(&ce_stack, &lat), 0);
	zassert_equal(nfcs_start(&ce_stack, &cfg), 0);
	ce_activate(&ce_stack);
	frames(4U);
	zassert_equal(lat.count, 4U);
	/* Answer 3 went to samples[3 % 3]. */
	zassert_equal(samples[0], lat.last_us);
}

ZTEST(ce_latency, test_a_late_answer_is_counted_not_sampled)
{
	zassert_equal(nfcs_ce_latency_attach(&ce_stack, &lat), 0);
	zassert_equal(nfcs_start(&ce_stack, &cfg), 0);
	ce_activate(&ce_stack);
	advance_us = CE_REPLY_US + 1U;
	frames(1U);
	zassert_equal(lat.count, 0U);
	zassert_equal(lat.missed, 1U);
}

ZTEST(ce_latency, test_nothing_is_recorded_when_detached)
{
	zassert_equal(nfcs_ce_latency_attach(&ce_stack, &lat), 0);
	zassert_equal(nfcs_ce_latency_attach(&ce_stack, NULL), 0);
	zassert_equal(nfcs_start(&ce_stack, &cfg), 0);
	ce_activate(&ce_stack);
	frames(1U);
	zassert_equal(lat.count, 0U);
}

ZTEST(ce_latency, test_the_record_goes_on_across_stop_and_start)
{
	zassert_equal(nfcs_ce_latency_attach(&ce_stack, &lat), 0);
	zassert_equal(nfcs_start(&ce_stack, &cfg), 0);
	ce_activate(&ce_stack);
	frames(1U);
	zassert_equal(nfcs_stop(&ce_stack), 0);
	zassert_equal(nfcs_start(&ce_stack, &cfg), 0);
	ce_activate(&ce_stack);
	frames(1U);
	zassert_equal(lat.count, 2U);
}

ZTEST_SUITE(ce_latency, NULL, NULL, before, after, NULL);

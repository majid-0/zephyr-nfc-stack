/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Type 2 Tag Operation 1.1 (T2TOP, 2011-05-31) Appendices B.1 and B.2;
 *          include/nfc_stack/stack.h (NFCS_RELEASE_SLEEP, nfcs_process(), nfcs_target_nfca())
 *          and rw.h
 */

/* Two tags on the antenna, each found, read and put to sleep in turn. */

#include <string.h>

#include "itest.h"

/* Three poll periods: long enough for a poll that would report a tag again. */
#define QUIET_TIMEOUT K_MSEC(3 * CONFIG_NFC_STACK_DIGITAL_POLL_PERIOD_MS)

ZTEST(it_two_tags, test_two_tags_each_its_message)
{
	static struct img im;
	uint8_t msg0[25];
	uint8_t msg1[70];
	bool seen0 = false;
	bool seen1 = false;
	struct nfcs_event evt;

	/* Card 1: the dynamic layout with 70 bytes; card 0: the static layout with 25. */
	it_msg_fill(10, msg0, sizeof(msg0));
	it_msg_fill(11, msg1, sizeof(msg1));
	it_img_b2(&im, 0x0CU, msg1, sizeof(msg1));
	it_tag2 = tag;
	it_img_b1(&im, msg0, sizeof(msg0));
	it_card_add(0, it_id0, sizeof(it_id0), &tag);
	it_card_add(1, it_id1, sizeof(it_id1), &it_tag2);

	it_start();
	for (int round = 0; round < 2; round++) {
		const struct nfcs_target *t = it_find(NULL, 0);
		const struct nfcs_nfca_params *a;
		size_t i;

		if (t->id_len == sizeof(it_id0) && memcmp(t->id, it_id0, sizeof(it_id0)) == 0) {
			zassert_false(seen0, "tag 0 reported twice");
			seen0 = true;
			i = 0;
		} else {
			zassert_equal(t->id_len, sizeof(it_id1), "unknown target");
			zassert_mem_equal(t->id, it_id1, sizeof(it_id1), "unknown target");
			zassert_false(seen1, "tag 1 reported twice");
			seen1 = true;
			i = 1;
		}

		/*
		 * Its own SEL_RES; its own SENS_RES, or 00h 00h when both tags
		 * answered the request before its resolution (stack.h).
		 */
		a = nfcs_target_nfca(t);
		zassert_not_null(a);
		zassert_equal(a->sel_res, it_cards[i].cfg.sel_res, "SEL_RES %02x", a->sel_res);
		zassert_true((memcmp(a->sens_res, it_cards[i].cfg.sens_res, 2) == 0) ||
				     ((a->sens_res[0] == 0U) && (a->sens_res[1] == 0U)),
			     "SENS_RES %02x %02x of tag %zu", a->sens_res[0], a->sens_res[1], i);
		zassert_is_null(nfcs_target_iso_dep(t));

		it_air_begin();
		if (i == 0) {
			it_read_expect(msg0, sizeof(msg0));
		} else {
			it_read_expect(msg1, sizeof(msg1));
		}
		(void)it_check_air(i, false);
		/* Only the active tag answered. */
		zassert_equal(it_cards[1 - i].count, 0, "the other tag received a command");
		zassert_ok(nfcs_rw_release(&it_stack, NFCS_RELEASE_SLEEP));
	}
	zassert_true(seen0 && seen1);

	/* stack.h, NFCS_RELEASE_SLEEP: neither is reported again while it stays. */
	zassert_equal(nfcs_process(&it_stack, &evt, QUIET_TIMEOUT), -EAGAIN);
	zassert_equal(tag.writes + it_tag2.writes, 0);
	it_stop_idle();
}

/*
 * stack.h, NFCS_RELEASE_SLEEP: a released target "is not reported again
 * while it stays in the field, also when other targets lie beside it", and
 * nfcs_process(): the others "are reported by later polls". Tag 0 hides tag 1
 * in every exchange (the emulated chip shows the stronger answer alone,
 * st25r3916_emul_mix_set()); over many polls each is reported exactly once,
 * tag 0 first.
 */
ZTEST(it_two_tags, test_hidden_tag_each_once)
{
	const struct st25r3916_emul_mix capture = {.kind = ST25R3916_EMUL_MIX_CAPTURE};
	uint32_t polls = 0;
	uint32_t seen[2] = {0};
	uint32_t want = CONFIG_SYS_CLOCK_TICKS_PER_SEC >= 1000 ? 40 : 8;
	int64_t end = k_uptime_get() + want * (CONFIG_NFC_STACK_DIGITAL_POLL_PERIOD_MS + 4000);
	int first = -1;
	static struct img im;
	uint8_t msg[25];

	it_msg_fill(12, msg, sizeof(msg));
	it_img_b1(&im, msg, sizeof(msg));
	it_tag2 = tag;
	it_card_add(0, it_id0, sizeof(it_id0), &tag);
	it_card_add(1, it_id1, sizeof(it_id1), &it_tag2);
	zassert_ok(st25r3916_emul_listener_strength(it_emul, &it_cards[0], 2));
	zassert_ok(st25r3916_emul_listener_strength(it_emul, &it_cards[1], 1));
	zassert_ok(st25r3916_emul_mix_set(it_emul, &capture, 1, true));
	it_start();
	while (polls < want) {
		struct nfcs_event evt = {0};
		int ret;

		zassert_true(k_uptime_get() < end, "%u polls in time", polls);
		st25r3916_emul_air_clear(it_emul);
		ret = nfcs_process(&it_stack, &evt,
				   K_MSEC(CONFIG_NFC_STACK_DIGITAL_POLL_PERIOD_MS));
		polls += st25r3916_emul_air_count(it_emul) == 0 ? 0 : 1;
		if (ret == -EAGAIN) {
			continue;
		}
		zassert_ok(ret, "nfcs_process() returned %d", ret);
		zassert_equal(evt.type, NFCS_EVT_TARGET_FOUND);
		if (evt.target->id_len == sizeof(it_id0) &&
		    memcmp(evt.target->id, it_id0, sizeof(it_id0)) == 0) {
			seen[0]++;
			first = first < 0 ? 0 : first;
		} else {
			zassert_equal(evt.target->id_len, sizeof(it_id1), "unknown target");
			zassert_mem_equal(evt.target->id, it_id1, sizeof(it_id1));
			seen[1]++;
			first = first < 0 ? 1 : first;
		}
		zassert_ok(nfcs_rw_release(&it_stack, NFCS_RELEASE_SLEEP));
	}
	zassert_true(st25r3916_emul_mix_contested(it_emul) > 0, "nothing was hidden");
	zassert_equal(seen[0], 1, "tag 0 reported %u times", seen[0]);
	zassert_equal(seen[1], 1, "tag 1 reported %u times", seen[1]);
	zassert_equal(first, 0, "the hidden tag reported first");
	it_stop_idle();
}

/*
 * stack.h, NFCS_DISCOVERY_SELECT_MANUAL: both tags are listed, the application
 * chooses the second, reads its message, writes a new one and releases it with
 * SLEEP; the next poll lists the first alone (one candidate is listed too), which
 * is chosen and read.
 */
ZTEST(it_two_tags, test_manual_choose_second_then_first)
{
	const struct nfcs_discovery_cfg cfg = {.poll_techs = NFCS_TECH_BIT(NFCS_TECH_A),
					       .flags = NFCS_DISCOVERY_SELECT_MANUAL};
	static struct img im;
	struct nfcs_candidate cands[2] = {0};
	const struct nfcs_target *t = NULL;
	struct nfcs_event evt = {0};
	uint8_t msg0[25];
	uint8_t msg1[70];
	uint8_t fresh[40];
	size_t count = 0;
	size_t second = 0;

	it_msg_fill(10, msg0, sizeof(msg0));
	it_msg_fill(11, msg1, sizeof(msg1));
	it_msg_fill(13, fresh, sizeof(fresh));
	it_img_b2(&im, 0x0CU, msg1, sizeof(msg1));
	it_tag2 = tag;
	it_img_b1(&im, msg0, sizeof(msg0));
	it_card_add(0, it_id0, sizeof(it_id0), &tag);
	it_card_add(1, it_id1, sizeof(it_id1), &it_tag2);

	zassert_ok(nfcs_start(&it_stack, &cfg));
	zassert_ok(nfcs_process(&it_stack, &evt, IT_FIND_TIMEOUT));
	zassert_equal(evt.type, NFCS_EVT_TARGETS_FOUND);
	zassert_equal(evt.count, 2);
	zassert_ok(nfcs_targets(&it_stack, cands, ARRAY_SIZE(cands), &count));
	zassert_equal(count, 2);
	for (size_t i = 0; i < count; i++) {
		zassert_equal(cands[i].protocols, BIT(NFCS_PROTO_T2T));
		if (cands[i].id_len == sizeof(it_id1)) {
			second = i;
		}
	}
	zassert_mem_equal(cands[second].id, it_id1, sizeof(it_id1), "tag 1 not listed");

	zassert_ok(nfcs_select(&it_stack, (uint8_t)second, NFCS_PROTO_T2T, IT_FIND_TIMEOUT, &t));
	zassert_mem_equal(t->id, it_id1, sizeof(it_id1));
	it_read_expect(msg1, sizeof(msg1));
	zassert_ok(nfcs_rw_write_ndef(&it_stack, fresh, sizeof(fresh)));
	it_read_expect(fresh, sizeof(fresh));
	zassert_equal(it_cards[0].count, 0, "tag 0 received a command");
	zassert_ok(nfcs_rw_release(&it_stack, NFCS_RELEASE_SLEEP));

	zassert_ok(nfcs_process(&it_stack, &evt, IT_FIND_TIMEOUT));
	zassert_equal(evt.type, NFCS_EVT_TARGETS_FOUND);
	zassert_equal(evt.count, 1, "the released tag is listed again");
	zassert_ok(nfcs_targets(&it_stack, cands, ARRAY_SIZE(cands), &count));
	zassert_equal(count, 1);
	zassert_mem_equal(cands[0].id, it_id0, sizeof(it_id0));
	zassert_ok(nfcs_select(&it_stack, 0, NFCS_PROTO_T2T, IT_FIND_TIMEOUT, &t));
	zassert_mem_equal(t->id, it_id0, sizeof(it_id0));
	it_read_expect(msg0, sizeof(msg0));
	it_stop_idle();
}

ZTEST_SUITE(it_two_tags, NULL, NULL, it_before, it_after, NULL);

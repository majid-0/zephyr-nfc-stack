/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum NCI 2.0 sections 3.2.1, 3.3, 3.4.3, 3.5, 3.6, 4.1, 4.4.4, 12.3.1,
 *          Tables 2-5, 18; subsys/nfc_stack/nci/nci.h (the contract under test);
 *          include/nfc_stack/errors.h
 */

/*
 * Mutated packets from the controller into the receive ring and the message parser (fixed seed).
 * The packets are queued raw in the emulated controller and read through nfcs_nci_wait_msg().
 */

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include "mutate.h"
#include "nci_test.h"

/* Bytes of the caller's message buffer, and the packets read per variant at most. */
#define CAP       32U
#define READS_MAX 16U
#define PKTS_MAX  3U
#define PKT_MAX   16U

/* An RF group notification with an OID NCI 2.0 Table 139 leaves undefined. Test value. */
#define T_OID_NTF_X 0x3DU

static uint8_t gbuf[MUTATE_GUARD + CAP + MUTATE_GUARD];
#define BUF (&gbuf[MUTATE_GUARD])

/* A message as packets: the first is the one that is mutated. NCI 2.0 Figures 2 and 3. */
struct seed {
	uint8_t pkt[PKTS_MAX][PKT_MAX];
	size_t len[PKTS_MAX];
	size_t count;
};

static const struct seed seeds[] = {
	/* A notification, RF group, 3 payload octets: MT 011b, GID 1, OID 3Dh. Section 3.4.1. */
	{.pkt = {{0x61, T_OID_NTF_X, 0x03, 0x11, 0x22, 0x33}}, .len = {6U}, .count = 1U},
	/* The same in two packets, PBF set on the first. Section 3.5. */
	{.pkt = {{0x71, T_OID_NTF_X, 0x02, 0xAA, 0xBB}, {0x61, T_OID_NTF_X, 0x01, 0xCC}},
	 .len = {5U, 4U},
	 .count = 2U},
	/* CORE_CONN_CREDITS_NTF: one entry, Conn ID 0, 1 credit. Table 18. */
	{.pkt = {{0x60, T_OID_CONN_CREDITS, 0x03, 0x01, 0x00, 0x01}}, .len = {6U}, .count = 1U},
	/* A data message on the Static RF Connection: Conn ID 0, 4 payload octets. Section 3.4.3.
	 */
	{.pkt = {{0x00, 0x00, 0x04, 0x01, 0x02, 0x03, 0x04}}, .len = {7U}, .count = 1U},
	/* The same in two packets, PBF set on the first. */
	{.pkt = {{0x10, 0x00, 0x02, 0x05, 0x06}, {0x00, 0x00, 0x01, 0x07}},
	 .len = {5U, 4U},
	 .count = 2U},
	/* CORE_GENERIC_ERROR_NTF, status 05h. Table 5. */
	{.pkt = {{0x60, T_OID_GENERIC_ERROR, 0x01, 0x05}}, .len = {4U}, .count = 1U},
};

/* Take every message the core offers; what it offers is 0 or a code of the table. */
static uint32_t read_all(const struct nci_target *t, uint32_t n, int *last)
{
	uint32_t got = 0U;

	for (size_t i = 0U; i < READS_MAX; i++) {
		struct nfcs_nci_msg msg = {.payload = BUF, .cap = CAP};
		int ret;

		mutate_guard_set(BUF, CAP);
		ret = nfcs_nci_wait_msg(t->dev, &msg, K_NO_WAIT);
		zassert_true(mutate_is_code(ret), "%s variant %u: returned %d", t->name, n, ret);
		zassert_true(mutate_guard_ok(BUF, CAP), "%s variant %u: guard hit", t->name, n);
		*last = ret;
		if (ret == 0) {
			got++;
			zassert_true(msg.len <= CAP, "%s variant %u: length %zu", t->name, n,
				     msg.len);
			zassert_true((msg.mt == NFCS_NCI_MT_NTF) || (msg.mt == NFCS_NCI_MT_DATA),
				     "%s variant %u: type %u", t->name, n, msg.mt);
		} else if (ret != -EMSGSIZE) {
			/* -EAGAIN: nothing more. -EIO and the others: the core reports an end. */
			break;
		}
	}

	return got;
}

/* Bring the target back to a started controller with the connection open. */
static void start(const struct nci_target *t)
{
	nci_test_init(t, NULL);
	nci_test_activate(t, 255U, NFCS_NCI_EMUL_NO_FLOW_CONTROL);
}

ZTEST(nci_mutate, test_mutated_packets_reach_the_message_parser_and_leave_the_ring_usable)
{
	ARRAY_FOR_EACH(nci_targets, _i) {
		const struct nci_target *t = nci_targets[_i];
		struct mutate m;
		uint32_t reached = 0U;

		mutate_init(&m);
		start(t);
		for (uint32_t n = 0U; n < MUTATE_N; n++) {
			const struct seed *s = &seeds[n % ARRAY_SIZE(seeds)];
			uint8_t pkt[PKT_MAX];
			size_t len;
			int last = 0;
			int ret;

			/* The payload length, the third octet, is the length field mutated. */
			len = mutate_variant(&m, s->pkt[0], s->len[0], 2U, pkt, n);
			ret = nfcs_nci_emul_queue_pkt(t->emul, pkt, len, 0U);
			if (ret == 0) {
				for (size_t k = 1U; k < s->count; k++) {
					zassert_ok(nfcs_nci_emul_queue_pkt(t->emul, s->pkt[k],
									   s->len[k], 0U));
				}
				reached += read_all(t, n, &last);
			} else {
				zassert_equal(ret, -EINVAL, "%s variant %u: queue gave %d", t->name,
					      n, ret);
			}
			/* A controller that reported an error, or reset itself, starts again. */
			if ((last == -EIO) || (last == -EBUSY) ||
			    (nfcs_nci_emul_queued(t->emul) > 0U)) {
				start(t);
			}
		}
		/* Both outcomes are reached: some variants give a message. */
		zassert_true(reached > 0U, "%s: no variant gave a message", t->name);
	}
}

ZTEST(nci_mutate, test_the_ring_takes_a_valid_message_after_mutated_ones)
{
	ARRAY_FOR_EACH(nci_targets, _i) {
		const struct nci_target *t = nci_targets[_i];
		static const uint8_t payload[] = {0x01, 0x02, 0x03};
		struct mutate m;

		mutate_init(&m);
		start(t);
		for (uint32_t n = 0U; n < MUTATE_N; n += 50U) {
			struct nfcs_nci_msg msg = {.payload = BUF, .cap = CAP};
			uint8_t pkt[PKT_MAX];
			const struct seed *s = &seeds[n % ARRAY_SIZE(seeds)];
			size_t len;
			int last = 0;

			len = mutate_variant(&m, s->pkt[0], s->len[0], 2U, pkt, n);
			if (nfcs_nci_emul_queue_pkt(t->emul, pkt, len, 0U) == 0) {
				(void)read_all(t, n, &last);
			}
			start(t);
			/* The core is back: one whole notification arrives as sent. */
			zassert_ok(nfcs_nci_emul_queue_ntf(t->emul, T_GID_RF, T_OID_NTF_X, payload,
							   sizeof(payload), 0U));
			zassert_ok(nfcs_nci_wait_msg(t->dev, &msg, K_MSEC(100)), "%s variant %u",
				   t->name, n);
			zassert_equal(msg.len, sizeof(payload));
			zassert_mem_equal(BUF, payload, sizeof(payload));
		}
	}
}

static void before(void *f)
{
	ARG_UNUSED(f);
	nci_fixture_before();
}

static void after(void *f)
{
	ARG_UNUSED(f);
	nci_test_abort_cancel();
}

ZTEST_SUITE(nci_mutate, NULL, NULL, before, after, NULL);

/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: include/nfc_stack/stack.h and subsys/nfc_stack/backend/backend.h (the contract under
 *          test: struct nfcs_candidate, the backend's candidates() and select())
 */

/**
 * @file
 * @brief The protocol a test selects a candidate with.
 *
 * Every backend suite that selects a target after NFCS_BE_EVT_DISCOVERED names the
 * protocol the candidate offers; this is the one place that finds it.
 */

#ifndef NFC_STACK_TESTS_SUPPORT_CAND_PROTO_H_
#define NFC_STACK_TESTS_SUPPORT_CAND_PROTO_H_

#include <stdint.h>

#include <zephyr/sys/util.h>
#include <zephyr/ztest.h>

#include <nfc_stack/stack.h>

#include "backend.h"

/** Candidates copied out: the most CONFIG_NFC_STACK_TARGETS_MAX allows (1 to 4). */
#define TEST_CAND_PROTO_CANDIDATES 4U

/**
 * The lowest-numbered protocol candidate @p index offers, as the core's automatic
 * mode picks it. Asserts that there is such a candidate and that it offers one.
 */
static inline enum nfcs_protocol test_cand_proto(const struct nfcs_backend *be, uint8_t index)
{
	struct nfcs_candidate cands[TEST_CAND_PROTO_CANDIDATES] = {0};
	uint8_t n = 0U;
	uint8_t p = 0U;

	zassert_ok(be->api->candidates(be, cands, ARRAY_SIZE(cands), &n));
	zassert_true(index < n, "candidate %u of %u", index, n);
	zassert_not_equal(cands[index].protocols, 0U, "candidate %u offers no protocol", index);
	while ((cands[index].protocols & BIT(p)) == 0U) {
		p++;
	}

	return (enum nfcs_protocol)p;
}

#endif /* NFC_STACK_TESTS_SUPPORT_CAND_PROTO_H_ */

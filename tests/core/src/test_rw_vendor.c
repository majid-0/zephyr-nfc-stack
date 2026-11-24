/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none
 */

/*
 * nfcs_rw_vendor() and nfcs_target_vendor() in the core (rw.h, stack.h),
 * over the fake backend, which has no vendor operation: its argument
 * checks, the order of its checks, and -ENOTSUP for a backend without one.
 */

#include <errno.h>

#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include "test_common.h"

static const uint8_t in[] = {0x01, 0x02};

/* Start with the fake's one target, reported with @p protocol. */
static const struct nfcs_target *start_with(enum nfcs_protocol protocol)
{
	static struct nfcs_backend_event evt[1];
	struct nfcs_event event;

	evt[0] = test_evt_activated[0];
	evt[0].target.protocol = protocol;
	evt[0].vendor.protocol = 0x80U;
	evt[0].vendor.intf = 0x81U;
	test_fake->events = evt;
	test_fake->event_count = 1U;
	zassert_ok(nfcs_start(&test_stack, &test_poll_a));
	zassert_ok(nfcs_process(&test_stack, &event, K_MSEC(100)));
	zassert_equal(event.type, NFCS_EVT_TARGET_FOUND);

	return event.target;
}

ZTEST(rw_vendor, test_arguments_are_checked_first)
{
	uint8_t out[4];
	size_t n;

	zassert_equal(nfcs_rw_vendor(NULL, 1U, in, sizeof(in), out, sizeof(out), &n, K_MSEC(10)),
		      -EINVAL);
	zassert_equal(
		nfcs_rw_vendor(&test_stack, 1U, in, sizeof(in), out, sizeof(out), NULL, K_MSEC(10)),
		-EINVAL);
	zassert_equal(nfcs_rw_vendor(&test_stack, 1U, NULL, 1U, out, sizeof(out), &n, K_MSEC(10)),
		      -EINVAL);
	zassert_equal(nfcs_rw_vendor(&test_stack, 1U, in, sizeof(in), NULL, 1U, &n, K_MSEC(10)),
		      -EINVAL);
	zassert_equal(
		nfcs_rw_vendor(&test_stack, 1U, in, sizeof(in), out, sizeof(out), &n, K_NO_WAIT),
		-EINVAL);
	zassert_equal(
		nfcs_rw_vendor(&test_stack, 1U, in, sizeof(in), out, sizeof(out), &n, K_FOREVER),
		-EINVAL);
	/* NULL buffers without a length are allowed: then the state is checked (not started). */
	zassert_equal(nfcs_rw_vendor(&test_stack, 1U, NULL, 0U, NULL, 0U, &n, K_MSEC(10)), -EBUSY);
}

ZTEST(rw_vendor, test_no_target_is_enotconn)
{
	size_t n;

	zassert_ok(nfcs_start(&test_stack, &test_poll_a));
	zassert_equal(nfcs_rw_vendor(&test_stack, 1U, in, sizeof(in), NULL, 0U, &n, K_MSEC(10)),
		      -ENOTCONN);
}

ZTEST(rw_vendor, test_a_target_not_on_a_vendor_interface_is_enotsup)
{
	const struct nfcs_target *t = start_with(NFCS_PROTO_T2T);
	size_t n;

	zassert_equal(nfcs_rw_vendor(&test_stack, 1U, in, sizeof(in), NULL, 0U, &n, K_MSEC(10)),
		      -ENOTSUP);
	zassert_is_null(nfcs_target_vendor(t));
	zassert_equal(test_fake->exchanges, 0U);
}

/* A vendor target on a backend without the vendor operation: -ENOTSUP, nothing sent. */
ZTEST(rw_vendor, test_a_backend_without_the_operation_is_enotsup)
{
	const struct nfcs_target *t = start_with(NFCS_PROTO_VENDOR);
	const struct nfcs_vendor_params *v;
	size_t n;

	zassert_is_null(test_stack.backend->api->vendor);
	zassert_equal(nfcs_rw_vendor(&test_stack, 1U, in, sizeof(in), NULL, 0U, &n, K_MSEC(10)),
		      -ENOTSUP);
	v = nfcs_target_vendor(t);
	zassert_not_null(v);
	zassert_equal(v->protocol, 0x80U);
	zassert_equal(v->intf, 0x81U);
	zassert_is_null(nfcs_target_iso_dep(t));

	/* No tag layer reads it. */
	zassert_equal(nfcs_rw_ndef_len(&test_stack, &n), -ENOTSUP);

	/* Released: the data is gone with the target. */
	zassert_ok(nfcs_rw_release(&test_stack, NFCS_RELEASE_DROP));
	zassert_is_null(nfcs_target_vendor(t));
	zassert_is_null(nfcs_target_vendor(NULL));
}

ZTEST_SUITE(rw_vendor, NULL, NULL, test_before, NULL, NULL);

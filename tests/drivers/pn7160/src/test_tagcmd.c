/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NXP UM11495 Rev 1.8 sections 5.4.1 (Table 15), 5.4.4 (Table 18), 7.1.4, 7.1.7,
 *          7.1.9, Tables 47, 50, 51, 55-58
 */

/*
 * The chip part's TAG-CMD declaration (pn7160_tagcmd.c) byte by byte: what
 * its requests are and how each status of a response is read, as
 * include/nfc_stack/drivers/pn7160.h states it.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include <nfc_stack/drivers/pn7160.h>

#include "nci.h"
#include "pn7160_priv.h"

static const struct nfcs_nci_vendor_ops *ops(void)
{
	return pn7160_tagcmd_intf.ops;
}

ZTEST(pn7160_tagcmd, test_declaration)
{
	zassert_equal(pn7160_desc.vendor_intfs, &pn7160_tagcmd_intf);
	zassert_equal(pn7160_desc.vendor_intf_count, 1U);
	zassert_equal(pn7160_tagcmd_intf.protocol, 0x80U);
	zassert_equal(pn7160_tagcmd_intf.intf, 0x80U);
	zassert_equal(pn7160_tagcmd_intf.xchg_overhead, 1U);
}

/* XCHG_DATA_REQ: ID 0x10, then the data. UM11495 section 7.1.4, Table 50. */
ZTEST(pn7160_tagcmd, test_exchange_request)
{
	static const uint8_t tx[] = {0x60, 0x04};
	uint8_t msg[8];
	size_t n = 0U;

	zassert_ok(ops()->xchg_wrap(tx, sizeof(tx), msg, sizeof(msg), &n));
	zassert_equal(n, 3U);
	zassert_equal(msg[0], 0x10U);
	zassert_mem_equal(&msg[1], tx, sizeof(tx));
	zassert_equal(ops()->xchg_wrap(tx, sizeof(tx), msg, 2U, &n), -EMSGSIZE);
}

/* XCHG_DATA_RSP: ID, data, status (Tables 47, 51), each status mapped as the driver header says. */
ZTEST(pn7160_tagcmd, test_exchange_response)
{
	static const struct {
		uint8_t st;
		int ret;
	} map[] = {
		{0x00, 0},          {0x03, -EPROTO}, {0xB0, -EBADMSG}, {0xB1, -EPROTO},
		{0xB2, -ETIMEDOUT}, {0x01, -EIO},    {0xFF, -EIO},
	};
	uint8_t msg[] = {0x10, 0x0A, 0x00};
	uint8_t rx[4];
	size_t n;

	for (size_t i = 0; i < ARRAY_SIZE(map); i++) {
		msg[2] = map[i].st;
		n = 99U;
		zassert_equal(ops()->xchg_unwrap(msg, sizeof(msg), rx, sizeof(rx), &n), map[i].ret,
			      "status 0x%02x", map[i].st);
	}
	/* A 4-bit answer comes as one whole byte (Table 51). */
	msg[2] = 0x00;
	zassert_ok(ops()->xchg_unwrap(msg, sizeof(msg), rx, sizeof(rx), &n));
	zassert_equal(n, 1U);
	zassert_equal(rx[0], 0x0AU);
	/* No data. */
	zassert_ok(ops()->xchg_unwrap((const uint8_t[]){0x10, 0x00}, 2U, rx, sizeof(rx), &n));
	zassert_equal(n, 0U);
	/* Too long for the buffer, another ID, too short. */
	zassert_equal(ops()->xchg_unwrap(msg, sizeof(msg), rx, 0U, &n), -EMSGSIZE);
	zassert_equal(ops()->xchg_unwrap((const uint8_t[]){0x40, 0x00}, 2U, rx, sizeof(rx), &n),
		      -EIO);
	zassert_equal(ops()->xchg_unwrap(msg, 1U, rx, sizeof(rx), &n), -EIO);
}

/*
 * A short answer of n bits, status 11h to 17h: the Frame RF Interface's data
 * mapping (UM11495 section 7.1.4; NCI 2.0 section 8.2.1.2, Table 129). One
 * data byte, the bits above n cleared.
 */
ZTEST(pn7160_tagcmd, test_exchange_response_short_answer)
{
	static const uint8_t want[] = {0x01, 0x03, 0x07, 0x0F, 0x1F, 0x3F, 0x7F};
	uint8_t msg[] = {0x10, 0xFF, 0x00};
	uint8_t rx[4];
	size_t n;
	int ret;

	for (uint8_t i = 0U; i < ARRAY_SIZE(want); i++) {
		msg[2] = 0x11U + i;
		n = 99U;
		rx[0] = 0x00U;
		ret = ops()->xchg_unwrap(msg, sizeof(msg), rx, sizeof(rx), &n);
		zassert_equal(ret, 0, "status 0x%02x: %d", msg[2], ret);
		zassert_equal(n, 1U, "status 0x%02x", msg[2]);
		zassert_equal(rx[0], want[i], "status 0x%02x", msg[2]);
	}
	/* The ACK of a Type 2 tag, 4 bits (NCI 2.0 section 8.2.1.2). */
	zassert_ok(ops()->xchg_unwrap((const uint8_t[]){0x10, 0x0A, 0x14}, 3U, rx, sizeof(rx), &n));
	zassert_equal(n, 1U);
	zassert_equal(rx[0], 0x0AU);
	/* No data byte, two data bytes. */
	zassert_equal(ops()->xchg_unwrap((const uint8_t[]){0x10, 0x14}, 2U, rx, sizeof(rx), &n),
		      -EIO);
	zassert_equal(ops()->xchg_unwrap((const uint8_t[]){0x10, 0x0A, 0x0A, 0x14}, 4U, rx,
					 sizeof(rx), &n),
		      -EIO);
	/* Just outside the range. */
	zassert_equal(
		ops()->xchg_unwrap((const uint8_t[]){0x10, 0x0A, 0x10}, 3U, rx, sizeof(rx), &n),
		-EIO);
	zassert_equal(
		ops()->xchg_unwrap((const uint8_t[]){0x10, 0x0A, 0x18}, 3U, rx, sizeof(rx), &n),
		-EIO);
	/* No room for the byte. */
	zassert_equal(ops()->xchg_unwrap((const uint8_t[]){0x10, 0x0A, 0x14}, 3U, rx, 0U, &n),
		      -EMSGSIZE);
}

/* The authenticate request: ID 0x40, then the parameters of Table 56 as given. */
ZTEST(pn7160_tagcmd, test_authenticate_request)
{
	struct pn7160_tagcmd_auth a = {
		.address = 0x07,
		.key_selector = PN7160_TAGCMD_KEY_SEL_EMBEDDED | PN7160_TAGCMD_KEY_SEL_KEY_B,
		.key = {1, 2, 3, 4, 5, 6},
	};
	uint8_t msg[16];
	size_t n = 0U;

	zassert_equal(PN7160_TAGCMD_KEY_SEL_KEY_B, 0x80U);
	zassert_equal(PN7160_TAGCMD_KEY_SEL_EMBEDDED, 0x10U);
	zassert_ok(ops()->op_wrap(PN7160_TAGCMD_OP_AUTHENTICATE, (const uint8_t *)&a, sizeof(a),
				  msg, sizeof(msg), &n));
	zassert_equal(n, 9U);
	zassert_equal(msg[0], 0x40U);
	zassert_mem_equal(&msg[1], &a, sizeof(a));

	a.key_selector = 0x0FU;
	zassert_ok(ops()->op_wrap(PN7160_TAGCMD_OP_AUTHENTICATE, (const uint8_t *)&a, 2U, msg,
				  sizeof(msg), &n));
	zassert_equal(n, 3U);
	zassert_equal(msg[2], 0x0FU);

	zassert_equal(ops()->op_wrap(PN7160_TAGCMD_OP_AUTHENTICATE, (const uint8_t *)&a, 8U, msg,
				     sizeof(msg), &n),
		      -EINVAL);
	a.key_selector = 0x20U;
	zassert_equal(ops()->op_wrap(PN7160_TAGCMD_OP_AUTHENTICATE, (const uint8_t *)&a, 2U, msg,
				     sizeof(msg), &n),
		      -EINVAL);
	zassert_equal(ops()->op_wrap(0x32U, (const uint8_t *)&a, 2U, msg, sizeof(msg), &n),
		      -ENOTSUP);
	a.key_selector = PN7160_TAGCMD_KEY_SEL_EMBEDDED;
	zassert_equal(
		ops()->op_wrap(PN7160_TAGCMD_OP_AUTHENTICATE, (const uint8_t *)&a, 8U, msg, 4U, &n),
		-EMSGSIZE);
}

/* Its response: ID and status (Tables 57, 58); STATUS_FAILED is -EACCES. */
ZTEST(pn7160_tagcmd, test_authenticate_response)
{
	size_t n = 99U;

	zassert_ok(ops()->op_unwrap(PN7160_TAGCMD_OP_AUTHENTICATE, (const uint8_t[]){0x40, 0x00},
				    2U, NULL, 0U, &n));
	zassert_equal(n, 0U);
	zassert_equal(ops()->op_unwrap(PN7160_TAGCMD_OP_AUTHENTICATE, (const uint8_t[]){0x40, 0x03},
				       2U, NULL, 0U, &n),
		      -EACCES);
	zassert_equal(ops()->op_unwrap(PN7160_TAGCMD_OP_AUTHENTICATE, (const uint8_t[]){0x40, 0x7E},
				       2U, NULL, 0U, &n),
		      -EIO);
	/* Table 58 has no short-answer status: the authenticate response stays as it is. */
	zassert_equal(ops()->op_unwrap(PN7160_TAGCMD_OP_AUTHENTICATE, (const uint8_t[]){0x40, 0x14},
				       2U, NULL, 0U, &n),
		      -EIO);
	zassert_equal(ops()->op_unwrap(PN7160_TAGCMD_OP_AUTHENTICATE, (const uint8_t[]){0x10, 0x00},
				       2U, NULL, 0U, &n),
		      -EIO);
	zassert_equal(ops()->op_unwrap(PN7160_TAGCMD_OP_AUTHENTICATE,
				       (const uint8_t[]){0x40, 0x01, 0x00}, 3U, NULL, 0U, &n),
		      -EIO);
}

ZTEST_SUITE(pn7160_tagcmd, NULL, NULL, NULL, NULL, NULL);

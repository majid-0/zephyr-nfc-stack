/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NXP UM11495 Rev 1.8 sections 7.1.4, 7.1.5, 7.1.9, Tables 47, 50, 51, 55-58, as
 *          include/nfc_stack/drivers/pn7160.h gives them; include/nfc_stack/stack.h and rw.h
 *          (the contract under test)
 */

/*
 * A target on the PN7160's vendor RF interface through the public calls:
 * found with NFCS_PROTO_VENDOR, its interface read with
 * nfcs_target_vendor(), the authenticate primitive with nfcs_rw_vendor(),
 * the raw exchange with nfcs_rw_exchange(), release. Without
 * CONFIG_NFC_STACK_PN7160_TAGCMD the target is never reported and
 * nfcs_rw_vendor() is -ENOTSUP.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include <nfc_stack/drivers/pn7160.h>

#include "itest.h"
#include "pn7160_emul.h"

static const uint8_t vid[] = {0x22, 0x33, 0x44, 0x55};
static const uint8_t key[PN7160_TAGCMD_KEY_LEN] = {0xB0, 0xB1, 0xB2, 0xB3, 0xB4, 0xB5};
static const uint8_t cmd1[] = {0x30, 0x08};
static const uint8_t ans1[] = {0xC0, 0xC1, 0xC2, 0xC3};

static void add_vendor_target(void)
{
	struct pn7160_emul_tagcmd tc = {
		.sens_res = {0x04, 0x00},
		.nfcid1_len = sizeof(vid),
		.sel_res = 0x08,
		.entries = 1U,
	};

	memcpy(tc.nfcid1, vid, sizeof(vid));
	memcpy(tc.key, key, sizeof(key));
	memcpy(tc.table[0].cmd, cmd1, sizeof(cmd1));
	tc.table[0].cmd_len = sizeof(cmd1);
	memcpy(tc.table[0].ans, ans1, sizeof(ans1));
	tc.table[0].ans_len = sizeof(ans1);
	zassert_ok(pn7160_emul_tagcmd_add(it_emul, 2, &tc));
}

static int authenticate(const uint8_t *k)
{
	struct pn7160_tagcmd_auth a = {
		.address = 0x08,
		.key_selector = PN7160_TAGCMD_KEY_SEL_EMBEDDED,
	};
	size_t n = 99U;

	memcpy(a.key, k, sizeof(a.key));

	return nfcs_rw_vendor(&it_stack, PN7160_TAGCMD_OP_AUTHENTICATE, &a, sizeof(a), NULL, 0U, &n,
			      K_MSEC(200));
}

static int exchange(uint8_t *rx, size_t cap, size_t *len)
{
	struct nfcs_xfer x = {
		.tx = cmd1,
		.tx_len = sizeof(cmd1),
		.rx = rx,
		.rx_cap = cap,
		.timeout = K_MSEC(200),
	};
	int ret = nfcs_rw_exchange(&it_stack, &x);

	*len = x.rx_len;

	return ret;
}

ZTEST(pn7160_vendor, test_vendor_target_end_to_end)
{
	static const uint8_t wrong[PN7160_TAGCMD_KEY_LEN] = {0};
	const struct nfcs_vendor_params *v;
	const struct nfcs_target *t;
	uint8_t rx[16];
	size_t n = 0U;

	Z_TEST_SKIP_IFNDEF(CONFIG_NFC_STACK_PN7160_TAGCMD);
	add_vendor_target();
	it_start();
	t = it_find();
	zassert_equal(t->protocol, NFCS_PROTO_VENDOR);
	zassert_equal(t->max_xfer, 254U);
	v = nfcs_target_vendor(t);
	zassert_not_null(v);
	zassert_equal(v->protocol, PN7160_TAGCMD_RF_PROTOCOL);
	zassert_equal(v->intf, PN7160_TAGCMD_RF_INTF);
	zassert_not_null(nfcs_target_nfca(t));
	zassert_is_null(nfcs_target_iso_dep(t));

	/* Before the authentication the chip refuses the exchange. */
	zassert_equal(exchange(rx, sizeof(rx), &n), -EPROTO);
	zassert_equal(authenticate(wrong), -EACCES);
	zassert_equal(exchange(rx, sizeof(rx), &n), -EPROTO);
	zassert_ok(authenticate(key));
	zassert_ok(exchange(rx, sizeof(rx), &n));
	zassert_equal(n, sizeof(ans1));
	zassert_mem_equal(rx, ans1, sizeof(ans1));

	/* No tag layer reads it. */
	zassert_equal(nfcs_rw_ndef_len(&it_stack, &n), -ENOTSUP);
	/* An unknown primitive. */
	zassert_equal(nfcs_rw_vendor(&it_stack, 0x7FU, NULL, 0U, NULL, 0U, &n, K_MSEC(10)),
		      -ENOTSUP);

	zassert_ok(nfcs_rw_release(&it_stack, NFCS_RELEASE_DROP));
	zassert_is_null(nfcs_target_vendor(t));
	zassert_equal(authenticate(key), -ENOTCONN);

	/* Found again: the authentication ended with the release. */
	t = it_find();
	zassert_equal(t->protocol, NFCS_PROTO_VENDOR);
	zassert_equal(exchange(rx, sizeof(rx), &n), -EPROTO);
	zassert_ok(nfcs_rw_release(&it_stack, NFCS_RELEASE_SLEEP));
}

/*
 * A short answer of 4 bits coded as NCI 2.0 codes it on the Frame RF
 * Interface, status 14h (UM11495 section 7.1.4; NCI 2.0 section 8.2.1.2,
 * Table 129): one byte, rx_last_bits 0, and the stack is not in a fault.
 */
ZTEST(pn7160_vendor, test_vendor_short_answer_end_to_end)
{
	static const uint8_t write_cmd[] = {0xA0, 0x08};
	static const uint8_t block[16] = {0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77,
					  0x88, 0x99, 0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF};
	static const uint8_t ack = 0x0A;
	struct pn7160_emul_tagcmd tc = {
		.sens_res = {0x04, 0x00},
		.nfcid1_len = sizeof(vid),
		.sel_res = 0x08,
		.entries = 3U,
	};
	struct nfcs_xfer x;
	uint8_t rx[16];
	size_t n = 0U;

	Z_TEST_SKIP_IFNDEF(CONFIG_NFC_STACK_PN7160_TAGCMD);
	memcpy(tc.nfcid1, vid, sizeof(vid));
	memcpy(tc.key, key, sizeof(key));
	memcpy(tc.table[0].cmd, cmd1, sizeof(cmd1));
	tc.table[0].cmd_len = sizeof(cmd1);
	memcpy(tc.table[0].ans, ans1, sizeof(ans1));
	tc.table[0].ans_len = sizeof(ans1);
	memcpy(tc.table[1].cmd, write_cmd, sizeof(write_cmd));
	tc.table[1].cmd_len = sizeof(write_cmd);
	tc.table[1].ans[0] = ack;
	tc.table[1].ans_len = 1U;
	tc.table[1].ans_status = 0x14U;
	memcpy(tc.table[2].cmd, block, sizeof(block));
	tc.table[2].cmd_len = sizeof(block);
	tc.table[2].ans[0] = ack;
	tc.table[2].ans_len = 1U;
	tc.table[2].ans_status = 0x14U;
	zassert_ok(pn7160_emul_tagcmd_add(it_emul, 2, &tc));
	it_start();
	zassert_equal(it_find()->protocol, NFCS_PROTO_VENDOR);
	zassert_ok(authenticate(key));

	x = (struct nfcs_xfer){
		.tx = write_cmd,
		.tx_len = sizeof(write_cmd),
		.rx = rx,
		.rx_cap = sizeof(rx),
		.rx_last_bits = 0xFFU,
		.timeout = K_MSEC(200),
	};
	zassert_ok(nfcs_rw_exchange(&it_stack, &x));
	zassert_equal(x.rx_len, 1U);
	zassert_equal(rx[0], ack);
	zassert_equal(x.rx_last_bits, 0U);

	x = (struct nfcs_xfer){
		.tx = block,
		.tx_len = sizeof(block),
		.rx = rx,
		.rx_cap = sizeof(rx),
		.rx_last_bits = 0xFFU,
		.timeout = K_MSEC(200),
	};
	zassert_ok(nfcs_rw_exchange(&it_stack, &x));
	zassert_equal(x.rx_len, 1U);
	zassert_equal(rx[0], ack);
	zassert_equal(x.rx_last_bits, 0U);

	/* The stack is not in a fault: the READ still answers, the release works. */
	zassert_ok(exchange(rx, sizeof(rx), &n));
	zassert_equal(n, sizeof(ans1));
	zassert_mem_equal(rx, ans1, sizeof(ans1));
	zassert_ok(nfcs_rw_release(&it_stack, NFCS_RELEASE_DROP));
}

/* A Type 2 tag on the same stack: not on a vendor interface, -ENOTSUP. */
ZTEST(pn7160_vendor, test_other_target_is_enotsup)
{
	static const uint8_t msg[] = {0xD0, 0x00, 0x00};
	const struct nfcs_target *t;
	size_t n;

	it_t2t_add(64U, msg, sizeof(msg));
	it_start();
	t = it_find();
	zassert_equal(t->protocol, NFCS_PROTO_T2T);
	zassert_is_null(nfcs_target_vendor(t));
	zassert_equal(authenticate(key), -ENOTSUP);
	zassert_equal(nfcs_rw_vendor(&it_stack, PN7160_TAGCMD_OP_AUTHENTICATE, key, 2U, NULL, 0U,
				     &n, K_MSEC(10)),
		      -ENOTSUP);
}

/* Without the option: the target is never reported. */
ZTEST(pn7160_vendor, test_vendor_target_not_reported_without_the_option)
{
	struct nfcs_event event;

	Z_TEST_SKIP_IFDEF(CONFIG_NFC_STACK_PN7160_TAGCMD);
	add_vendor_target();
	it_start();
	zassert_equal(nfcs_process(&it_stack, &event, K_MSEC(100)), -EAGAIN);
}

ZTEST_SUITE(pn7160_vendor, NULL, NULL, it_before, it_after, NULL);

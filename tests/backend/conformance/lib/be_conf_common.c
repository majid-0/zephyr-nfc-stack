/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) Tables 17 and 55; NFC Forum Type 2 Tag
 *          Operation 1.1 (2011-05-31) section 5.1, 5.2, Tables 3, 4 and Appendix B.1; NFC Forum
 *          Type 4 Tag Operation 3.0 (2014-01-23) Table 10 and Appendix C
 */

#include <errno.h>
#include <string.h>

#include "be_conf.h"

/* The ACK of a WRITE: Ah in 4 bits. Digital 2.3 Table 55. */
#define DOC_ACK      0x0AU
#define DOC_ACK_BITS 4U

const uint8_t be_conf_id4[4] = {0x12, 0x34, 0x56, 0x78};
const uint8_t be_conf_id7[7] = {0x04, 0xA1, 0xB2, 0xC3, 0xD4, 0xE5, 0xF6};
const uint8_t be_conf_id10[10] = {0x05, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88, 0x99};

/* NDEF Tag Application Select, T4TOP Table 10; its answer ends 90h 00h. */
const uint8_t be_conf_select_app[13] = {0x00, 0xA4, 0x04, 0x00, 0x07, 0xD2, 0x76,
					0x00, 0x00, 0x85, 0x01, 0x01, 0x00};

void be_conf_start(void)
{
	const struct nfcs_discovery_cfg cfg = {.poll_techs = NFCS_TECH_BIT(NFCS_TECH_A)};

	zassert_ok(BE_CONF_API->discovery_start(BE_CONF_BE, &cfg));
}

enum nfcs_protocol be_conf_proto_of(uint8_t index)
{
	struct nfcs_candidate cands[4] = {0};
	uint8_t n = 0U;
	uint8_t p = 0U;

	zassert_ok(BE_CONF_API->candidates(BE_CONF_BE, cands, ARRAY_SIZE(cands), &n));
	zassert_true(index < n, "candidate %u of %u", index, n);
	zassert_not_equal(cands[index].protocols, 0U, "candidate %u offers no protocol", index);
	while ((cands[index].protocols & BIT(p)) == 0U) {
		p++;
	}

	return (enum nfcs_protocol)p;
}

struct nfcs_target be_conf_find_index(uint8_t index)
{
	struct nfcs_backend_event evt = {0};
	k_timepoint_t end = sys_timepoint_calc(be_conf_target.find_timeout);
	int ret;

	for (;;) {
		ret = BE_CONF_API->wait_event(BE_CONF_BE, &evt, sys_timepoint_timeout(end));
		zassert_ok(ret, "%s: wait_event %d", be_conf_target.name, ret);
		if (evt.type == NFCS_BE_EVT_DISCOVERED) {
			zassert_true(evt.count > index, "%u candidates", evt.count);
			zassert_ok(BE_CONF_API->select(BE_CONF_BE, index, be_conf_proto_of(index)));
			continue;
		}
		zassert_equal(evt.type, NFCS_BE_EVT_ACTIVATED, "event %d", evt.type);
		return evt.target;
	}
}

struct nfcs_target be_conf_find(void)
{
	return be_conf_find_index(0U);
}

void be_conf_expect_quiet(void)
{
	struct nfcs_backend_event evt = {0};

	zassert_equal(BE_CONF_API->wait_event(BE_CONF_BE, &evt, be_conf_target.quiet_timeout),
		      -EAGAIN, "event %d reported", evt.type);
}

int be_conf_xchg(const uint8_t *tx, size_t tx_len, uint8_t *rx, size_t cap, size_t *rx_len,
		 uint8_t *bits)
{
	return be_conf_xchg_within(tx, tx_len, rx, cap, rx_len, bits, BE_CONF_XFER_TIMEOUT);
}

int be_conf_xchg_within(const uint8_t *tx, size_t tx_len, uint8_t *rx, size_t cap, size_t *rx_len,
			uint8_t *bits, k_timeout_t timeout)
{
	struct nfcs_xfer x = {
		.tx = tx,
		.tx_len = tx_len,
		.rx = rx,
		.rx_cap = cap,
		.timeout = timeout,
	};
	int ret = BE_CONF_API->exchange(BE_CONF_BE, &x);

	if (ret == 0) {
		*rx_len = x.rx_len;
		*bits = x.rx_last_bits;
	}

	return ret;
}

int be_conf_t2t_read(uint8_t bno, uint8_t *rx)
{
	const uint8_t cmd[] = {BE_CONF_READ, bno};
	size_t n = 0U;
	uint8_t bits = 0xFFU;
	int ret = be_conf_xchg(cmd, sizeof(cmd), rx, BE_CONF_READ_LEN, &n, &bits);

	if (ret == 0) {
		zassert_equal(n, BE_CONF_READ_LEN);
		zassert_equal(bits, 0U);
	}

	return ret;
}

int be_conf_t2t_write(uint8_t bno, const uint8_t data[4])
{
	const uint8_t cmd[] = {BE_CONF_WRITE, bno, data[0], data[1], data[2], data[3]};
	uint8_t rx[4];
	size_t n = 0U;
	uint8_t bits = 0U;
	int ret = be_conf_xchg(cmd, sizeof(cmd), rx, sizeof(rx), &n, &bits);

	if (ret == 0) {
		zassert_equal(n, 1U);
		zassert_equal(bits, DOC_ACK_BITS);
		zassert_equal(rx[0] & 0x0FU, DOC_ACK);
	}

	return ret;
}

void be_conf_expect_select_app(void)
{
	uint8_t rx[64];
	size_t n = 0U;
	uint8_t bits = 0U;

	zassert_ok(be_conf_xchg(be_conf_select_app, sizeof(be_conf_select_app), rx, sizeof(rx), &n,
				&bits));
	zassert_true(n >= 2U);
	zassert_equal(rx[n - 2U], 0x90U);
	zassert_equal(rx[n - 1U], 0x00U);
}

bool be_conf_isodep(void)
{
	return be_conf_target.add_t4t != NULL;
}

void be_conf_add_card(uint8_t slot, const uint8_t *id, uint8_t len)
{
	if (be_conf_isodep()) {
		zassert_ok(be_conf_target.add_t4t(slot, &be_conf_target.t4t[slot], id, len));
	} else {
		zassert_ok(be_conf_target.add_t2t(slot, &be_conf_target.t2t[slot], id, len));
	}
}

int be_conf_exchange_once(void)
{
	uint8_t rx[64];
	size_t n = 0U;
	uint8_t bits = 0U;

	if (be_conf_isodep()) {
		int ret = be_conf_xchg(be_conf_select_app, sizeof(be_conf_select_app), rx,
				       sizeof(rx), &n, &bits);

		if (ret == 0) {
			zassert_true(n >= 2U);
			zassert_equal(rx[n - 2U], 0x90U);
			zassert_equal(rx[n - 1U], 0x00U);
		}

		return ret;
	}

	return be_conf_t2t_read(0U, rx);
}

void be_conf_expect_exchange(void)
{
	zassert_ok(be_conf_exchange_once());
}

void be_conf_before(void *fixture)
{
	ARG_UNUSED(fixture);

	be_conf_target.reset();
	for (size_t i = 0; i < BE_CONF_SLOTS; i++) {
		t2t_tag_init(&be_conf_target.t2t[i], 16U);
		t2t_tag_load_b1(&be_conf_target.t2t[i]);
		if (be_conf_target.t4t != NULL) {
			t4t_tag_load(&be_conf_target.t4t[i], &t4t_spec_b, 0U);
		}
	}
}

void be_conf_after(void *fixture)
{
	ARG_UNUSED(fixture);

	be_conf_target.finish();
}

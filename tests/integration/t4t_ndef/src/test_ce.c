/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 6.6 to 6.8, 14.6 (RATS, Tables 54
 *          to 56) and 16.1 (I-blocks, Table 75); NFC Forum Type 4 Tag Operation 3.0 (T4TOP,
 *          2014-01-23) sections 5.4 (SELECT, ReadBinary) and 6.4 (NDEF Tag Application name),
 *          Table 8 (NLEN); include/nfc_stack/stack.h (nfcs_start(): a stack on a backend that
 *          does not listen emulates on the node's radio)
 */

/*
 * One stack on the chip's node polls through the digital backend and, between
 * two polls, emulates a Type 4 tag on the same chip that the emulator's reader
 * model reads.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/sys/byteorder.h>

#include <nfc_stack/ce.h>

#include "itest.h"
#include "st25r3916_emul_listen.h"

/* SENS_RES 04h 00h: single size; SEL_RES 20h: Type 4A tag (Digital 2.3 Table 20). */
static const struct nfcs_listen_a id_t4t = {
	.sens_res = {0x04, 0x00},
	.sel_res = DOC_SEL_RES_T4A,
	.nfcid1_len = 4U,
	.nfcid1 = {0x08, 0x9A, 0xBC, 0xDE},
};

/* One Text record "en", "ce": a short NDEF record (NDEF 1.0). */
static uint8_t ce_msg[32] = {0xD1, 0x01, 0x05, 0x54, 0x02, 'e', 'n', 'c', 'e'};
static size_t ce_len = 9U;
NFCS_CE_T4T_DEFINE(ce_tag, &id_t4t, ce_msg, sizeof(ce_msg), &ce_len, true);

/* RATS: E0h, PARAM FSDI 8h (FSD 256), DID 0. Digital 2.3 Tables 54 to 56. */
static const uint8_t rats[2] = {0xE0, 0x80};
/* I-block PCB with block number 0. Digital 2.3 Table 75. */
#define PCB_I 0x02U

static void pump_once(void)
{
	struct nfcs_event evt = {0};
	int ret = nfcs_process(&it_stack, &evt, K_MSEC(10));

	zassert_true((ret == 0) || (ret == -EAGAIN), "nfcs_process: %d", ret);
}

/* One frame with CRC_A to the card, its answer copied to @p out; the pump runs meanwhile. */
static void exchange(const uint8_t *cmd, size_t len, struct st25r3916_emul_reader_frame *out)
{
	uint32_t n = st25r3916_emul_reader_frame_count(it_emul);
	int ret;

	for (int i = 0; (i < 20) && !st25r3916_emul_reader_rx_ready(it_emul); i++) {
		pump_once();
	}
	ret = st25r3916_emul_reader_send(it_emul, cmd, 8U * len, ST25R3916_EMUL_READER_CRC, NULL,
					 0U, NULL);
	zassert_ok(ret, "reader send: %d", ret);
	for (int i = 0; (i < 20) && (st25r3916_emul_reader_frame_count(it_emul) == n); i++) {
		pump_once();
	}
	zassert_equal(st25r3916_emul_reader_frame_count(it_emul), n + 1U, "no answer");
	zassert_ok(st25r3916_emul_reader_frame_get(it_emul, n, out));
}

/* An I-block of @p apdu with block number @p bn; the answer's INF without SW 9000h, its length. */
static size_t apdu(uint8_t bn, const uint8_t *cmd, size_t len, uint8_t *rsp)
{
	struct st25r3916_emul_reader_frame f;
	uint8_t block[16];

	block[0] = PCB_I | bn;
	memcpy(&block[1], cmd, len);
	exchange(block, len + 1U, &f);
	zassert_true(f.bits >= 24U, "%zu bits", f.bits);
	zassert_equal(f.data[0], PCB_I | bn, "PCB %02x", f.data[0]);
	len = f.bits / 8U - 1U;
	zassert_equal(f.data[len - 1U], 0x90);
	zassert_equal(f.data[len], 0x00);
	memcpy(rsp, &f.data[1], len - 2U);
	return len - 2U;
}

/* The reader reads the emulated tag's NDEF message (T4TOP section 5.4). */
static void reader_reads_the_tag(void)
{
	/*
	 * SELECT of the NDEF Tag Application D2760000850101h by name, Le 00h (T4TOP section 6.4);
	 * SELECT E104h, no FCI; ReadBinary of NLEN; of the message.
	 */
	static const uint8_t sel_app[] = {0x00, 0xA4, 0x04, 0x00, 0x07, 0xD2, 0x76,
					  0x00, 0x00, 0x85, 0x01, 0x01, 0x00};
	static const uint8_t sel_ndef[] = {0x00, 0xA4, 0x00, 0x0C, 0x02, 0xE1, 0x04};
	static const uint8_t read_nlen[] = {0x00, 0xB0, 0x00, 0x00, 0x02};
	uint8_t read_msg[] = {0x00, 0xB0, 0x00, 0x02, 0x00};
	struct st25r3916_emul_reader_frame f;
	uint8_t sel_res = 0U;
	uint8_t id[10];
	uint8_t id_len = 0U;
	uint8_t rsp[32];

	st25r3916_emul_reader_field(it_emul, true);
	pump_once();
	zassert_ok(st25r3916_emul_reader_activate(it_emul, false, &sel_res, id, &id_len));
	zassert_equal(sel_res, DOC_SEL_RES_T4A, "SEL_RES %02x", sel_res);
	zassert_equal(id_len, id_t4t.nfcid1_len);
	zassert_mem_equal(id, id_t4t.nfcid1, id_len);

	/* The ATS, its length byte first (Digital 2.3 section 14.6.2). */
	exchange(rats, sizeof(rats), &f);
	zassert_equal(f.data[0], f.bits / 8U, "TL %u", f.data[0]);

	zassert_equal(apdu(0U, sel_app, sizeof(sel_app), rsp), 0U);
	zassert_equal(apdu(1U, sel_ndef, sizeof(sel_ndef), rsp), 0U);
	zassert_equal(apdu(0U, read_nlen, sizeof(read_nlen), rsp), DOC_NLEN_LEN);
	zassert_equal(sys_get_be16(rsp), ce_len);
	read_msg[4] = (uint8_t)ce_len;
	zassert_equal(apdu(1U, read_msg, sizeof(read_msg), rsp), ce_len);
	zassert_mem_equal(rsp, ce_msg, ce_len);
	st25r3916_emul_reader_field(it_emul, false);
}

ZTEST(it_ce, test_polling_stack_emulates_a_card)
{
	const struct nfcs_discovery_cfg listen = {.listen = &ce_tag};
	uint8_t msg[40];

	it_msg_fill(0, msg, sizeof(msg));
	it_tag_setup(&t4t_spec_b, msg, sizeof(msg));

	/* The stack reads the card in its field, through the digital backend. */
	it_card_add();
	it_start();
	(void)it_find();
	it_read_expect(msg, sizeof(msg));
	zassert_ok(nfcs_stop(&it_stack));
	st25r3916_emul_listeners_clear(it_emul);

	/* Stopped, it emulates a Type 4 tag on the same chip, which a reader reads. */
	zassert_ok(nfcs_start(&it_stack, &listen));
	reader_reads_the_tag();
	zassert_ok(nfcs_stop(&it_stack));
	it_expect_idle_power();

	/* And it polls again and reads the card. */
	it_card_add();
	it_start();
	(void)it_find();
	it_read_expect(msg, sizeof(msg));
	it_stop_idle();
}

ZTEST_SUITE(it_ce, NULL, NULL, it_before, it_after, NULL);

/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 6.3 and 6.10 (Tables 7, 8, 12 to
 *          15, 18, 21 to 23); NFC Forum Type 2 Tag Operation 1.1 (2011-05-31) Tables 3 to 5;
 *          ST DS12484 Rev 8 Table 48 (Mask receive timer step)
 */

/*
 * The mask receive time of every kind of frame the backend sends for NFC-A
 * and Type 2, read from the emulated chip's air log: the CHOSEN
 * TEST_MASK_RX_FC, a KNOWN DEPARTURE from the window of Digital 2.3
 * Req 6.10.1.5 (FDT_A,LISTEN,MIN - 128/fc after the frame's last pause), a
 * whole number of the chip's 64/fc steps, and before an on-time answer
 * (test_expect_mask()). Table 23 ("All other Commands") and Req 6.10.1.5
 * apply to Type 2 frames too. One test per kind of frame, each on the same session:
 * two Type 2 cards whose NFCID1s collide inside a byte, one selected, READ,
 * WRITE, SECTOR SELECT, SLEEP.
 */

#include <string.h>

#include "common.h"

ZTEST_SUITE(digital_masks, NULL, NULL, test_before, test_after, NULL);

/* The first difference is bit 3 of byte 1 (22h, 2Ah): an SDD_REQ of 12 CLn bits follows. */
static const uint8_t id_a[] = {0x11, 0x22, 0x33, 0x44};
static const uint8_t id_b[] = {0x11, 0x2A, 0x33, 0x44};

/* Type 2 commands: READ 30h, WRITE A2h, SECTOR SELECT C2h (T2TOP 1.1 Tables 3, 4, 5). */
#define T2T_READ  0x30
#define T2T_WRITE 0xA2
#define T2T_SS    0xC2

static void session(void)
{
	static const uint8_t write[] = {T2T_WRITE, 5, 0x01, 0x02, 0x03, 0x04};
	static const uint8_t ss[] = {T2T_SS, 0xFF};
	struct nfcs_backend_event evt;
	uint8_t rx[16];
	struct nfcs_xfer x = {.rx = rx, .rx_cap = sizeof(rx), .timeout = K_MSEC(100)};

	test_card_add(0, id_a, sizeof(id_a), NFCA_CARD_SEL_RES_T2T);
	test_card_add(1, id_b, sizeof(id_b), NFCA_CARD_SEL_RES_T2T);
	test_start();
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	zassert_equal(evt.type, NFCS_BE_EVT_DISCOVERED);
	zassert_equal(evt.count, 2);
	zassert_ok(BE_API->select(&test_be, 0, test_cand_proto(&test_be, 0)));
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	zassert_equal(evt.type, NFCS_BE_EVT_ACTIVATED);
	zassert_ok(test_read(4, rx, K_MSEC(100)));
	x.tx = write;
	x.tx_len = sizeof(write);
	zassert_ok(BE_API->exchange(&test_be, &x));
	x.tx = ss;
	x.tx_len = sizeof(ss);
	zassert_ok(BE_API->exchange(&test_be, &x));
	zassert_ok(BE_API->deactivate(&test_be, NFCS_RELEASE_SLEEP));
	test_stop();
}

/* What kind of frame an air-log event is, for these tests. */
enum kind {
	K_SHORT,
	K_ANTICOLL_SPLIT,
	K_ANTICOLL_WHOLE,
	K_CRC_NFCA,
	K_T2T,
	K_NONE,
};

static enum kind kind_of(const struct st25r3916_emul_air_event *ev)
{
	enum test_cmd cmd = test_cmd_of(ev);

	switch (cmd) {
	case TEST_CMD_SENS_REQ:
	case TEST_CMD_ALL_REQ:
		return K_SHORT;
	case TEST_CMD_SDD_REQ:
		return ev->last_bits != 0 ? K_ANTICOLL_SPLIT : K_ANTICOLL_WHOLE;
	case TEST_CMD_SEL_REQ:
	case TEST_CMD_SLP_REQ:
		return K_CRC_NFCA;
	default:
		break;
	}
	if (ev->tx_crc &&
	    (ev->bytes[0] == T2T_READ || ev->bytes[0] == T2T_WRITE || ev->bytes[0] == T2T_SS)) {
		return K_T2T;
	}

	return K_NONE;
}

/* Run the session and check the mask of every frame of kind @p k; returns how many there were. */
static uint32_t check_kind(enum kind k)
{
	uint32_t n = 0;

	session();
	for (uint32_t i = 0; i < test_air_count(); i++) {
		struct st25r3916_emul_air_event ev = test_air(i);

		if (ev.kind != ST25R3916_EMUL_AIR_FRAME || kind_of(&ev) != k) {
			continue;
		}
		test_expect_mask(&ev, test_last_bit(&ev));
		n++;
	}

	return n;
}

/* SENS_REQ and ALL_REQ, short frames of 7 bits (Tables 5, 6; section 4.3.2). */
DTEST(digital_masks, test_mask_short_frames)
{
	uint32_t n = check_kind(K_SHORT);

	zassert_true(n >= 2, "%u short frames", n);
	zassert_true(test_air_frames(0, TEST_CMD_SENS_REQ) >= 1);
}

/* SDD_REQ that ends inside a byte, after the collision (Tables 11, 12; section 4.3.4). */
DTEST(digital_masks, test_mask_anticollision_split_byte)
{
	zassert_true(check_kind(K_ANTICOLL_SPLIT) >= 1, "no SDD_REQ split inside a byte");
}

/*
 * SDD_REQ of whole bytes (93h 20h and the like, Digital 2.3 Table 12): the frames the
 * backend sends without CRC_A that end on a parity bit.
 */
DTEST(digital_masks, test_mask_anticollision_whole_bytes)
{
	zassert_true(check_kind(K_ANTICOLL_WHOLE) >= 1, "no SDD_REQ of whole bytes");
}

/* SEL_REQ and SLP_REQ, standard frames with CRC_A (Tables 15, 18). */
DTEST(digital_masks, test_mask_standard_frames_with_crc)
{
	zassert_true(check_kind(K_CRC_NFCA) >= 2, "SEL_REQ and SLP_REQ");
	zassert_true(test_air_frames(0, TEST_CMD_SLP_REQ) >= 1);
	zassert_true(test_air_frames(0, TEST_CMD_SEL_REQ) >= 1);
}

/* READ, WRITE and SECTOR SELECT packet 1 (Tables 51, 54, 56). */
DTEST(digital_masks, test_mask_t2t_commands)
{
	zassert_equal(check_kind(K_T2T), 3, "READ, WRITE, SECTOR SELECT");
}

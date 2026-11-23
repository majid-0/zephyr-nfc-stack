/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) section 6.10 (Tables 22, 23);
 *          NFC Forum Digital Protocol 1.0 (2010-11-17) section 9.9 (Table 118: Type 2 waits)
 */

/*
 * On-time and late answers under the scenario's reading of where the chip's
 * EoF ends (st25r3916_emul.h; the chip's timers start there, a card counts
 * from the end of the last pause). For Type 2 READ and WRITE: an answer at
 * FDT_T2T,x,MAX (Digital 1.0 Req 9.9.1.3, Table 118, as common.h says why) is
 * taken; one 4 bit durations after
 * FDT_T2T,x,MAX + Delta T_POLL, the latest the reader may still accept, is a
 * Timeout Error. The NFC-A commands are in test_errors.c
 * (test_answer_four_bd_late), RATS and ISO-DEP blocks in
 * test_isodep_timing.c.
 */

#include <string.h>

#include "common.h"

ZTEST_SUITE(digital_answer_times, NULL, NULL, test_before, test_after, NULL);

static const uint8_t id7[] = {0x04, 0x31, 0x32, 0x33, 0x34, 0x35, 0x36};

/* An exchange of @p cmd with the card answering @p delay_fc after it (the card's own grid). */
static int t2t_at(const uint8_t *cmd, size_t len, uint32_t delay_fc)
{
	uint8_t rx[16];
	struct nfcs_xfer x = {
		.tx = cmd, .tx_len = len, .rx = rx, .rx_cap = sizeof(rx), .timeout = K_MSEC(100)};

	test_cfgs[0].t2t_delay_fc = delay_fc;

	return BE_API->exchange(&test_be, &x);
}

DTEST(digital_answer_times, test_t2t_read_and_write_on_time_and_late)
{
	static const uint8_t read[] = {0x30, 4};
	static const uint8_t write[] = {0xA2, 5, 1, 2, 3, 4};
	const struct {
		const char *what;
		const uint8_t *cmd;
		size_t len;
		uint32_t fdt;
	} cmds[] = {
		{"READ", read, sizeof(read), DOC_T2T_READ_FC},
		{"WRITE", write, sizeof(write), DOC_T2T_WRITE_FC},
	};
	struct nfcs_backend_event evt;

	test_card_add(0, id7, 7, NFCA_CARD_SEL_RES_T2T);
	test_start();
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	test_expect_activated(&evt, id7, 7);
	for (size_t k = 0; k < ARRAY_SIZE(cmds); k++) {
		uint32_t late = cmds[k].fdt + DOC_DELTA_POLL_FC + 4 * DOC_BD_FC;

		zassert_ok(t2t_at(cmds[k].cmd, cmds[k].len, cmds[k].fdt), "%s at FDT_T2T,MAX",
			   cmds[k].what);
		zassert_equal(t2t_at(cmds[k].cmd, cmds[k].len, late), -ETIMEDOUT,
			      "reading %d: %s answer %u fc after the frame taken",
			      CONFIG_TEST_EOF_READING, cmds[k].what, late);
		zassert_ok(t2t_at(cmds[k].cmd, cmds[k].len, 0), "%s on the n = 9 grid",
			   cmds[k].what);
	}
}

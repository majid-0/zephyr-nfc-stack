/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: Nordic nRF54LM20A/B Datasheet v1.0, sections 8.13.1, 8.13.2, 8.13.7, 8.13.8 (Table
 *          43), 8.13.14.56 to 8.13.14.58, 8.13.14.68 to 8.13.14.73;
 *          NFC Forum Digital Protocol 2.3, section 6.6.3 (Tables 10 and 11) and Appendix B.2
 *          (Table 109, nA,MIN)
 */

/* Open, close, reset, the identity and what listen start programs. */

#include <errno.h>

#include "common.h"

ZTEST(nfct, test_open_close)
{
	zassert_equal(nfct_open(NULL, NULL, NULL), -EINVAL);
	t_open();
	zassert_equal(nfct_open(t_dev, NULL, NULL), -EALREADY);
	zassert_equal(nfct_model_state(), NFCT_MODEL_DISABLED);
	zassert_equal(nfct_model_reg(NFCT_INTEN), 0U);
	zassert_equal(nfct_close(t_dev), 0);
	zassert_equal(nfct_close(t_dev), -EALREADY);
}

ZTEST(nfct, test_open_clock_not_ready_is_enodev)
{
	nfct_model_fault(NFCT_MODEL_FAULT_CLOCK_NOT_READY);
	zassert_equal(nfct_open(t_dev, NULL, NULL), -ENODEV);
	zassert_equal(nfct_close(t_dev), -EALREADY, "opened anyway");
	t_open();
}

ZTEST(nfct, test_open_stuck_is_eio_and_not_open)
{
	nfct_model_fault(NFCT_MODEL_FAULT_STUCK_DISABLE);
	zassert_equal(nfct_open(t_dev, NULL, NULL), -EIO);
	zassert_equal(nfct_close(t_dev), -EALREADY, "opened anyway");
	t_open();
}

ZTEST(nfct, test_close_and_reset_stuck_are_eio_but_done)
{
	t_listen(&t_id4);
	nfct_model_fault(NFCT_MODEL_FAULT_STUCK_DISABLE);
	zassert_equal(nfct_reset(t_dev), -EIO);
	zassert_equal(nfct_listen_stop(t_dev), -EALREADY, "still listening after reset");
	zassert_equal(nfct_listen_start(t_dev, &t_id4), 0);
	nfct_model_fault(NFCT_MODEL_FAULT_STUCK_DISABLE);
	zassert_equal(nfct_close(t_dev), -EIO);
	zassert_equal(nfct_close(t_dev), -EALREADY, "still open after close");
	zassert_false(nfct_model_clock_on());
}

ZTEST(nfct, test_calls_need_open)
{
	zassert_equal(nfct_reset(t_dev), -EBUSY);
	zassert_equal(nfct_listen_start(t_dev, &t_id4), -EBUSY);
	zassert_equal(nfct_listen_stop(t_dev), -EBUSY);
	zassert_equal(t_wait(K_NO_WAIT), -EBUSY);
	zassert_equal(nfct_send(t_dev, t_rx, 8U, 0U), -EBUSY);
	zassert_equal(nfct_skip(t_dev, NFCT_NEXT_KEEP), -EBUSY);
	zassert_equal(nfct_model_accesses(), 0U, "a refused call touched the peripheral");
}

/*
 * CONFIG_NFC_STACK_NFCT_SELRES_RFU: SEL_RES 08h, 09h, 18h and 19h go on air in collision
 * resolution, and the model sees no register violation.
 */
ZTEST(nfct, test_selres_rfu_bits_presented)
{
	static const uint8_t values[] = {0x08, 0x09, 0x18, 0x19};

	Z_TEST_SKIP_IFNDEF(CONFIG_NFC_STACK_NFCT_SELRES_RFU);
	for (size_t i = 0U; i < ARRAY_SIZE(values); i++) {
		struct nfct_id id = t_id4;

		id.sel_res = values[i];
		t_selected(&id);
		zassert_equal(nfct_model_violations(), 0U, "%s", nfct_model_violation_reason());
		nfct_model_field(false);
		t_expect(NFCT_EVT_DESELECTED);
		t_expect(NFCT_EVT_FIELD_OFF);
		zassert_equal(nfct_listen_stop(t_dev), 0);
		(void)nfct_close(t_dev);
	}
}

ZTEST(nfct, test_check_id)
{
	struct nfct_id id = t_id4;

	zassert_equal(nfct_check_id(NULL), -EINVAL);
	zassert_equal(nfct_check_id(&t_id4), 0);
	zassert_equal(nfct_check_id(&t_id7), 0);
	zassert_equal(nfct_check_id(&t_id10), 0);
	/* Size bits 11b are RFU (Table 10); length not matching the size bits. */
	id.sens_res[0] = 0xC4;
	zassert_equal(nfct_check_id(&id), -EINVAL);
	id = t_id4;
	id.nfcid1_len = 7U;
	zassert_equal(nfct_check_id(&id), -EINVAL);
	/* Bit frame SDD with two bits set: SENSRES.BITFRAMESDD has no such value. */
	id = t_id4;
	id.sens_res[0] = 0x05;
	zassert_equal(nfct_check_id(&id), -EINVAL);
	/* Bits the registers shall hold at 0 (SENSRES RFU5 and RFU74, SELRES RFU). */
	id = t_id4;
	id.sens_res[0] |= 0x20;
	zassert_equal(nfct_check_id(&id), -ENOTSUP);
	id = t_id4;
	id.sens_res[1] = 0x10;
	zassert_equal(nfct_check_id(&id), -ENOTSUP);
	for (uint8_t bit = 0U; bit < 8U; bit++) {
		id = t_id4;
		id.sel_res = BIT(bit);
		const bool rfu_ok = IS_ENABLED(CONFIG_NFC_STACK_NFCT_SELRES_RFU) &&
				    ((bit == 0U) || (bit == 3U) || (bit == 4U));

		zassert_equal(nfct_check_id(&id),
			      ((bit == 5U) || (bit == 6U) || rfu_ok) ? 0 : -ENOTSUP,
			      "SEL_RES bit %u", bit);
	}
	/* Bit frame SDD 00000b is a value the register takes. */
	id = t_id4;
	id.sens_res[0] = 0x00;
	zassert_equal(nfct_check_id(&id), 0);
}

static void check_id_regs(const struct nfct_id *id, uint32_t third, uint32_t second, uint32_t last)
{
	t_listen(id);
	zassert_equal(nfct_model_reg(NFCT_SENSRES),
		      (uint32_t)id->sens_res[0] | ((uint32_t)id->sens_res[1] << 8));
	zassert_equal(nfct_model_reg(NFCT_SELRES), id->sel_res);
	zassert_equal(nfct_model_reg(NFCT_NFCID1_THIRDLAST), third);
	zassert_equal(nfct_model_reg(NFCT_NFCID1_SECONDLAST), second);
	zassert_equal(nfct_model_reg(NFCT_NFCID1_LAST), last);
	zassert_equal(nfct_close(t_dev), 0);
}

ZTEST(nfct, test_listen_start_programs_the_identity)
{
	/* Table 43: nfcid10 first on air, in the highest byte used. */
	check_id_regs(&t_id4, 0U, 0U, 0x01020304U);
	check_id_regs(&t_id7, 0U, 0x041122U, 0x33445566U);
	check_id_regs(&t_id10, 0x102030U, 0x405060U, 0x708090A0U);
}

ZTEST(nfct, test_listen_start_programs_timing_and_frames)
{
	t_listen(&t_id4);
	zassert_equal(nfct_model_reg(NFCT_FRAMEDELAYMODE), NFCT_FRAMEDELAYMODE_WINDOWGRID);
	/* nA,MIN = 9 bit durations of 128/fc (Digital 2.3 Table 109). */
	zassert_equal(nfct_model_reg(NFCT_FRAMEDELAYMIN), 9U * 128U);
	/* The reset value during collision resolution (8.13.14.57, 8.13.8). */
	zassert_equal(NFCT_FRAME_DELAY_COLRES_FC, 0x1000U);
	zassert_equal(nfct_model_reg(NFCT_FRAMEDELAYMAX), NFCT_FRAME_DELAY_COLRES_FC);
	zassert_equal(nfct_model_reg(NFCT_RXD_FRAMECONFIG), NFCT_RXD_FRAMECONFIG_PARITY |
								    NFCT_RXD_FRAMECONFIG_SOF |
								    NFCT_RXD_FRAMECONFIG_CRC16RX);
	zassert_equal(nfct_model_reg(NFCT_AUTOCOLRESCONFIG), NFCT_AUTOCOLRESCONFIG_BIT1);
	/*
	 * No receive shortcut during collision resolution (8.13.8); in the sense mode the
	 * activation at the field, when the crystal runs there and no delay applies (8.13.1).
	 */
	zassert_equal(nfct_model_reg(NFCT_SHORTS),
		      NFCT_SHORTS_FIELDLOST_SENSE |
			      ((!IS_ENABLED(CONFIG_NFC_STACK_NFCT_CLOCK_PER_FIELD) &&
				(CONFIG_NFC_STACK_NFCT_ACTIVATE_DELAY_US == 0))
				       ? NFCT_SHORTS_FIELDDETECTED_ACTIVATE
				       : 0U));
	zassert_equal(nfct_model_reg(NFCT_MAXLEN), NFCT_MAXLEN_MAX);
	/* The reply limit is the FRAMEDELAYMAX of the selected state at 13.56 MHz. */
	zassert_equal(NFCT_FRAME_DELAY_MAX_FC, NFCT_FRAMEDELAYMAX_MAX);
	zassert_equal(NFCT_REPLY_US, NFCT_FRAMEDELAYMAX_MAX * 100U / 1356U);
}

ZTEST(nfct, test_listen_start_without_field_goes_to_sense)
{
	t_listen(&t_id4);
	zassert_equal(nfct_listen_start(t_dev, &t_id4), -EALREADY);
	/* The sense mode, never activated without a field (doc/status.md, NFCT without a field). */
	zassert_equal(nfct_model_state(), NFCT_MODEL_SENSE);
	zassert_equal(t_wait(K_NO_WAIT), -EAGAIN);
	zassert_equal(nfct_model_clock_on(), !IS_ENABLED(CONFIG_NFC_STACK_NFCT_CLOCK_PER_FIELD),
		      "oscillator held as configured");
	/* The handler cleared the event whose interrupt is on; READY's is off (8.1.10). */
	zassert_equal(nfct_model_reg(NFCT_EVENTS_FIELDLOST), 0U);
	zassert_equal(nfct_model_reg(NFCT_INTEN) & NFCT_INT_READY, 0U);
}

ZTEST(nfct, test_listen_start_with_field_present)
{
	nfct_model_field(true);
	t_listen(&t_id4);
	/* The cost of the sense mode: a field already there is not reported (8.13.2). */
	zassert_equal(t_wait(K_NO_WAIT), -EAGAIN);
	zassert_equal(nfct_model_state(), NFCT_MODEL_SENSE);
	zassert_equal(nfct_model_reader_activate(&(uint8_t){0}), -EIO);
	/* Once the reader switches it off and on, it is. */
	nfct_model_field(false);
	nfct_model_field(true);
	t_expect(NFCT_EVT_FIELD_ON);
	zassert_true(nfct_model_clock_on());
	zassert_equal(nfct_model_state(), NFCT_MODEL_IDLE);
	/* The FIELDDETECTED that comes again after ACTIVATE (8.13.2) is not a second event. */
	zassert_equal(t_wait(K_NO_WAIT), -EAGAIN);
}

ZTEST(nfct, test_listen_start_failures)
{
	struct nfct_id bad = t_id4;

	t_open();
	bad.sel_res = 0x02; /* RFU, refused also with CONFIG_NFC_STACK_NFCT_SELRES_RFU */
	zassert_equal(nfct_listen_start(t_dev, &bad), -ENOTSUP);
	bad = t_id4;
	bad.nfcid1_len = 5U;
	zassert_equal(nfct_listen_start(t_dev, &bad), -EINVAL);
	if (!IS_ENABLED(CONFIG_NFC_STACK_NFCT_CLOCK_PER_FIELD)) {
		/* Requested at listen start only when held per listening (8.13.1). */
		nfct_model_fault(NFCT_MODEL_FAULT_CLOCK_FAIL);
		zassert_equal(nfct_listen_start(t_dev, &t_id4), -EIO);
		zassert_equal(nfct_listen_stop(t_dev), -EALREADY);
	}
	nfct_model_fault(NFCT_MODEL_FAULT_STUCK_DISABLE);
	zassert_equal(nfct_listen_start(t_dev, &t_id4), -EIO);
	zassert_equal(nfct_listen_stop(t_dev), -EALREADY);
	zassert_equal(nfct_listen_start(t_dev, &t_id4), 0);
}

ZTEST(nfct, test_listen_stop)
{
	t_listen(&t_id4);
	nfct_model_field(true);
	t_expect(NFCT_EVT_FIELD_ON);
	zassert_equal(nfct_listen_stop(t_dev), 0);
	zassert_equal(nfct_model_state(), NFCT_MODEL_DISABLED);
	zassert_false(nfct_model_clock_on());
	zassert_equal(nfct_model_reg(NFCT_INTEN), 0U);
	zassert_equal(nfct_listen_stop(t_dev), -EALREADY);
	zassert_equal(t_wait(K_NO_WAIT), -EBUSY);
	nfct_model_fault(NFCT_MODEL_FAULT_STUCK_DISABLE);
	zassert_equal(nfct_listen_start(t_dev, &t_id4), -EIO);
	zassert_equal(nfct_listen_start(t_dev, &t_id4), 0);
	nfct_model_fault(NFCT_MODEL_FAULT_STUCK_DISABLE);
	zassert_equal(nfct_listen_stop(t_dev), -EIO);
	zassert_equal(nfct_listen_stop(t_dev), -EALREADY);
}

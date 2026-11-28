/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 6.6 to 6.10 and B.2 (Table 109);
 *          NFC Forum Activity 2.3 (2023-02-03) sections 7.1 and 9 and Appendix C (Table 26);
 *          ST DS12484 Rev 8 and DS13541 Rev 11 Tables 38, 49 to 51
 */

#include <string.h>

#include <zephyr/pm/device_runtime.h>
#include <zephyr/sys/util.h>

#include <nfc_stack/drivers/st25r3916.h>
#include <nfc_stack/rf.h>

#include "common.h"
#include "st25r3916_reg.h"

#define CHIP_NODE DT_NODELABEL(nfc)

const struct device *const test_chip = DEVICE_DT_GET(CHIP_NODE);
const struct emul *const test_emul = EMUL_DT_GET(CHIP_NODE);
const struct device *const test_chip2 = DEVICE_DT_GET(DT_NODELABEL(nfc2));
const struct emul *const test_emul2 = EMUL_DT_GET(DT_NODELABEL(nfc2));
const struct nfcs_rf *const test_rf = NFCS_RF_DT_GET(CHIP_NODE);
const struct nfcs_rf *const test_rf2 = NFCS_RF_DT_GET(DT_NODELABEL(nfc2));

struct nfca_card test_cards[TEST_CARDS];
struct nfca_card_config test_cfgs[TEST_CARDS];
uint8_t test_memory[TEST_CARDS][TEST_MEMORY_SIZE];

/* Commands by their bytes. Digital 2.3 Tables 12, 18, 21. */
#define SEL_REQ_PAR 0x70
#define SLP_REQ_0   0x50

static uint32_t violations_at_start;
static uint32_t violations2_at_start;

int64_t test_now_us(void)
{
	return (int64_t)k_cyc_to_us_floor64(k_cycle_get_64());
}

int64_t test_tick_us(void)
{
	return DIV_ROUND_UP(USEC_PER_SEC, CONFIG_SYS_CLOCK_TICKS_PER_SEC);
}

static void card_setup(size_t i, uint8_t len, uint8_t sel_res)
{
	struct nfca_card_config *cfg = &test_cfgs[i];

	cfg->nfcid1_len = len;
	cfg->sens_res[0] = len == 4   ? TEST_SENS_RES_4
			   : len == 7 ? TEST_SENS_RES_7
				      : TEST_SENS_RES_10;
	cfg->sens_res[1] = 0x00;
	cfg->sel_res = sel_res;
	cfg->memory = test_memory[i];
	cfg->memory_size = TEST_MEMORY_SIZE;
	/* Any pattern; a sector of 1 KiB differs from the next, so a READ shows its sector. */
	for (size_t b = 0; b < TEST_MEMORY_SIZE; b++) {
		test_memory[i][b] = (uint8_t)(b * 7 + (b / 1024U) * 0x5BU + i * 31 + 1);
	}
}

void test_card_add(size_t i, const uint8_t *nfcid1, uint8_t len, uint8_t sel_res)
{
	memset(&test_cfgs[i], 0, sizeof(test_cfgs[i]));
	card_setup(i, len, sel_res);
	memcpy(test_cfgs[i].nfcid1, nfcid1, len);
	nfca_card_init(&test_cards[i], &test_cfgs[i]);
	zassert_ok(nfca_card_emul_attach(test_emul, &test_cards[i]));
}

void test_card_add_random(size_t i, uint32_t seed)
{
	memset(&test_cfgs[i], 0, sizeof(test_cfgs[i]));
	card_setup(i, 4, NFCA_CARD_SEL_RES_T2T);
	test_cfgs[i].random_nfcid1 = true;
	test_cfgs[i].seed = seed;
	nfca_card_init(&test_cards[i], &test_cfgs[i]);
	zassert_ok(nfca_card_emul_attach(test_emul, &test_cards[i]));
}

void test_card_fault(size_t i, const struct nfca_card_fault *fault)
{
	nfca_card_emul_set_fault(test_emul, &test_cards[i], fault);
}

void test_card_present(size_t i, bool present)
{
	nfca_card_emul_set_present(test_emul, &test_cards[i], present);
}

void test_start(void)
{
	const struct nfcs_discovery_cfg cfg = {.poll_techs = NFCS_TECH_BIT(NFCS_TECH_A)};

	zassert_ok(BE_API->discovery_start(&test_be, &cfg));
}

struct nfcs_backend_event test_wait(k_timeout_t timeout, int expect)
{
	struct nfcs_backend_event evt = {0};
	int ret = BE_API->wait_event(&test_be, &evt, timeout);

	zassert_equal(ret, expect, "wait_event() returned %d, expected %d", ret, expect);

	return evt;
}

/*
 * digital_backend.h, wait_event(), NFCS_BE_EVT_ACTIVATED: tech NFCS_TECH_A,
 * protocol NFCS_PROTO_T2T, max_xfer NFCS_DIGITAL_MAX_XFER, id the NFCID1,
 * nfcid1_0 first, id_len its length.
 */
void test_expect_activated(const struct nfcs_backend_event *evt, const uint8_t *nfcid1, uint8_t len)
{
	zassert_equal(evt->type, NFCS_BE_EVT_ACTIVATED, "event %d", evt->type);
	zassert_equal(evt->target.tech, NFCS_TECH_A);
	zassert_equal(evt->target.protocol, NFCS_PROTO_T2T);
	zassert_equal(evt->target.max_xfer, NFCS_DIGITAL_MAX_XFER);
	zassert_equal(evt->target.id_len, len, "id_len %u", evt->target.id_len);
	zassert_mem_equal(evt->target.id, nfcid1, len);
}

int test_read(uint8_t block, uint8_t *out, k_timeout_t timeout)
{
	const uint8_t cmd[] = {NFCS_DIG_T2T_READ, block};
	struct nfcs_xfer xfer = {
		.tx = cmd,
		.tx_len = sizeof(cmd),
		.rx = out,
		.rx_cap = 16,
		.timeout = timeout,
	};
	int ret = BE_API->exchange(&test_be, &xfer);

	if (ret == 0) {
		zassert_equal(xfer.rx_len, 16, "READ answer of %u bytes", xfer.rx_len);
		zassert_equal(xfer.rx_last_bits, 0);
	}

	return ret;
}

void test_stop(void)
{
	zassert_ok(BE_API->stop(&test_be));
}

enum test_cmd test_cmd_of(const struct st25r3916_emul_air_event *ev)
{
	if (ev->cmd == ST25R3916_CMD_TRANSMIT_REQA) {
		return TEST_CMD_SENS_REQ;
	}
	if (ev->cmd == ST25R3916_CMD_TRANSMIT_WUPA) {
		return TEST_CMD_ALL_REQ;
	}
	if (ev->antcl && ev->len >= 2) {
		return TEST_CMD_SDD_REQ;
	}
	if (ev->tx_crc && ev->len == 7 && ev->bytes[1] == SEL_REQ_PAR) {
		return TEST_CMD_SEL_REQ;
	}
	if (ev->tx_crc && ev->len == 2 && ev->bytes[0] == SLP_REQ_0 && ev->bytes[1] == 0) {
		return TEST_CMD_SLP_REQ;
	}

	return TEST_CMD_OTHER;
}

uint32_t test_air_count(void)
{
	return st25r3916_emul_air_count(test_emul);
}

struct st25r3916_emul_air_event test_air(uint32_t i)
{
	struct st25r3916_emul_air_event ev;

	zassert_ok(st25r3916_emul_air_get(test_emul, i, &ev), "air log event %u", i);

	return ev;
}

uint32_t test_air_frames(uint32_t from, enum test_cmd cmd)
{
	uint32_t n = 0;

	for (uint32_t i = from; i < test_air_count(); i++) {
		struct st25r3916_emul_air_event ev = test_air(i);

		if (ev.kind == ST25R3916_EMUL_AIR_FRAME && test_cmd_of(&ev) == cmd) {
			n++;
		}
	}

	return n;
}

uint32_t test_air_events(uint32_t from, uint8_t kind)
{
	uint32_t n = 0;

	for (uint32_t i = from; i < test_air_count(); i++) {
		if (test_air(i).kind == kind) {
			n++;
		}
	}

	return n;
}

/*
 * GT_A, Activity 2.3 Req 7.1.1.2 and the NOTE to Req 9.2.3.18, Table 26;
 * FDT_A,POLL,MIN, Digital 2.3 Req 6.10.3.1, Table 109, kept after every frame
 * by nfcs_dig_nfca_frame(); FDT_A,PP,SLP_REQ,MIN after SLP_REQ, Digital 2.3
 * Req 6.10.2.1, Table 109; tFIELD_OFF, Activity 2.3 Req 7.1.1.1, Table 26.
 */
void test_check_timing(uint32_t from)
{
	struct st25r3916_emul_air_event prev = {.kind = 0xFF};
	int64_t field_on = -1;
	int64_t field_off = -1;
	bool first_frame = false;

	for (uint32_t i = from; i < test_air_count(); i++) {
		struct st25r3916_emul_air_event ev = test_air(i);

		switch (ev.kind) {
		case ST25R3916_EMUL_AIR_FIELD_ON:
			if (field_off >= 0) {
				zassert_true(ev.start_us - field_off >= DOC_FIELD_OFF_US,
					     "event %u: field off for %lld us only", i,
					     ev.start_us - field_off);
			}
			field_on = ev.start_us;
			first_frame = true;
			break;
		case ST25R3916_EMUL_AIR_FIELD_OFF:
			field_off = ev.start_us;
			break;
		default:
			if (first_frame && field_on >= 0) {
				zassert_true(ev.start_us - field_on >= DOC_GT_A_US,
					     "event %u: first frame %lld us after field-on", i,
					     ev.start_us - field_on);
			} else if (prev.kind == ST25R3916_EMUL_AIR_FRAME) {
				zassert_true(prev.end_us > 0, "event %u: frame before not ended",
					     i);
				zassert_true(ev.start_us - prev.end_us >= DOC_FDT_POLL_US,
					     "event %u: %lld us after the previous frame", i,
					     ev.start_us - prev.end_us);
				if (test_cmd_of(&prev) == TEST_CMD_SLP_REQ) {
					zassert_true(ev.start_us - prev.end_us >=
							     DOC_FDT_PP_SLP_REQ_US,
						     "event %u: %lld us after a SLP_REQ", i,
						     ev.start_us - prev.end_us);
				}
			}
			first_frame = false;
			break;
		}
		prev = ev;
	}
}

uint32_t test_check_slp_req_gaps(uint32_t from)
{
	uint32_t n = 0;

	for (uint32_t i = from; i + 1 < test_air_count(); i++) {
		struct st25r3916_emul_air_event slp = test_air(i);
		struct st25r3916_emul_air_event next = test_air(i + 1);

		if (slp.kind != ST25R3916_EMUL_AIR_FRAME || test_cmd_of(&slp) != TEST_CMD_SLP_REQ ||
		    next.kind != ST25R3916_EMUL_AIR_FRAME) {
			continue;
		}
		zassert_true(slp.end_us > 0, "event %u: SLP_REQ not ended", i);
		zassert_true(next.start_us - slp.end_us >= DOC_FDT_PP_SLP_REQ_US,
			     "event %u: the next frame %lld us after the end of SLP_REQ", i + 1,
			     next.start_us - slp.end_us);
		n++;
	}

	return n;
}

static const char *const cmd_names[] = {"SENS_REQ", "ALL_REQ", "SDD_REQ",
					"SEL_REQ",  "SLP_REQ", "other"};

void test_expect_frames(uint32_t from, const enum test_cmd *seq, size_t n)
{
	size_t k = 0;

	for (uint32_t i = from; i < test_air_count(); i++) {
		struct st25r3916_emul_air_event ev = test_air(i);
		enum test_cmd c;

		if (ev.kind != ST25R3916_EMUL_AIR_FRAME) {
			continue;
		}
		c = test_cmd_of(&ev);
		zassert_true(k < n, "frame %zu (event %u, %s) after the %zu expected", k, i,
			     cmd_names[c], n);
		zassert_equal(c, seq[k], "frame %zu (event %u): %s, expected %s", k, i,
			      cmd_names[c], cmd_names[seq[k]]);
		k++;
	}
	zassert_equal(k, n, "%zu frames, expected %zu", k, n);
}

static bool odd_parity_bit(uint8_t byte)
{
	return (POPCOUNT(byte) % 2) == 0;
}

uint8_t test_last_bit(const struct st25r3916_emul_air_event *ev)
{
	uint16_t crc;

	if (ev->cmd == ST25R3916_CMD_TRANSMIT_REQA) {
		return (0x26 >> 6) & 1;
	}
	if (ev->cmd == ST25R3916_CMD_TRANSMIT_WUPA) {
		return (0x52 >> 6) & 1;
	}
	zassert_true(ev->len > 0 && ev->len <= ST25R3916_EMUL_AIR_LOG_BYTES);
	if (ev->last_bits != 0) {
		return (ev->bytes[ev->len - 1] >> (ev->last_bits - 1)) & 1;
	}
	if (ev->tx_crc) {
		crc = nfca_card_crc_a(ev->bytes, ev->len);
		return odd_parity_bit(crc >> 8);
	}

	return odd_parity_bit(ev->bytes[ev->len - 1]);
}

void test_expect_mask(const struct st25r3916_emul_air_event *ev, uint8_t last)
{
	/* TUNED in rf_st25r3916.c, the same for every frame. */
	zassert_equal(ev->mrt_fc, TEST_MASK_RX_FC,
		      "frame %02x, last bit %u: mask %u fc, not the provider's %u", ev->bytes[0],
		      last, ev->mrt_fc, TEST_MASK_RX_FC);
	zassert_equal(ev->mrt_fc % TEST_MASK_STEP_FC, 0, "frame %02x: mask %u fc, not whole steps",
		      ev->bytes[0], ev->mrt_fc);
	zassert_true(ev->mrt_fc >= TEST_MASK_MIN_FC && ev->mrt_fc <= TEST_MASK_MAX_FC,
		     "frame %02x: mask %u fc outside the chip's range", ev->bytes[0], ev->mrt_fc);
	/* An answer at FDT_A,LISTEN,MIN (Tables 19, 20) must be heard under both readings. */
	zassert_true(ev->mrt_fc < TEST_ON_TIME_EARLIEST_FC,
		     "frame %02x: mask %u fc, not before an on-time answer at %u", ev->bytes[0],
		     ev->mrt_fc, TEST_ON_TIME_EARLIEST_FC);
}

uint32_t test_chip_nrt(uint64_t wait_fc)
{
	uint64_t fc = wait_fc + TEST_RX_START_DETECT_FC;
	uint64_t n = DIV_ROUND_UP(fc, TEST_NRT_STEP_FC);

	if (n <= TEST_NRT_COUNT_MAX) {
		return (uint32_t)(n * TEST_NRT_STEP_FC);
	}

	n = MIN(DIV_ROUND_UP(fc, TEST_NRT_STEP_LONG_FC), TEST_NRT_COUNT_MAX);

	return (uint32_t)(n * TEST_NRT_STEP_LONG_FC);
}

void test_expect_nfca_timers(const struct st25r3916_emul_air_event *ev)
{
	uint8_t last = test_last_bit(ev);
	uint32_t nrt = test_chip_nrt(DOC_FDT_LISTEN(last) + TEST_NRT_MARGIN_FC);

	zassert_equal(ev->nrt_fc, nrt, "command %02x, last bit %u: no-response %u fc, want %u",
		      ev->bytes[0], last, ev->nrt_fc, nrt);
	test_expect_mask(ev, last);
}

bool test_chip_power_down(void)
{
	uint8_t op = 0;

	zassert_ok(st25r3916_emul_reg_get(test_emul, ST25R3916_REG_OPERATION_CONTROL, &op));

	return (op & ST25R3916_BIT_EN) == 0;
}

void test_expect_idle_power(void)
{
	zassert_false(st25r3916_emul_field_is_on(test_emul), "field on");
	if (IS_ENABLED(CONFIG_PM_DEVICE_RUNTIME)) {
		zassert_equal(pm_device_runtime_usage(test_chip), 0, "runtime PM usage %d",
			      pm_device_runtime_usage(test_chip));
		zassert_true(test_chip_power_down(), "chip not in Power-down");
	} else {
		zassert_false(test_chip_power_down(), "chip not in Ready mode");
	}
}

struct nfcs_digital_data *test_data(void)
{
	return test_be.data;
}

void test_late_in_tick(void)
{
	uint64_t per_tick = k_ticks_to_cyc_floor64(1);

	while ((k_cycle_get_64() % per_tick) < per_tick - per_tick / 10) {
		k_busy_wait(1);
	}
}

static bool chip_is_up;

void test_chip_up(void)
{
	/* The radio the backend polls over, as a poll starts (digital_backend.h). */
	zassert_ok(nfcs_rf_claim(test_rf));
	chip_is_up = true;
	zassert_ok(nfcs_rf_set_mode(test_rf, NFCS_RF_ROLE_POLL, NFCS_TECH_A, NFCS_BITRATE_106,
				    NFCS_BITRATE_106));
	zassert_ok(nfcs_rf_field(test_rf, true));
	k_sleep(K_USEC(DOC_GT_A_US));
}

void test_chip_down(void)
{
	if (!chip_is_up) {
		return;
	}
	chip_is_up = false;
	(void)nfcs_rf_release(test_rf);
}

bool test_period_normal(const void *state)
{
	ARG_UNUSED(state);

	return TEST_PERIOD_MS >= 100;
}

bool test_period_short(const void *state)
{
	ARG_UNUSED(state);

	return TEST_PERIOD_MS < 100;
}

void test_settle(void)
{
	k_sleep(K_USEC(MAX(TEST_PERIOD_MS * 1000LL, DOC_FIELD_OFF_US) + 500));
}

void test_before(void *fixture)
{
	/*
	 * The suites that rely on the default poll period skip in the short one,
	 * and in the start window (digital_first_find runs there).
	 */
	if (!test_period_normal(NULL) || (CONFIG_NFC_STACK_DIGITAL_POLL_START_MS != 0)) {
		ztest_test_skip();
	}
	test_before_any(fixture);
}

bool test_lpcd_active(void)
{
	return IS_ENABLED(CONFIG_NFC_STACK_POLL_LPCD) &&
	       IS_ENABLED(CONFIG_NFC_STACK_ST25R3916_WAKE_UP);
}

static void before_setup(void)
{
	(void)BE_API->stop(&test_be);
	(void)test_be2.api->stop(&test_be2);
	st25r3916_emul_listeners_clear(test_emul);
	st25r3916_emul_listeners_clear(test_emul2);
	/* The scenario's reading of where the chip's EoF ends (Kconfig, st25r3916_emul.h). */
	zassert_ok(st25r3916_emul_set_eof(test_emul, CONFIG_TEST_EOF_READING,
					  ST25R3916_EMUL_PAUSE_FC_DEFAULT));
	zassert_ok(st25r3916_emul_set_eof(test_emul2, CONFIG_TEST_EOF_READING,
					  ST25R3916_EMUL_PAUSE_FC_DEFAULT));
	st25r3916_emul_answer_clear(test_emul);
	st25r3916_emul_rf_faults(test_emul, 0);
	st25r3916_emul_fail(test_emul, 0, 0, 0);
	memset(test_cards, 0, sizeof(test_cards));
	/*
	 * A poll is due at once: the period since the last poll, tFIELD_OFF
	 * since any field-off (test_stop_polling_then_start checks the
	 * contract's own sentence on this).
	 */
	test_settle();
	st25r3916_emul_air_clear(test_emul);
	st25r3916_emul_air_clear(test_emul2);
	violations_at_start = st25r3916_emul_violations(test_emul);
	violations2_at_start = st25r3916_emul_violations(test_emul2);
}

void test_before_any(void *fixture)
{
	ARG_UNUSED(fixture);

	/*
	 * The suites below assume the radio is given back between polls
	 * (test_expect_idle_power()); with low-power card detection it is held,
	 * on purpose, and digital_lpcd is the suite that runs.
	 */
	if (test_lpcd_active()) {
		ztest_test_skip();
	}
	before_setup();
}

void test_before_lpcd(void *fixture)
{
	ARG_UNUSED(fixture);

	if (!test_lpcd_active()) {
		ztest_test_skip();
	}
	before_setup();
}

void test_after(void *fixture)
{
	ARG_UNUSED(fixture);

	st25r3916_emul_fail(test_emul, 0, 0, 0);
	st25r3916_emul_fail_write(test_emul, 0, 0, 0, 0, 0);
	st25r3916_emul_fail_cmd(test_emul, 0, 0, 0);
	st25r3916_emul_rf_faults(test_emul, 0);
	st25r3916_emul_answer_clear(test_emul);
	test_chip_down();
	(void)BE_API->stop(&test_be);
	(void)test_be2.api->stop(&test_be2);
	st25r3916_emul_listeners_clear(test_emul);
	st25r3916_emul_listeners_clear(test_emul2);
}

void test_check_violations(void)
{
	uint32_t n = st25r3916_emul_violations(test_emul) - violations_at_start;

	zassert_equal(n, 0, "%u emulator violation(s), last: %s", n,
		      st25r3916_emul_violation_reason(test_emul));
	n = st25r3916_emul_violations(test_emul2) - violations2_at_start;
	zassert_equal(n, 0, "%u violation(s) on the second chip, last: %s", n,
		      st25r3916_emul_violation_reason(test_emul2));
}

/*
 * The vectors below were written against the chip layer's frame
 * (struct st25r3916_nfca_frame), which the digital backend took before it
 * moved onto <nfc_stack/rf.h>. They are kept as they are and handed to the
 * backend's functions as the ST25R3916 radio provider hands the chip's
 * answer on (subsys/nfc_stack/rf/rf_st25r3916.c): the bits of a split byte
 * moved down to bit 0 of rx[0], the bit count taken from the bytes, and the
 * collision position counted in the answer.
 */
uint8_t test_last_bit_chip(const struct st25r3916_nfca_frame *c)
{
	static const uint8_t sens = NFCS_DIG_NFCA_SENS_REQ;
	static const uint8_t all = NFCS_DIG_NFCA_ALL_REQ;
	struct nfcs_rf_frame f = {.flags = NFCS_RF_SHORT_FRAME, .tx_bits = 7};

	switch (c->kind) {
	case ST25R3916_NFCA_TX_REQA:
		f.tx = &sens;
		break;
	case ST25R3916_NFCA_TX_WUPA:
		f.tx = &all;
		break;
	default:
		f.flags = ((c->flags & ST25R3916_NFCA_TX_CRC) != 0U) ? NFCS_RF_TX_CRC : 0U;
		f.tx = c->tx;
		f.tx_bits = 8U * c->tx_len - ((c->tx_last_bits != 0U) ? 8U - c->tx_last_bits : 0U);
		break;
	}

	return nfcs_dig_nfca_last_bit(&f);
}

int test_sdd_res_chip(uint8_t sdd[NFCS_DIG_NFCA_SDD_RES_LEN], uint8_t sent,
		      const struct st25r3916_nfca_frame *c, uint8_t *known)
{
	uint8_t shift = sent % 8U;
	uint8_t rx[NFCS_DIG_NFCA_SDD_RES_LEN + 1] = {0};
	struct nfcs_rf_frame f = {.rx = rx, .rx_cap = NFCS_DIG_NFCA_SDD_RES_LEN};
	size_t bits = 0;

	if (c->rx_len != 0U) {
		bits = 8U * c->rx_len - ((c->rx_last_bits != 0U) ? 8U - c->rx_last_bits : 0U);
	}
	if (bits > shift) {
		for (size_t i = 0; i < bits - shift; i++) {
			unsigned int from = i + shift;

			WRITE_BIT(rx[i / 8], i % 8, (c->rx[from / 8] & BIT(from % 8)) != 0);
		}
		f.rx_bits = bits - shift;
	}
	if (c->collision) {
		unsigned int at = 8U * c->collision_bytes + c->collision_bits;

		if (at < 16U + sent) {
			/* The provider reports a position inside the bits sent as damage. */
			return -EBADMSG;
		}
		f.coll_bit = (uint16_t)(at - 16U - sent);
	}

	return nfcs_dig_nfca_sdd_res(sdd, sent, &f, c->collision, known);
}

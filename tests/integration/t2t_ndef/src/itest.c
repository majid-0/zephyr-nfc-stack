/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 6.10 and 12.6 (Tables 13, 18, 22,
 *          23 and 109); NFC Forum Digital Protocol 1.0 (2010-11-17) Req 9.9.1.3 and Table 118
 *          (Type 2 waits); NFC Forum Activity 2.3 (2023-02-03) section 9.4.4; NFC Forum Type 2
 *          Tag Operation 1.1 (T2TOP, 2011-05-31) Tables 3 and 4 and Appendix B;
 *          include/nfc_stack/stack.h and rw.h (the contract under test)
 */

#include <string.h>

#include <zephyr/pm/device_runtime.h>
#include <zephyr/sys/util.h>

#include "itest.h"

#define CHIP_NODE DT_NODELABEL(nfc)

/* The application's side: one stack on the chip's node, as stack.h shows it. */
NFCS_STACK_DT_DEFINE(it_stack, CHIP_NODE);

const struct device *const it_chip = DEVICE_DT_GET(CHIP_NODE);
const struct emul *const it_emul = EMUL_DT_GET(CHIP_NODE);

struct t2t_card it_cards[2];
struct t2t_tag it_tag2;

const uint8_t it_id0[4] = {0x11, 0x22, 0x33, 0x44};
const uint8_t it_id1[7] = {0x04, 0xA1, 0xB2, 0xC3, 0xD4, 0xE5, 0xF6};

/* Lock Control and Memory Control TLVs of T2TOP Appendix B.2, and the areas they name. */
#define B2_LOCK_V0    0xE0U
#define B2_LOCK_V1    0x06U
#define B2_LOCK_V2    0x33U
#define B2_LOCK_AT    112U
#define B2_LOCK_LEN   1U
#define B2_MEM_V0     0xE1U
#define B2_MEM_V1     0x0FU
#define B2_MEM_V2     0x03U
#define B2_MEM_AT     113U
#define B2_MEM_LEN    15U
/* Lock Control and Memory Control tag field values. T2TOP Table 2. */
#define TLV_LOCK_CTRL 0x01U
#define TLV_MEM_CTRL  0x02U
/* CC2 of the static layout: 48 bytes. T2TOP Appendix B.1. */
#define B1_CC2        0x06U

static uint32_t violations_at_start;

uint8_t it_msg(unsigned int which, size_t i)
{
	/* Any bytes will do; these differ from message to message and from byte to byte. */
	return (uint8_t)(0x41U + which * 0x5BU + i * 0x0BU + (i >> 5));
}

void it_msg_fill(unsigned int which, uint8_t *buf, size_t n)
{
	for (size_t i = 0; i < n; i++) {
		buf[i] = it_msg(which, i);
	}
}

static void ndef_and_terminator(struct img *im, const uint8_t *msg, size_t n)
{
	/* 1-byte L up to 254 bytes, else 3. T2TOP section 2.3, RQ_T2T_MEM_014. */
	img_ndef(im, n <= 254U ? 1U : 3U, (uint16_t)n, msg);
	t2t_tlvs_byte(&im->s, DOC_TERMINATOR);
}

void it_img_b1(struct img *im, const uint8_t *msg, size_t n)
{
	img_start(im, B1_CC2);
	ndef_and_terminator(im, msg, n);
	img_commit(im);
}

void it_img_b2(struct img *im, uint8_t cc2, const uint8_t *msg, size_t n)
{
	img_start(im, cc2);
	img_ctrl(im, TLV_LOCK_CTRL, B2_LOCK_V0, B2_LOCK_V1, B2_LOCK_V2, B2_LOCK_AT, B2_LOCK_LEN);
	img_ctrl(im, TLV_MEM_CTRL, B2_MEM_V0, B2_MEM_V1, B2_MEM_V2, B2_MEM_AT, B2_MEM_LEN);
	ndef_and_terminator(im, msg, n);
	img_commit(im);
	/* Lock2 = 00h. T2TOP Appendix B.2. */
	tag.mem[B2_LOCK_AT] = 0x00U;
	pristine = tag;
}

void it_card_add(size_t i, const uint8_t *id, uint8_t len, struct t2t_tag *tg)
{
	zassert_ok(t2t_card_attach(it_emul, &it_cards[i], id, len, tg));
}

void it_start(void)
{
	const struct nfcs_discovery_cfg cfg = {.poll_techs = NFCS_TECH_BIT(NFCS_TECH_A)};

	zassert_ok(nfcs_start(&it_stack, &cfg));
}

const struct nfcs_target *it_find(const uint8_t *id, uint8_t len)
{
	struct nfcs_event evt = {0};
	int ret = nfcs_process(&it_stack, &evt, IT_FIND_TIMEOUT);

	zassert_ok(ret, "nfcs_process() returned %d", ret);
	zassert_equal(evt.type, NFCS_EVT_TARGET_FOUND);
	zassert_not_null(evt.target);
	zassert_equal(evt.target->tech, NFCS_TECH_A);
	zassert_equal(evt.target->protocol, NFCS_PROTO_T2T);
	if (id != NULL) {
		zassert_equal(evt.target->id_len, len, "id_len %u", evt.target->id_len);
		zassert_mem_equal(evt.target->id, id, len);
	}

	return evt.target;
}

void it_air_begin(void)
{
	st25r3916_emul_air_clear(it_emul);
	t2t_card_log_clear(it_emul, &it_cards[0]);
	t2t_card_log_clear(it_emul, &it_cards[1]);
	t2t_tag_clear_log(&tag);
	t2t_tag_clear_log(&it_tag2);
}

static struct st25r3916_emul_air_event air_event(uint32_t i)
{
	struct st25r3916_emul_air_event ev;

	zassert_ok(st25r3916_emul_air_get(it_emul, i, &ev), "air log event %u", i);

	return ev;
}

static bool is_write(const struct st25r3916_emul_air_event *ev)
{
	return ev->len == DOC_WRITE_LEN && ev->bytes[0] == DOC_WRITE;
}

/* SEL_REQ: SEL_CMD 93h, 95h or 97h, 70h, CLn and BCC, with CRC_A. Digital 2.3 Tables 13, 18. */
static bool is_sel_req(const struct st25r3916_emul_air_event *ev)
{
	return ev->cmd == ST25R3916_CMD_TRANSMIT_WITH_CRC && ev->len == 7 && ev->bytes[1] == 0x70 &&
	       (ev->bytes[0] == 0x93 || ev->bytes[0] == 0x95 || ev->bytes[0] == 0x97);
}

uint32_t it_air_recoveries(void)
{
	uint32_t n = 0;

	for (uint32_t k = 0; k < st25r3916_emul_air_count(it_emul); k++) {
		struct st25r3916_emul_air_event ev = air_event(k);

		if (ev.kind == ST25R3916_EMUL_AIR_FRAME && ev.cmd == ST25R3916_CMD_TRANSMIT_WUPA) {
			n++;
		}
	}

	return n;
}

uint32_t it_check_air(size_t i, bool writes)
{
	const struct t2t_card *c = &it_cards[i];
	int64_t prev_end = -1;
	uint32_t frames = 0;
	struct st25r3916_emul_air_event last = {0};
	bool recovering = false;

	for (uint32_t k = 0; k < st25r3916_emul_air_count(it_emul); k++) {
		struct st25r3916_emul_air_event ev = air_event(k);
		const struct t2t_card_entry *e;
		bool w;

		zassert_equal(ev.kind, ST25R3916_EMUL_AIR_FRAME, "event %u: the field changed", k);
		/* Digital 2.3 Table 109: FDT_A,POLL,MIN between frames. */
		if (prev_end >= 0) {
			zassert_true(ev.start_us - prev_end >= DOC_FDT_POLL_US,
				     "frame %u: %lld us after the previous one", k,
				     ev.start_us - prev_end);
		}
		prev_end = ev.end_us;
		/* A recovery: ALL_REQ right after a Type 2 command, then SEL_REQ frames. */
		if (ev.cmd == ST25R3916_CMD_TRANSMIT_WUPA) {
			zassert_true(frames > 0 && !recovering, "frame %u: ALL_REQ out of place",
				     k);
			recovering = true;
			continue;
		}
		if (recovering && is_sel_req(&ev)) {
			continue;
		}
		zassert_equal(ev.cmd, ST25R3916_CMD_TRANSMIT_WITH_CRC, "frame %u: command %02x", k,
			      ev.cmd);
		zassert_true(ev.tx_crc && !ev.antcl && ev.last_bits == 0,
			     "frame %u: not a standard frame with CRC_A", k);
		w = is_write(&ev);
		zassert_true((ev.len == DOC_READ_LEN && ev.bytes[0] == DOC_READ) || (writes && w),
			     "frame %u: %u bytes, %02x", k, ev.len, ev.bytes[0]);

		/* After a recovery, the same command once more (digital_backend.h, exchange()). */
		if (recovering) {
			zassert_true(ev.len == last.len &&
					     memcmp(ev.bytes, last.bytes, ev.len) == 0,
				     "frame %u: not the command before the recovery", k);
			recovering = false;
		}
		last = ev;

		/*
		 * Digital 1.0 Req 9.9.1.3, Table 118: wait FDT_T2T,x,MAX to + Delta
		 * T_POLL for the answer's first edge, which the chip's timer holds
		 * with its start-detection delay (Table 38).
		 */
		zassert_true(ev.nrt_fc - DOC_RX_START_DETECT_FC >=
					     (w ? DOC_POLL_WRITE_FC : DOC_POLL_READ_FC) &&
				     ev.nrt_fc - DOC_RX_START_DETECT_FC <=
					     (w ? DOC_POLL_WRITE_FC : DOC_POLL_READ_FC) +
						     DOC_DELTA_POLL_FC,
			     "frame %u: no-response time %u fc", k, ev.nrt_fc);

		zassert_true(frames < c->count, "frame %u: the card did not receive it", k);
		e = &c->log[frames];
		zassert_equal(e->cmd, ev.bytes[0], "frame %u: card saw %02x", k, e->cmd);
		zassert_equal(e->bno, ev.bytes[1], "frame %u: card saw block %u", k, e->bno);
		if (e->answered) {
			/* Digital 2.3 Tables 22, 23; Digital 1.0 Req 9.9.1.3, Listen Mode. */
			zassert_true(e->delay_fc >= DOC_FDT_LISTEN_MIN_FC &&
					     e->delay_fc <=
						     (w ? DOC_LISTEN_WRITE_FC : DOC_LISTEN_READ_FC),
				     "frame %u: answer after %u fc", k, e->delay_fc);
			zassert_equal(ev.outcome, ST25R3916_EMUL_AIR_RX,
				      "frame %u: answer not taken (%u)", k, ev.outcome);
			zassert_true(ev.answered != 0, "frame %u: no answer after the mask", k);
		}
		frames++;
	}
	zassert_equal(frames, c->count, "%u frames on air, the card received %u", frames, c->count);

	return frames;
}

uint32_t it_air_writes(void)
{
	uint32_t n = 0;

	for (uint32_t k = 0; k < st25r3916_emul_air_count(it_emul); k++) {
		struct st25r3916_emul_air_event ev = air_event(k);

		if (ev.kind == ST25R3916_EMUL_AIR_FRAME && is_write(&ev)) {
			n++;
		}
	}

	return n;
}

void it_check_air_writes(const struct exp_writes *x)
{
	size_t w = 0;

	for (uint32_t k = 0; k < st25r3916_emul_air_count(it_emul); k++) {
		struct st25r3916_emul_air_event ev = air_event(k);

		if (ev.kind != ST25R3916_EMUL_AIR_FRAME || !is_write(&ev)) {
			continue;
		}
		zassert_true(w < x->count, "more WRITEs on air than %zu", x->count);
		zassert_equal(ev.bytes[1], x->bno[w], "WRITE %zu on air to block %u, expected %u",
			      w, ev.bytes[1], x->bno[w]);
		zassert_mem_equal(&ev.bytes[2], x->data[w], 4, "WRITE %zu on air: data", w);
		w++;
	}
	zassert_equal(w, x->count, "%zu WRITEs on air, expected %zu", w, x->count);
}

uint32_t it_write_exchange_index(const uint8_t *msg, size_t n, uint32_t k)
{
	uint32_t writes = 0;

	replay = pristine;
	t2t_tag_clear_log(&replay);
	zassert_ok(nfcs_t2t_write_ndef(t2t_tag_exchange, &replay, msg, n), "dry run");
	for (uint32_t j = 0; j < MIN(replay.exchanges, T2T_TAG_LOG_MAX); j++) {
		if (t2t_log_is_write(&replay.log[j])) {
			if (writes == k) {
				return j;
			}
			writes++;
		}
	}
	zassert_unreachable("the dry run has no WRITE %u", k);

	return 0;
}

void it_replay_prefix(const struct exp_writes *x, size_t count)
{
	replay = pristine;
	for (size_t j = 0; j < count; j++) {
		zassert_ok(t2t_tag_apply_write(&replay, x->bno[j], x->data[j]));
	}
}

void it_expect_idle_power(void)
{
	uint8_t op = 0;

	zassert_false(st25r3916_emul_field_is_on(it_emul), "field on");
	zassert_ok(st25r3916_emul_reg_get(it_emul, ST25R3916_REG_OPERATION_CONTROL, &op));
	if (IS_ENABLED(CONFIG_PM_DEVICE_RUNTIME)) {
		zassert_equal(pm_device_runtime_usage(it_chip), 0, "runtime PM usage %d",
			      pm_device_runtime_usage(it_chip));
		zassert_equal(op & ST25R3916_BIT_EN, 0, "chip not in Power-down");
	} else {
		zassert_not_equal(op & ST25R3916_BIT_EN, 0, "chip not in Ready mode");
	}
}

void it_stop_idle(void)
{
	uint32_t n;

	zassert_ok(nfcs_stop(&it_stack));
	it_expect_idle_power();
	n = st25r3916_emul_violations(it_emul) - violations_at_start;
	zassert_equal(n, 0, "%u emulator violation(s), last: %s", n,
		      st25r3916_emul_violation_reason(it_emul));
}

void it_read_expect(const uint8_t *msg, size_t n)
{
	static uint8_t buf[IT_MSG_MAX];
	size_t len = 0;
	int ret;

	ret = nfcs_rw_read_ndef(&it_stack, buf, sizeof(buf), &len);
	zassert_ok(ret, "nfcs_rw_read_ndef() returned %d", ret);
	zassert_equal(len, n, "message of %zu bytes, expected %zu", len, n);
	zassert_mem_equal(buf, msg, n, "message");
}

static void faults_off(void)
{
	st25r3916_emul_fail(it_emul, 0, 0, 0);
	st25r3916_emul_fail_write(it_emul, 0, 0, 0, 0, 0);
	st25r3916_emul_fail_cmd(it_emul, 0, 0, 0);
	st25r3916_emul_rf_faults(it_emul, 0);
	st25r3916_emul_answer_clear(it_emul);
}

void it_before(void *fixture)
{
	ARG_UNUSED(fixture);

	(void)nfcs_stop(&it_stack);
	st25r3916_emul_listeners_clear(it_emul);
	/* The scenario's reading of where the chip's EoF ends (Kconfig, st25r3916_emul.h). */
	zassert_ok(st25r3916_emul_set_eof(it_emul, CONFIG_TEST_EOF_READING,
					  ST25R3916_EMUL_PAUSE_FC_DEFAULT));
	faults_off();
	memset(it_cards, 0, sizeof(it_cards));
	st25r3916_emul_air_clear(it_emul);
	violations_at_start = st25r3916_emul_violations(it_emul);
}

void it_after(void *fixture)
{
	ARG_UNUSED(fixture);

	faults_off();
	(void)nfcs_stop(&it_stack);
	st25r3916_emul_listeners_clear(it_emul);
}

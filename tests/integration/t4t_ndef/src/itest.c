/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 6.10, 14.8, 16.1 and 16.2
 *          (Tables 10, 17, 20, 75 to 80, 109 and 114); NFC Forum Type 4 Tag Operation 3.0
 *          (T4TOP, 2014-01-23) sections 4.2.1, 5.1.2, 5.1.2.1, 5.5.5 to 5.5.7, Tables 4, 8, 16,
 *          17, 24, 25 and 29, Appendix C;
 *          include/nfc_stack/stack.h and rw.h (the contract under test)
 */

#include <limits.h>
#include <string.h>

#include <zephyr/pm/device_runtime.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/util.h>

#include "itest.h"

#define CHIP_NODE DT_NODELABEL(nfc)

/* The application's side: one stack on the chip's node, as stack.h shows it. */
NFCS_STACK_DT_DEFINE(it_stack, CHIP_NODE);

const struct device *const it_chip = DEVICE_DT_GET(CHIP_NODE);
const struct emul *const it_emul = EMUL_DT_GET(CHIP_NODE);

struct isodep_emul_card it_card;
struct nfca_card_config it_ncfg;
struct isodep_card_config it_icfg;
struct t4t_isodep_app it_app;
struct t4t_tag it_tag;
struct t4t_tag it_pristine;

const uint8_t it_id[4] = {0x11, 0x22, 0x33, 0x44};

/* Offsets in a command APDU: P1 P2 (the file offset of ReadBinary and UpdateBinary), Le or Lc,
 * data. T4TOP Tables 16 and 24.
 */
#define APDU_OFFSET 2U
#define APDU_LEN    4U
#define APDU_DATA   5U

static uint32_t violations_at_start;

struct t4t_cc_spec it_spec_b_size(uint16_t size)
{
	struct t4t_cc_spec s = t4t_spec_b;

	s.max_size = size;

	return s;
}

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

void it_tag_setup(const struct t4t_cc_spec *spec, const uint8_t *msg, size_t n)
{
	t4t_tag_load(&it_tag, spec, 0U);
	zassert_true(n + DOC_NLEN_LEN <= it_tag.ndef_size || n == 0U, "message does not fit");
	if (n > 0U) {
		t4t_tag_set_msg(&it_tag, msg, n);
	}
	it_pristine = it_tag;
}

void it_card_add(void)
{
	memset(&it_ncfg, 0, sizeof(it_ncfg));
	memcpy(it_ncfg.nfcid1, it_id, sizeof(it_id));
	it_ncfg.nfcid1_len = sizeof(it_id);
	it_ncfg.sens_res[0] = DOC_SENS_RES_1;
	it_ncfg.sel_res = DOC_SEL_RES_T4A;
	/* it_icfg holds the default ATS from it_before(), and whatever the test changed. */
	t4t_isodep_app_init(&it_app, &it_tag, &it_icfg);
	it_icfg.app = t4t_isodep_app;
	it_icfg.app_ctx = &it_app;
	zassert_ok(isodep_card_emul_attach(it_emul, &it_card, &it_ncfg, &it_icfg));
}

void it_start(void)
{
	const struct nfcs_discovery_cfg cfg = {.poll_techs = NFCS_TECH_BIT(NFCS_TECH_A)};

	zassert_ok(nfcs_start(&it_stack, &cfg));
}

const struct nfcs_target *it_find(void)
{
	struct nfcs_event evt = {0};
	int ret = nfcs_process(&it_stack, &evt, IT_FIND_TIMEOUT);

	zassert_ok(ret, "nfcs_process() returned %d", ret);
	zassert_equal(evt.type, NFCS_EVT_TARGET_FOUND);
	zassert_not_null(evt.target);
	zassert_equal(evt.target->tech, NFCS_TECH_A);
	zassert_equal(evt.target->protocol, NFCS_PROTO_ISO_DEP, "protocol %d",
		      evt.target->protocol);
	zassert_true(evt.target->max_xfer >= DOC_T4T_CMD_MAX, "max_xfer %u", evt.target->max_xfer);
	zassert_equal(evt.target->id_len, sizeof(it_id), "id_len %u", evt.target->id_len);
	zassert_mem_equal(evt.target->id, it_id, sizeof(it_id));

	return evt.target;
}

void it_air_begin(void)
{
	st25r3916_emul_air_clear(it_emul);
	isodep_card_emul_stats_clear(it_emul, &it_card);
	t4t_tag_clear_log(&it_tag);
}

static struct st25r3916_emul_air_event air_event(uint32_t i)
{
	struct st25r3916_emul_air_event ev;

	zassert_ok(st25r3916_emul_air_get(it_emul, i, &ev), "air log event %u", i);

	return ev;
}

uint32_t it_air_frames(void)
{
	uint32_t n = 0;

	for (uint32_t k = 0; k < st25r3916_emul_air_count(it_emul); k++) {
		if (air_event(k).kind == ST25R3916_EMUL_AIR_FRAME) {
			n++;
		}
	}

	return n;
}

uint32_t it_check_air(void)
{
	const struct isodep_card_stats *s = &it_card.iso.stats;
	int64_t prev_end = -1;
	uint32_t frames = 0;

	for (uint32_t k = 0; k < st25r3916_emul_air_count(it_emul); k++) {
		struct st25r3916_emul_air_event ev = air_event(k);

		zassert_equal(ev.kind, ST25R3916_EMUL_AIR_FRAME, "event %u: the field changed", k);
		zassert_equal(ev.cmd, ST25R3916_CMD_TRANSMIT_WITH_CRC, "frame %u: command %02x", k,
			      ev.cmd);
		zassert_true(ev.tx_crc && !ev.antcl && ev.last_bits == 0,
			     "frame %u: not a standard frame with CRC_A", k);
		/* Digital 2.3 Table 109: FDT_A,POLL,MIN between frames. */
		if (prev_end >= 0) {
			zassert_true(ev.start_us - prev_end >= DOC_FDT_POLL_US,
				     "frame %u: %lld us after the previous one", k,
				     ev.start_us - prev_end);
		}
		prev_end = ev.end_us;
		zassert_equal(ev.outcome, ST25R3916_EMUL_AIR_RX, "frame %u: no answer taken (%u)",
			      k, ev.outcome);
		frames++;
	}
	zassert_equal(s->tx_errors, 0, "%u frames with a Transmission Error", s->tx_errors);
	zassert_equal(s->proto_errors, 0, "%u blocks with a Protocol Error", s->proto_errors);
	zassert_equal(s->fsc_over, 0, "%u blocks longer than FSC", s->fsc_over);
	zassert_equal(s->chain_len_bad, 0, "%u chaining blocks not of FSC", s->chain_len_bad);
	zassert_equal(s->did_nad, 0, "%u blocks with DID or NAD", s->did_nad);
	zassert_equal(s->cmd_overflow, 0);
	zassert_equal(it_tag.bad_cmds, 0, "%u commands the tag could not parse", it_tag.bad_cmds);
	zassert_equal(it_tag.buf_overlaps, 0);
	zassert_equal(it_app.errors, 0, "exchange error %d at the tag", it_app.last_ret);

	return frames;
}

const struct t4t_log_entry *it_tag_entry(unsigned int k)
{
	zassert_true(k < it_tag.exchanges, "tag exchange %u of %u", k, it_tag.exchanges);
	zassert_true(k < T4T_TAG_LOG_MAX, "tag exchange %u not logged", k);

	return &it_tag.log[k];
}

static void expect_ok(const struct t4t_log_entry *e, unsigned int k)
{
	zassert_equal(e->ret, 0, "tag exchange %u returned %d", k, e->ret);
	zassert_equal(e->sw, T4T_TAG_SW_OK, "tag exchange %u: SW %04x", k, e->sw);
}

unsigned int it_check_reads(size_t n, uint16_t mle)
{
	const size_t piece = MIN((size_t)mle, (size_t)DOC_PIECE_MAX);
	unsigned int first = UINT_MAX;
	unsigned int reads = 0;
	size_t next = DOC_NLEN_LEN;

	/* The reads of the NDEF file come after its select (T4TOP sections 5.5.5, 5.5.6). */
	for (unsigned int k = 0; k < it_tag.exchanges; k++) {
		if (it_tag_entry(k)->kind == T4T_CMD_SELECT_FILE) {
			first = k + 1U;
		}
	}
	zassert_true(first < it_tag.exchanges, "no ReadBinary after a file select");
	/* NLEN first: offset 0000h, 2 bytes. T4TOP section 5.5.6, read procedure item 1. */
	zassert_true(t4t_log_is_read(it_tag_entry(first), 0x0000U, DOC_NLEN_LEN),
		     "first read of the NDEF file is not of NLEN");
	expect_ok(it_tag_entry(first), first);
	for (unsigned int k = first + 1U; k < it_tag.exchanges; k++) {
		const struct t4t_log_entry *e = it_tag_entry(k);
		uint16_t off;
		uint8_t le;

		zassert_equal(e->kind, T4T_CMD_READ, "exchange %u is not a ReadBinary", k);
		off = sys_get_be16(&e->tx[APDU_OFFSET]);
		le = e->tx[APDU_LEN];
		zassert_true(t4t_log_is_read(e, off, le), "exchange %u is not as Table 16", k);
		zassert_equal(off, next, "read %u at offset %u, %zu expected", reads, off, next);
		zassert_true(le >= 1U && le <= piece, "read %u of %u bytes, MLe %u", reads, le,
			     mle);
		expect_ok(e, k);
		next += le;
		reads++;
	}
	zassert_equal(next, n + DOC_NLEN_LEN, "reads end at offset %zu, the message at %zu", next,
		      n + DOC_NLEN_LEN);
	zassert_equal(it_tag.reads_past_end, 0);
	zassert_equal(it_tag.reads_over_mle, 0);

	return reads;
}

unsigned int it_check_updates(const uint8_t *msg, size_t n, uint16_t mlc)
{
	static const uint8_t zero[DOC_NLEN_LEN];
	const size_t piece = MIN((size_t)mlc, (size_t)DOC_PIECE_MAX);
	uint8_t nlen[DOC_NLEN_LEN];
	unsigned int first = UINT_MAX;
	unsigned int last = 0;
	unsigned int updates = 0;
	size_t next = DOC_NLEN_LEN;

	sys_put_be16((uint16_t)n, nlen);
	for (unsigned int k = 0; k < it_tag.exchanges; k++) {
		if (it_tag_entry(k)->kind == T4T_CMD_UPDATE) {
			first = MIN(first, k);
			last = k;
			updates++;
		}
	}
	zassert_true(updates >= 3U, "%u UpdateBinary commands", updates);
	/* rw.h: NLEN to 0000h first, NLEN set by the last UpdateBinary (section 5.5.7). */
	zassert_true(t4t_log_is_update(it_tag_entry(first), 0x0000U, zero, sizeof(zero)),
		     "first UpdateBinary does not set NLEN 0000h");
	expect_ok(it_tag_entry(first), first);
	zassert_true(t4t_log_is_update(it_tag_entry(last), 0x0000U, nlen, sizeof(nlen)),
		     "last UpdateBinary does not set NLEN %zu", n);
	expect_ok(it_tag_entry(last), last);
	for (unsigned int k = first + 1U; k < last; k++) {
		const struct t4t_log_entry *e = it_tag_entry(k);
		uint16_t off;
		uint8_t lc;

		zassert_equal(e->kind, T4T_CMD_UPDATE, "exchange %u between the NLEN updates", k);
		off = sys_get_be16(&e->tx[APDU_OFFSET]);
		lc = e->tx[APDU_LEN];
		zassert_equal(off, next, "UpdateBinary at offset %u, %zu expected", off, next);
		zassert_true(lc >= 1U && lc <= piece, "UpdateBinary of %u bytes, MLc %u", lc, mlc);
		zassert_true(next - DOC_NLEN_LEN + lc <= n, "UpdateBinary past the message");
		zassert_true(t4t_log_is_update(e, off, &msg[next - DOC_NLEN_LEN], lc),
			     "UpdateBinary at offset %u: not the message's bytes", off);
		expect_ok(e, k);
		next += lc;
	}
	zassert_equal(next, n + DOC_NLEN_LEN, "message written to offset %zu of %zu", next,
		      n + DOC_NLEN_LEN);
	zassert_equal(it_tag.updates_over_mlc, 0);
	zassert_equal(it_tag.updates_past_end, 0);

	return updates;
}

void it_expect_file(const uint8_t *msg, size_t n)
{
	zassert_equal(t4t_tag_nlen(&it_tag), n, "NLEN %u, %zu expected", t4t_tag_nlen(&it_tag), n);
	zassert_mem_equal(&it_tag.ndef[DOC_NLEN_LEN], msg, n, "message on the tag");
	zassert_mem_equal(&it_tag.ndef[DOC_NLEN_LEN + n], &it_pristine.ndef[DOC_NLEN_LEN + n],
			  sizeof(it_tag.ndef) - DOC_NLEN_LEN - n, "bytes after the message");
	zassert_mem_equal(it_tag.cc, it_pristine.cc, sizeof(it_tag.cc), "CC file changed");
}

void it_expect_unchanged(void)
{
	zassert_mem_equal(it_tag.ndef, it_pristine.ndef, sizeof(it_tag.ndef), "NDEF file changed");
	zassert_mem_equal(it_tag.cc, it_pristine.cc, sizeof(it_tag.cc), "CC file changed");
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
	memset(&it_card, 0, sizeof(it_card));
	memset(&it_icfg, 0, sizeof(it_icfg));
	isodep_card_ats_default(&it_icfg.ats);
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

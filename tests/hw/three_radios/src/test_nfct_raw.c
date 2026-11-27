/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 6.3.3 (odd parity), 6.6
 *          (SENS_RES, the NFCID1 size; ALL_REQ), 6.7 (SDD_REQ, SEL_REQ, BCC), 6.8 (SEL_RES, Table
 *          20), 6.9 (SLP_REQ) and 6.10.1 (FDT_A); NFC Forum Activity 2.3 Req 7.1.1.2 (GT_A); NFC
 *          Forum Type 2 Tag Operation 1.1 (2011-05-31) section 6.1 (READ, command 30h); ISO/IEC
 *          14443-3:2018 annex B (CRC_A)
 */

/*
 * The NFCT presenting a raw NFC-A card (caller parity) and a frame card with the same answer,
 * read by the ST25R3916 and by the PN7160: the table of which reader finds which card.
 *
 * A cell is a card kind (frame, raw), a SEL_RES (00h, and 08h when
 * CONFIG_NFC_STACK_NFCT_SELRES_RFU lets the NFCT present it) and a reader, each card with a
 * 7-byte NFCID1, so that two neighbouring cells differ in one thing only; one more cell has the
 * raw card with SEL_RES 00h and a 4-byte NFCID1, read by the ST25R3916. Three rounds per cell. A
 * round: the card starts, the reader polls NFC-A and must find it within 5 s, then ten READs, each
 * answered with the 16 bytes; then the reader and the card stop. For the PN7160 on a card with
 * SEL_RES 08h only the find counts and the READs are printed (the controller may take such a card
 * on an interface of its own). A failed round prints its cell, round and what failed, and the next
 * round runs, so that one run shows the whole table. A card start that returns -EIO is VOID: an
 * earlier stop left the NFCT stuck, and the case ends there.
 *
 * A second case drives the ST25R3916's radio directly (rf.h) for what the stack's readers never
 * send: a frame with a wrong parity bit, one with a wrong CRC_A, and SLP_REQ then ALL_REQ in the
 * same field, sent by the test itself.
 *
 * Helpers and suite are those of test_paths.c. The name puts it after every other case.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/devicetree.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>
#include <zephyr/sys/util.h>
#include <zephyr/ztest.h>

#include <nfc_stack/ce.h>
#include <nfc_stack/rf.h>
#include <nfc_stack/rw.h>
#include <nfc_stack/stack.h>

extern struct nfcs_stack hw_st_stack;
extern struct nfcs_stack hw_nci_stack;
extern struct nfcs_stack hw_nfct_stack;
extern const struct nfcs_discovery_cfg hw_poll_a;

int hw_emu_start(unsigned int slot, struct nfcs_stack *stack,
		 const struct nfcs_ce_profile *profile);
int hw_emu_stop(unsigned int slot);
void hw_skip_without_digital(void);
int hw_exchange(struct nfcs_stack *reader, const uint8_t *tx, size_t tx_len, uint8_t *rx,
		size_t rx_cap, size_t *rx_len, int timeout_ms);

#define RAW_ROUNDS   3
#define RAW_READS    10
#define RAW_FIND_MS  5000
#define RAW_STEP_MS  50
#define RAW_READ_MS  500
#define RAW_MAX_CELL 9

/* READ of block 0 (T2TOP 6.1) and the 16 bytes every card here answers. */
static const uint8_t rd_cmd[2] = {0x30, 0x00};
static const uint8_t rd_block[16] = {0xB0, 0xB1, 0xB2, 0xB3, 0xB4, 0xB5, 0xB6, 0xB7,
				     0xB8, 0xB9, 0xBA, 0xBB, 0xBC, 0xBD, 0xBE, 0xBF};

/* CRC_A of ISO/IEC 14443-3 annex B: initial value 6363h, polynomial 8408h (reflected). */
static uint16_t crc_a(const uint8_t *data, size_t len)
{
	uint16_t crc = 0x6363U;

	for (size_t i = 0U; i < len; i++) {
		crc ^= data[i];
		for (uint8_t b = 0U; b < 8U; b++) {
			crc = ((crc & 1U) != 0U) ? (uint16_t)((crc >> 1) ^ 0x8408U)
						 : (uint16_t)(crc >> 1);
		}
	}
	return crc;
}

static enum nfcs_ce_action frame_rd(void *user, const uint8_t *cmd, size_t cmd_len, uint8_t *rsp,
				    size_t rsp_cap, size_t *rsp_bits)
{
	ARG_UNUSED(user);

	if ((cmd_len < sizeof(rd_cmd)) || (cmd[0] != rd_cmd[0]) || (rsp_cap < sizeof(rd_block))) {
		return NFCS_CE_SILENT;
	}
	memcpy(rsp, rd_block, sizeof(rd_block));
	*rsp_bits = 8U * sizeof(rd_block);
	return NFCS_CE_SEND;
}

/* The 16 bytes and their CRC_A, each byte followed by its odd parity bit. */
static enum nfcs_ce_action raw_rd(void *user, const uint8_t *cmd, const uint8_t *cmd_par,
				  size_t cmd_bits, uint8_t *rsp, uint8_t *rsp_par, size_t rsp_cap,
				  size_t *rsp_bits)
{
	const size_t n = sizeof(rd_block) + 2U;
	uint16_t crc;

	ARG_UNUSED(user);
	ARG_UNUSED(cmd_par);

	if ((cmd_bits < 32U) || (cmd[0] != rd_cmd[0]) || (rsp_cap < n)) {
		return NFCS_CE_SILENT;
	}
	memcpy(rsp, rd_block, sizeof(rd_block));
	crc = crc_a(rsp, sizeof(rd_block));
	rsp[sizeof(rd_block)] = (uint8_t)(crc & 0xFFU);
	rsp[sizeof(rd_block) + 1U] = (uint8_t)(crc >> 8);
	memset(rsp_par, 0, DIV_ROUND_UP(n, 8U));
	for (size_t i = 0U; i < n; i++) {
		if ((POPCOUNT(rsp[i]) & 1U) == 0U) {
			rsp_par[i / 8U] |= (uint8_t)BIT(i % 8U);
		}
	}
	*rsp_bits = 8U * n;
	return NFCS_CE_SEND;
}

/* SENS_RES 44h 00h: double-size NFCID1; 04h 00h: single size (Digital 2.3 section 6.6). */
#define RID7(sel, b1)                                                                              \
	{.sens_res = {0x44, 0x00},                                                                 \
	 .sel_res = (sel),                                                                         \
	 .nfcid1_len = 7U,                                                                         \
	 .nfcid1 = {0x04, (b1), 0x2B, 0x3B, 0x4B, 0x5B, 0x6B}}

static const struct nfcs_listen_a frame00_id = RID7(0x00, 0x41);
static const struct nfcs_listen_a raw00_id = RID7(0x00, 0x42);
static const struct nfcs_listen_a raw00_4_id = {
	.sens_res = {0x04, 0x00},
	.sel_res = 0x00,
	.nfcid1_len = 4U,
	.nfcid1 = {0x1C, 0x45, 0x56, 0x67},
};
NFCS_CE_FRAME_A_DEFINE(hw_rawt_frame00, &frame00_id, frame_rd, NULL);
NFCS_CE_RAW_A_DEFINE(hw_rawt_raw00, &raw00_id, raw_rd, NULL);
NFCS_CE_RAW_A_DEFINE(hw_rawt_raw00_4, &raw00_4_id, raw_rd, NULL);

#if defined(CONFIG_NFC_STACK_NFCT_SELRES_RFU)
static const struct nfcs_listen_a frame08_id = RID7(0x08, 0x43);
static const struct nfcs_listen_a raw08_id = RID7(0x08, 0x44);
NFCS_CE_FRAME_A_DEFINE(hw_rawt_frame08, &frame08_id, frame_rd, NULL);
NFCS_CE_RAW_A_DEFINE(hw_rawt_raw08, &raw08_id, raw_rd, NULL);
#endif

struct raw_cell {
	const char *name;
	const struct nfcs_ce_profile *profile;
	bool pn;
	/* The READs count (not for the PN7160 on SEL_RES 08h). */
	bool reads;
	int found;
	int read;
};

static struct raw_cell cells[RAW_MAX_CELL];
static size_t cell_count;

static void cell_add(const char *name, const struct nfcs_ce_profile *profile, bool pn, bool reads)
{
	zassert_true(cell_count < RAW_MAX_CELL);
	cells[cell_count] =
		(struct raw_cell){.name = name, .profile = profile, .pn = pn, .reads = reads};
	cell_count++;
}

/* Polls until the first target or RAW_FIND_MS. 1 found, 0 not, or the reader's error. */
static int raw_find(struct nfcs_stack *reader, int *ms)
{
	int64_t t0 = k_uptime_get();
	struct nfcs_event evt = {0};
	int ret;

	while ((k_uptime_get() - t0) < RAW_FIND_MS) {
		ret = nfcs_process(reader, &evt, K_MSEC(RAW_STEP_MS));
		if ((ret == 0) && (evt.type == NFCS_EVT_TARGET_FOUND)) {
			*ms = (int)(k_uptime_get() - t0);
			return 1;
		}
		if ((ret != 0) && (ret != -EAGAIN)) {
			*ms = (int)(k_uptime_get() - t0);
			return ret;
		}
	}
	*ms = (int)(k_uptime_get() - t0);
	return 0;
}

/* The ten READs; the count of READs answered with the 16 bytes. Prints the first that fails. */
static int raw_reads(struct raw_cell *c, int round, struct nfcs_stack *reader)
{
	uint8_t rx[32];
	size_t rx_len = 0U;
	int ok = 0;

	for (int n = 0; n < RAW_READS; n++) {
		int ret = hw_exchange(reader, rd_cmd, sizeof(rd_cmd), rx, sizeof(rx), &rx_len,
				      RAW_READ_MS);

		if ((ret == 0) && (rx_len >= sizeof(rd_block)) &&
		    (memcmp(rx, rd_block, sizeof(rd_block)) == 0)) {
			ok++;
		} else {
			printk("NOTE nfct_raw %s round %d: READ %d returned %d, %zu bytes\n",
			       c->name, round, n, ret, rx_len);
		}
	}
	return ok;
}

/* One round of a cell. false: VOID, the case ends. */
static bool raw_round(struct raw_cell *c, int round)
{
	struct nfcs_stack *reader = c->pn ? &hw_nci_stack : &hw_st_stack;
	int start = hw_emu_start(0U, &hw_nfct_stack, c->profile);
	int ms = 0;
	int find;
	int reads = 0;
	int rstop;
	int cstop;

	if (start == -EIO) {
		(void)hw_emu_stop(0U);
		printk("NOTE nfct_raw VOID: %s round %d, card start -5\n", c->name, round);
		return false;
	}
	if (start != 0) {
		(void)hw_emu_stop(0U);
		printk("NOTE nfct_raw %s round %d FAIL: card start %d\n", c->name, round, start);
		return true;
	}
	zassert_ok(nfcs_start(reader, &hw_poll_a));
	find = raw_find(reader, &ms);
	if (find == 1) {
		c->found++;
		reads = raw_reads(c, round, reader);
		if (reads == RAW_READS) {
			c->read++;
		}
		(void)nfcs_rw_release(reader, NFCS_RELEASE_DROP);
	}
	rstop = nfcs_stop(reader);
	cstop = hw_emu_stop(0U);
	printk("NOTE nfct_raw %s round %d: %s after %d ms (%d), READs %d of %d, reader stop %d, "
	       "card stop %d\n",
	       c->name, round, (find == 1) ? "found" : "NOT FOUND", ms, find, reads, RAW_READS,
	       rstop, cstop);
	return true;
}

/*
 * Cells: frame and raw, SEL_RES 00h (and 08h with the option), ST25R3916 and PN7160, three rounds
 * each; the raw card with a 4-byte NFCID1 under the ST25R3916. Passes when every round of every
 * cell finds the card and reads it ten times (only the find on the PN7160 with SEL_RES 08h).
 */
ZTEST(three_radios_paths, test_zzzzzzz_nfct_raw_card_found_by_st25r)
{
	bool all = true;
	bool rfu = IS_ENABLED(CONFIG_NFC_STACK_NFCT_SELRES_RFU);

	hw_skip_without_digital();
	cell_count = 0U;
	cell_add("frame/00h/st25r3916", &hw_rawt_frame00, false, true);
	cell_add("raw/00h/st25r3916", &hw_rawt_raw00, false, true);
	cell_add("frame/00h/pn7160", &hw_rawt_frame00, true, true);
	cell_add("raw/00h/pn7160", &hw_rawt_raw00, true, true);
	cell_add("raw/00h/4-byte/st25r3916", &hw_rawt_raw00_4, false, true);
#if defined(CONFIG_NFC_STACK_NFCT_SELRES_RFU)
	cell_add("frame/08h/st25r3916", &hw_rawt_frame08, false, true);
	cell_add("raw/08h/st25r3916", &hw_rawt_raw08, false, true);
	cell_add("frame/08h/pn7160", &hw_rawt_frame08, true, false);
	cell_add("raw/08h/pn7160", &hw_rawt_raw08, true, false);
#endif
	printk("NOTE nfct_raw: %zu cells, %d rounds each, SELRES_RFU %d\n", cell_count, RAW_ROUNDS,
	       (int)rfu);
	for (size_t i = 0U; i < cell_count; i++) {
		for (int round = 1; round <= RAW_ROUNDS; round++) {
			if (!raw_round(&cells[i], round)) {
				ztest_test_skip();
			}
		}
	}
	for (size_t i = 0U; i < cell_count; i++) {
		const struct raw_cell *c = &cells[i];
		bool pass = (c->found == RAW_ROUNDS) && (!c->reads || (c->read == RAW_ROUNDS));

		printk("NOTE nfct_raw cell %s: found %d of %d, read %d of %d%s: %s\n", c->name,
		       c->found, RAW_ROUNDS, c->read, RAW_ROUNDS, c->reads ? "" : " (printed only)",
		       pass ? "PASS" : "FAIL");
		all = all && pass;
	}
	zassert_true(all, "a cell failed (NOTE nfct_raw cell lines)");
}

/* ---- the raw card under frames a reader of the stack never sends ------------------------- */

/* Chosen: above GT_A (Activity 2.3 Req 7.1.1.2) and above the card's software answer time. */
#define PROBE_GT_MS     6
#define PROBE_FWT_FC    100000U
/* Collision resolution answers at FDT_A (Digital 2.3 section 6.10.1); chosen with margin. */
#define PROBE_COLRES_FC 4096U

static const struct nfcs_rf *const probe_rf = NFCS_RF_DT_GET(DT_NODELABEL(nfc_st));

static int probe_tx(uint32_t flags, const uint8_t *tx, size_t tx_bits, const uint8_t *tx_par,
		    uint32_t fwt_fc, uint8_t *rx, size_t rx_cap, uint8_t *rx_par, size_t *rx_bits)
{
	struct nfcs_rf_frame f = {
		.flags = flags,
		.tx = tx,
		.tx_bits = tx_bits,
		.tx_par = tx_par,
		.fwt_fc = fwt_fc,
		.rx = rx,
		.rx_cap = rx_cap,
		.rx_par = rx_par,
	};
	int ret = nfcs_rf_transceive(probe_rf, &f);

	*rx_bits = f.rx_bits;
	return ret;
}

/* Odd parity of each byte of @p b (Digital 2.3 section 6.3.3), packed as rf.h lays it out. */
static void probe_parity(const uint8_t *b, size_t n, uint8_t *par)
{
	memset(par, 0, DIV_ROUND_UP(n, 8U));
	for (size_t i = 0U; i < n; i++) {
		if ((POPCOUNT(b[i]) & 1U) == 0U) {
			par[i / 8U] |= (uint8_t)BIT(i % 8U);
		}
	}
}

/*
 * ALL_REQ and the two cascade levels of the 7-byte NFCID1 of raw00_id (Digital 2.3 sections 6.6.2,
 * 6.7, 6.8): 0 when the card is selected.
 */
static int probe_select(void)
{
	const uint8_t *id = raw00_id.nfcid1;
	const uint8_t all_req = 0x52U;
	uint8_t cl1[7] = {0x93, 0x70, 0x88, id[0], id[1], id[2], 0U};
	uint8_t cl2[7] = {0x95, 0x70, id[3], id[4], id[5], id[6], 0U};
	uint8_t rx[4];
	size_t bits = 0U;
	int ret;

	cl1[6] = (uint8_t)(0x88U ^ id[0] ^ id[1] ^ id[2]);
	cl2[6] = (uint8_t)(id[3] ^ id[4] ^ id[5] ^ id[6]);
	ret = probe_tx(NFCS_RF_SHORT_FRAME, &all_req, 7U, NULL, PROBE_COLRES_FC, rx, sizeof(rx),
		       NULL, &bits);
	if ((ret != 0) || (bits != 16U)) {
		printk("NOTE nfct_raw probe: ALL_REQ %d, %zu bits\n", ret, bits);
		return (ret != 0) ? ret : -EPROTO;
	}
	ret = probe_tx(NFCS_RF_TX_CRC | NFCS_RF_RX_CRC, cl1, 8U * sizeof(cl1), NULL,
		       PROBE_COLRES_FC, rx, sizeof(rx), NULL, &bits);
	if ((ret != 0) || (bits != 8U)) {
		printk("NOTE nfct_raw probe: SEL_REQ CL1 %d, %zu bits\n", ret, bits);
		return (ret != 0) ? ret : -EPROTO;
	}
	ret = probe_tx(NFCS_RF_TX_CRC | NFCS_RF_RX_CRC, cl2, 8U * sizeof(cl2), NULL,
		       PROBE_COLRES_FC, rx, sizeof(rx), NULL, &bits);
	if ((ret != 0) || (bits != 8U)) {
		printk("NOTE nfct_raw probe: SEL_REQ CL2 %d, %zu bits\n", ret, bits);
		return (ret != 0) ? ret : -EPROTO;
	}
	return 0;
}

/*
 * A READ sent with caller parity, its 4 bytes as given in @p cmd (with or without a valid CRC_A),
 * with odd parity except the bits set in @p flip. True when the card answered with the 16 bytes.
 */
static bool probe_read(const char *what, const uint8_t cmd[4], uint8_t flip)
{
	uint8_t par[1];
	uint8_t rx[24];
	uint8_t rx_par[3];
	size_t bits = 0U;
	int ret;
	bool ok;

	probe_parity(cmd, 4U, par);
	par[0] ^= flip;
	ret = probe_tx(NFCS_RF_CALLER_PARITY, cmd, 32U, par, PROBE_FWT_FC, rx, sizeof(rx), rx_par,
		       &bits);
	ok = (ret == 0) && (bits >= (8U * sizeof(rd_block))) &&
	     (memcmp(rx, rd_block, sizeof(rd_block)) == 0);
	printk("NOTE nfct_raw probe: %s: %d, %zu bits: %s\n", what, ret, bits,
	       ok ? "answered" : "no answer");
	return ok;
}

/*
 * The raw card on the NFCT, the ST25R3916 as a direct user of its radio (rf.h): selected, then a
 * READ with good parity, one with a wrong parity bit, one whose CRC_A is wrong, each followed by a
 * good READ; then SLP_REQ, and ALL_REQ and selection again in the same field, three times, each
 * followed by a good READ. A card that stays selected answers every READ it is given (the handler
 * answers any frame that starts with 30h): the line of each frame says whether it did. Passes when
 * every good READ and every selection is answered.
 */
ZTEST(three_radios_paths, test_zzzzzzzz_nfct_raw_frames_of_a_direct_st25r)
{
	const uint8_t good[4] = {0x30, 0x00, 0x02, 0xA8};
	const uint8_t bad_crc[4] = {0x30, 0x00, 0x02, 0xA9};
	const uint8_t slp_req[2] = {0x50, 0x00};
	size_t bits = 0U;
	bool all = true;
	int ret;

	hw_skip_without_digital();
	zassert_equal(crc_a(rd_cmd, sizeof(rd_cmd)), 0xA802U);
	zassert_true(nfcs_rf_has(probe_rf, NFCS_RF_FEAT_POLL_CALLER_PARITY));
	ret = hw_emu_start(0U, &hw_nfct_stack, &hw_rawt_raw00);
	if (ret == -EIO) {
		printk("NOTE nfct_raw probe VOID: card start -5\n");
		(void)hw_emu_stop(0U);
		ztest_test_skip();
	}
	zassert_ok(ret);
	zassert_ok(nfcs_rf_claim(probe_rf));
	ret = nfcs_rf_set_mode(probe_rf, NFCS_RF_ROLE_POLL, NFCS_TECH_A, NFCS_BITRATE_106,
			       NFCS_BITRATE_106);
	if (ret == 0) {
		ret = nfcs_rf_field(probe_rf, true);
	}
	if (ret == 0) {
		k_msleep(PROBE_GT_MS);
		ret = probe_select();
		printk("NOTE nfct_raw probe: selected: %d\n", ret);
	}
	if (ret == 0) {
		all = probe_read("READ, good parity", good, 0U) && all;
		(void)probe_read("READ, parity bit of byte 0 wrong", good, 0x01U);
		all = probe_read("READ, good parity, after it", good, 0U) && all;
		(void)probe_read("READ, CRC_A wrong", bad_crc, 0U);
		all = probe_read("READ, good parity, after that", good, 0U) && all;
		for (int n = 0; n < 3; n++) {
			ret = probe_tx(NFCS_RF_TX_CRC | NFCS_RF_NO_RX, slp_req, 16U, NULL, 0U, NULL,
				       0U, NULL, &bits);
			printk("NOTE nfct_raw probe: SLP_REQ %d: %d\n", n, ret);
			ret = probe_select();
			printk("NOTE nfct_raw probe: selected again after SLP_REQ %d: %d\n", n,
			       ret);
			all = (ret == 0) && probe_read("READ after the selection", good, 0U) && all;
		}
	} else {
		all = false;
	}
	(void)nfcs_rf_field(probe_rf, false);
	(void)nfcs_rf_release(probe_rf);
	zassert_ok(hw_emu_stop(0U));
	printk("NOTE nfct_raw probe: %s\n", all ? "PASS" : "FAIL");
	zassert_true(all, "a good READ or a selection was not answered");
}

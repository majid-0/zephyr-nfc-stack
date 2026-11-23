/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 6.3, 6.10, 14.6, 16.1, 16.2
 *          (Tables 20, 54 to 56, 60, 77)
 */

#include <string.h>

#include <zephyr/sys/util.h>

#include <nfc_stack/drivers/st25r3916.h>

#include "isodep_fixture.h"

struct isodep_emul_card iso_cards[ISO_CARDS];
struct nfca_card_config iso_ncfg[ISO_CARDS];
struct isodep_card_config iso_cfg[ISO_CARDS];
struct iso_app iso_apps[ISO_CARDS];

/* Digital 2.3 Tables 56 and 60: 0h to Ch; Dh to Fh are RFU (0 here). */
const uint16_t doc_frame_size[16] = {16,  24,  32,   40,   48,   64, 96, 128,
				     256, 512, 1024, 2048, 4096, 0,  0,  0};

uint16_t iso_reader_fsc(uint8_t fsci)
{
	/* Req 14.6.2.14: an RFU FSCI is read as Ch. */
	uint8_t c = MIN(fsci & 0x0FU, 0x0CU);

	return MIN(doc_frame_size[c], TEST_ISO_FSC_CAP);
}

uint8_t iso_pattern(size_t card, size_t i)
{
	return (uint8_t)(i * 13U + card * 101U + 7U);
}

static size_t app(void *ctx, const uint8_t *cmd, size_t len, uint8_t *ans, size_t cap)
{
	struct iso_app *a = ctx;
	size_t card = (size_t)(a - iso_apps);
	size_t n;

	a->calls++;
	a->cmd_len = MIN(len, sizeof(a->cmd));
	memcpy(a->cmd, cmd, a->cmd_len);
	if (a->len == ISO_APP_ECHO) {
		n = MIN(len, cap);
		memcpy(ans, cmd, n);
		return n;
	}
	n = MIN(a->len, cap);
	for (size_t i = 0; i < n; i++) {
		ans[i] = iso_pattern(card, i);
	}

	return n;
}

static void setup(size_t i, uint8_t len, uint8_t sel_res)
{
	memset(&iso_ncfg[i], 0, sizeof(iso_ncfg[i]));
	memset(&iso_cfg[i], 0, sizeof(iso_cfg[i]));
	memset(&iso_apps[i], 0, sizeof(iso_apps[i]));
	iso_ncfg[i].nfcid1_len = len;
	iso_ncfg[i].sens_res[0] = len == 4   ? TEST_SENS_RES_4
				  : len == 7 ? TEST_SENS_RES_7
					     : TEST_SENS_RES_10;
	iso_ncfg[i].sel_res = sel_res;
	isodep_card_ats_default(&iso_cfg[i].ats);
	iso_apps[i].len = ISO_APP_ECHO;
	iso_cfg[i].app = app;
	iso_cfg[i].app_ctx = &iso_apps[i];
}

void iso_card_add(size_t i, const uint8_t *nfcid1, uint8_t len, uint8_t sel_res)
{
	setup(i, len, sel_res);
	memcpy(iso_ncfg[i].nfcid1, nfcid1, len);
	zassert_ok(isodep_card_emul_attach(test_emul, &iso_cards[i], &iso_ncfg[i], &iso_cfg[i]));
}

void iso_card_add_random(size_t i, uint32_t seed)
{
	setup(i, 4, DOC_SEL_RES_T4A);
	iso_ncfg[i].random_nfcid1 = true;
	iso_ncfg[i].seed = seed;
	zassert_ok(isodep_card_emul_attach(test_emul, &iso_cards[i], &iso_ncfg[i], &iso_cfg[i]));
}

void iso_fault(size_t i, const struct isodep_card_fault *fault)
{
	isodep_card_emul_set_fault(test_emul, &iso_cards[i], fault);
}

void iso_fault2(size_t i, const struct isodep_card_fault *fault)
{
	isodep_card_emul_set_fault2(test_emul, &iso_cards[i], fault);
}

void iso_present(size_t i, bool present)
{
	nfca_card_emul_set_present(test_emul, &iso_cards[i].card, present);
	if (!present) {
		isodep_card_reset(&iso_cards[i].iso);
	}
}

void iso_clear(size_t i)
{
	isodep_card_emul_stats_clear(test_emul, &iso_cards[i]);
}

const struct isodep_card_stats *iso_stats(size_t i)
{
	return &iso_cards[i].iso.stats;
}

uint32_t iso_log_count(size_t i)
{
	return iso_cards[i].iso.log_count;
}

const struct isodep_card_log_entry *iso_log_at(size_t i, uint32_t k)
{
	uint32_t n = iso_log_count(i);
	const struct isodep_card_log_entry *e;

	zassert_true(k < n, "card %u: log entry %u of %u", (unsigned int)i, k, n);
	e = isodep_card_log(&iso_cards[i].iso, n - 1U - k);
	zassert_not_null(e, "card %u: log entry %u dropped", (unsigned int)i, k);

	return e;
}

void iso_expect_log(size_t i, uint32_t from, const struct iso_frame *frames, size_t n)
{
	zassert_equal(iso_log_count(i) - from, n, "card %u: %u frames logged, %u expected",
		      (unsigned int)i, iso_log_count(i) - from, (unsigned int)n);
	for (size_t k = 0; k < n; k++) {
		const struct isodep_card_log_entry *e = iso_log_at(i, from + k);
		uint16_t crc = nfca_card_crc_a(frames[k].bytes, frames[k].len);

		zassert_equal(e->tx, frames[k].card, "frame %u: %s expected", (unsigned int)k,
			      frames[k].card ? "the card's" : "the reader's");
		zassert_equal(e->len, frames[k].len + 2U, "frame %u: %u bytes, %u expected",
			      (unsigned int)k, e->len, frames[k].len + 2U);
		for (size_t b = 0; b < frames[k].len; b++) {
			zassert_equal(e->bytes[b], frames[k].bytes[b],
				      "frame %u byte %u: %02x, %02x expected", (unsigned int)k,
				      (unsigned int)b, e->bytes[b], frames[k].bytes[b]);
		}
		zassert_equal(e->bytes[frames[k].len], crc & 0xFF, "frame %u CRC_A1",
			      (unsigned int)k);
		zassert_equal(e->bytes[frames[k].len + 1U], crc >> 8, "frame %u CRC_A2",
			      (unsigned int)k);
	}
}

void iso_expect_dead(size_t i)
{
	static uint8_t cmd[300];
	static uint8_t rx[300];
	uint32_t mark = test_air_count();
	uint32_t log = iso_log_count(i);

	memset(cmd, 0x5D, sizeof(cmd));
	zassert_equal(iso_xchg(cmd, 1, rx, sizeof(rx), NULL, K_MSEC(200)), -EPROTO,
		      "an exchange on an ended session");
	zassert_equal(iso_xchg(cmd, sizeof(cmd), rx, sizeof(rx), NULL, K_MSEC(200)), -EPROTO,
		      "a chained exchange on an ended session");
	zassert_equal(iso_air_frames(mark), 0, "%u frames sent on an ended session",
		      iso_air_frames(mark));
	zassert_equal(iso_log_count(i), log, "the card received a frame");
}

uint32_t iso_deselects_on_air(uint32_t from)
{
	uint32_t n = 0;

	for (uint32_t i = from; i < test_air_count(); i++) {
		struct st25r3916_emul_air_event ev = test_air(i);

		if (ev.kind == ST25R3916_EMUL_AIR_FRAME && ev.tx_crc && ev.len == 1 &&
		    ev.bytes[0] == 0xC2) {
			n++;
		}
	}

	return n;
}

void iso_expect_activated(const struct nfcs_backend_event *evt, const uint8_t *nfcid1, uint8_t len)
{
	zassert_equal(evt->type, NFCS_BE_EVT_ACTIVATED, "event %d", evt->type);
	zassert_equal(evt->target.tech, NFCS_TECH_A);
	zassert_equal(evt->target.protocol, NFCS_PROTO_ISO_DEP, "protocol %d",
		      evt->target.protocol);
	/* digital_isodep.h, NFCS_DIG_ISODEP_MAX_XFER: 512, CHOSEN. */
	zassert_equal(evt->target.max_xfer, 512, "max_xfer %u", (unsigned int)evt->target.max_xfer);
	zassert_equal(evt->target.id_len, len, "id_len %u", evt->target.id_len);
	zassert_mem_equal(evt->target.id, nfcid1, len);
}

void iso_activate_be(const uint8_t *nfcid1, uint8_t len)
{
	struct nfcs_backend_event evt;

	test_start();
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	iso_expect_activated(&evt, nfcid1, len);
}

int iso_xchg(const uint8_t *tx, size_t tx_len, uint8_t *rx, size_t rx_cap, size_t *rx_len,
	     k_timeout_t timeout)
{
	struct nfcs_xfer xfer = {
		.tx = tx,
		.tx_len = tx_len,
		.rx = rx,
		.rx_cap = rx_cap,
		.timeout = timeout,
	};
	int ret = BE_API->exchange(&test_be, &xfer);

	if (ret == 0) {
		zassert_equal(xfer.rx_last_bits, 0, "rx_last_bits %u", xfer.rx_last_bits);
		if (rx_len != NULL) {
			*rx_len = xfer.rx_len;
		}
	}

	return ret;
}

uint32_t iso_chip_nrt(uint32_t fc)
{
	return test_chip_nrt(fc);
}

uint32_t iso_air_frames(uint32_t from)
{
	return test_air_events(from, ST25R3916_EMUL_AIR_FRAME);
}

uint32_t iso_air_frame(uint32_t from, uint32_t k)
{
	for (uint32_t i = from; i < test_air_count(); i++) {
		if (test_air(i).kind == ST25R3916_EMUL_AIR_FRAME) {
			if (k == 0U) {
				return i;
			}
			k--;
		}
	}
	zassert_unreachable("no frame %u from air log event %u", k, from);

	return 0;
}

uint8_t iso_last_bit(const uint8_t *payload, size_t len)
{
	uint16_t crc = nfca_card_crc_a(payload, len);

	return (POPCOUNT(crc >> 8) % 2) == 0 ? 1 : 0;
}

/* Digital 2.3 Req 6.10.1.5, as test_expect_mask(). */
void iso_expect_mask(const struct st25r3916_emul_air_event *ev, uint8_t last_bit)
{
	test_expect_mask(ev, last_bit);
}

int64_t iso_fc_us_floor(uint64_t fc)
{
	return (int64_t)(fc * 1000000U / 13560000U);
}

int64_t iso_fc_us_ceil(uint64_t fc)
{
	return (int64_t)DIV_ROUND_UP(fc * 1000000U, 13560000U);
}

void iso_before(void *fixture)
{
	test_before(fixture);
	memset(iso_cards, 0, sizeof(iso_cards));
}

void iso_before_any(void *fixture)
{
	test_before_any(fixture);
	memset(iso_cards, 0, sizeof(iso_cards));
}

void iso_after(void *fixture)
{
	test_after(fixture);
}

uint32_t iso_rats_on_air(uint32_t from, bool nre)
{
	uint32_t n = 0;

	for (uint32_t i = from; i < test_air_count(); i++) {
		struct st25r3916_emul_air_event ev = test_air(i);

		if (ev.kind == ST25R3916_EMUL_AIR_FRAME && ev.tx_crc && ev.len == 2 &&
		    ev.bytes[0] == 0xE0 && ev.bytes[1] == 0x80 &&
		    (!nre || ev.outcome == ST25R3916_EMUL_AIR_NRE)) {
			n++;
		}
	}

	return n;
}

uint8_t iso_candidate(bool isodep)
{
	const struct nfcs_digital_data *d = test_data();

	for (uint8_t i = 0; i < d->count; i++) {
		uint8_t sel = d->devs[i].sel_res;
		/* Digital 2.3 Table 20: b3 0, and b6 set (ISO-DEP) or b7 b6 00b (Type 2). */
		bool iso = (sel & BIT(2)) == 0 && (sel & BIT(5)) != 0;
		bool t2 = (sel & BIT(2)) == 0 && (sel & (BIT(6) | BIT(5))) == 0;

		if ((isodep && iso) || (!isodep && t2)) {
			return i;
		}
	}
	zassert_unreachable("no %s candidate among %u", isodep ? "ISO-DEP" : "Type 2", d->count);

	return 0;
}

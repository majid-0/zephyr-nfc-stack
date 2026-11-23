/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Type 2 Tag Operation 1.1 (2011-05-31) sections 2.1, 2.3 and 6.1 (memory,
 *          NDEF Message TLV, CC); NFC Forum Type 4 Tag Operation 3.0 (2014-01-23) section 4.3
 *          (NLEN); NFC Forum Digital Protocol 2.3 (2021-08-03) Tables 10 and 20; NFC Forum
 *          NDEF 1.0 section 3.2 and RTD Text 1.0 section 3 (the record of the cases)
 */

/*
 * An application's test: the stack reads and writes NDEF on card models in
 * the field of each emulated reader of the image, the same card on both.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/device.h>
#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include <nfc_stack/rw.h>
#include <nfc_stack/stack.h>
#include <nfc_stack/test/card_model.h>

#define FIND_TIMEOUT K_SECONDS(5)
#define NONE_TIMEOUT K_MSEC(300)

NFCS_STACK_DT_DEFINE(st_stack, DT_NODELABEL(nfc_st));
NFCS_STACK_DT_DEFINE(nci_stack, DT_NODELABEL(nfc_nci));

struct reader {
	const char *name;
	struct nfcs_stack *stack;
	const struct device *dev;
};

static const struct reader readers[] = {
	{"st25r3916b", &st_stack, DEVICE_DT_GET(DT_NODELABEL(nfc_st))},
	{"pn7160", &nci_stack, DEVICE_DT_GET(DT_NODELABEL(nfc_nci))},
};

/* A Text record "hi", language "en": NDEF 1.0 section 3.2, RTD Text 1.0 section 3. */
static const uint8_t msg_hi[] = {0xD1, 0x01, 0x05, 0x54, 0x02, 0x65, 0x6E, 0x68, 0x69};
static const uint8_t msg_new[] = {0xD1, 0x01, 0x07, 0x54, 0x02, 0x65,
				  0x6E, 0x6E, 0x65, 0x77, 0x21};

static const struct nfcs_card_model_a t2_id = {
	.sens_res = {0x44, 0x00}, /* double-size NFCID1 (Digital 2.3 Table 10) */
	.sel_res = 0x00,          /* Type 2 tag (Table 20) */
	.nfcid1 = {0x04, 0x21, 0x32, 0x43, 0x54, 0x65, 0x76},
	.nfcid1_len = 7,
};
static const struct nfcs_card_model_a t4_id = {
	.sens_res = {0x44, 0x00},
	.sel_res = 0x20, /* ISO-DEP (Table 20) */
	.nfcid1 = {0x04, 0x31, 0x42, 0x53, 0x64, 0x75, 0x86},
	.nfcid1_len = 7,
	.fwi = 8,
};

static struct nfcs_card_model card;
static uint8_t t2_mem[64];
static uint8_t t4_file[128];
static struct nfcs_card_model_t4t t4;

static void image_load(void)
{
	(void)memset(t2_mem, 0, sizeof(t2_mem));
	(void)memcpy(t2_mem, t2_id.nfcid1, 3);
	(void)memcpy(&t2_mem[4], &t2_id.nfcid1[3], 4);
	/* CC: mapping 1.0, 48 bytes of data area, read and write. T2TOP Table 4. */
	t2_mem[12] = 0xE1;
	t2_mem[13] = 0x10;
	t2_mem[14] = 0x06;
	t2_mem[15] = 0x00;
	/* NDEF Message TLV, then the Terminator TLV. T2TOP section 2.3. */
	t2_mem[16] = 0x03;
	t2_mem[17] = sizeof(msg_hi);
	(void)memcpy(&t2_mem[18], msg_hi, sizeof(msg_hi));
	t2_mem[18 + sizeof(msg_hi)] = 0xFE;
	zassert_ok(nfcs_card_model_init_t2t(&card, &t2_id, t2_mem, sizeof(t2_mem), false));
}

static void file_load(bool read_only)
{
	(void)memset(t4_file, 0, sizeof(t4_file));
	t4_file[1] = sizeof(msg_hi); /* NLEN */
	(void)memcpy(&t4_file[2], msg_hi, sizeof(msg_hi));
	zassert_ok(nfcs_card_model_t4t_init(&t4, t4_file, sizeof(t4_file), read_only));
	zassert_ok(nfcs_card_model_init_apdu(&card, &t4_id, nfcs_card_model_t4t_apdu, &t4));
}

static const struct nfcs_target *find(const struct reader *r, const struct nfcs_card_model_a *a,
				      enum nfcs_protocol proto)
{
	const struct nfcs_discovery_cfg cfg = {.poll_techs = NFCS_TECH_BIT(NFCS_TECH_A)};
	struct nfcs_event evt = {0};
	int ret;

	zassert_ok(nfcs_card_model_place(r->dev, &card), "%s", r->name);
	zassert_ok(nfcs_start(r->stack, &cfg), "%s", r->name);
	ret = nfcs_process(r->stack, &evt, FIND_TIMEOUT);
	zassert_ok(ret, "%s: nfcs_process: %d", r->name, ret);
	zassert_equal(evt.type, NFCS_EVT_TARGET_FOUND, "%s: event %d", r->name, evt.type);
	zassert_equal(evt.target->tech, NFCS_TECH_A);
	zassert_equal(evt.target->protocol, proto, "%s: protocol %d", r->name,
		      evt.target->protocol);
	zassert_equal(evt.target->id_len, a->nfcid1_len);
	zassert_mem_equal(evt.target->id, a->nfcid1, a->nfcid1_len);
	return evt.target;
}

static void read_expect(const struct reader *r, const uint8_t *msg, size_t n)
{
	uint8_t buf[64];
	size_t len = 0U;
	int ret = nfcs_rw_read_ndef(r->stack, buf, sizeof(buf), &len);

	zassert_ok(ret, "%s: nfcs_rw_read_ndef: %d", r->name, ret);
	zassert_equal(len, n, "%s: %u bytes", r->name, (unsigned int)len);
	zassert_mem_equal(buf, msg, n);
}

static void end(const struct reader *r)
{
	zassert_ok(nfcs_stop(r->stack), "%s", r->name);
	zassert_ok(nfcs_card_model_remove(r->dev));
}

ZTEST(card_model_ndef, test_t2t_read_on_each_reader)
{
	ARRAY_FOR_EACH_PTR(readers, r) {
		struct nfcs_card_model_stats st;

		image_load();
		(void)find(r, &t2_id, NFCS_PROTO_T2T);
		read_expect(r, msg_hi, sizeof(msg_hi));
		end(r);
		nfcs_card_model_stats_get(&card, &st);
		zassert_true(st.commands >= 1U, "%s: %u commands", r->name, st.commands);
		zassert_true(st.activations >= 1U);
	}
}

ZTEST(card_model_ndef, test_t2t_write_on_each_reader)
{
	ARRAY_FOR_EACH_PTR(readers, r) {
		int ret;

		image_load();
		(void)find(r, &t2_id, NFCS_PROTO_T2T);
		ret = nfcs_rw_write_ndef(r->stack, msg_new, sizeof(msg_new));
		zassert_ok(ret, "%s: nfcs_rw_write_ndef: %d", r->name, ret);
		read_expect(r, msg_new, sizeof(msg_new));
		end(r);
		zassert_equal(t2_mem[16], 0x03);
		zassert_equal(t2_mem[17], sizeof(msg_new), "%s", r->name);
		zassert_mem_equal(&t2_mem[18], msg_new, sizeof(msg_new));
	}
}

ZTEST(card_model_ndef, test_t4t_read_on_each_reader)
{
	ARRAY_FOR_EACH_PTR(readers, r) {
		struct nfcs_card_model_stats st;

		file_load(false);
		(void)find(r, &t4_id, NFCS_PROTO_ISO_DEP);
		read_expect(r, msg_hi, sizeof(msg_hi));
		end(r);
		nfcs_card_model_stats_get(&card, &st);
		zassert_true(st.commands >= 4U, "%s: %u APDUs", r->name, st.commands);
	}
}

ZTEST(card_model_ndef, test_t4t_write_on_each_reader)
{
	ARRAY_FOR_EACH_PTR(readers, r) {
		int ret;

		file_load(false);
		(void)find(r, &t4_id, NFCS_PROTO_ISO_DEP);
		ret = nfcs_rw_write_ndef(r->stack, msg_new, sizeof(msg_new));
		zassert_ok(ret, "%s: nfcs_rw_write_ndef: %d", r->name, ret);
		read_expect(r, msg_new, sizeof(msg_new));
		end(r);
		zassert_equal(t4_file[0], 0x00);
		zassert_equal(t4_file[1], sizeof(msg_new), "%s", r->name);
		zassert_mem_equal(&t4_file[2], msg_new, sizeof(msg_new));
		zassert_true(nfcs_card_model_t4t_updates(&t4) >= 2U);
	}
}

ZTEST(card_model_ndef, test_t4t_read_only_refuses_write)
{
	ARRAY_FOR_EACH_PTR(readers, r) {
		file_load(true);
		(void)find(r, &t4_id, NFCS_PROTO_ISO_DEP);
		zassert_not_ok(nfcs_rw_write_ndef(r->stack, msg_new, sizeof(msg_new)), "%s",
			       r->name);
		end(r);
		zassert_equal(t4_file[1], sizeof(msg_hi));
	}
}

ZTEST(card_model_ndef, test_empty_antenna_finds_nothing)
{
	const struct nfcs_discovery_cfg cfg = {.poll_techs = NFCS_TECH_BIT(NFCS_TECH_A)};

	ARRAY_FOR_EACH_PTR(readers, r) {
		struct nfcs_event evt = {0};

		zassert_ok(nfcs_card_model_remove(r->dev));
		zassert_ok(nfcs_start(r->stack, &cfg));
		zassert_equal(nfcs_process(r->stack, &evt, NONE_TIMEOUT), -EAGAIN, "%s",
			      r->name);
		zassert_ok(nfcs_stop(r->stack));
	}
}

ZTEST(card_model_ndef, test_silent_card_fails_the_read)
{
	ARRAY_FOR_EACH_PTR(readers, r) {
		uint8_t buf[64];
		size_t len = 0U;
		int ret;

		file_load(false);
		(void)find(r, &t4_id, NFCS_PROTO_ISO_DEP);
		/* The NDEF Tag Application Select goes through; then nothing answers. */
		nfcs_card_model_fault(&card, NFCS_CARD_MODEL_FAULT_SILENT, 1U, 0U);
		ret = nfcs_rw_read_ndef(r->stack, buf, sizeof(buf), &len);
		zassert_true(ret < 0, "%s: %d", r->name, ret);
		end(r);
	}
}

static void after(void *f)
{
	ARG_UNUSED(f);
	ARRAY_FOR_EACH_PTR(readers, r) {
		(void)nfcs_stop(r->stack);
		(void)nfcs_card_model_remove(r->dev);
	}
}

ZTEST_SUITE(card_model_ndef, NULL, NULL, NULL, after, NULL);

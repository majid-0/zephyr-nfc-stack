/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Type 4 Tag Operation 3.0 (T4TOP, 2014-01-23) sections 5.1, 5.1.1,
 *          5.1.2.1 to 5.1.2.3, 5.2, 5.4, 5.4.1 to 5.4.3, 5.5.1 to 5.5.6, Tables 4 to 6, 8,
 *          10 to 17, 20 to 23, 29 to 31, Appendices C, D, E.1, F;
 *          subsys/nfc_stack/tag/t4t.h
 */

/* nfcs_t4t_detect(): the procedure of T4TOP section 5.5.1 as t4t.h orders it. */

#include <errno.h>
#include <string.h>

#include <zephyr/sys/byteorder.h>
#include <zephyr/ztest.h>

#include "common.h"

static struct nfcs_t4t_tag info;

static int detect(void)
{
	memset(&info, 0xA5, sizeof(info));

	return nfcs_t4t_detect(t4t_tag_exchange, &tag, &info);
}

/* Load the Appendix C tag with one CC byte changed. */
static void load_b_with(size_t off, uint8_t v)
{
	t4t_tag_load_b(&tag);
	tag.cc[off] = v;
}

ZTEST(t4t_detect, test_appendix_c_command_for_command)
{
	t4t_tag_load_b(&tag);
	zassert_ok(detect());

	/* Appendix E.1: five commands, in this order, and nothing else. */
	zassert_equal(tag.exchanges, 5U);
	check_detect_cmds(&tag, 0U, 0xE104);
	check_xfers(&tag);
	for (unsigned int k = 0U; k < 5U; k++) {
		zassert_equal(tag.log[k].sw, 0x9000, "exchange %u", k);
	}

	/* Table 29 and Table 30. */
	zassert_equal(info.cc.cclen, 0x000F);
	zassert_equal(info.cc.version, 0x20);
	zassert_equal(info.cc.mle, 59);
	zassert_equal(info.cc.mlc, 52);
	zassert_equal(info.cc.fid, 0xE104);
	zassert_equal(info.cc.max_size, 50);
	zassert_equal(info.cc.read_access, 0x00);
	zassert_equal(info.cc.write_access, 0x00);
	zassert_equal(info.nlen, 3U);

	/* t4t.h: on 0 the NDEF file was the last file selected. */
	zassert_equal(tag.sel, T4T_SEL_NDEF);
}

ZTEST(t4t_detect, test_every_tag_variant)
{
	for (size_t v = 0U; v < variant_count; v++) {
		t4t_tag_load_b(&tag);
		variants[v].apply(&tag);
		zassert_ok(detect(), "variant %s", variants[v].name);
		zassert_equal(tag.exchanges, 5U, "variant %s", variants[v].name);
		check_detect_cmds(&tag, 0U, 0xE104);
		check_xfers(&tag);
		zassert_equal(info.nlen, 3U);
		zassert_equal(tag.sel, T4T_SEL_NDEF, "variant %s", variants[v].name);
	}
}

ZTEST(t4t_detect, test_fields_are_stored)
{
	struct t4t_cc_spec s = {
		.cclen = 0xFFFE,
		.version = 0x2F,
		.mle = 0xFFFF,
		.mlc = 0x0001,
		.t = 0x04,
		.l = 0x06,
		.fid = 0x0001,
		.max_size = 0xFFFE,
		.read_access = 0x00,
		.write_access = 0xFF,
	};

	/* Every field at an edge of its range (Table 4, section 5.1.2.1). */
	t4t_tag_load(&tag, &s, 0U);
	t4t_tag_set_nlen(&tag, 0xFFFC);
	zassert_ok(detect());
	check_detect_cmds(&tag, 0U, 0x0001);
	zassert_equal(info.cc.cclen, 0xFFFE);
	zassert_equal(info.cc.version, 0x2F);
	zassert_equal(info.cc.mle, 0xFFFF);
	zassert_equal(info.cc.mlc, 0x0001);
	zassert_equal(info.cc.fid, 0x0001);
	zassert_equal(info.cc.max_size, 0xFFFE);
	zassert_equal(info.cc.read_access, 0x00);
	zassert_equal(info.cc.write_access, 0xFF);
	/* Section 5.5.1 item 7: NLEN = max - 2 is a message. */
	zassert_equal(info.nlen, 0xFFFC);
}

ZTEST(t4t_detect, test_no_application)
{
	/* Section 5.5.1 item 2; t4t.h step 1: -ENOENT after one exchange. */
	t4t_tag_load_b(&tag);
	tag.app_present = false;
	zassert_equal(detect(), -ENOENT);
	zassert_equal(tag.exchanges, 1U);
	zassert_true(t4t_log_is_select_app(&tag.log[0]));

	/* Appendix F tag (1.0 only): t4t.h: -ENOENT, the 1.0 select is never sent. */
	t4t_tag_load_b(&tag);
	tag.app_present = false;
	tag.app_v1 = true;
	zassert_equal(detect(), -ENOENT);
	zassert_equal(tag.exchanges, 1U);
	zassert_equal(tag.selects_v1, 0U);
}

ZTEST(t4t_detect, test_cc_file_missing_or_unreadable)
{
	/* Section 5.5.1 item 4; Table 15 6A82h; t4t.h step 2: -EPROTO after two. */
	t4t_tag_load_b(&tag);
	tag.cc_present = false;
	zassert_equal(detect(), -EPROTO);
	zassert_equal(tag.exchanges, 2U);

	/* Section 5.5.4 item 3: the CC read fails (no read access); t4t.h step 3: -EPROTO. */
	t4t_tag_load_b(&tag);
	tag.cc_readable = false;
	zassert_equal(detect(), -EPROTO);
	zassert_equal(tag.exchanges, 3U);
}

ZTEST(t4t_detect, test_a_cc_file_shorter_than_15_bytes)
{
	/* t4t.h step 3: not 15 data bytes is -EPROTO; a file of 14 bytes answers 14 or refuses. */
	t4t_tag_load_b(&tag);
	tag.cc_size = 14U;
	zassert_equal(detect(), -EPROTO);
	zassert_equal(tag.exchanges, 3U);

	t4t_tag_load_b(&tag);
	tag.cc_size = 14U;
	tag.read_past_end = T4T_READ_PAST_REFUSE;
	zassert_equal(detect(), -EPROTO);
	zassert_equal(tag.exchanges, 3U);
}

ZTEST(t4t_detect, test_cc_rejections)
{
	static const struct {
		size_t off;
		uint8_t v;
		int want;
		const char *what;
	} cases[] = {
		/* Table 4 (CCLEN). */
		{1, 0x0E, -EPROTO, "CCLEN 000Eh"},
		{1, 0x00, -EPROTO, "CCLEN 0000h"},
		/* Table 5 cases 4 and 3; 30h is mapping 3.0 (section 5.1.1), see below. */
		{2, 0x10, -ENOTSUP, "version 1.0"},
		{2, 0x30, -ENOTSUP, "version 3.0"},
		{2, 0x00, -ENOTSUP, "version 0.0"},
		{2, 0xF2, -ENOTSUP, "version 15.2"},
		/* Table 4 (MLe, MLc). */
		{4, 0x0E, -EPROTO, "MLe 000Eh"},
		{6, 0x00, -EPROTO, "MLc 0000h"},
		/* RQ_T4T_NDA_006; section 5.1.2.1: T 04h, L 06h. */
		{7, 0x05, -EPROTO, "T 05h"},
		{8, 0x05, -EPROTO, "L 05h"},
		{8, 0xFF, -EPROTO, "L FFh"},
		/* Section 5.1.2.1, file identifier: E103h (the CC itself), with E1h kept. */
		{10, 0x03, -EPROTO, "fid E103h"},
		{10, 0x02, -EPROTO, "fid E102h"},
		/* Section 5.1.2.1, maximum NDEF file size. */
		{12, 0x04, -EPROTO, "size 0004h"},
		/* Any size to FFFEh, also past what 255-byte pieces reach (t4t.h parse step 7). */
		{11, 0xFF, 0, "size FF32h"},
	};

	for (size_t k = 0U; k < ARRAY_SIZE(cases); k++) {
		int want = cases[k].want;

		load_b_with(cases[k].off, cases[k].v);
		zassert_equal(detect(), want, "%s", cases[k].what);
		/* t4t.h step 4: the parse comes after the CC read, before the NDEF select. */
		zassert_equal(tag.exchanges, (want == 0) ? 5U : 3U, "%s", cases[k].what);
		check_xfers(&tag);
	}

	/* Reserved identifiers 0000h, 3F00h, 3FFFh, FFFFh. */
	static const uint16_t fids[] = {0x0000, 0x3F00, 0x3FFF, 0xFFFF};

	for (size_t k = 0U; k < ARRAY_SIZE(fids); k++) {
		t4t_tag_load_b(&tag);
		sys_put_be16(fids[k], &tag.cc[9]);
		zassert_equal(detect(), -EPROTO, "fid %04x", fids[k]);
		zassert_equal(tag.exchanges, 3U);
		/* Size FFFFh. */
		t4t_tag_load_b(&tag);
		sys_put_be16(0xFFFF, &tag.cc[11]);
		zassert_equal(detect(), -EPROTO);
	}
}

ZTEST(t4t_detect, test_a_tag_of_mapping_3)
{
	/*
	 * T4TOP 3.0 section 5.1.1 specifies mapping versions 2.0 and 3.0; this
	 * layer reads mapping 2.x only (t4t.h "Scope", NFCDevVNo 2.0). A tag of
	 * major version 3, its CC as 3.0 describes it, is then Table 5 case 3:
	 * the device SHALL reject it. t4t.h: -ENOTSUP from the version check
	 * (cc_parse step 2), before the Extended NDEF File Control TLV
	 * (section 5.1.2.3) is looked at, after the one CC read of 15 bytes;
	 * the NDEF file is never selected. Both tag field values the document
	 * gives the TLV, and three minor versions.
	 */
	static const uint8_t versions[] = {0x30, 0x31, 0x3F};
	static const uint8_t ts[] = {0x04, 0x06};

	for (size_t v = 0U; v < ARRAY_SIZE(versions); v++) {
		for (size_t k = 0U; k < ARRAY_SIZE(ts); k++) {
			load_mapping_3(versions[v], ts[k]);
			zassert_equal(detect(), -ENOTSUP, "version %02x T %02x", versions[v],
				      ts[k]);
			zassert_equal(tag.exchanges, 3U, "version %02x T %02x", versions[v], ts[k]);
			zassert_true(t4t_log_is_read(&tag.log[2], 0x0000U, 0x0FU));
			check_xfers(&tag);
		}
	}
}

ZTEST(t4t_detect, test_every_minor_version_and_every_major)
{
	for (uint32_t v = 0U; v <= 0xFFU; v++) {
		load_b_with(2, (uint8_t)v);
		zassert_equal(detect(), ((v >> 4) == 2U) ? 0 : -ENOTSUP, "version %02x", v);
	}
}

ZTEST(t4t_detect, test_read_access_every_value)
{
	/*
	 * Section 5.5.1 item 6, RQ_T4T_NDA_052 item 2; t4t.h step 5: read access
	 * not 00h (RFU, proprietary) is -ENOENT, before the NDEF select: no
	 * NDEF data for this reader. Every valid state has read access 00h
	 * (RQ_T4T_NDA_011 to RQ_T4T_NDA_013); t4t.h follows that normative text
	 * where the second NOTE of section 5.1.2.1 says such a value is not an
	 * invalid state.
	 */
	for (uint32_t r = 0U; r <= 0xFFU; r++) {
		load_b_with(13, (uint8_t)r);
		tag.read_access_enforced = false;
		zassert_equal(detect(), (r == 0U) ? 0 : -ENOENT, "read access %02x", r);
		zassert_equal(tag.exchanges, (r == 0U) ? 5U : 3U, "read access %02x", r);
	}
}

ZTEST(t4t_detect, test_write_access_is_not_judged)
{
	/*
	 * t4t.h nfcs_t4t_detect() step 5: write access is not judged, so every
	 * value is detected. The procedure of section 5.5.1 names read access
	 * only. With read access 00h and NLEN 0003h the tag is READ/WRITE for
	 * write access 00h (RQ_T4T_NDA_012) and READ-ONLY for every other
	 * value, FFh, RFU 01h to 7Fh and proprietary 80h to FEh alike
	 * (RQ_T4T_NDA_013: write access different from 00h); the first NOTE of
	 * section 5.1.2.1 has its message read.
	 */
	for (uint32_t w = 0U; w <= 0xFFU; w++) {
		load_b_with(14, (uint8_t)w);
		zassert_ok(detect(), "write access %02x", w);
		zassert_equal(info.cc.write_access, w);
	}
}

ZTEST(t4t_detect, test_ndef_file_missing)
{
	/* RQ_T4T_NDA_007, _008, Table 23 6A82h; t4t.h step 6: -EPROTO after four exchanges. */
	t4t_tag_load_b(&tag);
	tag.ndef_present = false;
	zassert_equal(detect(), -EPROTO);
	zassert_equal(tag.exchanges, 4U);

	/* The CC names a file the tag does not have. */
	t4t_tag_load_b(&tag);
	sys_put_be16(0x1234, &tag.cc[9]);
	zassert_equal(detect(), -EPROTO);
	zassert_equal(tag.exchanges, 4U);
	zassert_true(t4t_log_is_select_file(&tag.log[3], 0x1234));
}

ZTEST(t4t_detect, test_p2_of_the_file_selects)
{
	/*
	 * t4t.h: P2 0Ch for both file selects; a tag that takes only 00h fails
	 * with -EPROTO and no second select is sent. The CC select already
	 * uses 0Ch (Table 13), so such a tag fails there if it applies the rule
	 * to the CC file too.
	 */
	t4t_tag_load_b(&tag);
	tag.p2_ndef = T4T_P2_ONLY_00;
	zassert_equal(detect(), -EPROTO);
	zassert_equal(tag.exchanges, 4U);
	zassert_equal(tag.selects, 3U, "no second NDEF select");

	t4t_tag_load_b(&tag);
	tag.p2_cc = T4T_P2_ONLY_00;
	tag.p2_ndef = T4T_P2_ONLY_00;
	zassert_equal(detect(), -EPROTO);
	zassert_equal(tag.exchanges, 2U);

	t4t_tag_load_b(&tag);
	tag.p2_cc = T4T_P2_ONLY_0C;
	tag.p2_ndef = T4T_P2_ONLY_0C;
	zassert_ok(detect());
}

ZTEST(t4t_detect, test_nlen_against_the_file_size)
{
	static const struct {
		uint16_t max_size;
		uint16_t nlen;
		int want;
	} cases[] = {
		/* Section 5.5.1 item 7: 0000h is no message (0, t4t.h), up to max - 2. */
		{50, 0x0000, 0},
		{50, 0x0001, 0},
		{50, 48, 0},
		{50, 49, -EPROTO},
		{50, 50, -EPROTO},
		{50, 0xFFFF, -EPROTO},
		{5, 3, 0},
		{5, 4, -EPROTO},
		{0xFFFE, 0xFFFC, 0},
		{0xFFFE, 0xFFFD, -EPROTO},
		/* Table 8: FFFFh is RFU. */
		{0xFFFE, 0xFFFF, -EPROTO},
	};

	for (size_t k = 0U; k < ARRAY_SIZE(cases); k++) {
		struct t4t_cc_spec s = spec_with(59, 52, cases[k].max_size);

		t4t_tag_load(&tag, &s, 0U);
		t4t_tag_set_nlen(&tag, cases[k].nlen);
		zassert_equal(detect(), cases[k].want, "size %u NLEN %u", cases[k].max_size,
			      cases[k].nlen);
		zassert_equal(tag.exchanges, 5U);
		if (cases[k].want == 0) {
			zassert_equal(info.nlen, cases[k].nlen);
		}
	}
}

ZTEST(t4t_detect, test_an_ndef_file_shorter_than_nlen)
{
	/* t4t.h step 7: not 2 data bytes is -EPROTO. */
	t4t_tag_load_b(&tag);
	tag.ndef_size = 1U;
	zassert_equal(detect(), -EPROTO);
	zassert_equal(tag.exchanges, 5U);
}

ZTEST(t4t_detect, test_order_of_the_checks)
{
	/* CC broken and read access FFh: the parse (step 4) before read access (step 5). */
	load_b_with(13, 0xFF);
	tag.cc[1] = 0x0E;
	zassert_equal(detect(), -EPROTO);
	load_b_with(13, 0xFF);
	tag.cc[2] = 0x30;
	zassert_equal(detect(), -ENOTSUP);

	/* CCLEN broken and the version too: CCLEN first (t4t.h cc_parse step 1). */
	load_b_with(1, 0x0E);
	tag.cc[2] = 0x10;
	zassert_equal(detect(), -EPROTO);

	/* The version wrong and MLe too: the version (step 2) first. */
	load_b_with(2, 0x10);
	tag.cc[4] = 0x00;
	zassert_equal(detect(), -ENOTSUP);

	/* Read access FFh and the NDEF file missing: -ENOENT, the file is never selected. */
	load_b_with(13, 0xFF);
	tag.ndef_present = false;
	zassert_equal(detect(), -ENOENT);
	zassert_equal(tag.exchanges, 3U);

	/* No application and no CC file: step 1. */
	t4t_tag_load_b(&tag);
	tag.app_present = false;
	tag.cc_present = false;
	zassert_equal(detect(), -ENOENT);
}

ZTEST(t4t_detect, test_only_15_cc_bytes_are_read)
{
	/*
	 * t4t.h "Scope": TLV blocks from 000Fh on are never read, whatever
	 * CCLEN says (section 5.1.2.2, section 5.5.4). A Proprietary File
	 * Control TLV and an unknown one, with CCLEN covering them.
	 */
	static const uint8_t more[] = {0x05, 0x06, 0xE1, 0x05, 0x00, 0x10, 0x00, 0x00,
				       0x07, 0x02, 0xAA, 0xBB, 0x04, 0x06, 0x00, 0x01};

	t4t_tag_load_b(&tag);
	t4t_tag_cc_append(&tag, more, sizeof(more));
	sys_put_be16((uint16_t)tag.cc_size, &tag.cc[0]);
	zassert_ok(detect());
	zassert_equal(tag.exchanges, 5U);
	check_detect_cmds(&tag, 0U, 0xE104);
	zassert_equal(info.cc.cclen, 15U + sizeof(more));
}

ZTEST(t4t_detect, test_file_control_information_is_ignored)
{
	/* RQ_T4T_NDA_017: FCI may be ignored; t4t.h: any length up to 256 (rx_cap 258). */
	for (size_t n = 0U; n <= 256U; n++) {
		t4t_tag_load_b(&tag);
		tag.fci_len = n;
		zassert_ok(detect(), "FCI %zu bytes", n);
		zassert_equal(tag.exchanges, 5U);
	}
	/* 257 bytes do not fit rx_cap: the exchange gives -EMSGSIZE, t4t.h makes it -EPROTO. */
	t4t_tag_load_b(&tag);
	tag.fci_len = 257U;
	zassert_equal(detect(), -EPROTO);
	zassert_equal(tag.exchanges, 1U);

	/* File selects that return data (RQ_T4T_NDA_037, section 5.5.5). */
	for (size_t n = 0U; n <= 256U; n += 32U) {
		t4t_tag_load_b(&tag);
		tag.file_fci_len = n;
		zassert_ok(detect(), "file FCI %zu bytes", n);
	}
	t4t_tag_load_b(&tag);
	tag.file_fci_len = 257U;
	zassert_equal(detect(), -EPROTO);
	zassert_equal(tag.exchanges, 2U);
}

/* What t4t.h gives for fault @p f at detection step @p step (1 to 5). */
static int want_for(unsigned int step, const struct t4t_fault *f)
{
	bool is_read = (step == 3U) || (step == 5U);

	switch (f->kind) {
	case T4T_FAULT_ERRNO:
		return (f->ret == -EMSGSIZE) ? -EPROTO : f->ret;
	case T4T_FAULT_SW:
		return (step == 1U) ? -ENOENT : -EPROTO;
	case T4T_FAULT_TOO_LONG:
		/* A select ignores bytes before the SW; a ReadBinary answer overflows rx_cap. */
		return is_read ? -EPROTO : 0;
	default:
		return -EPROTO;
	}
}

ZTEST(t4t_detect, test_every_fault_at_every_step)
{
	struct t4t_fault faults[64];
	size_t nf = 0U;

	for (size_t k = 0U; k < xfer_err_count; k++) {
		faults[nf++] = (struct t4t_fault){.kind = T4T_FAULT_ERRNO, .ret = xfer_errs[k].ret};
	}
	for (size_t k = 0U; k < bad_sw_count; k++) {
		faults[nf++] = (struct t4t_fault){.kind = T4T_FAULT_SW, .sw = bad_sws[k]};
	}
	faults[nf++] = (struct t4t_fault){.kind = T4T_FAULT_NO_SW};
	faults[nf++] = (struct t4t_fault){.kind = T4T_FAULT_ONE_BYTE};
	for (uint8_t b = 1U; b <= 7U; b++) {
		faults[nf++] = (struct t4t_fault){.kind = T4T_FAULT_PARTIAL, .bits = b};
	}
	faults[nf++] = (struct t4t_fault){.kind = T4T_FAULT_TOO_LONG};
	faults[nf++] = (struct t4t_fault){.kind = T4T_FAULT_TOO_SHORT};

	for (unsigned int step = 1U; step <= 5U; step++) {
		for (size_t k = 0U; k < nf; k++) {
			for (int perf = 0; perf <= 1; perf++) {
				int want = want_for(step, &faults[k]);
				int ret;

				t4t_tag_load_b(&tag);
				tag.fault = faults[k];
				tag.fault.at = step;
				tag.fault.on = T4T_ON_ANY;
				/*
				 * An answer with an extra byte and 9000h comes from a tag that
				 * did the work; at a select it is played as performed.
				 */
				tag.fault.performed =
					(perf != 0) || (faults[k].kind == T4T_FAULT_TOO_LONG);
				ret = detect();
				zassert_equal(ret, want,
					      "step %u fault %zu (kind %d ret %d sw %04x) "
					      "performed %d: %d",
					      step, k, faults[k].kind, faults[k].ret, faults[k].sw,
					      perf, ret);
				/* The first failure ends the call. */
				zassert_equal(tag.exchanges, (want == 0) ? 5U : step,
					      "step %u fault %zu", step, k);
				check_xfers(&tag);
			}
		}
	}
}

ZTEST(t4t_detect, test_a_read_answer_with_the_wrong_length)
{
	static const struct {
		unsigned int step;
		struct t4t_fault f;
		int want;
	} cases[] = {
		/* t4t.h step 3: not 15 data bytes. 14 bytes and 9000h; no data and 9000h. */
		{3, {.kind = T4T_FAULT_TOO_SHORT}, -EPROTO},
		{3, {.kind = T4T_FAULT_ANSWER, .rx_len = 2, .rx = {0x90, 0x00}}, -EPROTO},
		/* t4t.h step 7: not 2 data bytes. */
		{5, {.kind = T4T_FAULT_ANSWER, .rx_len = 2, .rx = {0x90, 0x00}}, -EPROTO},
		{5, {.kind = T4T_FAULT_ANSWER, .rx_len = 3, .rx = {0x03, 0x90, 0x00}}, -EPROTO},
		{5, {.kind = T4T_FAULT_ANSWER, .rx_len = 4, .rx = {0x00, 0x03, 0x90, 0x00}}, 0},
		/* One byte more: it does not fit rx_cap (Le + 2), -EMSGSIZE, made -EPROTO. */
		{5,
		 {.kind = T4T_FAULT_ANSWER, .rx_len = 5, .rx = {0x00, 0x00, 0x03, 0x90, 0x00}},
		 -EPROTO},
	};

	for (size_t k = 0U; k < ARRAY_SIZE(cases); k++) {
		t4t_tag_load_b(&tag);
		tag.fault = cases[k].f;
		tag.fault.at = cases[k].step;
		tag.fault.on = T4T_ON_ANY;
		zassert_equal(detect(), cases[k].want, "case %zu", k);
		if (cases[k].want == 0) {
			zassert_equal(info.nlen, 3U);
		}
	}
}

ZTEST(t4t_detect, test_rejects_null_arguments)
{
	t4t_tag_load_b(&tag);
	spy_reset();
	zassert_equal(nfcs_t4t_detect(NULL, &tag, &info), -EINVAL);
	zassert_equal(nfcs_t4t_detect(spy_exchange, &tag, NULL), -EINVAL);
	zassert_equal(spy_calls, 0U, "t4t.h: nothing was sent");
	zassert_equal(tag.exchanges, 0U);
}

ZTEST_SUITE(t4t_detect, NULL, NULL, NULL, NULL, NULL);

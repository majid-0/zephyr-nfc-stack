/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum NCI 2.0 sections 3.2.1, 4.1, 4.2, Tables 5-10, 134
 */

/* Reset and initialisation by the core: nfcs_nci_init(). */

#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include "nci_test.h"

/* CORE_RESET_CMD, Reset Type 0x01 (Reset Configuration). NCI 2.0 Table 5. */
static const uint8_t reset_cmd_type1[] = {0x20U, 0x00U, 0x01U, 0x01U};
/* CORE_INIT_CMD, Feature Enable 0x0000. NCI 2.0 Tables 8, 9. */
static const uint8_t init_cmd[] = {0x20U, 0x01U, 0x02U, 0x00U, 0x00U};
/* CORE_GENERIC_ERROR_NTF, STATUS_FAILED. NCI 2.0 Table 19, Table 129. */
static const uint8_t generic_error_ntf[] = {0x60U, 0x07U, 0x01U, 0x03U};
/* CORE_RESET_RSP, STATUS_OK. NCI 2.0 Table 5. */
static const uint8_t reset_rsp_ok[] = {0x40U, 0x00U, 0x01U, 0x00U};

static void expect_pkt(const struct nci_target *t, uint32_t index, const uint8_t *want,
		       size_t want_len)
{
	uint8_t buf[NFCS_NCI_EMUL_PKT_MAX];
	size_t len;

	zassert_ok(nfcs_nci_emul_pkt_get(t->emul, index, buf, sizeof(buf), &len, NULL),
		   "%s: no packet %u", t->name, index);
	zassert_equal(len, want_len, "%s: packet %u has %u bytes", t->name, index, len);
	zassert_mem_equal(buf, want, want_len, "%s: packet %u differs", t->name, index);
}

/* Builds CORE_RESET_NTF as the emulator would send it for the target, in @p out. */
static size_t reset_ntf_of(const struct nci_target *t, uint8_t trigger, uint8_t cfg_status,
			   uint8_t *out)
{
	struct nfcs_nci_emul_reset_info ri;
	size_t n;

	nfcs_nci_emul_reset_info_get(t->emul, &ri);
	n = ri.mfr_sent;
	out[0] = 0x60U;
	out[1] = 0x00U;
	out[2] = (uint8_t)(5U + n);
	out[3] = trigger;
	out[4] = cfg_status;
	out[5] = ri.version;
	out[6] = ri.mfr_id;
	out[7] = ri.mfr_len;
	memcpy(&out[8], ri.mfr, n);

	return 8U + n;
}

/* NCI 2.0 sections 4.1, 4.2: CORE_RESET_CMD then CORE_INIT_CMD, and what they report. */
ZTEST(nci_core, test_init_reset_configuration)
{
	ARRAY_FOR_EACH(nci_targets, _i) {
		const struct nci_target *t = nci_targets[_i];

		struct nfcs_nci_emul_reset_info ri;
		struct nfcs_nci_emul_init_info ii;
		struct nfcs_nci_info info;
		struct nfcs_nci_emul_cmd c;

		nfcs_nci_emul_reset_info_get(t->emul, &ri);
		nfcs_nci_emul_init_info_get(t->emul, &ii);
		nci_test_init(t, &info);

		/* The first two packets, in order. NCI 2.0 Tables 5, 8, 9. */
		expect_pkt(t, 0U, reset_cmd_type1, sizeof(reset_cmd_type1));
		expect_pkt(t, 1U, init_cmd, sizeof(init_cmd));
		zassert_ok(nfcs_nci_emul_cmd_get(t->emul, 0U, &c));
		zassert_equal(c.oid, T_OID_RESET);

		/* CORE_RESET_NTF fields. NCI 2.0 Tables 5-7. */
		zassert_equal(info.nci_version, ri.version);
		zassert_equal(info.manufacturer_id, ri.mfr_id);
		zassert_equal(info.mfr_info_len, MIN(ri.mfr_len, NFCS_NCI_MFR_INFO_MAX));
		zassert_mem_equal(info.mfr_info, ri.mfr, info.mfr_info_len);
		zassert_false(info.config_kept, "%s: Reset Type 0x01 reported as kept", t->name);
		/* CORE_INIT_RSP fields. NCI 2.0 Table 8. */
		zassert_equal(info.max_ctrl_payload, ii.max_ctrl_payload);
		zassert_equal(info.rf_interface_count, ii.intf_count);
		zassert_mem_equal(info.rf_interfaces, ii.intf, ii.intf_count);
		nci_test_assert_clean(t);
	}
}

/* NCI 2.0 Table 7: Configuration Status after Reset Type 0x00 (Keep Configuration). */
ZTEST(nci_core, test_init_keep_configuration)
{
	ARRAY_FOR_EACH(nci_targets, _i) {
		const struct nci_target *t = nci_targets[_i];

		struct nfcs_nci_emul_reset_info ri;
		struct nfcs_nci_info info;
		struct nfcs_nci_emul_cmd c;

		zassert_ok(nci_test_try_init(t, true, &info), "%s", t->name);
		zassert_ok(nfcs_nci_emul_cmd_get(t->emul, 0U, &c));
		zassert_equal(c.len, 1U);
		zassert_equal(c.payload[0], 0x00U, "%s: Reset Type %u", t->name, c.payload[0]);
		zassert_true(info.config_kept, "%s: status 0x00 not reported as kept", t->name);

		/* The controller may reset its configuration anyway (0x01). */
		nfcs_nci_emul_reset_info_get(t->emul, &ri);
		ri.cfg_status_keep = 0x01U;
		nfcs_nci_emul_reset_info_set(t->emul, &ri);
		zassert_ok(nci_test_try_init(t, true, &info), "%s", t->name);
		zassert_false(info.config_kept, "%s: status 0x01 reported as kept", t->name);
		nci_test_assert_clean(t);
	}
}

/* NCI 2.0 section 4.1: after CORE_RESET_CMD the host ignores everything but the response,
 * and after the response everything until CORE_RESET_NTF.
 */
ZTEST(nci_core, test_init_drops_messages_between_reset_and_ntf)
{
	ARRAY_FOR_EACH(nci_targets, _i) {
		const struct nci_target *t = nci_targets[_i];

		/* RF_INTF_ACTIVATED_NTF, ISO-DEP, 255 octets, no flow control. Table 78. */
		static const uint8_t act_ntf[] = {0x61U, 0x05U, 0x0BU, 0x01U, 0x02U, 0x04U, 0x00U,
						  0xFFU, 0xFFU, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U};
		static uint8_t reset_ntf[8U + NFCS_NCI_EMUL_MFR_MAX];
		static struct nfcs_nci_emul_pkt raw[4];
		struct nfcs_nci_emul_script s = {
			.gid = T_GID_CORE,
			.oid = T_OID_RESET,
			.mode = NFCS_NCI_EMUL_RAW,
			.raw = raw,
			.raw_count = ARRAY_SIZE(raw),
		};
		uint8_t data[4] = {1, 2, 3, 4};

		raw[0] = (struct nfcs_nci_emul_pkt){generic_error_ntf, sizeof(generic_error_ntf)};
		raw[1] = (struct nfcs_nci_emul_pkt){reset_rsp_ok, sizeof(reset_rsp_ok)};
		raw[2] = (struct nfcs_nci_emul_pkt){act_ntf, sizeof(act_ntf)};
		raw[3].data = reset_ntf;
		raw[3].len = (uint16_t)reset_ntf_of(t, 0x02U, 0x01U, reset_ntf);
		zassert_ok(nfcs_nci_emul_script(t->emul, &s));

		nci_test_init(t, NULL);
		/* Neither the error nor the activation is returned, nor did it open a connection.
		 */
		nci_test_expect_no_msg(t, 20U);
		zassert_equal(NCI_TEST_DATA_SEND(t->dev, data, sizeof(data), K_MSEC(50)), -ENOTCONN,
			      "%s", t->name);
		nci_test_assert_clean(t);
	}
}

/*
 * A response that the controller holds behind a packet it sent first (NCI 2.0
 * section 3.2.1: a notification at any time): the core reads while it waits.
 */
ZTEST(nci_core, test_init_reset_response_behind_unread_packet)
{
	static const struct nfcs_nci_emul_pkt pre[] = {
		{generic_error_ntf, sizeof(generic_error_ntf)},
	};

	ARRAY_FOR_EACH(nci_targets, _i) {
		const struct nci_target *t = nci_targets[_i];

		struct nfcs_nci_emul_script s = {
			.gid = T_GID_CORE,
			.oid = T_OID_RESET,
			.pre = pre,
			.pre_count = ARRAY_SIZE(pre),
		};

		zassert_ok(nfcs_nci_emul_script(t->emul, &s));
		nci_test_init(t, NULL);
		nci_test_expect_no_msg(t, 20U);
		nci_test_assert_clean(t);
	}
}

/* NCI 2.0 Table 5, Reset Trigger 0x01: a notification of its own after power-up. */
ZTEST(nci_core, test_init_power_on_ntf_drained)
{
	ARRAY_FOR_EACH(nci_targets, _i) {
		const struct nci_target *t = nci_targets[_i];

		struct nfcs_nci_info info;

		nfcs_nci_emul_power_on_ntf(t->emul, true);
		nci_test_init(t, &info);
		zassert_false(info.config_kept);
		nci_test_expect_no_msg(t, 20U);
		nci_test_assert_clean(t);
		nfcs_nci_emul_power_on_ntf(t->emul, false);
	}
}

/* NCI 2.0 section 4.1: the host goes on only with a major version it supports (2). */
ZTEST(nci_core, test_init_nci_version)
{
	static const struct {
		uint8_t version;
		int ret;
	} cases[] = {
		{0x10U, -ENOTSUP}, {0x11U, -ENOTSUP}, {0x30U, -ENOTSUP}, {0x21U, 0}, {0x20U, 0},
	};

	ARRAY_FOR_EACH(nci_targets, _i) {
		const struct nci_target *t = nci_targets[_i];

		for (size_t i = 0; i < ARRAY_SIZE(cases); i++) {
			struct nfcs_nci_emul_reset_info ri;
			struct nfcs_nci_info info;
			int ret;

			nfcs_nci_emul_reset_info_get(t->emul, &ri);
			ri.version = cases[i].version;
			nfcs_nci_emul_reset_info_set(t->emul, &ri);
			ret = nci_test_try_init(t, false, &info);
			zassert_equal(ret, cases[i].ret, "%s: version 0x%02x gave %d", t->name,
				      cases[i].version, ret);
			if (ret == 0) {
				zassert_equal(info.nci_version, cases[i].version);
			} else {
				uint8_t rsp[4];
				size_t len;

				/* A failed init leaves the controller not initialised (nci.h). */
				zassert_equal(nci_test_cmd(t, rsp, sizeof(rsp), &len), -EBUSY);
			}
		}
	}
}

/* NCI 2.0 section 4.1: Configuration Status must fit the Reset Type; Reset Trigger 0x02. */
ZTEST(nci_core, test_init_reset_ntf_checks)
{
	ARRAY_FOR_EACH(nci_targets, _i) {
		const struct nci_target *t = nci_targets[_i];

		struct nfcs_nci_emul_reset_info def;
		struct nfcs_nci_emul_reset_info ri;

		nfcs_nci_emul_reset_info_get(t->emul, &def);

		/* Reset Type 0x01 answered with "kept". */
		ri = def;
		ri.cfg_status_type1 = 0x00;
		nfcs_nci_emul_reset_info_set(t->emul, &ri);
		zassert_equal(nci_test_try_init(t, false, NULL), -EIO, "%s", t->name);

		/* Reset Type 0x00 answered with an RFU status. NCI 2.0 Table 7. */
		ri = def;
		ri.cfg_status_keep = 0x02U;
		nfcs_nci_emul_reset_info_set(t->emul, &ri);
		zassert_equal(nci_test_try_init(t, true, NULL), -EIO, "%s", t->name);

		/* Reset Trigger "unrecoverable error" in answer to the command. */
		ri = def;
		ri.trigger = 0x00U;
		nfcs_nci_emul_reset_info_set(t->emul, &ri);
		zassert_equal(nci_test_try_init(t, false, NULL), -EIO, "%s", t->name);

		/* Shorter than its own Manufacturer Specific Information Length. */
		ri = def;
		ri.mfr_len = (uint8_t)(def.mfr_sent + 2U);
		nfcs_nci_emul_reset_info_set(t->emul, &ri);
		zassert_equal(nci_test_try_init(t, false, NULL), -EIO, "%s", t->name);

		/* Back to the defaults: initialises again. */
		nfcs_nci_emul_reset_info_set(t->emul, &def);
		nci_test_init(t, NULL);
	}
}

/* NCI 2.0 Table 5 allows up to 255 bytes of Manufacturer Specific Information. */
ZTEST(nci_core, test_init_long_manufacturer_info_kept_in_part)
{
	ARRAY_FOR_EACH(nci_targets, _i) {
		const struct nci_target *t = nci_targets[_i];

		struct nfcs_nci_emul_reset_info ri;
		struct nfcs_nci_info info;

		nfcs_nci_emul_reset_info_get(t->emul, &ri);
		/* Keep the chip's own first bytes; append to 12. */
		for (uint8_t i = ri.mfr_sent; i < 12U; i++) {
			ri.mfr[i] = (uint8_t)(0xA0U + i);
		}
		ri.mfr_len = 12U;
		ri.mfr_sent = 12U;
		nfcs_nci_emul_reset_info_set(t->emul, &ri);
		nci_test_init(t, &info);
		zassert_equal(info.mfr_info_len, NFCS_NCI_MFR_INFO_MAX);
		zassert_mem_equal(info.mfr_info, ri.mfr, NFCS_NCI_MFR_INFO_MAX);
	}
}

/* NCI 2.0 Table 8: Max Control Packet Payload Size is 32 to 255. */
ZTEST(nci_core, test_init_max_ctrl_payload_range)
{
	static const struct {
		uint8_t size;
		int ret;
	} cases[] = {
		{0U, -EIO},
		{31U, -EIO},
		{32U, 0},
		{255U, 0},
	};

	ARRAY_FOR_EACH(nci_targets, _i) {
		const struct nci_target *t = nci_targets[_i];

		for (size_t i = 0; i < ARRAY_SIZE(cases); i++) {
			struct nfcs_nci_emul_init_info ii;
			struct nfcs_nci_info info;
			int ret;

			nfcs_nci_emul_init_info_get(t->emul, &ii);
			ii.max_ctrl_payload = cases[i].size;
			nfcs_nci_emul_init_info_set(t->emul, &ii);
			ret = nci_test_try_init(t, false, &info);
			zassert_equal(ret, cases[i].ret, "%s: size %u gave %d", t->name,
				      cases[i].size, ret);
			if (ret == 0) {
				zassert_equal(info.max_ctrl_payload, cases[i].size);
			}
		}
	}
}

/* NCI 2.0 Table 8: a CORE_INIT_RSP shorter than its fields, or than its interface list. */
ZTEST(nci_core, test_init_rsp_truncated)
{
	/* Status OK, features, connections, routing, 255, 0, 0, 64, 3 interfaces, only 2 listed. */
	static const uint8_t list_short[] = {0x40U, 0x01U, 0x12U, 0x00U, 0x00U, 0x00U, 0x00U,
					     0x00U, 0x00U, 0x00U, 0x00U, 0xFFU, 0x00U, 0x00U,
					     0x40U, 0x00U, 0x03U, 0x01U, 0x00U, 0x02U, 0x00U};
	/* Status OK and the NFCC Features only. */
	static const uint8_t fields_short[] = {0x40U, 0x01U, 0x05U, 0x00U,
					       0x00U, 0x00U, 0x00U, 0x00U};
	/* One interface announcing 2 extensions, with none there. Table 8. */
	static const uint8_t ext_short[] = {0x40U, 0x01U, 0x10U, 0x00U, 0x00U, 0x00U, 0x00U,
					    0x00U, 0x00U, 0x00U, 0x00U, 0xFFU, 0x00U, 0x00U,
					    0x40U, 0x00U, 0x01U, 0x02U, 0x02U};
	static const struct nfcs_nci_emul_pkt raws[][1] = {
		{{list_short, sizeof(list_short)}},
		{{fields_short, sizeof(fields_short)}},
		{{ext_short, sizeof(ext_short)}},
	};

	ARRAY_FOR_EACH(nci_targets, _i) {
		const struct nci_target *t = nci_targets[_i];

		for (size_t i = 0; i < ARRAY_SIZE(raws); i++) {
			struct nfcs_nci_emul_script s = {
				.gid = T_GID_CORE,
				.oid = T_OID_INIT,
				.mode = NFCS_NCI_EMUL_RAW,
				.raw = raws[i],
				.raw_count = 1U,
			};

			zassert_ok(nfcs_nci_emul_script(t->emul, &s));
			zassert_equal(nci_test_try_init(t, false, NULL), -EIO, "%s: case %u",
				      t->name, i);
		}
		nci_test_init(t, NULL);
	}
}

/* NCI 2.0 sections 4.1, 4.2: a status other than STATUS_OK fails the init. */
ZTEST(nci_core, test_init_status_not_ok)
{
	/* CORE_RESET_RSP, STATUS_REJECTED. Table 129. */
	static const uint8_t reset_rejected[] = {0x40U, 0x00U, 0x01U, 0x01U};
	static const struct nfcs_nci_emul_pkt raw[] = {{reset_rejected, sizeof(reset_rejected)}};

	ARRAY_FOR_EACH(nci_targets, _i) {
		const struct nci_target *t = nci_targets[_i];

		struct nfcs_nci_emul_script s = {
			.gid = T_GID_CORE,
			.oid = T_OID_RESET,
			.mode = NFCS_NCI_EMUL_RAW,
			.raw = raw,
			.raw_count = 1U,
		};
		struct nfcs_nci_emul_init_info ii;

		zassert_ok(nfcs_nci_emul_script(t->emul, &s));
		zassert_equal(nci_test_try_init(t, false, NULL), -EIO, "%s", t->name);

		/* CORE_INIT_RSP with STATUS_FAILED. NCI 2.0 section 4.2. */
		nfcs_nci_emul_init_info_get(t->emul, &ii);
		ii.status = 0x03U;
		nfcs_nci_emul_init_info_set(t->emul, &ii);
		zassert_equal(nci_test_try_init(t, false, NULL), -EIO, "%s", t->name);
	}
}

/* More RF interfaces than NFCS_NCI_RF_INTERFACES_MAX: the first ones are kept. */
ZTEST(nci_core, test_init_many_interfaces)
{
	/* Table 134 values and proprietary ones (0x80 to 0xFE). */
	static const uint8_t intf[] = {0x00U, 0x01U, 0x02U, 0x03U, 0x06U,
				       0x80U, 0x81U, 0x82U, 0x83U, 0x84U};

	ARRAY_FOR_EACH(nci_targets, _i) {
		const struct nci_target *t = nci_targets[_i];

		struct nfcs_nci_emul_init_info ii;
		struct nfcs_nci_info info;

		nfcs_nci_emul_init_info_get(t->emul, &ii);
		ii.intf_count = ARRAY_SIZE(intf);
		memcpy(ii.intf, intf, sizeof(intf));
		nfcs_nci_emul_init_info_set(t->emul, &ii);
		nci_test_init(t, &info);
		zassert_equal(info.rf_interface_count, NFCS_NCI_RF_INTERFACES_MAX);
		zassert_mem_equal(info.rf_interfaces, intf, NFCS_NCI_RF_INTERFACES_MAX);
	}
}

/*
 * A controller that does not answer in init: -EIO within the stated bound
 * (nci.h: boot_time_us and three waits of rsp_timeout_ms).
 */
ZTEST(nci_core, test_init_silent_controller)
{
	static const struct nfcs_nci_emul_pkt rsp_only[] = {{reset_rsp_ok, sizeof(reset_rsp_ok)}};
	static const struct nfcs_nci_emul_script scripts[] = {
		{.gid = T_GID_CORE, .oid = T_OID_RESET, .mode = NFCS_NCI_EMUL_SILENT},
		/* The response but never CORE_RESET_NTF. */
		{.gid = T_GID_CORE,
		 .oid = T_OID_RESET,
		 .mode = NFCS_NCI_EMUL_RAW,
		 .raw = rsp_only,
		 .raw_count = 1U},
		{.gid = T_GID_CORE, .oid = T_OID_INIT, .mode = NFCS_NCI_EMUL_SILENT},
	};

	ARRAY_FOR_EACH(nci_targets, _i) {
		const struct nci_target *t = nci_targets[_i];

		uint32_t rsp_us = t->desc->rsp_timeout_ms * 1000U;
		uint32_t bound = t->desc->boot_time_us + 3U * rsp_us + NCI_TEST_SLACK_US;

		for (size_t i = 0; i < ARRAY_SIZE(scripts); i++) {
			int64_t t0;
			uint32_t us;
			int ret;

			zassert_ok(nfcs_nci_emul_script(t->emul, &scripts[i]));
			t0 = k_uptime_ticks();
			ret = nci_test_try_init(t, false, NULL);
			us = nci_test_us_since(t0);
			zassert_equal(ret, -EIO, "%s: case %u gave %d", t->name, i, ret);
			zassert_true(us >= rsp_us, "%s: case %u gave up after %u us", t->name, i,
				     us);
			zassert_true(us <= bound, "%s: case %u took %u us, bound %u", t->name, i,
				     us, bound);
		}
		/* The hard reset of the next init recovers it. */
		nci_test_init(t, NULL);
	}
}

/* The core sends nothing before the controller's boot time (nci.h, boot_time_us). */
ZTEST(nci_core, test_init_waits_boot_time)
{
	ARRAY_FOR_EACH(nci_targets, _i) {
		const struct nci_target *t = nci_targets[_i];

		struct nfcs_nci_emul_stats s;
		int64_t t0 = k_uptime_ticks();
		uint32_t us;

		nci_test_init(t, NULL);
		us = nci_test_us_since(t0);
		nfcs_nci_emul_stats_get(t->emul, &s);
		zassert_equal(s.writes_not_ready, 0U, "%s: %u writes during boot", t->name,
			      s.writes_not_ready);
		zassert_true(us >= t->desc->boot_time_us, "%s: init took %u us", t->name, us);
		zassert_equal(s.hard_resets, 1U);
	}
}

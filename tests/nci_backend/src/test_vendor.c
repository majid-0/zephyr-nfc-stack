/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum NCI 2.0 sections 5.2.5, 6.2, 7.2, Tables 48, 49, 77, 80, 133, 134;
 *          NXP UM11495 Rev 1.8 sections 5.4.1 (Table 15), 5.4.4 (Table 18), 7.1.4, 7.1.5,
 *          7.1.7, 7.1.9, 7.1.10 (Table 60), Tables 47, 50, 51, 55-58, as the emulated chip and
 *          include/nfc_stack/drivers/pn7160.h give them
 */

/*
 * The NCI backend's vendor RF interface (nci_backend.h, Vendor RF
 * interfaces) with the PN7160 chip part's TAG-CMD declaration, against the
 * emulated PN7160's TAG-CMD model (pn7160_emul.h). With
 * CONFIG_NFC_STACK_PN7160_TAGCMD the vendor cases run; without it, the
 * cases that check that nothing of it happens.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include <nfc_stack/drivers/pn7160.h>
#include <nfc_stack/xfer.h>

#include "fixture.h"
#include "pn7160_emul.h"

/* RF Management opcodes. NCI 2.0 Table 139. */
#define DOC_OID_MAP        0x00U
#define DOC_OID_SELECT     0x04U
#define DOC_OID_DEACTIVATE 0x06U

/* Deactivation Types. NCI 2.0 Table 80. */
#define DOC_SLEEP     0x01U
#define DOC_DISCOVERY 0x03U

/* A Mapping Configuration: RF Protocol, Mode (Poll, b0), RF Interface. NCI 2.0 Tables 48, 49. */
static const uint8_t tagcmd_map[] = {0x80, 0x01, 0x80};

static const uint8_t vid[] = {0x22, 0x33, 0x44, 0x55};
static const uint8_t key[PN7160_TAGCMD_KEY_LEN] = {0xA0, 0xA1, 0xA2, 0xA3, 0xA4, 0xA5};
static const uint8_t cmd1[] = {0x30, 0x04};
static const uint8_t ans1[] = {0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17,
			       0x18, 0x19, 0x1A, 0x1B, 0x1C, 0x1D, 0x1E, 0x1F};

static void add_vendor_target(uint8_t slot)
{
	struct pn7160_emul_tagcmd tc = {
		.sens_res = {0x04, 0x00},
		.nfcid1_len = sizeof(vid),
		.sel_res = 0x08,
		.entries = 1U,
	};

	memcpy(tc.nfcid1, vid, sizeof(vid));
	memcpy(tc.key, key, sizeof(key));
	memcpy(tc.table[0].cmd, cmd1, sizeof(cmd1));
	tc.table[0].cmd_len = sizeof(cmd1);
	memcpy(tc.table[0].ans, ans1, sizeof(ans1));
	tc.table[0].ans_len = sizeof(ans1);
	zassert_ok(pn7160_emul_tagcmd_add(fx_emul, slot, &tc));
}

static struct pn7160_emul_tagcmd_stats tc_stats(void)
{
	struct pn7160_emul_tagcmd_stats st;

	pn7160_emul_tagcmd_stats_get(fx_emul, &st);

	return st;
}

static struct nfcs_nci_emul_rf_stats rf_stats(void)
{
	struct nfcs_nci_emul_rf_stats st;

	nfcs_nci_emul_rf_stats_get(fx_nci(), &st);

	return st;
}

static int xchg(const uint8_t *tx, size_t n, uint8_t *rx, size_t cap, size_t *rx_len)
{
	struct nfcs_xfer x = {
		.tx = tx,
		.tx_len = n,
		.rx = rx,
		.rx_cap = cap,
		.timeout = K_MSEC(100),
	};
	int ret = fx_be->api->exchange(fx_be, &x);

	*rx_len = x.rx_len;

	return ret;
}

static int auth(const uint8_t *k, uint8_t selector, k_timeout_t timeout)
{
	struct pn7160_tagcmd_auth a = {.address = 0x04, .key_selector = selector};
	size_t n = 99U;
	size_t len = PN7160_TAGCMD_AUTH_LEN_NO_KEY;
	int ret;

	if (k != NULL) {
		memcpy(a.key, k, sizeof(a.key));
		len = PN7160_TAGCMD_AUTH_LEN;
	}
	ret = fx_be->api->vendor(fx_be, PN7160_TAGCMD_OP_AUTHENTICATE, &a, len, NULL, 0U, &n,
				 timeout);
	if (ret == 0) {
		zassert_equal(n, 0U);
	}

	return ret;
}

/*
 * UM11495 Table 60, NCI 2.0 section 6.2: the vendor protocol is mapped to
 * TAG-CMD in Poll Mode after T2T and ISO-DEP; the target is reported with
 * NFCS_PROTO_VENDOR, the two values, and a max_xfer of the Max Data Packet
 * Payload Size (255, the emulated chip's) less the one REQ ID byte.
 */
ZTEST(nci_vendor, test_discovery_reports_the_vendor_target)
{
	struct nfcs_backend_event evt = {0};
	uint8_t buf[32];
	size_t n;

	Z_TEST_SKIP_IFNDEF(CONFIG_NFC_STACK_PN7160_TAGCMD);

	add_vendor_target(0);
	fx_start();
	fx_rf_cmd_last(DOC_OID_MAP, buf, sizeof(buf), &n);
	zassert_equal(n, 1U + 3U * 3U);
	zassert_equal(buf[0], 3U);
	zassert_mem_equal(&buf[7], tagcmd_map, sizeof(tagcmd_map));
	zassert_ok(fx_be->api->wait_event(fx_be, &evt, fx_conf.find_timeout));
	zassert_equal(evt.type, NFCS_BE_EVT_ACTIVATED);
	zassert_equal(evt.target.protocol, NFCS_PROTO_VENDOR);
	zassert_equal(evt.target.tech, NFCS_TECH_A);
	zassert_equal(evt.target.max_xfer, 254U);
	zassert_equal(evt.target.id_len, sizeof(vid));
	zassert_mem_equal(evt.target.id, vid, sizeof(vid));
	zassert_equal(evt.vendor.protocol, PN7160_TAGCMD_RF_PROTOCOL);
	zassert_equal(evt.vendor.intf, PN7160_TAGCMD_RF_INTF);
	zassert_equal(evt.nfca.sel_res, 0x08U);
	zassert_equal(evt.iso_dep.ats_len, 0U);
}

/*
 * UM11495 section 7.1.9: the authenticate request goes out as REQ ID 0x40
 * and the parameters as given; a wrong key is STATUS_FAILED, -EACCES; the
 * configured key is accepted. A raw exchange before it is refused
 * (STATUS_FAILED, -EPROTO); after it, XCHG_DATA_REQ 0x10 and the command,
 * the answer's data back (Tables 50, 51).
 */
ZTEST(nci_vendor, test_authenticate_then_exchange)
{
	static const uint8_t wrong[PN7160_TAGCMD_KEY_LEN] = {1, 2, 3, 4, 5, 6};
	uint8_t rx[32];
	uint8_t data[16];
	size_t n = 0U;
	uint8_t seg = 0U;
	struct pn7160_emul_tagcmd_stats st;

	Z_TEST_SKIP_IFNDEF(CONFIG_NFC_STACK_PN7160_TAGCMD);

	add_vendor_target(0);
	fx_start();
	(void)fx_find();

	zassert_equal(xchg(cmd1, sizeof(cmd1), rx, sizeof(rx), &n), -EPROTO);
	zassert_equal(tc_stats().xchgs_refused, 1U);

	zassert_equal(auth(wrong, PN7160_TAGCMD_KEY_SEL_EMBEDDED, K_MSEC(100)), -EACCES);
	st = tc_stats();
	zassert_false(st.authenticated);
	zassert_equal(st.last_auth_len, 1U + PN7160_TAGCMD_AUTH_LEN);
	zassert_equal(st.last_auth[0], PN7160_TAGCMD_OP_AUTHENTICATE);
	zassert_equal(st.last_auth[1], 0x04U);
	zassert_equal(st.last_auth[2], PN7160_TAGCMD_KEY_SEL_EMBEDDED);
	zassert_mem_equal(&st.last_auth[3], wrong, sizeof(wrong));

	/* A pre-loaded key: two bytes, which the model refuses (it holds none). */
	zassert_equal(auth(NULL, PN7160_TAGCMD_KEY_SEL_KEY_B | 0x03U, K_MSEC(100)), -EACCES);
	zassert_equal(tc_stats().last_auth_len, 1U + PN7160_TAGCMD_AUTH_LEN_NO_KEY);
	zassert_equal(tc_stats().last_auth[2], PN7160_TAGCMD_KEY_SEL_KEY_B | 0x03U);

	zassert_ok(auth(key, PN7160_TAGCMD_KEY_SEL_EMBEDDED, K_MSEC(100)));
	zassert_true(tc_stats().authenticated);

	zassert_ok(xchg(cmd1, sizeof(cmd1), rx, sizeof(rx), &n));
	zassert_equal(n, sizeof(ans1));
	zassert_mem_equal(rx, ans1, sizeof(ans1));
	zassert_ok(nfcs_nci_emul_data_get(fx_nci(), nfcs_nci_emul_data_count(fx_nci()) - 1U, data,
					  sizeof(data), &n, &seg));
	zassert_equal(n, 1U + sizeof(cmd1));
	zassert_equal(data[0], PN7160_TAGCMD_REQ_XCHG_DATA);
	zassert_mem_equal(&data[1], cmd1, sizeof(cmd1));

	/* A command the card does not answer: RF_TIMEOUT_ERROR from the chip, -ETIMEDOUT. */
	zassert_equal(xchg(ans1, 3U, rx, sizeof(rx), &n), -ETIMEDOUT);
	/* The chip answered, so nothing is owed: the next request goes out. */
	zassert_ok(xchg(cmd1, sizeof(cmd1), rx, sizeof(rx), &n));
	/* An answer longer than the buffer. */
	zassert_equal(xchg(cmd1, sizeof(cmd1), rx, 4U, &n), -EMSGSIZE);
}

/* What the chip part checks before anything is sent (pn7160.h). */
ZTEST(nci_vendor, test_requests_checked_before_sending)
{
	struct pn7160_tagcmd_auth a = {.key_selector = PN7160_TAGCMD_KEY_SEL_EMBEDDED};
	struct nfcs_xfer x = {.tx = cmd1,
			      .tx_len = sizeof(cmd1),
			      .flags = NFCS_XFER_NO_RX,
			      .timeout = K_MSEC(10)};
	uint32_t sent;
	size_t n;

	Z_TEST_SKIP_IFNDEF(CONFIG_NFC_STACK_PN7160_TAGCMD);

	add_vendor_target(0);
	fx_start();
	(void)fx_find();
	sent = nfcs_nci_emul_data_count(fx_nci());

	/* Unknown primitive. */
	zassert_equal(fx_be->api->vendor(fx_be, 0x32U, &a, 2U, NULL, 0U, &n, K_MSEC(10)), -ENOTSUP);
	/* Embedded key announced but not given; key given but not announced; RFU bits set. */
	zassert_equal(fx_be->api->vendor(fx_be, PN7160_TAGCMD_OP_AUTHENTICATE, &a, 2U, NULL, 0U, &n,
					 K_MSEC(10)),
		      -EINVAL);
	a.key_selector = 0x00U;
	zassert_equal(fx_be->api->vendor(fx_be, PN7160_TAGCMD_OP_AUTHENTICATE, &a,
					 PN7160_TAGCMD_AUTH_LEN, NULL, 0U, &n, K_MSEC(10)),
		      -EINVAL);
	a.key_selector = PN7160_TAGCMD_KEY_SEL_RFU_MASK;
	zassert_equal(fx_be->api->vendor(fx_be, PN7160_TAGCMD_OP_AUTHENTICATE, &a, 2U, NULL, 0U, &n,
					 K_MSEC(10)),
		      -EINVAL);
	zassert_equal(fx_be->api->vendor(fx_be, PN7160_TAGCMD_OP_AUTHENTICATE, &a, 1U, NULL, 0U, &n,
					 K_MSEC(10)),
		      -EINVAL);
	/* Every request is answered: no NO_RX. */
	zassert_equal(fx_be->api->exchange(fx_be, &x), -EINVAL);
	zassert_equal(nfcs_nci_emul_data_count(fx_nci()), sent, "a request was sent");
}

/*
 * UM11495 section 7.1.5: a request the chip did not answer in time leaves
 * its answer owed; nothing more is sent until release.
 */
ZTEST(nci_vendor, test_unanswered_request_blocks_until_release)
{
	uint8_t rx[32];
	size_t n;
	uint32_t sent;

	Z_TEST_SKIP_IFNDEF(CONFIG_NFC_STACK_PN7160_TAGCMD);

	add_vendor_target(0);
	fx_start();
	(void)fx_find();
	nfcs_nci_emul_rf_fault(fx_nci(), 0, NFCS_NCI_EMUL_RF_FAULT_NO_NTF, 0U, 1U);
	zassert_equal(auth(key, PN7160_TAGCMD_KEY_SEL_EMBEDDED, K_MSEC(20)), -ETIMEDOUT);
	sent = nfcs_nci_emul_data_count(fx_nci());
	zassert_equal(auth(key, PN7160_TAGCMD_KEY_SEL_EMBEDDED, K_MSEC(20)), -EPROTO);
	zassert_equal(xchg(cmd1, sizeof(cmd1), rx, sizeof(rx), &n), -EPROTO);
	zassert_equal(nfcs_nci_emul_data_count(fx_nci()), sent, "sent while an answer was owed");

	zassert_ok(fx_be->api->deactivate(fx_be, NFCS_RELEASE_DROP));
	(void)fx_find();
	zassert_ok(auth(key, PN7160_TAGCMD_KEY_SEL_EMBEDDED, K_MSEC(100)));
}

/*
 * Release. DROP: Discovery, found again. SLEEP: Sleep Mode with no data
 * first (no SLP_REQ on a vendor interface), and the target is not reported
 * again while it stays (sleep list). A deactivation ends the
 * authentication in the model.
 */
ZTEST(nci_vendor, test_release)
{
	struct nfcs_target t;
	struct nfcs_backend_event evt = {0};
	uint32_t sent;

	Z_TEST_SKIP_IFNDEF(CONFIG_NFC_STACK_PN7160_TAGCMD);

	add_vendor_target(0);
	fx_start();
	(void)fx_find();
	zassert_ok(auth(key, PN7160_TAGCMD_KEY_SEL_EMBEDDED, K_MSEC(100)));
	zassert_ok(fx_be->api->deactivate(fx_be, NFCS_RELEASE_DROP));
	zassert_equal(rf_stats().last_deactivate, DOC_DISCOVERY);
	zassert_false(tc_stats().authenticated);
	t = fx_find();
	zassert_equal(t.protocol, NFCS_PROTO_VENDOR);

	sent = nfcs_nci_emul_data_count(fx_nci());
	zassert_ok(fx_be->api->deactivate(fx_be, NFCS_RELEASE_SLEEP));
	zassert_equal(rf_stats().last_deactivate, DOC_SLEEP);
	zassert_equal(nfcs_nci_emul_data_count(fx_nci()), sent, "data sent to release");
	zassert_equal(tc_stats().unknown, 0U);
	zassert_equal(fx_be->api->wait_event(fx_be, &evt, K_MSEC(50)), -EAGAIN);
}

/*
 * Two targets: the vendor target is a candidate like a Type 2 tag, and
 * RF_DISCOVER_SELECT_CMD names its vendor interface (NCI 2.0 section 7.2,
 * Table 77). The vendor interface adds no listen technology.
 */
ZTEST(nci_vendor, test_select_names_the_vendor_interface)
{
	struct nfcs_backend_event evt = {0};
	struct nfcs_backend_caps caps;
	uint8_t buf[8];
	size_t n;

	Z_TEST_SKIP_IFNDEF(CONFIG_NFC_STACK_PN7160_TAGCMD);

	zassert_ok(fx_be->api->get_caps(fx_be, &caps));
	/* The listen side is the ISO-DEP card emulation of nci_backend.h, not a vendor one. */
	zassert_equal(caps.listen_techs, NFCS_TECH_BIT(NFCS_TECH_A) | NFCS_TECH_BIT(NFCS_TECH_B));
	add_vendor_target(0);
	zassert_ok(nci_rf_t2t_add(fx_nci(), 1, &fx_t2t_join[1], &conf_t2t[1], conf_id7, 7));
	fx_start();
	zassert_ok(fx_be->api->wait_event(fx_be, &evt, fx_conf.find_timeout));
	zassert_equal(evt.type, NFCS_BE_EVT_DISCOVERED);
	zassert_equal(evt.count, 2U);
	zassert_ok(fx_be->api->select(fx_be, 0U, test_cand_proto(fx_be, 0U)));
	fx_rf_cmd_last(DOC_OID_SELECT, buf, sizeof(buf), &n);
	zassert_equal(n, 3U);
	zassert_equal(buf[1], PN7160_TAGCMD_RF_PROTOCOL);
	zassert_equal(buf[2], PN7160_TAGCMD_RF_INTF);
	zassert_ok(fx_be->api->wait_event(fx_be, &evt, fx_conf.find_timeout));
	zassert_equal(evt.type, NFCS_BE_EVT_ACTIVATED);
	zassert_equal(evt.target.protocol, NFCS_PROTO_VENDOR);
	zassert_equal(evt.vendor.intf, PN7160_TAGCMD_RF_INTF);
	zassert_ok(auth(key, PN7160_TAGCMD_KEY_SEL_EMBEDDED, K_MSEC(100)));
}

/* A Type 2 tag beside the declaration stays on the Frame RF Interface, with no vendor op. */
ZTEST(nci_vendor, test_other_targets_have_no_vendor_op)
{
	struct nfcs_target t;
	size_t n;

	Z_TEST_SKIP_IFNDEF(CONFIG_NFC_STACK_PN7160_TAGCMD);

	zassert_ok(nci_rf_t2t_add(fx_nci(), 0, &fx_t2t_join[0], &conf_t2t[0], conf_id4, 4));
	fx_start();
	t = fx_find();
	zassert_equal(t.protocol, NFCS_PROTO_T2T);
	zassert_equal(fx_be->api->vendor(fx_be, PN7160_TAGCMD_OP_AUTHENTICATE, key, 2U, NULL, 0U,
					 &n, K_MSEC(10)),
		      -ENOTSUP);
	zassert_ok(fx_be->api->deactivate(fx_be, NFCS_RELEASE_DROP));
	zassert_equal(fx_be->api->vendor(fx_be, PN7160_TAGCMD_OP_AUTHENTICATE, key, 2U, NULL, 0U,
					 &n, K_MSEC(10)),
		      -ENOTCONN);
}

/* A controller that does not list TAG-CMD in CORE_INIT_RSP: no mapping, no report. */
ZTEST(nci_vendor, test_interface_not_listed_is_not_mapped)
{
	struct nfcs_nci_emul_init_info ii;
	struct nfcs_backend_event evt = {0};
	uint8_t buf[32];
	size_t n;

	Z_TEST_SKIP_IFNDEF(CONFIG_NFC_STACK_PN7160_TAGCMD);

	nfcs_nci_emul_init_info_get(fx_nci(), &ii);
	ii.intf_count = 2U;
	nfcs_nci_emul_init_info_set(fx_nci(), &ii);
	add_vendor_target(0);
	fx_start();
	fx_rf_cmd_last(DOC_OID_MAP, buf, sizeof(buf), &n);
	zassert_equal(n, 1U + 2U * 3U);
	zassert_equal(fx_be->api->wait_event(fx_be, &evt, K_MSEC(50)), -EAGAIN);
	zassert_true(tc_stats().frames == 0U);
	zassert_true(rf_stats().deactivate_cmds[DOC_DISCOVERY] > 0U);
}

/*
 * Without CONFIG_NFC_STACK_PN7160_TAGCMD: the map is T2T and ISO-DEP only,
 * the chip activates the target on the Frame RF Interface (NCI 2.0 section
 * 6.2), and it is deactivated, not reported.
 */
ZTEST(nci_vendor_off, test_vendor_target_not_reported)
{
	struct nfcs_backend_event evt = {0};
	uint8_t buf[32];
	size_t n;

	Z_TEST_SKIP_IFDEF(CONFIG_NFC_STACK_PN7160_TAGCMD);

	add_vendor_target(0);
	fx_start();
	fx_rf_cmd_last(DOC_OID_MAP, buf, sizeof(buf), &n);
	zassert_equal(n, 1U + 2U * 3U);
	zassert_equal(fx_be->api->wait_event(fx_be, &evt, K_MSEC(50)), -EAGAIN);
	zassert_true(rf_stats().activations > 0U);
	zassert_true(rf_stats().deactivate_cmds[DOC_DISCOVERY] > 0U);
	zassert_equal(tc_stats().auths + tc_stats().xchgs, 0U);
}

/* Without it, a Type 2 tag has no vendor op either; the listen side is only the ISO-DEP one. */
ZTEST(nci_vendor_off, test_no_vendor_op_and_no_listen)
{
	struct nfcs_backend_caps caps;
	struct nfcs_target t;
	size_t n;

	Z_TEST_SKIP_IFDEF(CONFIG_NFC_STACK_PN7160_TAGCMD);

	zassert_ok(fx_be->api->get_caps(fx_be, &caps));
	/* The listen side is the ISO-DEP card emulation of nci_backend.h, not a vendor one. */
	zassert_equal(caps.listen_techs, NFCS_TECH_BIT(NFCS_TECH_A) | NFCS_TECH_BIT(NFCS_TECH_B));
	zassert_ok(nci_rf_t2t_add(fx_nci(), 0, &fx_t2t_join[0], &conf_t2t[0], conf_id4, 4));
	fx_start();
	t = fx_find();
	zassert_equal(t.protocol, NFCS_PROTO_T2T);
	zassert_equal(fx_be->api->vendor(fx_be, PN7160_TAGCMD_OP_AUTHENTICATE, key, 2U, NULL, 0U,
					 &n, K_MSEC(10)),
		      -ENOTSUP);
}

ZTEST_SUITE(nci_vendor, NULL, NULL, conf_before, conf_after, NULL);
ZTEST_SUITE(nci_vendor_off, NULL, NULL, conf_before, conf_after, NULL);

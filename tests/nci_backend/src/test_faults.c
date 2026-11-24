/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum NCI 2.0 sections 3.4, 5.2, 7.1-7.3, 8.2.1.2, 8.3.2.4, 8.3.2.5, Tables 20,
 *          66, 68, 78-81, 129, 139; NFC Forum Digital Protocol 2.3 (2021-08-03) Table 17
 */

/*
 * A controller that does not behave, or answers in ways the emulated chip
 * does not by itself: raw packets in place of its answers (nci_emul.h
 * scripts) and notifications queued by the test. What nci_backend.h says
 * each becomes.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include <nfc_stack/ce.h>
#include <nfc_stack/rw.h>
#include <nfc_stack/stack.h>
#include <nfc_stack/xfer.h>

#include "fixture.h"

/* Packet headers: MT RSP 010b, MT NTF 011b, GID in the low nibble. NCI 2.0 section 3.4. */
#define RSP_CORE 0x40U
#define RSP_RF   0x41U
#define NTF_CORE 0x60U
#define NTF_RF   0x61U

/* Opcodes. NCI 2.0 Table 139. */
#define OID_RESET         0x00U
#define OID_MAP           0x00U
#define OID_DISCOVER      0x03U
#define OID_SELECT        0x04U
#define OID_ACTIVATED     0x05U
#define OID_DEACTIVATE    0x06U
#define OID_T3T_POLLING   0x08U
#define OID_PRESENCE      0x10U
#define OID_GENERIC_ERROR 0x07U
#define OID_INTF_ERROR    0x08U

/* NDEF Tag Application Select: CLA, INS, P1, P2, Lc, the name, Le. T4TOP 3.0 Table 10. */
#define NDEF_APP_NAME 0xD2U, 0x76U, 0x00U, 0x00U, 0x85U, 0x01U, 0x01U
static const uint8_t select_app[] = {0x00U, 0xA4U, 0x04U, 0x00U, 7U, NDEF_APP_NAME, 0x00U};
static const uint8_t read0[] = {0x30, 0x00};

/* The answer of the RF command @p oid is the raw packets @p pkts instead. */
static void raw_answer(uint8_t gid, uint8_t oid, const struct nfcs_nci_emul_pkt *pkts, uint8_t n)
{
	const struct nfcs_nci_emul_script s = {
		.gid = gid,
		.oid = oid,
		.mode = NFCS_NCI_EMUL_RAW,
		.raw = pkts,
		.raw_count = n,
	};

	zassert_ok(nfcs_nci_emul_script(fx_nci(), &s));
}

static int xchg_rx(const uint8_t *tx, size_t n, uint8_t *rx, size_t cap, k_timeout_t timeout,
		   size_t *rx_len, uint8_t *bits)
{
	struct nfcs_xfer x = {
		.tx = tx,
		.tx_len = n,
		.rx = rx,
		.rx_cap = cap,
		.timeout = timeout,
	};
	int ret = fx_be->api->exchange(fx_be, &x);

	if (ret == 0) {
		*rx_len = x.rx_len;
		*bits = x.rx_last_bits;
	}

	return ret;
}

static int xchg(const uint8_t *tx, size_t n, k_timeout_t timeout)
{
	uint8_t rx[64];
	size_t len;
	uint8_t bits;

	return xchg_rx(tx, n, rx, sizeof(rx), timeout, &len, &bits);
}

static void start_expect(int code)
{
	const struct nfcs_discovery_cfg cfg = {.poll_techs = NFCS_TECH_BIT(NFCS_TECH_A)};

	zassert_equal(fx_be->api->discovery_start(fx_be, &cfg), code);
}

/* discovery_start(): a Status other than STATUS_OK, a response without one, no response. */
ZTEST(nci_faults, test_start_failures)
{
	static const uint8_t disc_rejected[] = {RSP_RF, OID_DISCOVER, 1U, 0x01U};
	static const uint8_t map_failed[] = {RSP_RF, OID_MAP, 1U, 0x03U};
	static const uint8_t map_empty[] = {RSP_RF, OID_MAP, 0U};
	static const struct nfcs_nci_emul_pkt p1[] = {{disc_rejected, sizeof(disc_rejected)}};
	static const struct nfcs_nci_emul_pkt p2[] = {{map_failed, sizeof(map_failed)}};
	static const struct nfcs_nci_emul_pkt p3[] = {{map_empty, sizeof(map_empty)}};
	const struct nfcs_nci_emul_script silent = {
		.gid = 0x0U,
		.oid = OID_RESET,
		.mode = NFCS_NCI_EMUL_SILENT,
	};
	struct nfcs_backend_event evt;

	raw_answer(0x1U, OID_DISCOVER, p1, 1U);
	/*
	 * STATUS_REJECTED to a command the backend built: host and controller
	 * disagree, a chip fault. NCI 2.0 Table 129.
	 */
	start_expect(-EIO);
	zassert_equal(fx_be->api->wait_event(fx_be, &evt, K_NO_WAIT), -EBUSY, "not IDLE");
	raw_answer(0x1U, OID_MAP, p2, 1U);
	start_expect(-EIO);
	raw_answer(0x1U, OID_MAP, p3, 1U);
	start_expect(-EIO);
	zassert_ok(nfcs_nci_emul_script(fx_nci(), &silent));
	start_expect(-EIO);
	fx_start();
}

/* NCI 2.0 section 8.2.1.2: the Frame answers the emulated tag does not give by itself. */
ZTEST(nci_faults, test_frame_answers)
{
	static const uint8_t no_status[] = {0};
	static const uint8_t long_short[] = {0x0AU, 0x0BU, 0x14U};
	static const uint8_t three_bits[] = {0xFDU, 0x13U};
	static const uint8_t unknown[] = {0x01U, 0x99U};
	static uint8_t too_long[21];
	static const struct {
		const uint8_t *p;
		size_t n;
		int code;
	} cases[] = {
		{no_status, 0U, -EIO},
		{long_short, sizeof(long_short), -EIO},
		{three_bits, sizeof(three_bits), 0},
		{unknown, sizeof(unknown), -EIO},
		{too_long, sizeof(too_long), -EMSGSIZE},
	};

	too_long[sizeof(too_long) - 1U] = 0x00U;
	zassert_ok(nci_rf_t2t_add(fx_nci(), 0, &fx_t2t_join[0], &conf_t2t[0], conf_id4, 4));
	fx_start();
	(void)fx_find();
	ARRAY_FOR_EACH(cases, i) {
		uint8_t rx[16];
		size_t len = 0U;
		uint8_t bits = 0U;

		nfcs_nci_emul_rf_fault(fx_nci(), 0, NFCS_NCI_EMUL_RF_FAULT_SILENT, 0U, 1U);
		zassert_ok(
			nfcs_nci_emul_queue_data(fx_nci(), 0U, 0U, cases[i].p, cases[i].n, 2000U));
		zassert_equal(
			xchg_rx(read0, sizeof(read0), rx, sizeof(rx), K_MSEC(50), &len, &bits),
			cases[i].code, "case %zu", i);
		if (cases[i].code == 0) {
			/* Three bits in the low bits of the one octet. */
			zassert_equal(len, 1U);
			zassert_equal(bits, 3U);
			zassert_equal(rx[0], 0x05U);
		}
	}
}

/* NCI 2.0 Table 129: RF_UNEXPECTED_DATA is -EPROTO, an unknown Status -EIO. */
ZTEST(nci_faults, test_interface_error_codes)
{
	static const struct {
		uint8_t st;
		int code;
	} cases[] = {{0xB3U, -EPROTO}, {0xE0U, -EIO}};

	zassert_ok(nci_rf_t4t_add(fx_nci(), 0, &fx_t4t_join[0], &conf_t4t[0], conf_id4, 4));
	fx_start();
	ARRAY_FOR_EACH(cases, i) {
		uint8_t p[2] = {cases[i].st, 0x00U};

		(void)fx_find();
		nfcs_nci_emul_rf_fault(fx_nci(), 0, NFCS_NCI_EMUL_RF_FAULT_NO_NTF, 0U, 1U);
		zassert_ok(nfcs_nci_emul_queue_ntf(fx_nci(), 0x0U, OID_INTF_ERROR, p, sizeof(p),
						   2000U));
		zassert_equal(xchg(select_app, sizeof(select_app), K_MSEC(100)), cases[i].code);
		zassert_ok(fx_be->api->deactivate(fx_be, NFCS_RELEASE_DROP));
	}
}

/* STATUS_FAILED. NCI 2.0 Table 129. */
#define ST_FAILED 0x03U

/*
 * A Status of the proprietary range (NCI 2.0 Table 129): E9h, which the PN7160
 * sends when it retried the start of its crystal (PN7160 UM11495 Table 98,
 * ENABLE_OTHER_NTF_CFG A06Fh).
 */
#define ST_XTAL_RETRIED 0xE9U

static struct nfcs_nci_backend_data *be_data(void)
{
	return fx_be->data;
}

/* The backend's fault op (backend.h); 0 when it filled @p f. */
static int read_fault(struct nfcs_fault *f)
{
	zassert_not_null(fx_be->api->fault, "the backend has no fault op");

	return fx_be->api->fault(fx_be, f);
}

/* Queued @p delay_us after the host's next write, as the tests of this file do for an answer. */
static void queue_error_ntf_in(uint8_t oid, const uint8_t *p, size_t n, uint32_t delay_us)
{
	zassert_ok(nfcs_nci_emul_queue_ntf(fx_nci(), 0x0U, oid, p, n, delay_us));
}

static void queue_error_ntf(uint8_t oid, const uint8_t *p, size_t n)
{
	queue_error_ntf_in(oid, p, n, 0U);
}

/*
 * A CORE_GENERIC_ERROR_NTF or CORE_INTERFACE_ERROR_NTF that no operation waits
 * for is logged with its Status and counted; the wait it came in goes on.
 */
ZTEST(nci_faults, test_stray_error_notifications_counted)
{
	static const uint8_t generic[] = {ST_FAILED};
	static const uint8_t intf[] = {0xB3U, 0x00U};
	struct nfcs_backend_event evt;
	uint32_t before;

	fx_start();
	before = be_data()->unhandled_ntf;
	queue_error_ntf(OID_GENERIC_ERROR, generic, sizeof(generic));
	zassert_equal(fx_be->api->wait_event(fx_be, &evt, K_MSEC(50)), -EAGAIN);
	zassert_equal(be_data()->unhandled_ntf, before + 1U);
	zassert_equal(be_data()->unhandled_status, ST_FAILED);
	queue_error_ntf(OID_INTF_ERROR, intf, sizeof(intf));
	zassert_equal(fx_be->api->wait_event(fx_be, &evt, K_MSEC(50)), -EAGAIN);
	zassert_equal(be_data()->unhandled_ntf, before + 2U);
	zassert_equal(be_data()->unhandled_status, 0xB3U);
}

/*
 * A proprietary Status, such as the PN7160's crystal retry E9h, is information:
 * counted per session with its Status kept, not as a stray error.
 */
ZTEST(nci_faults, test_proprietary_status_counted_per_session)
{
	static const uint8_t xtal[] = {ST_XTAL_RETRIED};
	struct nfcs_backend_event evt;
	uint32_t before;

	fx_start();
	before = be_data()->unhandled_ntf;
	zassert_equal(be_data()->vendor_ntf, 0U);
	queue_error_ntf(OID_GENERIC_ERROR, xtal, sizeof(xtal));
	queue_error_ntf(OID_GENERIC_ERROR, xtal, sizeof(xtal));
	zassert_equal(fx_be->api->wait_event(fx_be, &evt, K_MSEC(50)), -EAGAIN);
	zassert_equal(be_data()->vendor_ntf, 2U);
	zassert_equal(be_data()->vendor_status, ST_XTAL_RETRIED);
	zassert_equal(be_data()->unhandled_ntf, before, "E9h counted as an error");
	zassert_ok(fx_be->api->stop(fx_be));
	fx_start();
	zassert_equal(be_data()->vendor_ntf, 0U, "a new session kept the old count");
}

/*
 * NCI 2.0 Table 129 through nci_status_to_errno(): the Status of a response to
 * RF_DISCOVER_CMD becomes the code of the table; only a chip fault is -EIO,
 * and then the fault record holds the Status.
 */
ZTEST(nci_faults, test_status_maps_to_table_code)
{
	static const struct {
		uint8_t st;
		int code;
	} cases[] = {
		{0x01U, -EIO},      {0x03U, -EIO},       {0x04U, -EIO},
		{0x05U, -EIO},      {0x06U, -EIO},       {0x09U, -EIO},
		{0x0AU, -EMSGSIZE}, {0xB2U, -ETIMEDOUT}, {0xE0U, -EIO},
	};

	ARRAY_FOR_EACH(cases, i) {
		const uint8_t rsp[] = {RSP_RF, OID_DISCOVER, 1U, cases[i].st};
		const struct nfcs_nci_emul_pkt pkt[] = {{rsp, sizeof(rsp)}};
		struct nfcs_fault f = {0};

		raw_answer(0x1U, OID_DISCOVER, pkt, 1U);
		start_expect(cases[i].code);
		if (cases[i].code == -EIO) {
			zassert_ok(read_fault(&f), "case %zu", i);
			zassert_equal(f.layer, NFCS_FAULT_NCI);
			zassert_equal(f.cause, -EIO);
			zassert_equal(f.detail, cases[i].st);
		}
	}
}

/* A failure with no Status of its own is -EIO with the NCI layer and detail 0. */
ZTEST(nci_faults, test_core_failure_is_fault_record)
{
	const struct nfcs_nci_emul_script silent = {
		.gid = 0x0U,
		.oid = OID_RESET,
		.mode = NFCS_NCI_EMUL_SILENT,
	};
	struct nfcs_fault f = {0};

	zassert_ok(nfcs_nci_emul_script(fx_nci(), &silent));
	start_expect(-EIO);
	zassert_ok(read_fault(&f));
	zassert_equal(f.layer, NFCS_FAULT_NCI);
	zassert_equal(f.cause, -EIO);
	zassert_equal(f.detail, 0U);
}

/*
 * A CORE_INTERFACE_ERROR_NTF during an exchange takes the code of the table
 * for its Status; one the table calls a chip fault is -EIO with the Status in
 * the fault record. None of them is a stray notification.
 */
ZTEST(nci_faults, test_interface_error_maps_and_records)
{
	static const struct {
		uint8_t st;
		int code;
	} cases[] = {{0xB0U, -EBADMSG}, {0xB1U, -EPROTO}, {0xB2U, -ETIMEDOUT}, {0xE0U, -EIO}};
	uint32_t before;

	zassert_ok(nci_rf_t4t_add(fx_nci(), 0, &fx_t4t_join[0], &conf_t4t[0], conf_id4, 4));
	fx_start();
	before = be_data()->unhandled_ntf;
	ARRAY_FOR_EACH(cases, i) {
		uint8_t p[2] = {cases[i].st, 0x00U};
		struct nfcs_fault f = {0};

		(void)fx_find();
		nfcs_nci_emul_rf_fault(fx_nci(), 0, NFCS_NCI_EMUL_RF_FAULT_NO_NTF, 0U, 1U);
		queue_error_ntf_in(OID_INTF_ERROR, p, sizeof(p), 2000U);
		zassert_equal(xchg(select_app, sizeof(select_app), K_MSEC(100)), cases[i].code,
			      "case %zu", i);
		if (cases[i].code == -EIO) {
			zassert_ok(read_fault(&f));
			zassert_equal(f.layer, NFCS_FAULT_NCI);
			zassert_equal(f.detail, cases[i].st);
		}
		zassert_ok(fx_be->api->deactivate(fx_be, NFCS_RELEASE_DROP));
	}
	zassert_equal(be_data()->unhandled_ntf, before);
}

/*
 * An APDU answer longer than the backend holds (its buffer of the larger of
 * NFCS_NCI_BACKEND_RX_MAX and NFCS_NCI_BACKEND_APDU_MAX) is -EMSGSIZE.
 */
ZTEST(nci_faults, test_isodep_answer_beyond_backend)
{
	static uint8_t big[MAX(NFCS_NCI_BACKEND_RX_MAX, NFCS_NCI_BACKEND_APDU_MAX) + 1U];
	uint8_t rx[sizeof(big) + 4U];
	size_t len;
	uint8_t bits;

	zassert_ok(nci_rf_t4t_add(fx_nci(), 0, &fx_t4t_join[0], &conf_t4t[0], conf_id4, 4));
	fx_start();
	(void)fx_find();
	nfcs_nci_emul_rf_fault(fx_nci(), 0, NFCS_NCI_EMUL_RF_FAULT_NO_NTF, 0U, 1U);
	zassert_ok(nfcs_nci_emul_queue_data(fx_nci(), 0U, 0U, big, sizeof(big), 2000U));
	zassert_equal(
		xchg_rx(select_app, sizeof(select_app), rx, sizeof(rx), K_MSEC(100), &len, &bits),
		-EMSGSIZE);
}

/* exchange(): arguments. */
ZTEST(nci_faults, test_exchange_arguments)
{
	static uint8_t big[NFCS_NCI_BACKEND_APDU_MAX + 1U];

	zassert_ok(nci_rf_t4t_add(fx_nci(), 0, &fx_t4t_join[0], &conf_t4t[0], conf_id4, 4));
	fx_start();
	(void)fx_find();
	zassert_equal(fx_be->api->exchange(fx_be, NULL), -EINVAL);
	zassert_equal(xchg(big, sizeof(big), K_MSEC(100)), -EMSGSIZE);
	/* Every exchange takes a finite time: nothing is sent for the two that are not. */
	zassert_equal(xchg(select_app, sizeof(select_app), K_FOREVER), -EINVAL);
	zassert_equal(xchg(select_app, sizeof(select_app), K_NO_WAIT), -EINVAL);
	zassert_equal(fx_t4t_join[0].apdus, 0U);
}

/* RF_DEACTIVATE_NTF while an answer is awaited: -ENOTCONN. */
ZTEST(nci_faults, test_deactivated_during_exchange)
{
	static const uint8_t ntf[] = {0x03U, 0x02U};

	zassert_ok(nci_rf_t4t_add(fx_nci(), 0, &fx_t4t_join[0], &conf_t4t[0], conf_id4, 4));
	fx_start();
	(void)fx_find();
	nfcs_nci_emul_rf_fault(fx_nci(), 0, NFCS_NCI_EMUL_RF_FAULT_NO_NTF, 0U, 1U);
	zassert_ok(
		nfcs_nci_emul_queue_ntf(fx_nci(), 0x1U, OID_DEACTIVATE, ntf, sizeof(ntf), 2000U));
	zassert_equal(xchg(select_app, sizeof(select_app), K_MSEC(100)), -ENOTCONN);
	zassert_equal(fx_be->api->presence(fx_be), -ENOTCONN);
}

/*
 * An Idle Mode deactivation by the controller (RFST_IDLE): the target is
 * gone, and the release starts discovery again with RF_DISCOVER_CMD.
 */
ZTEST(nci_faults, test_idle_deactivation_by_controller)
{
	static const uint8_t ntf[] = {0x00U, 0x02U};
	uint32_t disc;

	zassert_ok(nci_rf_t2t_add(fx_nci(), 0, &fx_t2t_join[0], &conf_t2t[0], conf_id4, 4));
	fx_start();
	(void)fx_find();
	zassert_ok(nfcs_nci_emul_queue_ntf(fx_nci(), 0x1U, OID_DEACTIVATE, ntf, sizeof(ntf), 0U));
	k_sleep(K_MSEC(5));
	zassert_equal(xchg(read0, sizeof(read0), K_MSEC(100)), -ENOTCONN);
	disc = fx_rf_cmds(OID_DISCOVER);
	zassert_ok(fx_be->api->deactivate(fx_be, NFCS_RELEASE_SLEEP));
	zassert_equal(fx_rf_cmds(OID_DISCOVER), disc + 1U);
}

/*
 * Deactivations whose notification does not come, or comes of another type:
 * DROP starts discovery again; SLEEP with none is -EIO; SLEEP answered with
 * Discovery (a link loss meanwhile) is a release to DISCOVERY.
 */
ZTEST(nci_faults, test_deactivation_notifications)
{
	static const uint8_t rsp_ok[] = {RSP_RF, OID_DEACTIVATE, 1U, 0x00U};
	static const uint8_t ntf_disc[] = {NTF_RF, OID_DEACTIVATE, 2U, 0x03U, 0x02U};
	static const uint8_t ntf_short[] = {NTF_RF, OID_DEACTIVATE, 1U, 0x01U};
	static const struct nfcs_nci_emul_pkt only_rsp[] = {{rsp_ok, sizeof(rsp_ok)}};
	static const struct nfcs_nci_emul_pkt other_type[] = {{rsp_ok, sizeof(rsp_ok)},
							      {ntf_disc, sizeof(ntf_disc)}};
	static const struct nfcs_nci_emul_pkt short_ntf[] = {{rsp_ok, sizeof(rsp_ok)},
							     {ntf_short, sizeof(ntf_short)}};
	uint32_t disc;

	zassert_ok(nci_rf_t4t_add(fx_nci(), 0, &fx_t4t_join[0], &conf_t4t[0], conf_id4, 4));
	fx_start();
	(void)fx_find();
	/* The card left, and the notification is lost: the next poll finds nothing. */
	nfcs_nci_emul_rf_remove(fx_nci(), 0);
	raw_answer(0x1U, OID_DEACTIVATE, only_rsp, 1U);
	disc = fx_rf_cmds(OID_DISCOVER);
	zassert_ok(fx_be->api->deactivate(fx_be, NFCS_RELEASE_DROP));
	zassert_equal(fx_rf_cmds(OID_DISCOVER), disc + 1U, "discovery not started again");

	nfcs_nci_emul_rf_return(fx_nci(), 0);
	(void)fx_find();
	raw_answer(0x1U, OID_DEACTIVATE, only_rsp, 1U);
	zassert_equal(fx_be->api->deactivate(fx_be, NFCS_RELEASE_SLEEP), -EIO);
	zassert_ok(fx_be->api->stop(fx_be));

	fx_start();
	(void)fx_find();
	raw_answer(0x1U, OID_DEACTIVATE, other_type, 2U);
	zassert_ok(fx_be->api->deactivate(fx_be, NFCS_RELEASE_SLEEP));
	zassert_ok(fx_be->api->stop(fx_be));

	fx_start();
	(void)fx_find();
	raw_answer(0x1U, OID_DEACTIVATE, short_ntf, 2U);
	zassert_equal(fx_be->api->deactivate(fx_be, NFCS_RELEASE_SLEEP), -EIO);
}

/* presence(): a refused command, no notification, a deactivation meanwhile. */
ZTEST(nci_faults, test_presence_failures)
{
	static const uint8_t rsp_sem[] = {RSP_RF, OID_PRESENCE, 1U, 0x06U};
	static const uint8_t rsp_ok[] = {RSP_RF, OID_PRESENCE, 1U, 0x00U};
	static const uint8_t ntf_deact[] = {NTF_RF, OID_DEACTIVATE, 2U, 0x03U, 0x02U};
	static const struct nfcs_nci_emul_pkt refused[] = {{rsp_sem, sizeof(rsp_sem)}};
	static const struct nfcs_nci_emul_pkt none[] = {{rsp_ok, sizeof(rsp_ok)}};
	static const struct nfcs_nci_emul_pkt deact[] = {{rsp_ok, sizeof(rsp_ok)},
							 {ntf_deact, sizeof(ntf_deact)}};

	zassert_ok(nci_rf_t4t_add(fx_nci(), 0, &fx_t4t_join[0], &conf_t4t[0], conf_id4, 4));
	fx_start();
	(void)fx_find();
	raw_answer(0x1U, OID_PRESENCE, refused, 1U);
	/* STATUS_SEMANTIC_ERROR to a command the backend built: a chip fault. NCI 2.0 Table 129. */
	zassert_equal(fx_be->api->presence(fx_be), -EIO);
	raw_answer(0x1U, OID_PRESENCE, none, 1U);
	zassert_equal(fx_be->api->presence(fx_be), -EIO);
	raw_answer(0x1U, OID_PRESENCE, deact, 2U);
	zassert_equal(fx_be->api->presence(fx_be), -ENOTCONN);
}

/* Malformed RF_INTF_ACTIVATED_NTF and RF_DISCOVER_NTF (NCI 2.0 Tables 66, 68, 78): -EIO. */
ZTEST(nci_faults, test_malformed_notifications)
{
	static const uint8_t act_short[] = {0x01U, 0x01U, 0x02U};
	/* Technology length 13, but fewer octets follow. */
	static const uint8_t act_tl[] = {0x01U, 0x01U, 0x02U, 0x00U, 0xFFU,
					 0x01U, 13U,   0x44U, 0x00U, 0x04U};
	/* NFCID1 Length 5, not 4, 7 or 10. */
	static const uint8_t act_id[] = {0x01U, 0x01U, 0x02U, 0x00U, 0xFFU, 0x01U, 0x09U,
					 0x44U, 0x00U, 0x05U, 1,     2,     3,     4,
					 5,     0x00U, 0x00U, 0x00U, 0x00U, 0x00U};
	static const uint8_t disc_short[] = {0x01U, 0x02U};
	static const uint8_t disc_tl[] = {0x01U, 0x02U, 0x00U, 0x09U, 0x44U};
	/* NFC-B ISO-DEP: SENSB_RES Response Length 11, but 5 octets follow (Table 70). */
	static const uint8_t disc_b[] = {0x01U, 0x04U, 0x01U, 0x06U, 11U, 1, 2, 3, 4, 5, 0x00U};
	/* NFC-B: a SENSB_RES Response Length of 10, which no value of Table 70 is. */
	static const uint8_t disc_b_len[] = {0x01U, 0x04U, 0x01U, 0x0BU, 10U, 1, 2,  3,
					     4,     5,     6,     7,     8,   9, 10, 0x00U};
	/* NFC-V: 9 octets, not RES_FLAG, DSFID and a UID of 8 (Table 74). */
	static const uint8_t disc_v[] = {0x01U, 0x06U, 0x06U, 0x09U, 0x00U, 0x00U, 1,
					 2,     3,     4,     5,     6,     7,     0x00U};
	/* An activation as that: the same in RF_INTF_ACTIVATED_NTF, Max Payload, Credits first. */
	static const uint8_t act_b[] = {0x01U, 0x02U, 0x04U, 0x01U, 0xFFU, 0x01U, 0x06U, 11U,  1, 2,
					3,     4,     5,     0x00U, 0x00U, 0x00U, 0x00U, 0x00U};
	/* NFC-B on the ISO-DEP RF Interface: ATTRIB Response Length 5, but 2 octets of parameters.
	 */
	static const uint8_t act_b_attrib[] = {
		0x01U, 0x02U, 0x04U, 0x01U, 0xFFU, 0x01U, 0x0CU, 11U,   1,     2,     3,    4, 5, 6,
		7,     8,     9,     10,    11,    0x01U, 0x00U, 0x00U, 0x02U, 0x05U, 0xAAU};
	static const uint8_t act_v[] = {0x01U, 0x01U, 0x06U, 0x06U, 0xFFU, 0x01U, 0x09U,
					0x00U, 0x00U, 1,     2,     3,     4,     5,
					6,     7,     0x06U, 0x20U, 0x20U, 0x00U};
	static const struct {
		uint8_t oid;
		const uint8_t *p;
		size_t n;
	} cases[] = {
		{OID_ACTIVATED, act_short, sizeof(act_short)},
		{OID_ACTIVATED, act_tl, sizeof(act_tl)},
		{OID_ACTIVATED, act_id, sizeof(act_id)},
		{OID_DISCOVER, disc_short, sizeof(disc_short)},
		{OID_DISCOVER, disc_tl, sizeof(disc_tl)},
		{OID_DISCOVER, disc_b, sizeof(disc_b)},
		{OID_DISCOVER, disc_b_len, sizeof(disc_b_len)},
		{OID_DISCOVER, disc_v, sizeof(disc_v)},
		{OID_ACTIVATED, act_b, sizeof(act_b)},
		{OID_ACTIVATED, act_b_attrib, sizeof(act_b_attrib)},
		{OID_ACTIVATED, act_v, sizeof(act_v)},
	};

	ARRAY_FOR_EACH(cases, i) {
		struct nfcs_backend_event evt;

		fx_start();
		zassert_ok(nfcs_nci_emul_queue_ntf(fx_nci(), 0x1U, cases[i].oid, cases[i].p,
						   cases[i].n, 0U));
		zassert_equal(fx_be->api->wait_event(fx_be, &evt, K_MSEC(50)), -EIO, "case %zu", i);
		zassert_ok(fx_be->api->stop(fx_be));
	}
}

/*
 * An activation that is not an NFC-A poll (Activation RF Technology and Mode
 * 01h, NCI 2.0 Table 131) is deactivated and not reported. Other
 * notifications in DISCOVERY are dropped.
 */
ZTEST(nci_faults, test_not_nfca_and_dropped)
{
	static const uint8_t act_b[] = {0x01U, 0x01U, 0x02U, 0x01U, 0xFFU, 0x01U,
					0x00U, 0x01U, 0x00U, 0x00U, 0x00U};
	static const uint8_t gen_err[] = {0xA2U};
	struct nfcs_backend_event evt;

	fx_start();
	zassert_ok(nfcs_nci_emul_queue_ntf(fx_nci(), 0x0U, OID_GENERIC_ERROR, gen_err,
					   sizeof(gen_err), 0U));
	zassert_ok(
		nfcs_nci_emul_queue_ntf(fx_nci(), 0x1U, OID_ACTIVATED, act_b, sizeof(act_b), 0U));
	zassert_equal(fx_be->api->wait_event(fx_be, &evt, K_MSEC(300)), -EAGAIN);
	zassert_equal(fx_rf_cmds(OID_DEACTIVATE), 1U);
}

/* More RF_DISCOVER_NTFs in one series than NFCS_NCI_BACKEND_CANDIDATES_MAX: the rest dropped. */
ZTEST(nci_faults, test_candidates_full)
{
	struct nfcs_backend_event evt = {0};

	fx_start();
	for (uint8_t i = 0U; i <= NFCS_NCI_BACKEND_CANDIDATES_MAX; i++) {
		/* RF_DISCOVER_NTF, a Type 2 tag. NCI 2.0 Tables 66, 68. */
		uint8_t p[] = {(uint8_t)(i + 1U),
			       0x02U,
			       0x00U,
			       10U,
			       0x44U,
			       0x00U,
			       4U,
			       0x10U,
			       0x20U,
			       0x30U,
			       i,
			       1U,
			       0x00U,
			       0U,
			       0x02U};

		if (i == NFCS_NCI_BACKEND_CANDIDATES_MAX) {
			p[sizeof(p) - 1U] = 0x00U;
		}
		zassert_ok(nfcs_nci_emul_queue_ntf(fx_nci(), 0x1U, OID_DISCOVER, p, sizeof(p), 0U));
	}
	zassert_ok(fx_be->api->wait_event(fx_be, &evt, K_MSEC(100)));
	zassert_equal(evt.type, NFCS_BE_EVT_DISCOVERED);
	zassert_equal(evt.count, NFCS_NCI_BACKEND_CANDIDATES_MAX);
}

/* backend.h wait_event(): candidates not selected are no longer valid; discovery again. */
ZTEST(nci_faults, test_candidates_not_selected)
{
	struct nfcs_backend_event evt = {0};
	uint32_t disc;

	zassert_ok(nci_rf_t2t_add(fx_nci(), 0, &fx_t2t_join[0], &conf_t2t[0], conf_id4, 4));
	zassert_ok(nci_rf_t2t_add(fx_nci(), 1, &fx_t2t_join[1], &conf_t2t[1], conf_id7, 7));
	fx_start();
	zassert_ok(fx_be->api->wait_event(fx_be, &evt, K_SECONDS(1)));
	zassert_equal(evt.type, NFCS_BE_EVT_DISCOVERED);
	disc = fx_rf_cmds(OID_DISCOVER);
	zassert_ok(fx_be->api->wait_event(fx_be, &evt, K_SECONDS(1)));
	zassert_equal(evt.type, NFCS_BE_EVT_DISCOVERED);
	zassert_equal(evt.count, 2U);
	zassert_equal(fx_rf_cmds(OID_DISCOVER), disc + 1U);
}

/*
 * The sleep list holds NFCS_NCI_BACKEND_SLEPT_MAX NFCID1s; the oldest is
 * forgotten first. A fixed non-unique NFCID1 (nfcid10 xFh, Digital 2.3
 * Table 17) is not remembered.
 */
ZTEST(nci_faults, test_sleep_list_bound)
{
	uint8_t ids[NFCS_NCI_BACKEND_SLEPT_MAX + 1U][4];
	static const uint8_t nonunique[4] = {0x3FU, 0x01U, 0x02U, 0x03U};
	struct nfcs_target t;

	fx_start();
	for (uint8_t k = 0U; k <= NFCS_NCI_BACKEND_SLEPT_MAX; k++) {
		ids[k][0] = 0x40U;
		ids[k][1] = 0x41U;
		ids[k][2] = 0x42U;
		ids[k][3] = k;
		zassert_ok(nci_rf_t2t_add(fx_nci(), 0, &fx_t2t_join[0], &conf_t2t[0], ids[k], 4));
		t = fx_find();
		zassert_mem_equal(t.id, ids[k], 4U);
		zassert_ok(fx_be->api->deactivate(fx_be, NFCS_RELEASE_SLEEP));
	}
	/* The first one was forgotten when the list was full: reported again. */
	zassert_ok(nci_rf_t2t_add(fx_nci(), 0, &fx_t2t_join[0], &conf_t2t[0], ids[0], 4));
	t = fx_find();
	zassert_mem_equal(t.id, ids[0], 4U);
	zassert_ok(fx_be->api->deactivate(fx_be, NFCS_RELEASE_DROP));

	zassert_ok(nci_rf_t2t_add(fx_nci(), 0, &fx_t2t_join[0], &conf_t2t[0], nonunique, 4));
	(void)fx_find();
	zassert_ok(fx_be->api->deactivate(fx_be, NFCS_RELEASE_SLEEP));
	t = fx_find();
	zassert_mem_equal(t.id, nonunique, 4U);
}

/*
 * Unrelated notifications, and a deadline that passes while they wait. The
 * emulated controller's request line is wrapped: when the host has read the
 * last packet that waited, in the host's own thread,
 * - phase 1 (the answer to a command was just read): a burst of notifications
 *   the backend drops is queued;
 * - phase 2 (the burst was just read, and sits in the core's ring): the thread
 *   is held for @c stall_us, longer than the deadline under test, so that the
 *   deadline has passed with the burst waiting.
 * A loop that looks at its deadline only when nothing is offered then reads
 * the whole burst; one that looks on every pass leaves most of it. The count
 * of what is left tells them apart, with no dependence on how fast a pass is.
 * With @c refills, a stream: every time the controller is read empty, another
 * burst is queued, @c refills times.
 */
#define BURST_LEN     16U
/* RF_NFCEE_ACTION_NTF: a notification no loop under test waits for. NCI 2.0 Table 139. */
#define OID_UNRELATED 0x09U

static struct {
	const struct nfcs_nci_emul_ops *orig;
	struct nfcs_nci_emul_ops ops;
	uint8_t phase;
	uint32_t stall_us;
	uint32_t refills;
	/* RF Management opcode: the phases wait until the host has sent it; 0 for none. */
	uint8_t after_oid;
	bool stalled;
} gate;

/* Queues BURST_LEN notifications, in half of the emulated controller's queue. */
static void burst_queue(void)
{
	static const uint8_t payload[] = {0x00U};

	for (uint32_t i = 0U; i < BURST_LEN; i++) {
		(void)nfcs_nci_emul_queue_ntf(fx_nci(), 0x1U, OID_UNRELATED, payload,
					      sizeof(payload), 0U);
	}
}

static void gate_pending_changed(struct nfcs_nci_emul *emul, bool pending)
{
	if (gate.orig->pending_changed != NULL) {
		gate.orig->pending_changed(emul, pending);
	}
	if (pending) {
		return;
	}
	if (gate.refills > 0U) {
		/* Only into an empty queue; one that still holds a delayed packet is left. */
		if (emul->q_count == 0U) {
			gate.refills--;
			burst_queue();
		}
	} else if ((gate.after_oid != 0U) && (fx_rf_cmds(gate.after_oid) == 0U)) {
		/* Not yet: the command the phases wait for has not been sent. */
	} else if (gate.phase == 1U) {
		gate.phase = 2U;
		burst_queue();
	} else if (gate.phase == 2U) {
		gate.phase = 0U;
		gate.stalled = true;
		k_busy_wait(gate.stall_us);
	}
}

/* Arms the wrapper at @p phase; with @p refills, as a stream of that many bursts. */
static void gate_arm(uint8_t phase, uint32_t stall_ms, uint32_t refills)
{
	gate.orig = fx_nci()->ops;
	gate.ops = *gate.orig;
	gate.ops.pending_changed = gate_pending_changed;
	gate.phase = phase;
	gate.stall_us = stall_ms * 1000U;
	gate.refills = refills;
	gate.after_oid = 0U;
	gate.stalled = false;
	fx_nci()->ops = &gate.ops;
}

/*
 * Takes the wrapper off and reads what the call left waiting, so that nothing
 * waits when the backend stops. Returns the number of messages that were left.
 */
static uint32_t gate_end(void)
{
	uint8_t buf[NFCS_NCI_BACKEND_RX_MAX];
	struct nfcs_nci_msg m = {.payload = buf, .cap = sizeof(buf)};
	uint32_t left = 0U;

	fx_nci()->ops = gate.orig;
	gate.refills = 0U;
	while ((nfcs_nci_wait_msg(fx_dev, &m, K_NO_WAIT) == 0) && (left < 1000U)) {
		left++;
		m.cap = sizeof(buf);
	}

	return left;
}

/* drain(): a controller that keeps offering is read to a bound, not for ever. */
ZTEST(nci_faults, test_drain_ends_at_its_deadline)
{
	uint32_t left;
	int ret;

	zassert_ok(nci_rf_t4t_add(fx_nci(), 0, &fx_t4t_join[0], &conf_t4t[0], conf_id4, 4));
	fx_start();
	(void)fx_find();
	/* 60 bursts of 16: more than NFCS_NCI_DRAIN_PKTS_MAX messages at the default ring. */
	gate_arm(0U, 0U, 60U);
	burst_queue();
	k_sleep(K_MSEC(1));
	ret = xchg(select_app, sizeof(select_app), K_MSEC(200));
	left = gate_end();
	zassert_equal(ret, -EIO, "exchange: %d, %u left", ret, left);
}

/* The wait for the answer to an exchange: unrelated notifications do not extend it. */
ZTEST(nci_faults, test_roundtrip_ends_at_its_deadline)
{
	uint32_t left;
	int ret;

	zassert_ok(nci_rf_t4t_add(fx_nci(), 0, &fx_t4t_join[0], &conf_t4t[0], conf_id4, 4));
	fx_start();
	(void)fx_find();
	nfcs_nci_emul_rf_fault(fx_nci(), 0, NFCS_NCI_EMUL_RF_FAULT_NO_NTF, 0U, 1U);
	gate_arm(1U, 30U, 0U);
	ret = xchg(select_app, sizeof(select_app), K_MSEC(20));
	left = gate_end();
	zassert_true(gate.stalled, "the deadline did not pass with notifications waiting");
	zassert_equal(ret, -ETIMEDOUT);
	zassert_true(left > 0U, "all notifications were read after the deadline");
}

/* presence(): the wait for RF_ISO_DEP_NAK_PRESENCE_NTF ends at its time. */
ZTEST(nci_faults, test_presence_ends_at_its_deadline)
{
	static const uint8_t rsp_ok[] = {RSP_RF, OID_PRESENCE, 1U, 0x00U};
	static const struct nfcs_nci_emul_pkt none[] = {{rsp_ok, sizeof(rsp_ok)}};
	uint32_t left;
	int ret;

	zassert_ok(nci_rf_t4t_add(fx_nci(), 0, &fx_t4t_join[0], &conf_t4t[0], conf_id4, 4));
	fx_start();
	(void)fx_find();
	raw_answer(0x1U, OID_PRESENCE, none, 1U);
	gate_arm(1U, NFCS_NCI_BACKEND_PRESENCE_TIMEOUT_MS + 100U, 0U);
	ret = fx_be->api->presence(fx_be);
	left = gate_end();
	zassert_true(gate.stalled, "the deadline did not pass with notifications waiting");
	zassert_equal(ret, -EIO);
	zassert_true(left > 0U, "all notifications were read after the deadline");
}

/* The wait for the RF_DEACTIVATE_NTF that answers the host's command: 100 ms of the chip. */
ZTEST(nci_faults, test_wait_deactivate_ntf_ends_at_its_deadline)
{
	static const uint8_t rsp_ok[] = {RSP_RF, OID_DEACTIVATE, 1U, 0x00U};
	static const struct nfcs_nci_emul_pkt only_rsp[] = {{rsp_ok, sizeof(rsp_ok)}};
	uint32_t left;
	int ret;

	zassert_ok(nci_rf_t4t_add(fx_nci(), 0, &fx_t4t_join[0], &conf_t4t[0], conf_id4, 4));
	fx_start();
	(void)fx_find();
	raw_answer(0x1U, OID_DEACTIVATE, only_rsp, 1U);
	gate_arm(1U, 150U, 0U);
	ret = fx_be->api->deactivate(fx_be, NFCS_RELEASE_SLEEP);
	left = gate_end();
	zassert_true(gate.stalled, "the deadline did not pass with notifications waiting");
	zassert_equal(ret, -EIO);
	zassert_true(left > 0U, "all notifications were read after the deadline");
}

static const struct nfcs_listen_a flood_id = {
	.sens_res = {0x44U, 0x00U},
	.sel_res = 0x20U,
	.nfcid1_len = 7U,
	.nfcid1 = {0x04U, 0x11U, 0x22U, 0x33U, 0x44U, 0x55U, 0x66U},
};
static uint8_t flood_msg[64];
static size_t flood_msg_len;

NFCS_CE_T4T_DEFINE(flood_tag, &flood_id, flood_msg, sizeof(flood_msg), &flood_msg_len, false);

/* wait_event() in listen: no reader comes, and the wait still ends at its time. */
ZTEST(nci_faults, test_listen_wait_ends_at_its_deadline)
{
	const struct nfcs_discovery_cfg cfg = {.listen = &flood_tag};
	struct nfcs_backend_event evt = {0};
	uint32_t left;
	int ret;

	zassert_ok(fx_be->api->discovery_start(fx_be, &cfg));
	gate_arm(2U, 30U, 0U);
	burst_queue();
	ret = fx_be->api->wait_event(fx_be, &evt, K_MSEC(20));
	left = gate_end();
	zassert_true(gate.stalled, "the deadline did not pass with notifications waiting");
	zassert_equal(ret, -EAGAIN);
	zassert_true(left > 0U, "all notifications were read after the deadline");
}

/* wait_event() in discovery: no target comes, and the wait still ends at its time. */
ZTEST(nci_faults, test_discovery_wait_ends_at_its_deadline)
{
	struct nfcs_backend_event evt = {0};
	uint32_t left;
	int ret;

	fx_start();
	gate_arm(2U, 30U, 0U);
	burst_queue();
	ret = fx_be->api->wait_event(fx_be, &evt, K_MSEC(20));
	left = gate_end();
	zassert_true(gate.stalled, "the deadline did not pass with notifications waiting");
	zassert_equal(ret, -EAGAIN);
	zassert_true(left > 0U, "all notifications were read after the deadline");
}

/* reactivate(): the wait for the activation after RF_DISCOVER_SELECT ends at its time. */
ZTEST(nci_faults, test_reactivate_ends_at_its_deadline)
{
	static const uint8_t rsp_ok[] = {RSP_RF, OID_SELECT, 1U, 0x00U};
	static const struct nfcs_nci_emul_pkt only_rsp[] = {{rsp_ok, sizeof(rsp_ok)}};
	struct nfcs_backend_event evt = {0};
	uint32_t left;
	int ret;

	zassert_ok(nci_rf_t4t_add(fx_nci(), 0, &fx_t4t_join[0], &conf_t4t[0], conf_id4, 4));
	fx_start();
	(void)fx_find();
	raw_answer(0x1U, OID_SELECT, only_rsp, 1U);
	gate_arm(1U, NFCS_NCI_BACKEND_REACTIVATE_TIMEOUT_MS + 100U, 0U);
	/* The Sleep Mode before it is answered as it is; the phases start with the selection. */
	gate.after_oid = OID_SELECT;
	ret = fx_be->api->reactivate(fx_be, &evt);
	left = gate_end();
	zassert_true(gate.stalled, "the deadline did not pass with notifications waiting");
	zassert_equal(ret, -EIO);
	zassert_true(left > 0U, "all notifications were read after the deadline");
}

static enum nfcs_nci_emul_rf_result f_frame(void *ctx, const uint8_t *cmd, size_t len, uint8_t *ans,
					    size_t cap, size_t *ans_len, uint8_t *last_bits)
{
	ARG_UNUSED(ctx);
	ARG_UNUSED(cmd);
	ARG_UNUSED(len);
	ARG_UNUSED(ans);
	ARG_UNUSED(cap);
	*ans_len = 0U;
	*last_bits = 0U;

	return NFCS_NCI_EMUL_RF_SILENT;
}

/* t3t_poll(): the wait for RF_T3T_POLLING_NTF ends at its time. */
ZTEST(nci_faults, test_t3t_poll_ends_at_its_deadline)
{
	static const uint8_t rsp_ok[] = {RSP_RF, OID_T3T_POLLING, 1U, 0x00U};
	static const struct nfcs_nci_emul_pkt only_rsp[] = {{rsp_ok, sizeof(rsp_ok)}};
	const struct nfcs_discovery_cfg cfg = {.poll_techs = NFCS_TECH_BIT(NFCS_TECH_F)};
	const struct nfcs_nci_emul_rf_target t = {
		.kind = NFCS_NCI_EMUL_RF_T3T,
		.frame = f_frame,
		.sensf_res = {0x02U, 0xFEU, 0x00U, 0x51U, 0x62U, 0x73U, 0x84U, 0x01U},
	};
	uint8_t res[NFCS_T3T_POLL_RES_LEN];
	size_t count = 0U;
	uint32_t left;
	int ret;

	zassert_ok(nfcs_nci_emul_rf_add(fx_nci(), 0, &t));
	zassert_ok(fx_be->api->discovery_start(fx_be, &cfg));
	(void)fx_find();
	raw_answer(0x1U, OID_T3T_POLLING, only_rsp, 1U);
	gate_arm(1U, NFCS_NCI_BACKEND_T3T_POLL_TIMEOUT_MS + 100U, 0U);
	ret = fx_be->api->t3t_poll(fx_be, 0xFFFFU, 0U, 0U, res, 1U, &count);
	left = gate_end();
	zassert_true(gate.stalled, "the deadline did not pass with notifications waiting");
	zassert_equal(ret, -EIO);
	zassert_true(left > 0U, "all notifications were read after the deadline");
}

ZTEST_SUITE(nci_faults, NULL, NULL, conf_before, conf_after, NULL);

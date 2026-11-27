/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum NCI 2.0 sections 3.4, 7.1, Table 139 (message names); NFC Forum Type 2
 *          Tag Operation 1.1 (2011-05-31) section 5.1 (READ); NXP UM11495 Rev 1.8 section
 *          11.2.1, Table 99 (TAG_DETECTOR_CFG)
 */

/*
 * The bench trace (CONFIG_NFC_STACK_NCI_TRACE, nci_trace.h) and the stored
 * poll configuration (CONFIG_NFC_STACK_PN7160_POLL_CFG_LOG): control
 * messages named, data payloads never printed, the sleep list at each
 * discovery start, the chip's poll configuration logged.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/pm/device_runtime.h>
#include <zephyr/ztest.h>

#include <nfc_stack/xfer.h>

#include "fixture.h"
#include "log_capture.h"
#include "pn7160_emul.h"

#define TRACE "nfcs_l2_nci_trace"

/* READ of block 4. T2TOP section 5.1. */
static const uint8_t read4[] = {0x30, 0x04};

/* Bytes of block 4 that no control message carries. */
static const uint8_t secret[4] = {0xC3, 0x5A, 0x96, 0x69};

static size_t found(uint8_t level, const char *source, const char *w0, const char *w1)
{
	const char *const words[] = {w0, w1, NULL};

	return log_capture_find(level, source, words);
}

static void expect_trace(const char *w0, const char *w1)
{
	if (found(LOG_LEVEL_DBG, TRACE, w0, w1) == 0U) {
		log_capture_dump();
		zassert_unreachable("no trace line with '%s' '%s'", w0, (w1 != NULL) ? w1 : "");
	}
}

/* Control messages named in order of the start; the data of a READ not printed. */
ZTEST(nci_backend, test_trace_control_named_data_hidden)
{
	uint8_t rx[18];
	struct nfcs_xfer x = {
		.tx = read4,
		.tx_len = sizeof(read4),
		.rx = rx,
		.rx_cap = sizeof(rx),
		.timeout = K_MSEC(100),
	};

	memcpy(&conf_t2t[0].mem[16], secret, sizeof(secret));
	zassert_ok(nci_rf_t2t_add(fx_nci(), 0, &fx_t2t_join[0], &conf_t2t[0], conf_id4, 4));

	log_capture_clear();
	fx_start();
	expect_trace("CORE_RESET_CMD", NULL);
	expect_trace("CORE_RESET_NTF", NULL);
	expect_trace("CORE_INIT_RSP", NULL);
	expect_trace("init: ready after", NULL);
	expect_trace("RF_DISCOVER_MAP_CMD", NULL);
	expect_trace("RF_DISCOVER_CMD", ": 01 00 01");
	expect_trace("discovery start: sleep list", "0 entries");

	log_capture_clear();
	(void)fx_find();
	expect_trace("RF_INTF_ACTIVATED_NTF", NULL);

	log_capture_clear();
	zassert_ok(fx_be->api->exchange(fx_be, &x));
	zassert_equal(x.rx_len, 16U, "%zu bytes", x.rx_len);
	zassert_mem_equal(rx, secret, sizeof(secret));
	expect_trace("> DATA conn 0", "2 bytes");
	expect_trace("< DATA conn 0", NULL);
	/* The tag's bytes appear nowhere, in any module. */
	zassert_equal(found(LOG_LEVEL_DBG, NULL, "c3 5a 96 69", NULL), 0U);
	zassert_equal(found(LOG_LEVEL_DBG, NULL, "c35a9669", NULL), 0U);
}

/*
 * The session's power in the trace (nci_backend.h, Power): the runtime PM get
 * at the start and the put at the stop, each with the device's PM state
 * after it, and the chip part's session end.
 */
ZTEST(nci_backend, test_trace_session_power)
{
	const bool rpm = pm_device_runtime_is_enabled(fx_dev);

	fx_start();
	expect_trace("backend: start:", rpm ? "runtime PM get (runtime PM on): device active"
					    : "runtime PM get (runtime PM off)");
	zassert_ok(fx_be->api->stop(fx_be));
	expect_trace("session end: chip part 0", NULL);
	expect_trace("backend: stop:",
		     rpm ? "runtime PM put: 0; device suspended" : "runtime PM put: 0; device");
}

/* A target put to sleep is in the list shown when discovery starts again. */
ZTEST(nci_backend, test_trace_sleep_list_shown)
{
	struct nfcs_backend_event evt = {0};

	zassert_ok(nci_rf_t2t_add(fx_nci(), 0, &fx_t2t_join[0], &conf_t2t[0], conf_id4, 4));
	fx_start();
	(void)fx_find();
	zassert_ok(fx_be->api->deactivate(fx_be, NFCS_RELEASE_SLEEP));

	log_capture_clear();
	/* The sleeping target is not reported again; discovery starts again. */
	(void)fx_be->api->wait_event(fx_be, &evt, K_NO_WAIT);
	expect_trace("discovery again: sleep list", "1 entries");
	expect_trace("entry 0: NFCID1", NULL);
}

#if defined(CONFIG_NFC_STACK_PN7160_POLL_CFG_LOG)
/* The stored poll configuration is read at the start and logged; a tag detector is warned of. */
ZTEST(nci_backend, test_poll_cfg_logged)
{
	static const uint8_t on[] = {0x01};

	log_capture_clear();
	fx_start();
	zassert_true(found(LOG_LEVEL_INF, "nfcs_l0_pn7160", "TOTAL_DURATION", "0x03e8") > 0U);
	zassert_true(found(LOG_LEVEL_INF, "nfcs_l0_pn7160", "PA_DEVICES_LIMIT", "0x02") > 0U);
	zassert_true(found(LOG_LEVEL_INF, "nfcs_l0_pn7160", "TAG_DETECTOR_CFG", "0x00") > 0U);
	zassert_true(found(LOG_LEVEL_INF, "nfcs_l0_pn7160", "POLL_PROFILE_SEL_CFG", "0x00") > 0U);
	zassert_equal(found(LOG_LEVEL_WRN, "nfcs_l0_pn7160", "tag detector is on", NULL), 0U);
	(void)fx_be->api->stop(fx_be);

	zassert_ok(nfcs_nci_emul_cfg_set(fx_nci(), PN7160_EMUL_TAG_TAG_DETECTOR, on, 1U));
	/* The stored values are read at an initialisation: a start after a power loss has one. */
	nfcs_nci_power_lost(fx_dev);
	log_capture_clear();
	fx_start();
	zassert_true(found(LOG_LEVEL_WRN, "nfcs_l0_pn7160", "tag detector is on", NULL) > 0U);
}
#endif /* CONFIG_NFC_STACK_PN7160_POLL_CFG_LOG */

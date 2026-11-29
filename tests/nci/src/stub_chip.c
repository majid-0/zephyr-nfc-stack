/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum NCI 2.0 sections 12.2, 12.3.1
 */

#include <errno.h>
#include <string.h>

#include <zephyr/device.h>
#include <zephyr/init.h>
#include <zephyr/kernel.h>

#include "stub_chip.h"

struct stub_config {
	/* The core's part comes first (nci.h, Instance). */
	struct nfcs_nci_config nci;
	struct nfcs_nci_emul *emul;
	bool bad;
};

struct stub_data {
	/* The core's part comes first (nci.h, Instance). */
	struct nfcs_nci_data nci;
};

/*
 * Test bounds of a controller with no documents: 100 ms for a response and
 * for a credit, 1 s for a non-volatile configuration write, 3 resends 5 ms
 * apart.
 */
static const struct nfcs_nci_chip_desc stub_desc = {
	.boot_time_us = 0U,
	.rsp_timeout_ms = 100U,
	.config_rsp_timeout_ms = 1000U,
	.credit_timeout_ms = 100U,
	.write_retries = 3U,
	.write_retry_delay_ms = 5U,
	.config_nonvolatile = false,
};

static const struct nfcs_nci_chip_desc stub_nv_desc = {
	.boot_time_us = 0U,
	.rsp_timeout_ms = 100U,
	.config_rsp_timeout_ms = 1000U,
	.credit_timeout_ms = 100U,
	.write_retries = 3U,
	.write_retry_delay_ms = 5U,
	.config_nonvolatile = true,
};

static const struct nfcs_nci_chip_desc stub_vendor_desc = {
	.boot_time_us = STUB_VENDOR_BOOT_US,
	.rsp_timeout_ms = 100U,
	.config_rsp_timeout_ms = 1000U,
	.credit_timeout_ms = 100U,
	.write_retries = 3U,
	.write_retry_delay_ms = 5U,
	.config_nonvolatile = false,
};

struct stub_vendor_ctl stub_vendor_ctl;

static const struct stub_config *cfg_of(const struct device *dev)
{
	return dev->config;
}

static int stub_ready(const struct device *dev)
{
	return cfg_of(dev)->bad ? -ENODEV : 0;
}

static int stub_pending(const struct device *dev)
{
	return nfcs_nci_emul_pending(cfg_of(dev)->emul) ? 1 : 0;
}

static int stub_write(const struct device *dev, const uint8_t *pkt, size_t len)
{
	int ret = nfcs_nci_emul_host_write(cfg_of(dev)->emul, pkt, len);

	if (ret == -EAGAIN) {
		return -EAGAIN;
	}

	return (ret == 0) ? 0 : -EIO;
}

static int stub_read(const struct device *dev, uint8_t *pkt, size_t *len)
{
	int ret = nfcs_nci_emul_host_read(cfg_of(dev)->emul, pkt, NFCS_NCI_PKT_MAX, len);

	if ((ret == 0) && (stub_vendor_ctl.read_hook != NULL)) {
		stub_vendor_ctl.read_hook(dev, pkt, *len);
	}
	return (ret == 0) ? 0 : -EIO;
}

static int stub_hard_reset(const struct device *dev)
{
	const struct stub_config *cfg = cfg_of(dev);

	if (stub_vendor_ctl.hard_reset_rc != 0) {
		return stub_vendor_ctl.hard_reset_rc;
	}
	nfcs_nci_emul_hard_reset(cfg->emul, cfg->nci.desc->boot_time_us);

	return 0;
}

static int stub_vendor_init(const struct device *dev, const struct nfcs_nci_info *info,
			    unsigned int pass)
{
	if (stub_vendor_ctl.pass_count < ARRAY_SIZE(stub_vendor_ctl.passes)) {
		stub_vendor_ctl.passes[stub_vendor_ctl.pass_count++] = pass;
	}
	if (stub_vendor_ctl.vendor_init != NULL) {
		return stub_vendor_ctl.vendor_init(dev, info, pass);
	}

	return 0;
}

static void stub_ntf_hook(const struct device *dev, uint8_t gid, uint8_t oid,
			  const uint8_t *payload, size_t len)
{
	ARG_UNUSED(dev);

	if (stub_vendor_ctl.ntf_count < ARRAY_SIZE(stub_vendor_ctl.ntfs)) {
		struct stub_ntf *n = &stub_vendor_ctl.ntfs[stub_vendor_ctl.ntf_count++];

		n->gid = gid;
		n->oid = oid;
		n->len = (uint8_t)MIN(len, 255U);
		memcpy(n->payload, payload, MIN(len, sizeof(n->payload)));
	}
}

static int stub_session_state(const struct device *dev, enum nfcs_nci_session_state state)
{
	ARG_UNUSED(dev);

	if (stub_vendor_ctl.state_count < ARRAY_SIZE(stub_vendor_ctl.states)) {
		stub_vendor_ctl.states[stub_vendor_ctl.state_count++] = state;
	}

	return stub_vendor_ctl.session_state_rc;
}

static int stub_session_end(const struct device *dev)
{
	stub_vendor_ctl.end_calls++;
	if (nfcs_nci_ready(dev)) {
		stub_vendor_ctl.end_calls_ready++;
	}

	return 0;
}

static const struct nfcs_nci_chip_api stub_api = {
	.ready = stub_ready,
	.pending = stub_pending,
	.write = stub_write,
	.read = stub_read,
	.hard_reset = stub_hard_reset,
};

static const struct nfcs_nci_chip_api stub_vendor_api = {
	.ready = stub_ready,
	.pending = stub_pending,
	.write = stub_write,
	.read = stub_read,
	.hard_reset = stub_hard_reset,
	.vendor_init = stub_vendor_init,
	.ntf_hook = stub_ntf_hook,
	.session_state = stub_session_state,
	.session_end = stub_session_end,
};

/* The controller's request rises: wake the owner, as a chip part's interrupt would. */
static void stub_pending_changed(struct nfcs_nci_emul *emul, bool pending)
{
	if (pending) {
		nfcs_nci_rx_signal(nfcs_nci_emul_ctx(emul));
	}
}

static const struct nfcs_nci_emul_ops stub_emul_ops = {
	.pending_changed = stub_pending_changed,
};

static int stub_init(const struct device *dev)
{
	nfcs_nci_emul_init(cfg_of(dev)->emul, &stub_emul_ops, (void *)dev);

	return nfcs_nci_instance_init(dev);
}

#define STUB_DEFINE(name, desc_, api_, bad_)                                                       \
	static struct nfcs_nci_emul name##_emul;                                                   \
	static struct stub_data name##_data;                                                       \
	static const struct stub_config name##_config = {                                          \
		.nci = {.desc = &(desc_)},                                                         \
		.emul = &name##_emul,                                                              \
		.bad = (bad_),                                                                     \
	};                                                                                         \
	DEVICE_DEFINE(name, #name, stub_init, NULL, &name##_data, &name##_config, POST_KERNEL,     \
		      CONFIG_KERNEL_INIT_PRIORITY_DEVICE, &(api_))

STUB_DEFINE(stub, stub_desc, stub_api, false);
STUB_DEFINE(stub_nv, stub_nv_desc, stub_api, false);
STUB_DEFINE(stub_vendor, stub_vendor_desc, stub_vendor_api, false);
STUB_DEFINE(stub_bad, stub_desc, stub_api, true);

const struct device *const stub_bad_dev = DEVICE_GET(stub_bad);

static void stub_restart(const struct nci_target *t)
{
	nfcs_nci_emul_restart(t->emul);
	if (t == &stub_vendor_target) {
		memset(&stub_vendor_ctl, 0, sizeof(stub_vendor_ctl));
	}
}

static void stub_fail_next_read(const struct nci_target *t)
{
	nfcs_nci_emul_fail_read(t->emul, 1U);
}

const struct nci_target stub_target = {
	.name = "stub",
	.dev = DEVICE_GET(stub),
	.emul = &stub_emul,
	.desc = &stub_desc,
	.restart = stub_restart,
	.fail_next_read = stub_fail_next_read,
};

const struct nci_target stub_nv_target = {
	.name = "stub_nv",
	.dev = DEVICE_GET(stub_nv),
	.emul = &stub_nv_emul,
	.desc = &stub_nv_desc,
	.restart = stub_restart,
	.fail_next_read = stub_fail_next_read,
};

const struct nci_target stub_vendor_target = {
	.name = "stub_vendor",
	.dev = DEVICE_GET(stub_vendor),
	.emul = &stub_vendor_emul,
	.desc = &stub_vendor_desc,
	.restart = stub_restart,
	.fail_next_read = stub_fail_next_read,
};

/* The core tests run on the plain stub and on the one with vendor steps and a boot time. */
const struct nci_target *const nci_targets[NCI_TARGET_COUNT] = {&stub_target, &stub_vendor_target};
int nci_cmd_before_init[NCI_TARGET_COUNT];

/* Before the first test of any suite: the core's answer before any init. */
static int fixture_init(void)
{
	ARRAY_FOR_EACH(nci_targets, _i) {
		const struct nci_target *t = nci_targets[_i];

		uint8_t rsp[8];
		size_t len;

		nci_cmd_before_init[_i] = nci_test_cmd(t, rsp, sizeof(rsp), &len);
	}

	return 0;
}

SYS_INIT(fixture_init, APPLICATION, 99);

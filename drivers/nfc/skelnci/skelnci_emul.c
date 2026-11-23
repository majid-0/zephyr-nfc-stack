/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none (an invented chip; its data sheet is skelnci.h)
 */

/*
 * SKELETON: the emulated skelnci (skelnci_emul.h). PORT marks what a real
 * chip changes: its bus framing, its pins, its own commands, its defaults.
 */

#define DT_DRV_COMPAT vnd_skelnci

#include <errno.h>
#include <string.h>

#include <zephyr/device.h>
#include <zephyr/drivers/emul.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/gpio/gpio_emul.h>
#include <zephyr/drivers/i2c.h>
#include <zephyr/drivers/i2c_emul.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/util.h>

#include "nci_emul.h"
#include "nci_emul_rf.h"
#include "skelnci.h"
#include "skelnci_emul.h"

/* Status octets of RF_ISO_DEP_NAK_PRESENCE_NTF: STATUS_OK and STATUS_FAILED. NCI 2.0 Table 129. */
#define EMUL_PRESENCE_OK   0x00U
#define EMUL_PRESENCE_GONE 0x03U

/* Static RF Connection of an activation: 255-byte payloads, one credit. Chosen. */
#define EMUL_RF_MAX_PAYLOAD 255U
#define EMUL_RF_CREDITS     1U

/* Firmware version GET_VERSION reports. Chosen. */
#define EMUL_FW_MAJOR 1U
#define EMUL_FW_MINOR 0U

struct skelnci_emul_cfg {
	struct gpio_dt_spec irq;
	struct gpio_dt_spec en;
};

struct skelnci_emul_data {
	const struct emul *target;
	struct nfcs_nci_emul nci;
	struct nfcs_nci_emul_rf rf;
	struct gpio_callback en_cb;
	/* EN high. */
	bool en;
	/* When EN fell, for the shortest reset pulse. */
	uint32_t en_low_cyc;
	/* The header of the head packet was read; its payload comes next. */
	bool header_read;
	uint32_t fail_skip;
	uint32_t fail_count;
};

static bool en_level(const struct skelnci_emul_cfg *cfg)
{
	int raw = gpio_emul_output_get(cfg->en.port, cfg->en.pin);

	/* Not an output yet: the chip's pull-down holds EN low. PORT: the chip's pin. */
	return (raw > 0) != ((cfg->en.dt_flags & GPIO_ACTIVE_LOW) != 0U);
}

static void irq_drive(const struct skelnci_emul_cfg *cfg, bool active)
{
	gpio_flags_t flags;

	if ((gpio_emul_flags_get(cfg->irq.port, cfg->irq.pin, &flags) != 0) ||
	    ((flags & GPIO_INPUT) == 0U)) {
		/* The host has not made it an input yet. */
		return;
	}
	(void)gpio_emul_input_set(cfg->irq.port, cfg->irq.pin,
				  (active != ((cfg->irq.dt_flags & GPIO_ACTIVE_LOW) != 0U)) ? 1
											    : 0);
}

static void pending_changed(struct nfcs_nci_emul *nci, bool pending)
{
	const struct emul *target = nfcs_nci_emul_ctx(nci);

	irq_drive(target->cfg, pending);
}

/* The chip's own commands. PORT: the user manual's. */
static int chip_cmd(struct nfcs_nci_emul *nci, uint8_t gid, uint8_t oid, const uint8_t *payload,
		    size_t len)
{
	ARG_UNUSED(payload);

	if ((gid == NFCS_NCI_EMUL_GID_PROP) && (oid == SKELNCI_OID_GET_VERSION)) {
		uint8_t rsp[SKELNCI_VERSION_RSP_LEN] = {NFCS_NCI_EMUL_STATUS_OK, EMUL_FW_MAJOR,
							EMUL_FW_MINOR};

		if (len != 0U) {
			rsp[0] = NFCS_NCI_EMUL_STATUS_SYNTAX_ERROR;
		}
		nfcs_nci_emul_reply(nci, gid, oid, rsp, sizeof(rsp));
		return 0;
	}
	return -ENOENT;
}

static const struct nfcs_nci_emul_ops chip_ops = {
	.cmd = chip_cmd,
	.pending_changed = pending_changed,
};

/* EN changed (gpio_emul calls back on output changes). */
static void en_changed(const struct device *port, struct gpio_callback *cb, uint32_t pins)
{
	struct skelnci_emul_data *data = CONTAINER_OF(cb, struct skelnci_emul_data, en_cb);
	bool en = en_level(data->target->cfg);
	uint32_t now = k_cycle_get_32();

	ARG_UNUSED(port);
	ARG_UNUSED(pins);
	if (en == data->en) {
		return;
	}
	data->en = en;
	data->header_read = false;
	if (!en) {
		data->en_low_cyc = now;
		nfcs_nci_emul_power_off(&data->nci);
		return;
	}
	if (k_cyc_to_us_floor32(now - data->en_low_cyc) < SKELNCI_RESET_US) {
		nfcs_nci_emul_violate(&data->nci, "EN low shorter than the reset pulse");
	}
	nfcs_nci_emul_hard_reset(&data->nci, SKELNCI_BOOT_US);
}

/* A scripted read fault: after @c fail_skip good reads, @c fail_count failed ones. */
static bool read_fails(struct skelnci_emul_data *data)
{
	if (data->fail_skip > 0U) {
		data->fail_skip--;
		return false;
	}
	if (data->fail_count > 0U) {
		data->fail_count--;
		return true;
	}
	return false;
}

static int skelnci_emul_transfer(const struct emul *target, struct i2c_msg *msgs, int num_msgs,
				 int addr)
{
	struct skelnci_emul_data *data = target->data;

	ARG_UNUSED(addr);
	if (!data->en) {
		/* Powered down: no acknowledge. */
		nfcs_nci_emul_violate(&data->nci, "I2C transfer while EN is low");
		return -EIO;
	}
	if (num_msgs != 1) {
		nfcs_nci_emul_violate(&data->nci, "I2C transfer of more than one message");
		return -EIO;
	}

	if ((msgs[0].flags & I2C_MSG_READ) == 0U) {
		/* A NACK refuses the packet (skelnci.h). */
		return (nfcs_nci_emul_host_write(&data->nci, msgs[0].buf, msgs[0].len) == 0) ? 0
											     : -EIO;
	}

	if (read_fails(data)) {
		return -EIO;
	}

	size_t len = 0U;
	const uint8_t *head = nfcs_nci_emul_head(&data->nci, &len);

	if (head == NULL) {
		nfcs_nci_emul_read_idle(&data->nci);
		memset(msgs[0].buf, 0, msgs[0].len);
		return 0;
	}
	if (!data->header_read) {
		/* PORT: the chip's read framing. Here: the header alone first. */
		if (msgs[0].len != NFCS_NCI_EMUL_HDR_LEN) {
			nfcs_nci_emul_violate(&data->nci, "header read not of 3 bytes");
		}
		memcpy(msgs[0].buf, head, MIN(msgs[0].len, NFCS_NCI_EMUL_HDR_LEN));
		if (len == NFCS_NCI_EMUL_HDR_LEN) {
			nfcs_nci_emul_head_done(&data->nci);
		} else {
			data->header_read = true;
		}
		return 0;
	}
	if (msgs[0].len != (len - NFCS_NCI_EMUL_HDR_LEN)) {
		nfcs_nci_emul_violate(&data->nci, "payload read not of the header's length");
	}
	memcpy(msgs[0].buf, &head[NFCS_NCI_EMUL_HDR_LEN],
	       MIN(msgs[0].len, len - NFCS_NCI_EMUL_HDR_LEN));
	data->header_read = false;
	nfcs_nci_emul_head_done(&data->nci);
	return 0;
}

static const struct i2c_emul_api skelnci_emul_api = {
	.transfer = skelnci_emul_transfer,
};

void skelnci_emul_restart(const struct emul *target)
{
	const struct skelnci_emul_cfg *cfg = target->cfg;
	struct skelnci_emul_data *data = target->data;
	struct nfcs_nci_emul_init_info ii;

	nfcs_nci_emul_restart(&data->nci);
	/* PORT: the chip's CORE_INIT_RSP. Here: the Frame and ISO-DEP RF Interfaces. */
	nfcs_nci_emul_init_info_get(&data->nci, &ii);
	ii.intf_count = 2U;
	ii.intf[0] = 0x01U;
	ii.intf[1] = 0x02U;
	nfcs_nci_emul_init_info_set(&data->nci, &ii);
	nfcs_nci_emul_rf_restart(&data->nci);
	nfcs_nci_emul_rf_config(&data->nci, SKELNCI_POLL_DEVICES_MAX,
				SKELNCI_DISCOVERY_PERIOD_MS * 1000U, EMUL_PRESENCE_OK,
				EMUL_PRESENCE_GONE, EMUL_RF_MAX_PAYLOAD, EMUL_RF_CREDITS);
	data->header_read = false;
	data->fail_skip = 0U;
	data->fail_count = 0U;
	data->en = en_level(cfg);
	data->en_low_cyc = k_cycle_get_32();
	if (!data->en) {
		nfcs_nci_emul_power_off(&data->nci);
	}
	irq_drive(cfg, false);
}

struct nfcs_nci_emul *skelnci_emul_nci(const struct emul *target)
{
	struct skelnci_emul_data *data = target->data;

	return &data->nci;
}

void skelnci_emul_fail_read(const struct emul *target, uint32_t skip, uint32_t count)
{
	struct skelnci_emul_data *data = target->data;

	data->fail_skip = skip;
	data->fail_count = count;
}

bool skelnci_emul_powered(const struct emul *target)
{
	struct skelnci_emul_data *data = target->data;

	return data->en;
}

static int skelnci_emul_init(const struct emul *target, const struct device *parent)
{
	const struct skelnci_emul_cfg *cfg = target->cfg;
	struct skelnci_emul_data *data = target->data;

	ARG_UNUSED(parent);
	data->target = target;
	nfcs_nci_emul_init(&data->nci, &chip_ops, (void *)target);
	nfcs_nci_emul_rf_init(&data->rf, &data->nci);
	gpio_init_callback(&data->en_cb, en_changed, BIT(cfg->en.pin));
	(void)gpio_add_callback(cfg->en.port, &data->en_cb);
	skelnci_emul_restart(target);
	return 0;
}

#define SKELNCI_EMUL_DEFINE(inst)                                                                  \
	static struct skelnci_emul_data skelnci_emul_data_##inst;                                  \
	static const struct skelnci_emul_cfg skelnci_emul_cfg_##inst = {                           \
		.irq = GPIO_DT_SPEC_INST_GET(inst, irq_gpios),                                     \
		.en = GPIO_DT_SPEC_INST_GET(inst, en_gpios),                                       \
	};                                                                                         \
	EMUL_DT_INST_DEFINE(inst, skelnci_emul_init, &skelnci_emul_data_##inst,                    \
			    &skelnci_emul_cfg_##inst, &skelnci_emul_api, NULL)

DT_INST_FOREACH_STATUS_OKAY(SKELNCI_EMUL_DEFINE)

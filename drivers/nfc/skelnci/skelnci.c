/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none (an invented chip; its data sheet is skelnci.h)
 */

/*
 * SKELETON: the chip part of an NCI controller on the shared NCI 2.0 core
 * (doc/porting.md, "NCI path"): devices from devicetree, the I2C transport,
 * the IRQ and enable pins, the hard reset, one vendor initialisation step,
 * and device power management. Everything NCI itself does is the core's
 * (subsys/nfc_stack/nci/nci.h); the backend on top is defined by the line
 * for vnd,skelnci in subsys/nfc_stack/backend/nci_dt.c.
 *
 * To start a port: copy drivers/nfc/skelnci/ to drivers/nfc/<chip>/, rename
 * skelnci and SKELNCI, replace skelnci.h with the chip's facts and cite the
 * user manual for each, and rewrite what each PORT comment names. One file
 * per bus is the pattern when a chip has more than one (drivers/nfc/pn7160);
 * this chip has I2C only, so its transport is in this file.
 */

#define DT_DRV_COMPAT vnd_skelnci

#include <errno.h>

#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/i2c.h>
#include <zephyr/logging/log.h>
#include <zephyr/pm/device.h>
#include <zephyr/pm/device_runtime.h>

#include "nci.h"
#include "skelnci.h"

LOG_MODULE_REGISTER(nfcs_l0_skelnci, CONFIG_NFC_STACK_SKELNCI_LOG_LEVEL);

struct skelnci_config {
	/* The core's part; first member (nci.h, Instance). */
	struct nfcs_nci_config nci;
	struct i2c_dt_spec i2c;
	struct gpio_dt_spec irq;
	struct gpio_dt_spec en;
};

struct skelnci_data {
	/* The core's part; first member (nci.h, Instance). */
	struct nfcs_nci_data nci;
	const struct device *dev;
	struct gpio_callback irq_cb;
	/* The response of the vendor command. */
	uint8_t rsp[SKELNCI_VERSION_RSP_LEN];
	/*
	 * A session is open on the chip: set by hard_reset() (a cold start) and by
	 * session_state() (a warm one, whose first report comes before any command),
	 * cleared by session_end(). Without runtime PM it is what holds the device
	 * (skelnci_pm_action()).
	 */
	bool session_open;
};

/*
 * What the core needs to know of the chip. PORT: each value from the chip's
 * documents, cited; NCI 2.0 gives no response or credit time, so a chip
 * that gives none either is "chosen" here, as these are.
 */
static const struct nfcs_nci_chip_desc skelnci_desc = {
	.boot_time_us = SKELNCI_BOOT_US,
	/* Chosen. */
	.rsp_timeout_ms = 100U,
	/* Chosen; unused, the configuration is volatile. */
	.config_rsp_timeout_ms = 1000U,
	/* Chosen. */
	.credit_timeout_ms = 1000U,
	/* Chosen: a NACKed write is sent again three times, 5 ms apart. */
	.write_retries = 3U,
	.write_retry_delay_ms = 5U,
	.config_nonvolatile = false,
	.poll_devices_max = SKELNCI_POLL_DEVICES_MAX,
	/* STATUS_OK, NCI 2.0 section 8.3.2.5: the chip keeps to the standard. */
	.nak_presence_ok = 0x00U,
	.discovery_period_ms = SKELNCI_DISCOVERY_PERIOD_MS,
	/* None: a chip of this skeleton states no Listen B defaults, so it keeps what it holds. */
	.listen_b_defaults = NULL,
};

static int skelnci_ready(const struct device *dev)
{
	const struct skelnci_config *cfg = dev->config;

	if (!i2c_is_ready_dt(&cfg->i2c) || !gpio_is_ready_dt(&cfg->irq) ||
	    !gpio_is_ready_dt(&cfg->en)) {
		LOG_ERR("%s: I2C bus or a GPIO controller not ready", dev->name);
		return -ENODEV;
	}
	return 0;
}

static int skelnci_pending(const struct device *dev)
{
	const struct skelnci_config *cfg = dev->config;
	int level = gpio_pin_get_dt(&cfg->irq);

	if (level < 0) {
		return -EIO;
	}
	return (level != 0) ? 1 : 0;
}

/* PORT: the chip's write. Here one I2C write per packet; a NACK refuses it. */
static int skelnci_write(const struct device *dev, const uint8_t *pkt, size_t len)
{
	const struct skelnci_config *cfg = dev->config;

	if (i2c_write_dt(&cfg->i2c, pkt, len) < 0) {
		/* The I2C API does not tell a NACK from another failure: taken as refused. */
		return -EAGAIN;
	}
	return 0;
}

/* PORT: the chip's read. Here the header, then the payload it announces. */
static int skelnci_read(const struct device *dev, uint8_t *pkt, size_t *len)
{
	const struct skelnci_config *cfg = dev->config;
	size_t payload;

	if (i2c_read_dt(&cfg->i2c, pkt, NFCS_NCI_HDR_LEN) < 0) {
		return -EIO;
	}
	payload = pkt[2];
	if ((payload > 0U) && (i2c_read_dt(&cfg->i2c, &pkt[NFCS_NCI_HDR_LEN], payload) < 0)) {
		return -EIO;
	}
	*len = NFCS_NCI_HDR_LEN + payload;
	return 0;
}

static int skelnci_hard_reset(const struct device *dev)
{
	const struct skelnci_config *cfg = dev->config;
	struct skelnci_data *data = dev->data;

#ifdef CONFIG_PM_DEVICE
	enum pm_device_state state;

	if ((pm_device_state_get(dev, &state) == 0) && (state != PM_DEVICE_STATE_ACTIVE)) {
		return -EBUSY;
	}
#endif
	/* A reset starts a session: the device is held until session_end() (nci.h). */
	data->session_open = true;
	/* PORT: the chip's reset pulse. Here: enable low for SKELNCI_RESET_US. */
	if (gpio_pin_set_dt(&cfg->en, 0) < 0) {
		return -EIO;
	}
	k_busy_wait(SKELNCI_RESET_US);
	if (gpio_pin_set_dt(&cfg->en, 1) < 0) {
		return -EIO;
	}
	return 0;
}

/*
 * The chip's own step after CORE_INIT_RSP. PORT: what the user manual asks
 * for. Here one proprietary command that reads the firmware version. A step
 * that writes configuration taking effect only after a reset returns
 * NFCS_NCI_VENDOR_INIT_AGAIN on pass 0 (pn7160_vendor.c does).
 */
static int skelnci_vendor_init(const struct device *dev, const struct nfcs_nci_info *info,
			       unsigned int pass)
{
	struct skelnci_data *data = dev->data;
	size_t len = 0U;
	int ret;

	ARG_UNUSED(info);
	ARG_UNUSED(pass);

	ret = nfcs_nci_cmd(dev, NFCS_NCI_GID_PROPRIETARY, SKELNCI_OID_GET_VERSION, NULL, 0U,
			   data->rsp, sizeof(data->rsp), &len);
	if (ret != 0) {
		return ret;
	}
	if ((len != SKELNCI_VERSION_RSP_LEN) || (data->rsp[0] != 0x00U)) {
		LOG_ERR("%s: version: %zu bytes, status 0x%02x", dev->name, len, data->rsp[0]);
		return -EIO;
	}
	LOG_DBG("%s: firmware %u.%u", dev->name, data->rsp[1], data->rsp[2]);
	return 0;
}

/*
 * The state of the session, once for each change (nci.h, session_state()). PORT:
 * the chip's power mode for each state, set with the chip's own command
 * (pn7160_vendor.c sets Standby off while it discovers, has a target or has a
 * card active, and on while it only listens). Here the chip has no power
 * mode: the state is only noted, so that the device counts as held. The core
 * calls it only with an initialised controller, and returns -EBUSY itself
 * for one that is not: this part never sees that case.
 */
static int skelnci_session_state(const struct device *dev, enum nfcs_nci_session_state state)
{
	struct skelnci_data *data = dev->data;

	switch (state) {
	case NFCS_NCI_SESSION_DISCOVERING:
	case NFCS_NCI_SESSION_TARGET:
	case NFCS_NCI_SESSION_LISTENING:
	case NFCS_NCI_SESSION_CARD_ACTIVE:
		data->session_open = true;
		return 0;
	default:
		return -EINVAL;
	}
}

/*
 * The end of the session (nci.h, session_end()), before the runtime PM put that
 * follows: a device with a session open is not suspended. PORT: the chip's
 * power mode for the end of a session, if it has one.
 */
static int skelnci_session_end(const struct device *dev)
{
	struct skelnci_data *data = dev->data;

	data->session_open = false;
	return 0;
}

static const struct nfcs_nci_chip_api skelnci_api = {
	.ready = skelnci_ready,
	.pending = skelnci_pending,
	.write = skelnci_write,
	.read = skelnci_read,
	.hard_reset = skelnci_hard_reset,
	.vendor_init = skelnci_vendor_init,
	.session_state = skelnci_session_state,
	.session_end = skelnci_session_end,
	/* PORT: a hook that logs the chip's own notifications, if it has any. */
	.ntf_hook = NULL,
};

/* Interrupt context: wake the owner, nothing else. */
static void irq_callback(const struct device *port, struct gpio_callback *cb, gpio_port_pins_t pins)
{
	struct skelnci_data *data = CONTAINER_OF(cb, struct skelnci_data, irq_cb);

	ARG_UNUSED(port);
	ARG_UNUSED(pins);
	nfcs_nci_rx_signal(data->dev);
}

static int skelnci_pm_action(const struct device *dev, enum pm_device_action action)
{
	const struct skelnci_config *cfg = dev->config;
	struct skelnci_data *data = dev->data;
	enum pm_device_state state = PM_DEVICE_STATE_ACTIVE;

	switch (action) {
	case PM_DEVICE_ACTION_SUSPEND:
		/*
		 * The -EBUSY rule: a device that is in use is not suspended (the PN7160's
		 * pn7160_pm_action() has it too). In use is, with runtime PM, a
		 * reference held; without it, a session open. Zephyr's asynchronous
		 * suspend work asserts that this action succeeds, so it is refused only
		 * for a holder that is still there: not during a delayed suspend, whose
		 * state is suspending (a get that arrives then raises the count before
		 * it waits for it).
		 */
		(void)pm_device_state_get(dev, &state);
		if ((pm_device_runtime_is_enabled(dev) && (pm_device_runtime_usage(dev) > 0) &&
		     (state != PM_DEVICE_STATE_SUSPENDING)) ||
		    (!pm_device_runtime_is_enabled(dev) && data->session_open)) {
			return -EBUSY;
		}
		/* PORT: the chip's power-down. Here enable low; the chip loses its state. */
		if (gpio_pin_set_dt(&cfg->en, 0) < 0) {
			/*
			 * PORT: Zephyr's delayed suspend work asserts that this action returns 0
			 * and has given the device up already, so a failure there is logged and
			 * the device is counted suspended; the chip's state is dropped as for a
			 * suspend. The next RESUME brings the chip up from whatever state it is
			 * in: here nfcs_nci_init() resets it. A suspend that runs at once
			 * returns its error.
			 */
			if (state != PM_DEVICE_STATE_SUSPENDING) {
				return -EIO;
			}
			LOG_ERR("%s: delayed suspend failed; the device is counted suspended",
				dev->name);
		}
		nfcs_nci_power_lost(dev);
		return 0;
	case PM_DEVICE_ACTION_RESUME:
		/* The chip stays down until nfcs_nci_init() resets it. */
		return 0;
	default:
		return -ENOTSUP;
	}
}

static int skelnci_init(const struct device *dev)
{
	const struct skelnci_config *cfg = dev->config;
	struct skelnci_data *data = dev->data;
	int ret;

	data->dev = dev;
	ret = nfcs_nci_instance_init(dev);
	if (ret < 0) {
		return ret;
	}
	/* Down from the start: the chip is reset when the core initialises it. */
	ret = gpio_pin_configure_dt(&cfg->en, GPIO_OUTPUT_INACTIVE);
	if (ret == 0) {
		ret = gpio_pin_configure_dt(&cfg->irq, GPIO_INPUT);
	}
	if (ret == 0) {
		gpio_init_callback(&data->irq_cb, irq_callback, BIT(cfg->irq.pin));
		ret = gpio_add_callback_dt(&cfg->irq, &data->irq_cb);
	}
	if (ret == 0) {
		/* The level says whether a packet waits; the edge only wakes the owner. */
		ret = gpio_pin_interrupt_configure_dt(&cfg->irq, GPIO_INT_EDGE_TO_ACTIVE);
	}
	if (ret < 0) {
		LOG_ERR("%s: pins: %d", dev->name, ret);
		return ret;
	}
	return pm_device_driver_init(dev, skelnci_pm_action);
}

#define SKELNCI_DEFINE(inst)                                                                       \
	BUILD_ASSERT((DT_INST_REG_ADDR(inst) >= SKELNCI_I2C_ADDR_FIRST) &&                         \
			     (DT_INST_REG_ADDR(inst) <= SKELNCI_I2C_ADDR_LAST),                    \
		     "skelnci answers at I2C addresses 0x30 to 0x37 only");                        \
	static const struct skelnci_config skelnci_config_##inst = {                               \
		.nci = {.desc = &skelnci_desc},                                                    \
		.i2c = I2C_DT_SPEC_INST_GET(inst),                                                 \
		.irq = GPIO_DT_SPEC_INST_GET(inst, irq_gpios),                                     \
		.en = GPIO_DT_SPEC_INST_GET(inst, en_gpios),                                       \
	};                                                                                         \
	static struct skelnci_data skelnci_data_##inst;                                            \
	PM_DEVICE_DT_INST_DEFINE(inst, skelnci_pm_action);                                         \
	DEVICE_DT_INST_DEFINE(inst, skelnci_init, PM_DEVICE_DT_INST_GET(inst),                     \
			      &skelnci_data_##inst, &skelnci_config_##inst, POST_KERNEL,           \
			      CONFIG_NFC_STACK_SKELNCI_INIT_PRIORITY, &skelnci_api);

DT_INST_FOREACH_STATUS_OKAY(SKELNCI_DEFINE)

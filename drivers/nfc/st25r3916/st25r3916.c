/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: ST DS12484 Rev 8 and DS13541 Rev 11, sections 4.2.11 (B 4.2.10), 4.3.3, 4.5, 5.5
 */

/*
 * ST25R3916 and ST25R3916B devices from devicetree.
 *
 * One driver serves both compatibles; the compatible says which IC type code
 * to expect. Init checks that the bus and the IRQ pin are ready, sets up the
 * interrupt service, and hands the chip to device power management. The
 * power-on action checks that the chip on the bus is the one the node
 * describes, so a missing or wrong chip leaves the device not ready. Without
 * CONFIG_PM_DEVICE, or without runtime PM on the node, the chip ends init in
 * Ready mode; with runtime PM enabled on the node it stays in Power-down mode
 * until the first runtime reference.
 */

#include <errno.h>
#include <stdint.h>

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/spi.h>
#include <zephyr/logging/log.h>
#include <zephyr/pm/device.h>
#include <zephyr/sys/util.h>

#include "st25r3916_bus.h"
#include "st25r3916_irq.h"
#include "st25r3916_priv.h"
#include "st25r3916_reg.h"

LOG_MODULE_REGISTER(st25r3916, CONFIG_NFC_STACK_ST25R3916_LOG_LEVEL);

/*
 * SPI mode the chip requires: 8-bit words, most significant bit first, clock
 * idle low and data sampled on the falling edge (CPOL 0, CPHA 1). DS12484
 * section 4.3.3; DS13541 section 4.3.3.
 */
#define ST25R3916_SPI_OPERATION                                                                    \
	(SPI_OP_MODE_CONTROLLER | SPI_WORD_SET(8) | SPI_TRANSFER_MSB | SPI_MODE_CPHA)

int st25r3916_check_id(const struct device *dev)
{
	const struct st25r3916_config *cfg = dev->config;
	uint8_t id;
	uint8_t type;
	int ret;

	ret = st25r3916_reg_read(dev, ST25R3916_REG_IC_IDENTITY, &id);
	if (ret < 0) {
		return ret;
	}

	type = FIELD_GET(ST25R3916_FIELD_IC_TYPE, id);
	if (type != cfg->ic_type) {
		LOG_ERR("%s: expected IC type 0x%02x, found 0x%02x (identity 0x%02x)", dev->name,
			cfg->ic_type, type, id);
		return -ENODEV;
	}

	LOG_INF("%s: IC type 0x%02x, revision %u", dev->name, type,
		(unsigned int)FIELD_GET(ST25R3916_FIELD_IC_REV, id));

	return 0;
}

static int st25r3916_init(const struct device *dev)
{
	const struct st25r3916_config *cfg = dev->config;
	int ret;

	if (!spi_is_ready_dt(&cfg->bus)) {
		LOG_ERR("%s: SPI bus not ready", dev->name);
		return -ENODEV;
	}

	if (!gpio_is_ready_dt(&cfg->irq)) {
		LOG_ERR("%s: IRQ GPIO port not ready", dev->name);
		return -ENODEV;
	}

	ret = gpio_pin_configure_dt(&cfg->irq, GPIO_INPUT);
	if (ret < 0) {
		LOG_ERR("%s: IRQ pin configuration: %d", dev->name, ret);
		return ret;
	}

	ret = st25r3916_irq_init(dev);
	if (ret < 0) {
		return ret;
	}

	/*
	 * The rest needs the chip to be powered: the power-on action checks
	 * which chip is there and sets it up. If the chip sits on a power
	 * domain that is still off, that happens when the domain turns on.
	 */
	return pm_device_driver_init(dev, st25r3916_pm_action);
}

/*
 * One device for instance @p inst of the current compatible, named by @p name.
 * A devicetree SPI property that would change the frame format is a build
 * error, because the chip would not understand a single frame. The supply
 * mode selects sup3V (DS12484 section 4.2.11; DS13541 section 4.2.10).
 */
#define ST25R3916_DEFINE(inst, name, type)                                                         \
	BUILD_ASSERT(DT_INST_PROP(inst, spi_max_frequency) <= ST25R3916_SPI_MAX_HZ,                \
		     "spi-max-frequency is above what the chip takes");                            \
	BUILD_ASSERT(!DT_INST_PROP(inst, spi_cpol) && !DT_INST_PROP(inst, spi_lsb_first) &&        \
			     !DT_INST_PROP(inst, spi_cs_high) && !DT_INST_PROP(inst, spi_hold_cs), \
		     "spi-cpol, spi-lsb-first, spi-cs-high and spi-hold-cs do not fit the chip");  \
	static const struct st25r3916_config name##_config_##inst = {                              \
		.bus = SPI_DT_SPEC_INST_GET(inst, ST25R3916_SPI_OPERATION),                        \
		.irq = GPIO_DT_SPEC_INST_GET(inst, irq_gpios),                                     \
		.ic_type = (type),                                                                 \
		.supply_3v3 = DT_INST_ENUM_HAS_VALUE(inst, st_supply_mode, 3v3),                   \
		.strong_io_drive = DT_INST_PROP(inst, st_strong_io_drive),                         \
	};                                                                                         \
	static struct st25r3916_data name##_data_##inst;                                           \
	PM_DEVICE_DT_INST_DEFINE(inst, st25r3916_pm_action);                                       \
	DEVICE_DT_INST_DEFINE(inst, st25r3916_init, PM_DEVICE_DT_INST_GET(inst),                   \
			      &name##_data_##inst, &name##_config_##inst, POST_KERNEL,             \
			      CONFIG_NFC_STACK_ST25R3916_INIT_PRIORITY, NULL);

#define DT_DRV_COMPAT st_st25r3916
DT_INST_FOREACH_STATUS_OKAY_VARGS(ST25R3916_DEFINE, st25r3916, ST25R3916_IC_TYPE_ST25R3916)
#undef DT_DRV_COMPAT

#define DT_DRV_COMPAT st_st25r3916b
DT_INST_FOREACH_STATUS_OKAY_VARGS(ST25R3916_DEFINE, st25r3916b, ST25R3916_IC_TYPE_ST25R3916B)
#undef DT_DRV_COMPAT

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
#include <zephyr/kernel.h>
#include <zephyr/pm/device.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/util.h>

#include <nfc_stack/compat.h>
#include <nfc_stack/drivers/st25r3916.h>

#include "st25r3916_bus.h"
#include "st25r3916_irq.h"
#include "st25r3916_priv.h"
#include "st25r3916_reg.h"

LOG_MODULE_REGISTER(nfcs_l0_st25r3916, CONFIG_NFC_STACK_ST25R3916_LOG_LEVEL);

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

/*
 * The holder and the abort mark (st25r3916_priv.h): two atomics, no lock.
 * @c holder is the token of the user holding the chip. @c abort_state counts
 * the takes and gives in its upper bits and carries the mark in bit 0; every
 * take and give moves the count on and clears the mark in one
 * compare-and-swap, and an abort sets the mark only with a compare-and-swap
 * on the value it read while its token held the chip. A mark therefore
 * belongs to one holding: an abort meant for one user never cuts short a
 * frame of the next. No logging: these may run in an interrupt.
 */

/*
 * The next holding: count moved on, mark cleared. Worked on unsigned; the
 * result stays within ST25R3916_HOLDING_COUNT, so it converts back as is.
 */
static void abort_state_next(struct st25r3916_data *data)
{
	atomic_val_t old;
	unsigned long next;

	do {
		old = atomic_get(&data->abort_state);
		next = (((unsigned long)old) + ST25R3916_HOLDING_STEP) & ST25R3916_HOLDING_COUNT;
	} while (!atomic_cas(&data->abort_state, old, (atomic_val_t)next));
}

/* Set (@p mark true) or clear the mark while @p who holds the chip; nothing otherwise. */
static void abort_state_mark(const struct device *dev, void *who, bool mark)
{
	struct st25r3916_data *data = dev->data;
	atomic_val_t old;
	unsigned long next;

	if (who == NULL) {
		return;
	}
	do {
		old = atomic_get(&data->abort_state);
		if (atomic_ptr_get(&data->holder) != who) {
			return;
		}
		next = (unsigned long)old;
		next = mark ? (next | ST25R3916_ABORT_MARK) : (next & ~ST25R3916_ABORT_MARK);
	} while (!atomic_cas(&data->abort_state, old, (atomic_val_t)next));
}

int st25r3916_take(const struct device *dev, void *who)
{
	struct st25r3916_data *data = dev->data;

	if (who == NULL) {
		return -EINVAL;
	}

	if (atomic_ptr_cas(&data->holder, NULL, who)) {
		abort_state_next(data);
		return 0;
	}

	return (atomic_ptr_get(&data->holder) == who) ? 0 : -EBUSY;
}

void st25r3916_give(const struct device *dev, void *who)
{
	struct st25r3916_data *data = dev->data;

	if ((who == NULL) || (atomic_ptr_get(&data->holder) != who)) {
		return;
	}
	abort_state_next(data);
	(void)atomic_ptr_cas(&data->holder, who, NULL);
}

void st25r3916_abort(const struct device *dev, void *who)
{
	struct st25r3916_data *data = dev->data;

	abort_state_mark(dev, who, true);
	/* Wakes a frame's wait, which then looks at the mark. */
	k_sem_give(&data->irq_sem);
}

void st25r3916_abort_clear(const struct device *dev, void *who)
{
	abort_state_mark(dev, who, false);
}

bool st25r3916_abort_marked(const struct device *dev)
{
	struct st25r3916_data *data = dev->data;

	return (((unsigned long)atomic_get(&data->abort_state)) & ST25R3916_ABORT_MARK) != 0UL;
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

/* RF setting of register @p addr: element @p idx of an array @p prop, or an int @p prop. */
#define ST25R3916_RF_ARRAY(inst, prop, idx, addr)                                                  \
	{.reg = (addr),                                                                            \
	 .declared = DT_INST_NODE_HAS_PROP(inst, prop),                                            \
	 .val = COND_CODE_1(DT_INST_NODE_HAS_PROP(inst, prop),                                     \
			    (DT_INST_PROP_BY_IDX(inst, prop, idx)), (0U))}
#define ST25R3916_RF_INT(inst, prop, addr)                                                         \
	{.reg = (addr),                                                                            \
	 .declared = DT_INST_NODE_HAS_PROP(inst, prop),                                            \
	 .val = (uint8_t)DT_INST_PROP_OR(inst, prop, 0)}

/*
 * The RF-shaping registers a node may declare (st,st25r3916-common.yaml), in the order of
 * struct st25r3916_config.rf. DS12484 and DS13541 Tables 40 to 43, 76, 83 and 86.
 */
#define ST25R3916_RF_SETTINGS(inst)                                                                \
	BUILD_ASSERT(DT_INST_PROP_LEN_OR(inst, st_receiver_configuration, 4) == 4,                 \
		     "st,receiver-configuration takes 4 bytes");                                   \
	BUILD_ASSERT(DT_INST_PROP_LEN_OR(inst, st_field_detector_thresholds, 2) == 2,              \
		     "st,field-detector-thresholds takes 2 bytes");                                \
	BUILD_ASSERT(IN_RANGE(DT_INST_PROP_OR(inst, st_tx_driver, 0), 0, UINT8_MAX),               \
		     "st,tx-driver is one byte")

#define ST25R3916_RF_TABLE(inst)                                                                   \
	{                                                                                          \
		ST25R3916_RF_ARRAY(inst, st_receiver_configuration, 0,                             \
				   ST25R3916_REG_RECEIVER_CONFIGURATION_1),                        \
		ST25R3916_RF_ARRAY(inst, st_receiver_configuration, 1,                             \
				   ST25R3916_REG_RECEIVER_CONFIGURATION_2),                        \
		ST25R3916_RF_ARRAY(inst, st_receiver_configuration, 2,                             \
				   ST25R3916_REG_RECEIVER_CONFIGURATION_3),                        \
		ST25R3916_RF_ARRAY(inst, st_receiver_configuration, 3,                             \
				   ST25R3916_REG_RECEIVER_CONFIGURATION_4),                        \
		ST25R3916_RF_INT(inst, st_tx_driver, ST25R3916_REG_TX_DRIVER),                     \
		ST25R3916_RF_ARRAY(inst, st_field_detector_thresholds, 0,                          \
				   ST25R3916_REG_EXTERNAL_FIELD_DETECTOR_ACTIVATION_THRESHOLD),    \
		ST25R3916_RF_ARRAY(inst, st_field_detector_thresholds, 1,                          \
				   ST25R3916_REG_EXTERNAL_FIELD_DETECTOR_DEACTIVATION_THRESHOLD),  \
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
	ST25R3916_RF_SETTINGS(inst);                                                               \
	static const struct st25r3916_config name##_config_##inst = {                              \
		.bus = SPI_DT_SPEC_INST_GET(inst, ST25R3916_SPI_OPERATION),                        \
		.irq = GPIO_DT_SPEC_INST_GET(inst, irq_gpios),                                     \
		.ic_type = (type),                                                                 \
		.supply_3v3 = DT_INST_ENUM_HAS_VALUE(inst, st_supply_mode, 3v3),                   \
		.strong_io_drive = DT_INST_PROP(inst, st_strong_io_drive),                         \
		.rf = ST25R3916_RF_TABLE(inst),                                                    \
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

/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NXP UM11495 Rev 1.8 sections 4.2.2-4.2.5, 4.3.1-4.3.6, 5.3.1, 5.3.5, 5.4.4,
 *          5.4.7, 5.4.9, 6.1-6.3, 7.3.3, 7.3.5, 10.6.1, 11.2.1, 13.2.1, Tables 5, 7, 10, 13,
 *          14, 18, 34-38, 73, 92-95, 97-99; NXP PN7160/PN7161 data sheet Rev 4.2 sections 6.1,
 *          11.1.2.1, 11.2.2.1, 11.5.4, 15.2.1, Tables 15, 36, 42; NXP AN12988 Rev 1.6 section
 *          7.5; NFC Forum NCI 2.0 sections 1.11, 3.4, 4.1, 8.3.2.5, Tables 5, 8, 129, 139
 */

#define DT_DRV_COMPAT nxp_pn7160

#include <errno.h>
#include <limits.h>
#include <string.h>

#include <zephyr/device.h>
#include <zephyr/drivers/emul.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/gpio/gpio_emul.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>
#include <zephyr/sys/util.h>

#ifdef CONFIG_NFC_STACK_PN7160_I2C
#include <zephyr/drivers/i2c.h>
#include <zephyr/drivers/i2c_emul.h>
#endif
#ifdef CONFIG_NFC_STACK_PN7160_SPI
#include <zephyr/drivers/spi.h>
#include <zephyr/drivers/spi_emul.h>
#endif

#include <nfc_stack/compat.h>

#include "nci_emul.h"
#include "nci_emul_rf.h"
#include "pn7160_emul.h"
#include "pn7160_priv.h"

/* tWL(VEN), shortest VEN low that resets the chip, us. Data sheet Table 36. */
#define EMUL_VEN_LOW_MIN_US    10U
/* tboot, VEN high to host communication possible, us. Data sheet Table 36. */
#define EMUL_BOOT_US           2500U
/* SPI clock limit, Hz. Data sheet section 11.2.2.1, Table 42 (Tclk >= 142 ns). */
#define EMUL_SPI_MAX_HZ        7000000U
/* SPI direction bytes and idle MISO. UM11495 sections 4.3.1, 4.3.2, Table 7. */
#define EMUL_SPI_READ          0xFFU
#define EMUL_SPI_IDLE          0xFFU
#define EMUL_SPI_WRITE         BIT(7) /* bit that must be clear for a write */
/* First MISO byte of a refused write: anything but 0xFF (UM11495 section 4.3.3). Chosen. */
#define EMUL_SPI_NOT_READY     0x00U
/* Proprietary group and NCI_PROPRIETARY_ACT. UM11495 section 6.3.1, Table 36. */
#define EMUL_GID_PROP          0xFU
#define EMUL_OID_PROP_ACT      0x02U
/* CORE_SET_POWER_MODE and its Mode values. UM11495 section 10.6.1, Tables 92 to 95. */
#define EMUL_OID_POWER_MODE    0x00U
#define EMUL_POWER_MODE_MAX    0x03U
#define EMUL_STATUS_INVALID    0x09U
#define EMUL_STATUS_SEMANTIC   0x06U
/* Reset Trigger "assert" of the chip. UM11495 section 5.4.9, Table 24. */
#define EMUL_TRIGGER_ASSERT    0xA0U
/* First octet of a proprietary configuration tag. UM11495 section 5.4.7. */
#define EMUL_TAG_PREFIX        0xA0U
/* PA_DEVICES_LIMIT, default 0x02. UM11495 section 5.3.5, Table 14. */
#define EMUL_DEVICES_LIMIT     2U
/*
 * One discovery period of the model, in us: 5 ms, a test value. The chip's
 * TOTAL_DURATION is 1 s by default (UM11495 Table 14); a period shorter than
 * that only finds a target sooner.
 */
#define EMUL_PERIOD_US         5000U
/*
 * An RF_DISCOVER_CMD less than 25 ms after an RF_DEACTIVATE_RSP does not poll
 * (NXP RN00185 Rev 3.0 section 4).
 */
#define EMUL_DISCOVER_FLOOR_MS 25U
/*
 * RF_ISO_DEP_NAK_PRESENCE_NTF: a Status, 0x00 STATUS_OK when the card answered the R(NAK), 0x03
 * STATUS_FAILED once it has gone (NCI 2.0 section 8.3.2.5, Table 129), as the PN7160 sends it on
 * firmware 12.50.11 (doc/status.md, finding 2, run 133543-pair-b-ncitrace), not the Presence
 * octet of UM11495 Table 73.
 */
#define EMUL_PRESENCE_OK       0x00U
#define EMUL_PRESENCE_GONE     0x03U
/* Static RF Connection: Max Data Packet Payload Size 255, 1 credit. UM11495 5.3.1, Table 10. */
#define EMUL_RF_MAX_PAYLOAD    255U
#define EMUL_RF_CREDITS        1U
/* TAG-CMD: RF Protocol and RF Interface 0x80. UM11495 Tables 15, 18. */
#define EMUL_TAGCMD_PROTO      0x80U
/* REQ/RSP IDs: XCHG_DATA, authenticate. UM11495 Table 49. */
#define EMUL_TAGCMD_XCHG       0x10U
#define EMUL_TAGCMD_AUTH       0x40U
/* Status octets. UM11495 Tables 47, 58. */
#define EMUL_TAGCMD_OK         0x00U
#define EMUL_TAGCMD_FAILED     0x03U
#define EMUL_TAGCMD_TIMEOUT    0xB2U
/* Key selector b4: key embedded in the request. UM11495 Table 56. */
#define EMUL_TAGCMD_KEY_EMB    BIT(4)
/* RF_DISCOVER_CMD and RF_TXLDO_ERROR_NTF. NCI 2.0 Table 139; UM11495 Table 97. */
#define EMUL_GID_RF            0x1U
#define EMUL_OID_RF_DISCOVER   0x03U
#define EMUL_OID_TXLDO_ERR     0x23U
/* PMU_CFG byte 9, the TXLDO check: b7 for VUP at 5 V, b6 at 3.6 V. UM11495 Table 98. */
#define EMUL_PMU_CHECK_BYTE    9U
#define EMUL_PMU_CHECK_MASK    (BIT(7) | BIT(6))
/* The TXLDO check passes only at 3.6 V or 5 V, in uV. AN12988 Rev 1.6 section 7.5. */
#define EMUL_CHECK_3V6_UV      3600000U
/* CORE_SET_POWER_MODE Mode 0x01: Standby mode enabled. UM11495 Table 93. */
#define EMUL_STANDBY_ON        0x01U
/*
 * The crystal stops in Hard Power Down (data sheet section 11.1.2.1) and in
 * Standby (section 11.1.2.2, "most blocks ... disconnected"), and the next
 * start retries its kick (section 6.3). VEN low for this long or more, in us,
 * is a stop. 1 ms is 100 times tWL(VEN) (10 us, Table 36) and the driver's
 * reset pulse (also 10 us), so a reset pulse never counts, and far below any
 * gap in which a host powers the chip down. Chosen, not in the documents.
 */
#define EMUL_XTAL_STOP_US      1000U
/* CORE_GENERIC_ERROR_NTF, and the Status of a retried start-up kick (bench). UM11495 Table 98. */
#define EMUL_OID_GENERIC_ERR   0x07U
#define EMUL_STATUS_XTAL_RTY   0xE9U
/* Retried kicks one cold start reports with ENABLE_OTHER_NTF_CFG = 0x01. Measured on the bench. */
#define EMUL_XTAL_RETRIES      6U
/* ENABLE_OTHER_NTF_CFG (0xA06F), 1 byte, default 0x00. UM11495 Table 98. */
#define EMUL_TAG_OTHER_NTF     0xA06FU
#define EMUL_OTHER_NTF_XTAL    0x01U
/*
 * Discovery periods in which a cold start without CLOCK_SEL_CFG b4 brings up
 * no field. On the bench it is "often k periods, sometimes 3 s": the model
 * takes a fixed count, chosen well above the tick rounding of a 100 Hz test.
 */
#define EMUL_COLD_PERIODS      20U

enum {
	DIR_NONE,
	DIR_READ,
	DIR_WRITE,
	DIR_DISCARD,
};

struct pn7160_emul_cfg {
	struct gpio_dt_spec irq;
	struct gpio_dt_spec ven;
	struct gpio_dt_spec dwl_req;
	bool on_spi;
	/* VDD(UP) of the board in uV, from the node; 0 when not modelled (never refuses). */
	uint32_t vdd_up_uv;
};

struct pn7160_emul_data {
	/* Set up once. */
	const struct emul *target;
	struct nfcs_nci_emul nci;
	struct nfcs_nci_emul_rf rf;
	struct gpio_callback pin_cb;
	struct gpio_callback dwl_cb;
	/* Gives the targets held back by a cold start their field again. */
	struct k_work_delayable cold_work;

	/* From here on, cleared by a restart. */
	bool ven;
	/* The crystal is stopped: the next RF_DISCOVER_CMD starts it from cold. */
	bool xtal_stopped;
	/* Slots taken out of the field by a cold start without CLOCK_SEL_CFG b4. */
	uint8_t cold_held;
	bool hpd;
	bool download;
	bool irq_active;
	uint32_t ven_low_cyc;
	uint32_t ven_rise_cyc;
	bool first_traffic_seen;
	uint8_t prop_act_status;
	uint8_t power_mode_status;
	bool standby_off;
	uint32_t fail_skip;
	uint32_t fail_count;
	/* Read cursor in the head packet. */
	size_t rpos;
	/* SPI frame. */
	bool in_frame;
	uint8_t dir;
	bool frame_has_pkt;
	bool frame_done;
	uint8_t frame_xfers;
	/* The configuration of the transfer that left chip select held, or NULL. */
	const struct spi_config *held;
	uint8_t wbuf[NFCS_NCI_EMUL_PKT_MAX];
	size_t wlen;
	uint8_t last_dir;
	uint16_t last_write_len;
	uint16_t read_lens[PN7160_EMUL_READ_LOG];
	uint32_t read_count;
	struct pn7160_emul_stats stats;
	/* The TAG-CMD model. */
	struct pn7160_emul_tagcmd tagcmd;
	struct pn7160_emul_tagcmd_stats tagcmd_stats;
};

static bool pin_level(const struct gpio_dt_spec *spec)
{
	int raw;

	if (spec->port == NULL) {
		return false;
	}
	raw = gpio_emul_output_get(spec->port, spec->pin);
	if (raw < 0) {
		/* Not an output: the chip's pull-down holds it low (data sheet Tables 49, 52). */
		return false;
	}

	return ((raw != 0) != ((spec->dt_flags & GPIO_ACTIVE_LOW) != 0));
}

static void irq_drive(const struct pn7160_emul_cfg *cfg, bool active)
{
	gpio_flags_t flags;
	bool phys = active != ((cfg->irq.dt_flags & GPIO_ACTIVE_LOW) != 0);

	if (cfg->irq.port == NULL || !device_is_ready(cfg->irq.port)) {
		return;
	}
	if (gpio_emul_flags_get(cfg->irq.port, cfg->irq.pin, &flags) != 0 ||
	    (flags & GPIO_INPUT) == 0) {
		return;
	}
	(void)gpio_emul_input_set(cfg->irq.port, cfg->irq.pin, phys ? 1 : 0);
}

static void pending_changed(struct nfcs_nci_emul *nci, bool pending)
{
	const struct emul *target = nfcs_nci_emul_ctx(nci);
	const struct pn7160_emul_cfg *cfg = target->cfg;
	struct pn7160_emul_data *data = target->data;

	if (pending && !data->irq_active) {
		data->stats.irq_rises++;
	}
	data->irq_active = pending;
	irq_drive(cfg, pending);
}

static uint8_t cfg_id_len(uint8_t first)
{
	/* Two-octet tags start with 0xA0. UM11495 section 5.4.7. */
	return (first == EMUL_TAG_PREFIX) ? 2U : 1U;
}

/*
 * The transmitter does not start when the TXLDO check is on and VDD(UP) is
 * not one the check expects. UM11495 Table 98, byte 9; AN12988 section 7.5.
 * Only voltages below 3.6 V are modelled; 5 V and 3.6 V pass.
 */
static bool txldo_check_fails(struct nfcs_nci_emul *nci, const struct pn7160_emul_cfg *cfg)
{
	uint8_t pmu[NFCS_NCI_EMUL_CFG_VAL_MAX];
	size_t n = 0U;

	if ((cfg->vdd_up_uv == 0U) || (cfg->vdd_up_uv >= EMUL_CHECK_3V6_UV)) {
		return false;
	}
	if (nfcs_nci_emul_cfg_get(nci, PN7160_EMUL_TAG_PMU, pmu, sizeof(pmu), &n) != 0) {
		return false;
	}

	return (n > EMUL_PMU_CHECK_BYTE) &&
	       ((pmu[EMUL_PMU_CHECK_BYTE] & EMUL_PMU_CHECK_MASK) != 0U);
}

/* Put the targets a cold start held back into the field again. */
static void cold_release(struct pn7160_emul_data *data)
{
	(void)k_work_cancel_delayable(&data->cold_work);
	for (uint8_t i = 0U; i < NFCS_NCI_EMUL_RF_TARGETS_MAX; i++) {
		if ((data->cold_held & BIT(i)) != 0U) {
			nfcs_nci_emul_rf_return(&data->nci, i);
		}
	}
	data->cold_held = 0U;
}

static void cold_work_fn(struct k_work *work)
{
	struct k_work_delayable *dw = k_work_delayable_from_work(work);
	struct pn7160_emul_data *data = CONTAINER_OF(dw, struct pn7160_emul_data, cold_work);

	cold_release(data);
}

/*
 * RF_DISCOVER_CMD with the crystal stopped: its start-up kick. Data sheet
 * sections 6.3 (the retried kick and its notification, firmware 12.50.10+),
 * 11.1.2; UM11495 Table 98 (CLOCK_SEL_CFG b4, ENABLE_OTHER_NTF_CFG).
 * The kick fails and is retried: with ENABLE_OTHER_NTF_CFG = 0x01 each retry
 * is a CORE_GENERIC_ERROR_NTF, queued here so that they come before the
 * response the generic model gives next. (The bench response came about 22 ms
 * late; the model does not delay it.) Without CLOCK_SEL_CFG b4 (the higher
 * kick voltage) the field then does not come up for EMUL_COLD_PERIODS discovery
 * periods: the targets in the field are not found meanwhile. With b4 set the
 * start is as a warm one.
 */
static void xtal_cold_start(struct nfcs_nci_emul *nci, struct pn7160_emul_data *data)
{
	uint8_t val[NFCS_NCI_EMUL_CFG_VAL_MAX];
	size_t n = 0U;
	bool boost = true;

	data->xtal_stopped = false;
	if ((nfcs_nci_emul_cfg_get(nci, EMUL_TAG_OTHER_NTF, val, sizeof(val), &n) == 0) &&
	    (n >= 1U) && (val[0] == EMUL_OTHER_NTF_XTAL)) {
		uint8_t st = EMUL_STATUS_XTAL_RTY;

		for (uint8_t i = 0U; i < EMUL_XTAL_RETRIES; i++) {
			(void)nfcs_nci_emul_queue_ntf(nci, 0x0U, EMUL_OID_GENERIC_ERR, &st, 1U, 0U);
		}
	}
	if ((nfcs_nci_emul_cfg_get(nci, PN7160_EMUL_TAG_CLOCK_SEL, val, sizeof(val), &n) == 0) &&
	    (n >= 1U)) {
		boost = (val[0] & PN7160_CLOCK_SEL_KICK_BOOST) != 0U;
	}
	if (boost) {
		return;
	}
	for (uint8_t i = 0U; i < NFCS_NCI_EMUL_RF_TARGETS_MAX; i++) {
		if (data->rf.present[i]) {
			data->cold_held |= (uint8_t)BIT(i);
			nfcs_nci_emul_rf_remove(nci, i);
		}
	}
	if (data->cold_held != 0U) {
		(void)k_work_reschedule(&data->cold_work,
					K_USEC(EMUL_COLD_PERIODS * EMUL_PERIOD_US));
	}
}

static int chip_cmd(struct nfcs_nci_emul *nci, uint8_t gid, uint8_t oid, const uint8_t *payload,
		    size_t len)
{
	const struct emul *target = nfcs_nci_emul_ctx(nci);
	const struct pn7160_emul_cfg *cfg = target->cfg;
	struct pn7160_emul_data *data = target->data;

	if (data->download) {
		/* Download mode: NCI is not answered. UM11495 section 13.2.1. */
		return 0;
	}
	if (gid == 0x0U && oid == 0x00U && pin_level(&cfg->dwl_req)) {
		/* CORE_RESET_CMD with DWL_REQ high: download mode. UM11495 section 13.2.1. */
		data->stats.dwl_high_at_reset++;
		data->download = true;
		nfcs_nci_emul_violate(nci, "CORE_RESET_CMD with DWL_REQ high");
		return 0;
	}
	if (gid == EMUL_GID_PROP && oid == EMUL_OID_PROP_ACT) {
		/* Status, FW_Build_Number (UM11495 Tables 37, 38); the number is a test value. */
		uint8_t rsp[5] = {data->prop_act_status, 0x01U, 0x02U, 0x03U, 0x04U};

		data->stats.prop_acts++;
		nfcs_nci_emul_reply(nci, gid, oid, rsp, sizeof(rsp));
		return 0;
	}
	if (gid == EMUL_GID_RF && oid == EMUL_OID_RF_DISCOVER && txldo_check_fails(nci, cfg)) {
		/* Accepted, then the transmitter fails: no field. UM11495 Table 97. */
		uint8_t st = 0x00U;

		nfcs_nci_emul_reply(nci, gid, oid, &st, 1U);
		(void)nfcs_nci_emul_queue_ntf(nci, EMUL_GID_RF, EMUL_OID_TXLDO_ERR, NULL, 0U, 0U);
		return 0;
	}
	if (gid == EMUL_GID_RF && oid == EMUL_OID_RF_DISCOVER && data->xtal_stopped) {
		xtal_cold_start(nci, data);
	}
	if (gid == 0x0U && oid == 0x00U) {
		/* CORE_RESET_CMD reboots the chip (UM11495 Table 34): Standby mode as at boot. */
		data->standby_off = false;
		/* The field is off after it; the targets are in it again. */
		cold_release(data);
	}
	if (gid == EMUL_GID_PROP && oid == EMUL_OID_POWER_MODE) {
		uint8_t st = data->power_mode_status;

		data->stats.power_modes++;
		if ((len != 1U) || (payload[0] > EMUL_POWER_MODE_MAX)) {
			st = EMUL_STATUS_INVALID;
		} else if (nfcs_nci_emul_rf_state(nci) == NFCS_NCI_EMUL_RFST_LISTEN_ACTIVE) {
			/*
			 * STATUS_SEMANTIC_ERROR (UM11495 Table 95) with a reader on the card: what
			 * the chip on the bench answers there; UM11495 does not state the rule.
			 */
			st = EMUL_STATUS_SEMANTIC;
		} else {
			/* Accepted as the test set it (pn7160_emul_power_mode_status()). */
		}
		if (st == 0x00U) {
			data->standby_off = payload[0] == 0x00U;
			if (payload[0] == EMUL_STANDBY_ON) {
				/* The crystal stops in Standby. Data sheet section 11.1.2.2. */
				data->xtal_stopped = true;
			}
		}
		nfcs_nci_emul_reply(nci, gid, oid, &st, 1U);
		return 0;
	}

	return -ENOENT;
}

/* ---- The TAG-CMD model (pn7160_emul.h) ---- */

static size_t tagcmd_rsp(uint8_t *ans, uint8_t id, const uint8_t *d, size_t n, uint8_t st)
{
	ans[0] = id;
	if (n > 0U) {
		(void)memcpy(&ans[1], d, n);
	}
	ans[1U + n] = st;

	return n + 2U;
}

static enum nfcs_nci_emul_rf_result tagcmd_data(void *ctx, uint8_t intf, const uint8_t *msg,
						size_t len, uint8_t *ans, size_t cap,
						size_t *ans_len)
{
	struct pn7160_emul_data *data = ctx;
	struct pn7160_emul_tagcmd *tc = &data->tagcmd;
	struct pn7160_emul_tagcmd_stats *st = &data->tagcmd_stats;

	ARG_UNUSED(intf);
	ARG_UNUSED(cap);

	if (len < 1U) {
		return NFCS_NCI_EMUL_RF_SILENT;
	}
	switch (msg[0]) {
	case EMUL_TAGCMD_AUTH: {
		bool ok;

		st->auths++;
		st->last_auth_len = (uint8_t)MIN(len, sizeof(st->last_auth));
		(void)memcpy(st->last_auth, msg, st->last_auth_len);
		/* Address, key selector, and the key when b4 is set. UM11495 Table 56. */
		ok = (len == 1U + 2U + PN7160_EMUL_TAGCMD_KEY_LEN) &&
		     ((msg[2] & EMUL_TAGCMD_KEY_EMB) != 0U) &&
		     (memcmp(&msg[3], tc->key, PN7160_EMUL_TAGCMD_KEY_LEN) == 0);
		st->authenticated = ok;
		st->auths_ok += ok ? 1U : 0U;
		*ans_len = tagcmd_rsp(ans, EMUL_TAGCMD_AUTH, NULL, 0U,
				      ok ? EMUL_TAGCMD_OK : EMUL_TAGCMD_FAILED);
		break;
	}
	case EMUL_TAGCMD_XCHG:
		st->xchgs++;
		if (!st->authenticated) {
			st->xchgs_refused++;
			*ans_len = tagcmd_rsp(ans, EMUL_TAGCMD_XCHG, NULL, 0U, EMUL_TAGCMD_FAILED);
			break;
		}
		*ans_len = tagcmd_rsp(ans, EMUL_TAGCMD_XCHG, NULL, 0U, EMUL_TAGCMD_TIMEOUT);
		for (uint8_t i = 0U; i < tc->entries; i++) {
			const struct pn7160_emul_tagcmd_entry *e = &tc->table[i];

			if ((e->cmd_len == len - 1U) &&
			    (memcmp(e->cmd, &msg[1], e->cmd_len) == 0)) {
				*ans_len = tagcmd_rsp(ans, EMUL_TAGCMD_XCHG, e->ans, e->ans_len,
						      e->ans_status);
				break;
			}
		}
		break;
	default:
		st->unknown++;
		*ans_len = tagcmd_rsp(ans, msg[0], NULL, 0U, EMUL_TAGCMD_FAILED);
		break;
	}

	return NFCS_NCI_EMUL_RF_ANSWER;
}

/* On the Frame RF Interface (not mapped): no frame is answered. */
static enum nfcs_nci_emul_rf_result tagcmd_frame(void *ctx, const uint8_t *cmd, size_t len,
						 uint8_t *ans, size_t cap, size_t *ans_len,
						 uint8_t *last_bits)
{
	struct pn7160_emul_data *data = ctx;

	ARG_UNUSED(cmd);
	ARG_UNUSED(len);
	ARG_UNUSED(ans);
	ARG_UNUSED(cap);
	ARG_UNUSED(ans_len);
	ARG_UNUSED(last_bits);
	data->tagcmd_stats.frames++;

	return NFCS_NCI_EMUL_RF_SILENT;
}

static void tagcmd_event(void *ctx, enum nfcs_nci_emul_rf_event ev)
{
	struct pn7160_emul_data *data = ctx;

	if (ev != NFCS_NCI_EMUL_RF_EV_ACTIVATED) {
		data->tagcmd_stats.authenticated = false;
	}
}

int pn7160_emul_tagcmd_add(const struct emul *target, uint8_t slot,
			   const struct pn7160_emul_tagcmd *cfg)
{
	struct pn7160_emul_data *data = target->data;
	struct nfcs_nci_emul_rf_target t = {
		.kind = NFCS_NCI_EMUL_RF_PROP,
		.protocol = EMUL_TAGCMD_PROTO,
		.frame = tagcmd_frame,
		.prop_data = tagcmd_data,
		.event = tagcmd_event,
		.ctx = data,
	};

	if (cfg == NULL || cfg->entries > PN7160_EMUL_TAGCMD_ENTRIES ||
	    cfg->nfcid1_len > sizeof(t.nfcid1)) {
		return -EINVAL;
	}
	for (uint8_t i = 0U; i < cfg->entries; i++) {
		if (cfg->table[i].cmd_len > PN7160_EMUL_TAGCMD_BYTES ||
		    cfg->table[i].ans_len > PN7160_EMUL_TAGCMD_BYTES) {
			return -EINVAL;
		}
	}
	data->tagcmd = *cfg;
	(void)memset(&data->tagcmd_stats, 0, sizeof(data->tagcmd_stats));
	(void)memcpy(t.sens_res, cfg->sens_res, sizeof(t.sens_res));
	(void)memcpy(t.nfcid1, cfg->nfcid1, cfg->nfcid1_len);
	t.nfcid1_len = cfg->nfcid1_len;
	t.sel_res = cfg->sel_res;

	return nfcs_nci_emul_rf_add(&data->nci, slot, &t);
}

void pn7160_emul_tagcmd_stats_get(const struct emul *target, struct pn7160_emul_tagcmd_stats *stats)
{
	struct pn7160_emul_data *data = target->data;

	*stats = data->tagcmd_stats;
}

static const struct nfcs_nci_emul_ops chip_ops = {
	.cmd = chip_cmd,
	.cfg_id_len = cfg_id_len,
	.pending_changed = pending_changed,
};

/*
 * Define a parameter with its default. One the emulator's table cannot hold is a
 * fault of this emulator, not of the host, and would leave the chip without it:
 * the image stops.
 */
static void cfg_define(struct pn7160_emul_data *data, uint16_t id, const uint8_t *def, uint8_t len,
		       bool nonvolatile)
{
	int ret = nfcs_nci_emul_cfg_define(&data->nci, id, def, len, nonvolatile);

	if (ret != 0) {
		printk("pn7160_emul: parameter 0x%04x not defined: %d\n", id, ret);
		k_panic();
	}
}

/*
 * The chip's listen side: the NCI 2.0 Listen A, Listen B and Listen ISO-DEP
 * parameters (NCI 2.0 Table 138) with the defaults of UM11495 section 5.3.5,
 * Table 14, lost with a Reset Configuration (UM11495 Table 34); and the
 * routing CORE_INIT_RSP announces: technology, protocol and AID based (the
 * three kinds UM11495 Tables 81 and 82 use; NCI 2.0 Table 10, octet 1).
 * LI_B_H_INFO_RESP is not defined: Table 14, "No Support".
 */
static void load_listen_state(struct pn7160_emul_data *data)
{
	static const uint8_t sdd[] = {0x01U};
	static const uint8_t zero[] = {0x00U};
	static const uint8_t nfcid1[] = {0x00U, 0x00U, 0x00U, 0x00U};
	static const uint8_t sensb_info[] = {0x81U};
	static const uint8_t nfcid0[] = {0x00U, 0x00U, 0x00U, 0x00U};
	static const uint8_t fwi_adc_fo[] = {0x05U};
	static const uint8_t tb1[] = {0x04U};
	/*
	 * Table 14 gives no default for LI_A_RATS_TC1, and section 7.3.5 says the chip's is wrong;
	 * test value, DID clear, so that a host which offers DID has to write it.
	 */
	static const uint8_t tc1[] = {0x00U};
	struct nfcs_nci_emul_init_info ii;

	cfg_define(data, 0x30U, sdd, sizeof(sdd), false);
	cfg_define(data, 0x31U, zero, sizeof(zero), false);
	cfg_define(data, 0x32U, zero, sizeof(zero), false);
	cfg_define(data, 0x33U, nfcid1, sizeof(nfcid1), false);
	cfg_define(data, 0x38U, sensb_info, sizeof(sensb_info), false);
	/* LB_NFCID0 00000000h; LB_APPLICATION_DATA "Empty" (no octet). */
	cfg_define(data, 0x39U, nfcid0, sizeof(nfcid0), false);
	cfg_define(data, 0x3AU, zero, 0U, false);
	/* LB_SFGI 00h, LB_FWI_ADC_FO 05h, LB_BIT_RATE 00h (106 kbit/s). */
	cfg_define(data, 0x3BU, zero, sizeof(zero), false);
	cfg_define(data, 0x3CU, fwi_adc_fo, sizeof(fwi_adc_fo), false);
	cfg_define(data, 0x3EU, zero, sizeof(zero), false);
	/* LI_A_RATS_TB1 04h: UM11495 Table 14. */
	cfg_define(data, 0x58U, tb1, sizeof(tb1), false);
	cfg_define(data, 0x5CU, tc1, sizeof(tc1), false);
	/* LI_A_HIST_BY "empty", LI_A_BIT_RATE 00h (106 kbit/s): UM11495 Table 14. */
	cfg_define(data, 0x59U, zero, 0U, false);
	cfg_define(data, 0x5BU, zero, sizeof(zero), false);

	nfcs_nci_emul_init_info_get(&data->nci, &ii);
	ii.features[1] |= BIT(1) | BIT(2) | BIT(3);
	/* Max Routing Table Size: test value; UM11495 gives none. */
	ii.max_routing_table = 0x00F0U;
	nfcs_nci_emul_init_info_set(&data->nci, &ii);
}

/* Defaults of the chip, on top of the generic controller's. */
static void load_power_on_state(struct pn7160_emul_data *data)
{
	/* UM11495 Table 98, defaults. PLL_SETTING and DPLL_SETTING as printed, little endian on the
	 * wire (NCI 2.0 section 1.11).
	 */
	static const uint8_t clock_sel[] = {0x08U};
	static const uint8_t pmu[] = {0x11U, 0x01U, 0xC2U, 0xB2U, 0x00U, 0xDAU,
				      0x1EU, 0x14U, 0x00U, 0xD0U, 0x0CU};
	/* 0x02E3518802E121B8, 19.2 MHz. */
	static const uint8_t pll[] = {0xB8U, 0x21U, 0xE1U, 0x02U, 0x88U, 0x51U, 0xE3U, 0x02U};
	/* 0x02E2018801A200F0, 19.2 MHz. */
	static const uint8_t dpll[] = {0xF0U, 0x00U, 0xA2U, 0x01U, 0x88U, 0x01U, 0xE2U, 0x02U};
	static const uint8_t total_duration[] = {0xE8U, 0x03U};
	static const uint8_t devices_limit[] = {EMUL_DEVICES_LIMIT};
	static const uint8_t zero[] = {0x00U};
	static const uint8_t td_threshold[] = {0x04U};
	static const uint8_t td_fallback[] = {0x50U};
	/* 0x21C4, 5.1 ms. */
	static const uint8_t gt_a[] = {0xC4U, 0x21U};
	/* TO_BEFORE_STDBY_CFG 0x03E8, 1 s, little endian. UM11495 Table 98. */
	static const uint8_t to_before_stdby[] = {0xE8U, 0x03U};
	/* XTAL_SETTINGS_CFG: kick 20 us, start 0 us (LSB, MSB), stop 20 us. UM11495 Table 98. */
	static const uint8_t xtal_settings[] = {0x14U, 0x00U, 0x00U, 0x14U};
	struct nfcs_nci_emul_reset_info ri;
	struct nfcs_nci_emul_init_info ii;

	nfcs_nci_emul_reset_info_get(&data->nci, &ri);
	/* Manufacturer 0x04 and 4 bytes: model 0x61, firmware 12.50.05. Data sheet section 6.1;
	 * UM11495 section 6.2, Table 35.
	 */
	ri.mfr_id = 0x04U;
	ri.mfr_len = 4U;
	ri.mfr_sent = 4U;
	ri.mfr[0] = 0x61U;
	ri.mfr[1] = 0x12U;
	ri.mfr[2] = 0x50U;
	ri.mfr[3] = 0x05U;
	nfcs_nci_emul_reset_info_set(&data->nci, &ri);

	nfcs_nci_emul_init_info_get(&data->nci, &ii);
	/* One dynamic connection, one credit on the static HCI connection. UM11495 5.3.1. */
	ii.max_logical_conns = 1U;
	ii.hci_credits = 1U;
	ii.hci_max_data = 255U;
	/* Frame, ISO-DEP, NFC-DEP (UM11495 Table 13) and TAG-CMD (section 5.4.4, Table 18). */
	ii.intf_count = 4U;
	ii.intf[0] = 0x01U;
	ii.intf[1] = 0x02U;
	ii.intf[2] = 0x03U;
	ii.intf[3] = 0x80U;
	nfcs_nci_emul_init_info_set(&data->nci, &ii);

	cfg_define(data, PN7160_EMUL_TAG_CLOCK_SEL, clock_sel, sizeof(clock_sel), true);
	cfg_define(data, PN7160_EMUL_TAG_PMU, pmu, sizeof(pmu), true);
	cfg_define(data, PN7160_EMUL_TAG_PLL, pll, sizeof(pll), true);
	cfg_define(data, PN7160_EMUL_TAG_DPLL, dpll, sizeof(dpll), true);

	/* TOTAL_DURATION 1000 ms, little endian. UM11495 section 5.3.5, Table 14. */
	cfg_define(data, 0x00U, total_duration, sizeof(total_duration), true);
	/* PA_DEVICES_LIMIT 0x02 (NCI 2.0 Table 24, tag 0x09 Table 139). UM11495 Table 14. */
	cfg_define(data, 0x09U, devices_limit, sizeof(devices_limit), true);
	/* Poll Mode configuration defaults. UM11495 section 11.2.1, Table 99. */
	cfg_define(data, PN7160_EMUL_TAG_TAG_DETECTOR, zero, 1U, true);
	cfg_define(data, 0xA041U, td_threshold, 1U, true);
	cfg_define(data, 0xA043U, td_fallback, 1U, true);
	cfg_define(data, PN7160_EMUL_TAG_POLL_PROFILE, zero, 1U, true);
	cfg_define(data, 0xA047U, gt_a, sizeof(gt_a), true);
	cfg_define(data, 0xA061U, zero, 1U, true);
	/* ENABLE_OTHER_NTF_CFG, default 0x00. UM11495 Table 98. */
	cfg_define(data, EMUL_TAG_OTHER_NTF, zero, 1U, true);
	/* Read by the poll configuration log; defaults of UM11495 Table 98. */
	cfg_define(data, 0xA009U, to_before_stdby, sizeof(to_before_stdby), true);
	cfg_define(data, 0xA0A7U, xtal_settings, sizeof(xtal_settings), true);
	load_listen_state(data);
}

static void frame_reset(struct pn7160_emul_data *data)
{
	data->rpos = 0U;
	data->in_frame = false;
	data->dir = DIR_NONE;
	data->wlen = 0U;
}

/* VEN or DWL_REQ changed (gpio_emul calls back on output changes). */
static void pins_changed(const struct device *port, struct gpio_callback *cb, uint32_t pins)
{
	struct pn7160_emul_data *data = CONTAINER_OF(cb, struct pn7160_emul_data, pin_cb);
	const struct emul *target = data->target;
	const struct pn7160_emul_cfg *cfg = target->cfg;
	bool ven = pin_level(&cfg->ven);
	uint32_t now = k_cycle_get_32();

	ARG_UNUSED(port);
	ARG_UNUSED(pins);

	if (ven == data->ven) {
		return;
	}
	data->ven = ven;
	if (!ven) {
		/* Hard Power Down. Data sheet section 11.1.2.1. */
		data->ven_low_cyc = now;
		data->hpd = true;
		data->download = false;
		cold_release(data);
		frame_reset(data);
		nfcs_nci_emul_power_off(&data->nci);
		return;
	}

	{
		uint32_t low_us = k_cyc_to_us_floor32(now - data->ven_low_cyc);

		data->stats.ven_pulses++;
		data->stats.ven_low_min_us = MIN(data->stats.ven_low_min_us, low_us);
		if (low_us < EMUL_VEN_LOW_MIN_US) {
			data->stats.ven_short_pulses++;
			nfcs_nci_emul_violate(&data->nci, "VEN low shorter than tWL(VEN)");
		}
		if (low_us >= EMUL_XTAL_STOP_US) {
			/* Hard Power Down stopped the crystal; a reset pulse does not. */
			data->xtal_stopped = true;
		}
	}
	data->hpd = false;
	data->standby_off = false;
	data->ven_rise_cyc = now;
	data->first_traffic_seen = false;
	frame_reset(data);
	if (pin_level(&cfg->dwl_req)) {
		/* DWL_REQ high at a VEN reset: download mode. UM11495 section 13.2.1. */
		data->stats.dwl_high_at_reset++;
		data->download = true;
		nfcs_nci_emul_violate(&data->nci, "VEN reset with DWL_REQ high");
	} else {
		data->download = false;
	}
	nfcs_nci_emul_hard_reset(&data->nci, EMUL_BOOT_US);
}

static void dwl_changed(const struct device *port, struct gpio_callback *cb, uint32_t pins)
{
	ARG_UNUSED(port);
	ARG_UNUSED(cb);
	ARG_UNUSED(pins);
	/* DWL_REQ is read at each reset; a change alone does nothing. */
}

/* Every transfer: in Hard Power Down the chip answers nothing. */
static bool traffic(struct pn7160_emul_data *data)
{
	if (!data->first_traffic_seen && !data->hpd) {
		data->first_traffic_seen = true;
		data->stats.first_traffic_us =
			k_cyc_to_us_floor32(k_cycle_get_32() - data->ven_rise_cyc);
	}
	if (data->hpd) {
		data->stats.traffic_in_hpd++;
		nfcs_nci_emul_violate(&data->nci, "bus transfer while VEN is low");
		return false;
	}

	return true;
}

static void read_logged(struct pn7160_emul_data *data, size_t len)
{
	data->read_lens[data->read_count % PN7160_EMUL_READ_LOG] = (uint16_t)len;
	data->read_count++;
}

static bool read_fails(struct pn7160_emul_data *data)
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

/* The next byte of the head packet, or @p fill past its end or with none waiting. */
static uint8_t read_byte(struct pn7160_emul_data *data, uint8_t fill)
{
	size_t len;
	const uint8_t *head = nfcs_nci_emul_head(&data->nci, &len);
	uint8_t b;

	if (head == NULL) {
		/* A read with nothing waiting is counted once, where the transfer starts. */
		if (data->rpos != 0U) {
			data->stats.overreads++;
		}
		return fill;
	}
	b = head[data->rpos++];
	if (data->rpos == len) {
		data->rpos = 0U;
		nfcs_nci_emul_head_done(&data->nci);
		/* What follows in the same read is past the packet. */
		data->frame_done = true;
	}

	return b;
}

#ifdef CONFIG_NFC_STACK_PN7160_I2C
static int pn7160_emul_i2c_transfer(const struct emul *target, struct i2c_msg *msgs, int num_msgs,
				    int addr)
{
	struct pn7160_emul_data *data = target->data;
	bool writes = false;
	bool reads = false;
	size_t wlen = 0U;

	ARG_UNUSED(addr);

	for (int i = 0; i < num_msgs; i++) {
		if ((msgs[i].flags & I2C_MSG_READ) != 0U) {
			reads = true;
		} else {
			writes = true;
		}
	}
	if (!traffic(data)) {
		/* No answer in Hard Power Down: an address NACK. */
		return -EIO;
	}
	if (writes && reads) {
		data->stats.i2c_mixed++;
		nfcs_nci_emul_violate(&data->nci, "I2C transfer mixes a write and a read");
	}

	if (writes) {
		for (int i = 0; i < num_msgs; i++) {
			if ((msgs[i].flags & I2C_MSG_READ) == 0U) {
				size_t n = MIN(msgs[i].len, sizeof(data->wbuf) - wlen);

				(void)memcpy(&data->wbuf[wlen], msgs[i].buf, n);
				wlen += n;
			}
		}
		data->stats.i2c_writes++;
		data->last_write_len = (uint16_t)wlen;
		if (data->download) {
			return 0;
		}
		/* No framing: the packet as it is. UM11495 section 4.2.2. NACK: section 4.2.3. */
		if (nfcs_nci_emul_host_write(&data->nci, data->wbuf, wlen) == -EAGAIN) {
			return -EIO;
		}
		return 0;
	}

	for (int i = 0; i < num_msgs; i++) {
		if (read_fails(data)) {
			return -EIO;
		}
		data->stats.i2c_reads++;
		read_logged(data, msgs[i].len);
		data->frame_done = false;
		if (data->rpos == 0U && nfcs_nci_emul_head(&data->nci, &(size_t){0}) == NULL) {
			/* The host reads only when IRQ asks (UM11495 section 4.2.4). */
			nfcs_nci_emul_read_idle(&data->nci);
		}
		for (uint32_t k = 0; k < msgs[i].len; k++) {
			/* More clocks than the packet give zeros. UM11495 Figure 17. */
			msgs[i].buf[k] = data->frame_done ? 0x00U : read_byte(data, 0x00U);
			if (data->frame_done && k + 1U < msgs[i].len) {
				data->stats.overreads += msgs[i].len - k - 1U;
				(void)memset(&msgs[i].buf[k + 1U], 0, msgs[i].len - k - 1U);
				break;
			}
		}
	}

	return 0;
}

static const struct i2c_emul_api pn7160_emul_i2c_api = {
	.transfer = pn7160_emul_i2c_transfer,
};
#endif /* CONFIG_NFC_STACK_PN7160_I2C */

#ifdef CONFIG_NFC_STACK_PN7160_SPI
static bool spi_config_ok(const struct spi_config *config)
{
	spi_operation_t op = config->operation;

	/* Mode 0, 8-bit words, MSB first (data sheet Table 15); NSS active low; 7 MHz. */
	return SPI_OP_MODE_GET(op) == SPI_OP_MODE_CONTROLLER && SPI_WORD_SIZE_GET(op) == 8 &&
	       (op & SPI_TRANSFER_LSB) == 0U && SPI_MODE_GET(op) == 0U &&
	       (op & SPI_CS_ACTIVE_HIGH) == 0U && (op & SPI_LINES_MASK) == SPI_LINES_SINGLE &&
	       config->frequency <= EMUL_SPI_MAX_HZ;
}

/* Byte @p i of a buffer set; NULL where the set has no buffer for it. */
static uint8_t *set_byte(const struct spi_buf_set *set, size_t i)
{
	if (set == NULL || set->buffers == NULL) {
		return NULL;
	}
	for (size_t b = 0; b < set->count; b++) {
		const struct spi_buf *buf = &set->buffers[b];

		if (i < buf->len) {
			return (buf->buf == NULL) ? NULL : &((uint8_t *)buf->buf)[i];
		}
		i -= buf->len;
	}

	return NULL;
}

static size_t set_len(const struct spi_buf_set *set)
{
	size_t n = 0U;

	if (set == NULL || set->buffers == NULL) {
		return 0U;
	}
	for (size_t b = 0; b < set->count; b++) {
		n += set->buffers[b].len;
	}

	return n;
}

static void spi_frame_end(struct pn7160_emul_data *data)
{
	if (data->dir == DIR_WRITE) {
		data->last_write_len = (uint16_t)data->wlen;
		if (!data->download) {
			/* The refusal was given on the first MISO byte; this uses it up. */
			(void)nfcs_nci_emul_host_write(&data->nci, data->wbuf, data->wlen);
		}
	} else if (data->dir == DIR_READ) {
		if (data->frame_has_pkt && !data->frame_done) {
			data->stats.spi_read_cut++;
			nfcs_nci_emul_violate(&data->nci, "SPI read frame ended inside a packet");
			data->rpos = 0U;
		}
		if (data->frame_has_pkt && data->frame_xfers > 1U) {
			data->stats.spi_split_reads++;
		}
	}
	data->in_frame = false;
	data->dir = DIR_NONE;
}

static int pn7160_emul_spi_io(const struct emul *target, const struct spi_config *config,
			      const struct spi_buf_set *tx_bufs, const struct spi_buf_set *rx_bufs)
{
	struct pn7160_emul_data *data = target->data;
	size_t total = MAX(set_len(tx_bufs), set_len(rx_bufs));
	bool hold = (config->operation & SPI_HOLD_ON_CS) != 0U;
	bool reading;
	size_t frame_bytes = 0U;

	if (!spi_config_ok(config)) {
		data->stats.spi_bad_config++;
		nfcs_nci_emul_violate(&data->nci,
				      "SPI mode, word, bit order or clock not the chip's");
	}
	/*
	 * Chip select held between transfers is safe on a shared bus only with
	 * the bus kept too (SPI_LOCK_ON), and the lock belongs to the
	 * configuration that took it (Zephyr spi.h, SPI_LOCK_ON): otherwise
	 * another device's transfer can come in while the chip is selected.
	 */
	if (hold && ((config->operation & SPI_LOCK_ON) == 0U)) {
		data->stats.spi_hold_unlocked++;
		nfcs_nci_emul_violate(&data->nci, "SPI chip select held without the bus lock");
	}
	if (data->in_frame && (data->held != NULL) && (config != data->held)) {
		data->stats.spi_hold_unlocked++;
		nfcs_nci_emul_violate(
			&data->nci, "SPI frame continued with another configuration than its lock");
	}
	if (!traffic(data)) {
		for (size_t i = 0; i < total; i++) {
			uint8_t *rx = set_byte(rx_bufs, i);

			if (rx != NULL) {
				*rx = 0x00U;
			}
		}
		return 0;
	}
	{
		uint8_t *first = set_byte(tx_bufs, 0);

		reading = data->in_frame ? data->dir == DIR_READ
					 : (first != NULL && *first == EMUL_SPI_READ);
	}
	if (reading && read_fails(data)) {
		frame_reset(data);
		return -EIO;
	}

	for (size_t i = 0; i < total; i++) {
		uint8_t *txp = set_byte(tx_bufs, i);
		uint8_t *rxp = set_byte(rx_bufs, i);
		uint8_t tx = (txp != NULL) ? *txp : 0x00U;
		uint8_t rx = EMUL_SPI_IDLE;

		if (!data->in_frame) {
			/* The direction byte. UM11495 section 4.3.2, Table 7. */
			data->in_frame = true;
			data->frame_xfers = 0U;
			data->frame_done = false;
			data->stats.spi_frames++;
			if (tx == EMUL_SPI_READ) {
				size_t len;

				data->dir = DIR_READ;
				data->stats.spi_read_frames++;
				data->frame_has_pkt = nfcs_nci_emul_head(&data->nci, &len) != NULL;
				if (!data->frame_has_pkt) {
					nfcs_nci_emul_read_idle(&data->nci);
				}
			} else if ((tx & EMUL_SPI_WRITE) == 0U) {
				data->dir = DIR_WRITE;
				data->last_dir = tx;
				data->wlen = 0U;
				/* Not ready: first MISO byte not 0xFF. UM11495 section 4.3.3. */
				rx = nfcs_nci_emul_write_refused_next(&data->nci)
					     ? EMUL_SPI_NOT_READY
					     : EMUL_SPI_IDLE;
			} else {
				/* Discarded frame. UM11495 section 4.3.6. */
				data->dir = DIR_DISCARD;
				data->stats.spi_discarded++;
			}
		} else if (data->dir == DIR_READ) {
			if (data->frame_has_pkt && !data->frame_done) {
				rx = read_byte(data, EMUL_SPI_IDLE);
			} else if (data->frame_has_pkt) {
				data->stats.overreads++;
			}
		} else if (data->dir == DIR_WRITE) {
			if (data->wlen < sizeof(data->wbuf)) {
				data->wbuf[data->wlen++] = tx;
			}
		}
		frame_bytes++;
		if (rxp != NULL) {
			*rxp = rx;
		}
	}
	data->frame_xfers++;
	if (data->dir == DIR_READ) {
		read_logged(data, frame_bytes);
	}

	if (!hold || (data->dir == DIR_READ && (data->frame_done || !data->frame_has_pkt)) ||
	    (data->dir == DIR_WRITE && data->wlen >= NFCS_NCI_EMUL_HDR_LEN &&
	     data->wlen >= NFCS_NCI_EMUL_HDR_LEN + data->wbuf[2]) ||
	    data->dir == DIR_DISCARD) {
		spi_frame_end(data);
	}
	data->held = data->in_frame ? config : NULL;

	return 0;
}

static const struct spi_emul_api pn7160_emul_spi_api = {
	.io = pn7160_emul_spi_io,
};
#endif /* CONFIG_NFC_STACK_PN7160_SPI */

void pn7160_emul_restart(const struct emul *target)
{
	const struct pn7160_emul_cfg *cfg = target->cfg;
	struct pn7160_emul_data *data = target->data;

	(void)k_work_cancel_delayable(&data->cold_work);
	nfcs_nci_emul_restart(&data->nci);
	(void)memset(&data->ven, 0, sizeof(*data) - offsetof(struct pn7160_emul_data, ven));
	data->stats.ven_low_min_us = UINT32_MAX;
	data->stats.first_traffic_us = UINT32_MAX;
	data->first_traffic_seen = true;
	data->prop_act_status = 0x00U;
	load_power_on_state(data);
	nfcs_nci_emul_rf_restart(&data->nci);
	nfcs_nci_emul_rf_config(&data->nci, EMUL_DEVICES_LIMIT, EMUL_PERIOD_US, EMUL_PRESENCE_OK,
				EMUL_PRESENCE_GONE, EMUL_RF_MAX_PAYLOAD, EMUL_RF_CREDITS);
	nfcs_nci_emul_rf_discover_floor(&data->nci, EMUL_DISCOVER_FLOOR_MS);
	data->ven = pin_level(&cfg->ven);
	data->hpd = !data->ven;
	data->ven_low_cyc = k_cycle_get_32();
	if (data->hpd) {
		nfcs_nci_emul_power_off(&data->nci);
	}
	irq_drive(cfg, false);
}

static int pn7160_emul_init(const struct emul *target, const struct device *parent)
{
	const struct pn7160_emul_cfg *cfg = target->cfg;
	struct pn7160_emul_data *data = target->data;
	gpio_port_pins_t mask = BIT(cfg->ven.pin);

	ARG_UNUSED(parent);

	data->target = target;
	nfcs_nci_emul_init(&data->nci, &chip_ops, (void *)target);
	nfcs_nci_emul_rf_init(&data->rf, &data->nci);
	k_work_init_delayable(&data->cold_work, cold_work_fn);
	if (cfg->dwl_req.port != NULL && cfg->dwl_req.port == cfg->ven.port) {
		mask |= BIT(cfg->dwl_req.pin);
	} else if (cfg->dwl_req.port != NULL) {
		gpio_init_callback(&data->dwl_cb, dwl_changed, BIT(cfg->dwl_req.pin));
		(void)gpio_add_callback(cfg->dwl_req.port, &data->dwl_cb);
	}
	gpio_init_callback(&data->pin_cb, pins_changed, mask);
	(void)gpio_add_callback(cfg->ven.port, &data->pin_cb);
	pn7160_emul_restart(target);

	return 0;
}

struct nfcs_nci_emul *pn7160_emul_nci(const struct emul *target)
{
	struct pn7160_emul_data *data = target->data;

	return &data->nci;
}

void pn7160_emul_stats_get(const struct emul *target, struct pn7160_emul_stats *stats)
{
	struct pn7160_emul_data *data = target->data;

	*stats = data->stats;
}

size_t pn7160_emul_read_lens(const struct emul *target, uint16_t *out, size_t cap)
{
	struct pn7160_emul_data *data = target->data;
	uint32_t kept = MIN(data->read_count, PN7160_EMUL_READ_LOG);
	size_t n = MIN((size_t)kept, cap);

	for (size_t i = 0; i < n; i++) {
		out[i] = data->read_lens[(data->read_count - n + i) % PN7160_EMUL_READ_LOG];
	}

	return n;
}

uint16_t pn7160_emul_last_write_len(const struct emul *target)
{
	struct pn7160_emul_data *data = target->data;

	return data->last_write_len;
}

uint8_t pn7160_emul_spi_last_write_dir(const struct emul *target)
{
	struct pn7160_emul_data *data = target->data;

	return data->last_dir;
}

void pn7160_emul_fail_read(const struct emul *target, uint32_t skip, uint32_t count)
{
	struct pn7160_emul_data *data = target->data;

	data->fail_skip = skip;
	data->fail_count = count;
}

void pn7160_emul_prop_act_status(const struct emul *target, uint8_t status)
{
	struct pn7160_emul_data *data = target->data;

	data->prop_act_status = status;
}

bool pn7160_emul_standby(const struct emul *target)
{
	const struct pn7160_emul_data *data = target->data;

	return !data->standby_off;
}

void pn7160_emul_power_mode_status(const struct emul *target, uint8_t status)
{
	struct pn7160_emul_data *data = target->data;

	data->power_mode_status = status;
}

bool pn7160_emul_ven(const struct emul *target)
{
	struct pn7160_emul_data *data = target->data;

	return data->ven;
}

bool pn7160_emul_download(const struct emul *target)
{
	struct pn7160_emul_data *data = target->data;

	return data->download;
}

bool pn7160_emul_irq_active(const struct emul *target)
{
	struct pn7160_emul_data *data = target->data;

	return data->irq_active;
}

int pn7160_emul_assert_reset(const struct emul *target, uint8_t cfg_status, uint32_t pc)
{
	struct pn7160_emul_data *data = target->data;
	uint8_t p[6] = {EMUL_TRIGGER_ASSERT, cfg_status};

	p[2] = (uint8_t)(pc & 0xFFU);
	p[3] = (uint8_t)((pc >> 8) & 0xFFU);
	p[4] = (uint8_t)((pc >> 16) & 0xFFU);
	p[5] = (uint8_t)(pc >> 24);

	return nfcs_nci_emul_queue_ntf(&data->nci, 0x0U, 0x00U, p, sizeof(p), 0U);
}

#ifdef CONFIG_NFC_STACK_PN7160_I2C
#define PN7160_EMUL_I2C_API(inst) (&pn7160_emul_i2c_api)
#else
#define PN7160_EMUL_I2C_API(inst) NULL
#endif
#ifdef CONFIG_NFC_STACK_PN7160_SPI
#define PN7160_EMUL_SPI_API(inst) (&pn7160_emul_spi_api)
#else
#define PN7160_EMUL_SPI_API(inst) NULL
#endif

#define PN7160_EMUL_DEFINE(inst)                                                                   \
	static struct pn7160_emul_data pn7160_emul_data_##inst;                                    \
	static const struct pn7160_emul_cfg pn7160_emul_cfg_##inst = {                             \
		.irq = GPIO_DT_SPEC_INST_GET(inst, irq_gpios),                                     \
		.ven = GPIO_DT_SPEC_INST_GET(inst, ven_gpios),                                     \
		.dwl_req = GPIO_DT_SPEC_INST_GET_OR(inst, dwl_req_gpios, {0}),                     \
		.on_spi = DT_INST_ON_BUS(inst, spi),                                               \
		.vdd_up_uv = DT_INST_PROP_OR(inst, nxp_vdd_up_microvolt, 0),                       \
	};                                                                                         \
	EMUL_DT_INST_DEFINE(                                                                       \
		inst, pn7160_emul_init, &pn7160_emul_data_##inst, &pn7160_emul_cfg_##inst,         \
		COND_CODE_1(DT_INST_ON_BUS(inst, spi), (PN7160_EMUL_SPI_API(inst)),    \
					(PN7160_EMUL_I2C_API(inst))), NULL)

DT_INST_FOREACH_STATUS_OKAY(PN7160_EMUL_DEFINE)

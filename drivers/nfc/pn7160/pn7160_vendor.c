/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NXP UM11495 Rev 1.8 sections 5.4.7, 6.1, 6.2, 6.3.1, 6.4, 6.5, 10.4, 10.5.1, 10.6.1, 11
 *          (preamble), 11.2.1, Tables 22, 34-38, 92-95, 98, 99; NXP PN7160/PN7161 data sheet
 *          Rev 4.2 sections 6.1, 11.4.3.1, 11.4.3.4, Tables 20, 30; NXP AN12988 Rev 1.6
 *          section 7.5; NFC Forum NCI 2.0 sections 1.11, 4.3, 6.1, Tables 11, 12, 46
 */

/*
 * The PN7160's own initialisation steps, run by the NCI core after
 * CORE_INIT_RSP: the model and firmware from CORE_RESET_NTF, the
 * proprietary activation, and the clock and supply configuration.
 *
 * The configuration lives in the chip's EEPROM (UM11495 chapter 11
 * preamble): it is read and compared first, and only a value that differs
 * is written. The clock values are written only with
 * CONFIG_NFC_STACK_PN7160_WRITE_CLOCK_CFG.
 */

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/device.h>
#include <zephyr/logging/log.h>
#include <zephyr/pm/device_runtime.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/util.h>

#include <nfc_stack/drivers/pn7160.h>

#include "nci.h"
#include "pn7160_priv.h"

LOG_MODULE_DECLARE(pn7160, CONFIG_NFC_STACK_PN7160_LOG_LEVEL);

/* Lengths of the parameters' values. UM11495 Table 98. */
#define CLOCK_SEL_LEN 1U
#define PMU_LEN       11U
#define PLL_LEN       8U

/* Index of the crystal in the nxp,clock enum; the PLL inputs follow it. */
#define CLOCK_XTAL 0

/* Bytes of a parameter's tag and length: 0xA0, the tag, then Len. UM11495 Table 22. */
#define TLV_HDR_LEN 3U

/* Most parameters read or written at once: CLOCK_SEL_CFG, PMU_CFG, PLL_SETTING, DPLL_SETTING. */
#define CFG_PARAMS_MAX 4U

/*
 * PLL_SETTING and DPLL_SETTING for each PLL input of nxp,clock, in its enum
 * order: 13, 19.2, 24, 26, 32, 38.4, 48 MHz. UM11495 Table 98 prints each as
 * one 64-bit number; it goes on the wire least significant octet first, as
 * NCI 2.0 section 1.11 orders every multi-octet value (not confirmed on a
 * chip).
 */
static const uint64_t pll_setting[] = {
	0x02A2520802E10130ULL, 0x02E3518802E121B8ULL, 0x83A2C22802E11188ULL, 0x82A2520802E10130ULL,
	0x82A351B802F0F188ULL, 0x82E3518802E12188ULL, 0x82D3513802E0E158ULL,
};

static const uint64_t dpll_setting[] = {
	0x02A3424002E20188ULL, 0x02E2018801A200F0ULL, 0x02D3413802E20188ULL, 0x01A3412002E20188ULL,
	0x82A301B002E20188ULL, 0x82E2018801A200F0ULL, 0x82D3413802E20188ULL,
};

BUILD_ASSERT(ARRAY_SIZE(pll_setting) == ARRAY_SIZE(dpll_setting));

/* The configuration as the chip holds it. */
struct cfg_now {
	uint8_t clock_sel;
	uint8_t pmu[PMU_LEN];
	uint8_t pll[PLL_LEN];
	uint8_t dpll[PLL_LEN];
	/* Which of them the chip returned: BIT(tag index). */
	uint8_t have;
};

/* Tags and where each goes in struct cfg_now. */
enum cfg_param {
	PARAM_CLOCK_SEL,
	PARAM_PMU,
	PARAM_PLL,
	PARAM_DPLL,
};

static const uint8_t param_tag[] = {
	[PARAM_CLOCK_SEL] = PN7160_CFG_CLOCK_SEL,
	[PARAM_PMU] = PN7160_CFG_PMU,
	[PARAM_PLL] = PN7160_CFG_PLL_SETTING,
	[PARAM_DPLL] = PN7160_CFG_DPLL_SETTING,
};

static const uint8_t param_len[] = {
	[PARAM_CLOCK_SEL] = CLOCK_SEL_LEN,
	[PARAM_PMU] = PMU_LEN,
	[PARAM_PLL] = PLL_LEN,
	[PARAM_DPLL] = PLL_LEN,
};

static const char *const param_name[] = {
	[PARAM_CLOCK_SEL] = "CLOCK_SEL_CFG",
	[PARAM_PMU] = "PMU_CFG",
	[PARAM_PLL] = "PLL_SETTING",
	[PARAM_DPLL] = "DPLL_SETTING",
};

static uint8_t *param_value(struct cfg_now *now, enum cfg_param param)
{
	switch (param) {
	case PARAM_CLOCK_SEL:
		return &now->clock_sel;
	case PARAM_PMU:
		return now->pmu;
	case PARAM_PLL:
		return now->pll;
	default:
		return now->dpll;
	}
}

/* NCI_PROPRIETARY_ACT_CMD; only the Status of its response is read. UM11495 6.3.1, Table 38. */
static int prop_act(const struct device *dev)
{
	struct pn7160_data *data = dev->data;
	size_t len = 0U;
	int ret;

	ret = nfcs_nci_cmd(dev, NFCS_NCI_GID_PROPRIETARY, PN7160_OID_PROP_ACT, NULL, 0U, data->rsp,
			   sizeof(data->rsp), &len);
	if (ret < 0) {
		return ret;
	}
	if ((len < 1U) || (data->rsp[0] != NFCS_NCI_STATUS_OK)) {
		LOG_ERR("%s: NCI_PROPRIETARY_ACT_RSP status 0x%02x", dev->name,
			(len > 0U) ? data->rsp[0] : 0xFFU);
		return -EIO;
	}

	return 0;
}

/*
 * CORE_GET_CONFIG_CMD for the parameters in @p want (BIT(enum cfg_param)).
 * NCI 2.0 Table 12, with the chip's two-octet tags (UM11495 section 5.4.7).
 */
static int config_read(const struct device *dev, uint8_t want, struct cfg_now *now)
{
	struct pn7160_data *data = dev->data;
	uint8_t cmd[1U + (2U * CFG_PARAMS_MAX)];
	size_t cmd_len = 1U;
	size_t len = 0U;
	size_t at;
	int ret;

	cmd[0] = 0U;
	for (unsigned int i = 0U; i < CFG_PARAMS_MAX; i++) {
		if ((want & BIT(i)) != 0U) {
			cmd[cmd_len] = PN7160_CFG_TAG_PREFIX;
			cmd[cmd_len + 1U] = param_tag[i];
			cmd_len += 2U;
			cmd[0]++;
		}
	}

	ret = nfcs_nci_cmd(dev, NFCS_NCI_GID_CORE, NFCS_NCI_OID_CORE_GET_CONFIG, cmd, cmd_len,
			   data->rsp, sizeof(data->rsp), &len);
	if (ret < 0) {
		return ret;
	}
	if ((len < 2U) || (data->rsp[0] != NFCS_NCI_STATUS_OK)) {
		LOG_ERR("%s: CORE_GET_CONFIG_RSP status 0x%02x", dev->name,
			(len > 0U) ? data->rsp[0] : 0xFFU);
		return -EIO;
	}

	/* Status, Number of Parameters, then each as tag, Len, Val; extra ones are skipped. */
	now->have = 0U;
	at = 2U;
	for (unsigned int n = 0U; n < data->rsp[1]; n++) {
		size_t tag_len;
		size_t vlen;

		if (at >= len) {
			break;
		}
		tag_len = (data->rsp[at] == PN7160_CFG_TAG_PREFIX) ? 2U : 1U;
		if ((at + tag_len + 1U) > len) {
			break;
		}
		vlen = data->rsp[at + tag_len];
		if ((at + tag_len + 1U + vlen) > len) {
			break;
		}
		for (unsigned int i = 0U; (tag_len == 2U) && (i < CFG_PARAMS_MAX); i++) {
			if ((data->rsp[at + 1U] == param_tag[i]) && (vlen == param_len[i])) {
				memcpy(param_value(now, (enum cfg_param)i), &data->rsp[at + 3U],
				       vlen);
				now->have |= BIT(i);
			}
		}
		at += tag_len + 1U + vlen;
	}

	if ((now->have & want) != want) {
		LOG_ERR("%s: CORE_GET_CONFIG_RSP lacks a parameter asked for", dev->name);
		return -EIO;
	}

	return 0;
}

/* What the devicetree asks for, and which parameters differ from it. */
struct cfg_diff {
	struct cfg_now want;
	/* BIT(enum cfg_param) of the parameters that differ. */
	uint8_t pmu;
	uint8_t clock;
	/* The transmitter voltage derived from nxp,vdd-up-microvolt, in uV; 0 when not derived. */
	uint32_t tx_uv;
};

/*
 * The voltage codes of PMU_CFG byte 7, one nibble each for the DC/DC bypassed
 * and used, in rising order of voltage. UM11495 Table 98, byte 7.
 */
static const struct {
	uint32_t uv;
	uint8_t code;
} txldo_code[] = {
	{2700000U, 0x8U}, {3000000U, 0x0U}, {3300000U, 0x1U}, {3600000U, 0x2U},
	{3900000U, 0x9U}, {4200000U, 0xAU}, {4500000U, 0x3U}, {4700000U, 0xBU},
	{4750000U, 0x4U}, {5000000U, 0xFU}, {5250000U, 0x5U},
};

/*
 * The transmitter voltage and the TXLDO check for a VDD(UP) of @p vdd_up_uv,
 * into @p pmu, which holds PMU_CFG as it is to be written; only byte 7 and
 * byte 9 change.
 *
 * VDD(TX) is the highest code at least PN7160_TXLDO_DROP_UV below VDD(UP) (data
 * sheet Rev 4.2 section 11.4.3.4, Table 20 note 1), and at most
 * PN7160_TXLDO_CFG1_MAX_UV in supply configuration 1 (Table 20). The code goes
 * in the nibble of the DC/DC state in reader mode with the device on (byte 2).
 * The TXLDO check stays on only at the VDD(UP) it is made for; at any other it
 * is off, or the transmitter does not start (AN12988 section 7.5).
 */
static uint32_t pmu_derive(uint32_t vdd_up_uv, uint8_t *pmu)
{
	uint32_t limit =
		(vdd_up_uv > PN7160_TXLDO_DROP_UV) ? (vdd_up_uv - PN7160_TXLDO_DROP_UV) : 0U;
	uint32_t uv = txldo_code[0].uv;
	uint8_t code = txldo_code[0].code;
	unsigned int shift;

	if ((pmu[PN7160_PMU_VUP_BYTE_ON] & PN7160_PMU_VUP_MASK) == 1U) {
		limit = MIN(limit, PN7160_TXLDO_CFG1_MAX_UV);
	}
	for (size_t i = 0U; i < ARRAY_SIZE(txldo_code); i++) {
		if (txldo_code[i].uv <= limit) {
			uv = txldo_code[i].uv;
			code = txldo_code[i].code;
		}
	}

	shift = ((pmu[PN7160_PMU_VUP_BYTE_ON] & PN7160_PMU_DCDC_READER) != 0U)
			? PN7160_PMU_TXLDO_DCDC_SHIFT
			: PN7160_PMU_TXLDO_BYPASS_SHIFT;
	pmu[PN7160_PMU_TXLDO_BYTE] =
		(uint8_t)((pmu[PN7160_PMU_TXLDO_BYTE] & ~(PN7160_PMU_TXLDO_CODE_MASK << shift)) |
			  ((unsigned int)code << shift));

	if (vdd_up_uv == PN7160_CHECK_5V_UV) {
		pmu[PN7160_PMU_CHECK_BYTE] |= (uint8_t)PN7160_PMU_CHECK_5V;
	} else if (vdd_up_uv == PN7160_CHECK_3V6_UV) {
		pmu[PN7160_PMU_CHECK_BYTE] |= (uint8_t)PN7160_PMU_CHECK_3V6;
	} else {
		pmu[PN7160_PMU_CHECK_BYTE] &=
			(uint8_t)~(PN7160_PMU_CHECK_5V | PN7160_PMU_CHECK_3V6);
	}

	return uv;
}

static void config_compare(const struct pn7160_config *cfg, struct cfg_now *now,
			   struct cfg_diff *diff)
{
	diff->pmu = 0U;
	diff->clock = 0U;
	diff->tx_uv = 0U;

	if ((cfg->txldo != 0U) || (cfg->vdd_up_uv != 0U)) {
		memcpy(diff->want.pmu, now->pmu, PMU_LEN);
	}

	if (cfg->txldo != 0U) {
		/* The VUP fields of bytes 2 and 3 change. UM11495 Table 98. */
		for (unsigned int b = PN7160_PMU_VUP_BYTE_ON; b <= PN7160_PMU_VUP_BYTE_OFF; b++) {
			diff->want.pmu[b] = (uint8_t)((now->pmu[b] & ~PN7160_PMU_VUP_MASK) |
						      (cfg->txldo & PN7160_PMU_VUP_MASK));
		}
	}

	if (cfg->vdd_up_uv != 0U) {
		/* After the VUP field: the limit in configuration 1 depends on it. */
		diff->tx_uv = pmu_derive(cfg->vdd_up_uv, diff->want.pmu);
	}

	if (((cfg->txldo != 0U) || (cfg->vdd_up_uv != 0U)) &&
	    (memcmp(diff->want.pmu, now->pmu, PMU_LEN) != 0)) {
		diff->pmu = BIT(PARAM_PMU);
	}

	if (cfg->clock >= 0) {
		bool xtal = cfg->clock == CLOCK_XTAL;

		/* Only the mode bit; the others keep what the chip holds. UM11495 Table 98. */
		diff->want.clock_sel = xtal ? (now->clock_sel | PN7160_CLOCK_SEL_XTAL)
					    : (now->clock_sel & (uint8_t)~PN7160_CLOCK_SEL_XTAL);
		if (diff->want.clock_sel != now->clock_sel) {
			diff->clock |= BIT(PARAM_CLOCK_SEL);
		}

		if (!xtal) {
			sys_put_le64(pll_setting[cfg->clock - 1], diff->want.pll);
			sys_put_le64(dpll_setting[cfg->clock - 1], diff->want.dpll);
			if (memcmp(diff->want.pll, now->pll, PLL_LEN) != 0) {
				diff->clock |= BIT(PARAM_PLL);
			}
			if (memcmp(diff->want.dpll, now->dpll, PLL_LEN) != 0) {
				diff->clock |= BIT(PARAM_DPLL);
			}
		}
	}
}

/*
 * One CORE_SET_CONFIG_CMD with the parameters in @p which, from @p want.
 * NCI 2.0 Table 11, with the chip's two-octet tags (UM11495 Table 22).
 */
static int config_write(const struct device *dev, uint8_t which, struct cfg_now *want)
{
	struct pn7160_data *data = dev->data;
	uint8_t cmd[1U + (CFG_PARAMS_MAX * TLV_HDR_LEN) + CLOCK_SEL_LEN + PMU_LEN + (2U * PLL_LEN)];
	size_t cmd_len = 1U;
	size_t len = 0U;
	int ret;

	cmd[0] = 0U;
	for (unsigned int i = 0U; i < CFG_PARAMS_MAX; i++) {
		if ((which & BIT(i)) == 0U) {
			continue;
		}
		LOG_WRN("%s: writing %s to the chip's EEPROM", dev->name, param_name[i]);
		cmd[cmd_len] = PN7160_CFG_TAG_PREFIX;
		cmd[cmd_len + 1U] = param_tag[i];
		cmd[cmd_len + 2U] = param_len[i];
		memcpy(&cmd[cmd_len + TLV_HDR_LEN], param_value(want, (enum cfg_param)i),
		       param_len[i]);
		cmd_len += TLV_HDR_LEN + param_len[i];
		cmd[0]++;
	}

	ret = nfcs_nci_cmd(dev, NFCS_NCI_GID_CORE, NFCS_NCI_OID_CORE_SET_CONFIG, cmd, cmd_len,
			   data->rsp, sizeof(data->rsp), &len);
	if (ret < 0) {
		return ret;
	}
	if ((len < 1U) || (data->rsp[0] != NFCS_NCI_STATUS_OK)) {
		LOG_ERR("%s: CORE_SET_CONFIG_RSP status 0x%02x", dev->name,
			(len > 0U) ? data->rsp[0] : 0xFFU);
		return -EIO;
	}

	return 0;
}

static void log_diff(const struct device *dev, uint8_t which, const char *what)
{
	for (unsigned int i = 0U; i < CFG_PARAMS_MAX; i++) {
		if ((which & BIT(i)) != 0U) {
			LOG_WRN("%s: %s differs from the devicetree; %s", dev->name, param_name[i],
				what);
		}
	}
}

#if defined(CONFIG_NFC_STACK_PN7160_POLL_CFG_LOG)
/* The stored values that shape discovery (Kconfig NFC_STACK_PN7160_POLL_CFG_LOG). */
struct poll_param {
	/* 0x00 for an NCI tag; the second octet of a 0xA0 tag otherwise. */
	uint8_t tag;
	bool prop;
	const char *name;
};

static const struct poll_param poll_params[] = {
	/* NCI 2.0 section 6.1, Table 46: 2 octets, ms; UM11495 Table 14: default 1000 ms. */
	{0x00U, false, "TOTAL_DURATION"},
	/* UM11495 section 11.2.1, Table 99. */
	{0x40U, true, "TAG_DETECTOR_CFG"},
	{0x41U, true, "TAG_DETECTOR_THRESHOLD_CFG"},
	{0x43U, true, "TAG_DETECTOR_FALLBACK_CNT_CFG"},
	{0x44U, true, "POLL_PROFILE_SEL_CFG"},
	{0x47U, true, "GT_NFC-AP_CFG"},
	{0x61U, true, "TechDet_AFTER_LPCD_CFG"},
};

/* TAG_DETECTOR_CFG b0: tag detector on. UM11495 Table 99. */
#define TAG_DETECTOR_ON BIT(0)

static void poll_cfg_one(const struct device *dev, const uint8_t *tlv, size_t tag_len, size_t vlen)
{
	const uint8_t *v = &tlv[tag_len + 1U];
	uint8_t tag = (tag_len == 2U) ? tlv[1] : tlv[0];
	const char *name = "?";

	for (size_t i = 0U; i < ARRAY_SIZE(poll_params); i++) {
		if ((poll_params[i].tag == tag) && (poll_params[i].prop == (tag_len == 2U))) {
			name = poll_params[i].name;
		}
	}
	if (vlen == 1U) {
		LOG_INF("%s: stored %s = 0x%02x", dev->name, name, v[0]);
	} else if (vlen == 2U) {
		/* Little endian on the wire. NCI 2.0 section 1.11. */
		LOG_INF("%s: stored %s = 0x%04x", dev->name, name, sys_get_le16(v));
	} else {
		LOG_INF("%s: stored %s, %u octets", dev->name, name, (unsigned int)vlen);
	}

	if ((tag_len == 2U) && (tag == 0x40U) && (vlen == 1U) && ((v[0] & TAG_DETECTOR_ON) != 0U)) {
		/* UM11495 section 10.4: detection by a change of the antenna's load. */
		LOG_WRN("%s: the tag detector is on: a tag already lying on the antenna may start "
			"no technology detection",
			dev->name);
	}
	if ((tag_len == 2U) && (tag == 0x44U) && (vlen == 1U) && (v[0] != 0x00U)) {
		/* UM11495 section 10.5.1: 0x01 is the EMVCo poll profile. */
		LOG_WRN("%s: the poll profile is 0x%02x, not the NFC Forum one", dev->name, v[0]);
	}
}

/* One CORE_GET_CONFIG_CMD for poll_params; logged, never fatal. NCI 2.0 Table 12. */
static void poll_cfg_log(const struct device *dev)
{
	struct pn7160_data *data = dev->data;
	uint8_t cmd[1U + (2U * ARRAY_SIZE(poll_params))];
	size_t cmd_len = 1U;
	size_t len = 0U;
	size_t at;
	int ret;

	cmd[0] = (uint8_t)ARRAY_SIZE(poll_params);
	for (size_t i = 0U; i < ARRAY_SIZE(poll_params); i++) {
		if (poll_params[i].prop) {
			cmd[cmd_len++] = PN7160_CFG_TAG_PREFIX;
		}
		cmd[cmd_len++] = poll_params[i].tag;
	}

	ret = nfcs_nci_cmd(dev, NFCS_NCI_GID_CORE, NFCS_NCI_OID_CORE_GET_CONFIG, cmd, cmd_len,
			   data->rsp, sizeof(data->rsp), &len);
	if (ret < 0) {
		LOG_WRN("%s: poll configuration not read (%d)", dev->name, ret);
		return;
	}
	if ((len < 2U) || (data->rsp[0] != NFCS_NCI_STATUS_OK)) {
		LOG_WRN("%s: poll configuration: CORE_GET_CONFIG_RSP status 0x%02x", dev->name,
			(len > 0U) ? data->rsp[0] : 0xFFU);
	}

	/* Status, Number of Parameters, then tag, Len, Val; what is cut short is not read. */
	at = 2U;
	for (unsigned int n = 0U; (len >= 2U) && (n < data->rsp[1]); n++) {
		size_t tag_len;
		size_t vlen;

		if (at >= len) {
			break;
		}
		tag_len = (data->rsp[at] == PN7160_CFG_TAG_PREFIX) ? 2U : 1U;
		if ((at + tag_len + 1U) > len) {
			break;
		}
		vlen = data->rsp[at + tag_len];
		if ((at + tag_len + 1U + vlen) > len) {
			break;
		}
		poll_cfg_one(dev, &data->rsp[at], tag_len, vlen);
		at += tag_len + 1U + vlen;
	}
}
#endif /* CONFIG_NFC_STACK_PN7160_POLL_CFG_LOG */

/*
 * CORE_SET_POWER_MODE_CMD with @p mode. UM11495 section 10.6.1, Tables 92 to
 * 95. Not a configuration parameter: nothing goes to the EEPROM. 0, the code
 * of nfcs_nci_cmd(), or -EIO for a Status other than STATUS_OK; each failure
 * logged at warning level, naming @p what.
 */
static int power_mode(const struct device *dev, uint8_t mode, const char *what)
{
	struct pn7160_data *data = dev->data;
	size_t len = 0U;
	int ret;

	ret = nfcs_nci_cmd(dev, NFCS_NCI_GID_PROPRIETARY, PN7160_OID_POWER_MODE, &mode, 1U,
			   data->rsp, sizeof(data->rsp), &len);
	if ((ret == 0) && ((len < 1U) || (data->rsp[0] != NFCS_NCI_STATUS_OK))) {
		LOG_WRN("%s: Standby mode not switched %s (Status 0x%02x)", dev->name, what,
			(len > 0U) ? data->rsp[0] : 0xFFU);
		return -EIO;
	}
	if (ret < 0) {
		LOG_WRN("%s: Standby mode not switched %s (%d)", dev->name, what, ret);
		return ret;
	}
	LOG_DBG("%s: Standby mode %s", dev->name, what);
	return 0;
}

int pn7160_session_end(const struct device *dev)
{
	if (pm_device_runtime_is_enabled(dev) && (pm_device_runtime_usage(dev) <= 1)) {
		/* The session's is the last reference: the put that follows takes VEN low. */
		return 0;
	}
	return power_mode(dev, PN7160_POWER_MODE_STANDBY_ON, "on");
}

int pn7160_vendor_init(const struct device *dev, const struct nfcs_nci_info *info,
		       unsigned int pass)
{
	const struct pn7160_config *cfg = dev->config;
	struct pn7160_data *data = dev->data;
	struct cfg_now now = {0};
	struct cfg_diff diff = {0};
	uint8_t want = 0U;
	int ret;

	/* Model and firmware. UM11495 section 6.2, Table 35; data sheet section 6.1. */
	if (info->mfr_info_len < PN7160_MFR_INFO_LEN) {
		LOG_ERR("%s: CORE_RESET_NTF carries %u manufacturer bytes, not %u", dev->name,
			info->mfr_info_len, PN7160_MFR_INFO_LEN);
		return -EIO;
	}
	data->version.model_id = info->mfr_info[0];
	memcpy(data->version.fw, &info->mfr_info[1], sizeof(data->version.fw));
	LOG_INF("%s: model 0x%02x, firmware %02x.%02x.%02x", dev->name, data->version.model_id,
		data->version.fw[0], data->version.fw[1], data->version.fw[2]);

	ret = prop_act(dev);
	if (ret < 0) {
		return ret;
	}

	if ((cfg->txldo != 0U) || (cfg->vdd_up_uv != 0U)) {
		want |= BIT(PARAM_PMU);
	}
	if (cfg->clock >= 0) {
		want |= BIT(PARAM_CLOCK_SEL);
		if (cfg->clock != CLOCK_XTAL) {
			want |= BIT(PARAM_PLL) | BIT(PARAM_DPLL);
		}
	}

	if (want != 0U) {
		ret = config_read(dev, want, &now);
		if (ret < 0) {
			return ret;
		}
		config_compare(cfg, &now, &diff);
	}

	if ((pass == 0U) && (diff.tx_uv != 0U)) {
		uint8_t check = diff.want.pmu[PN7160_PMU_CHECK_BYTE];

		/* So that a transmitter that does not start has its cause in the log. */
		LOG_INF("%s: VDD(UP) %u mV: transmitter %u mV, TXLDO check %s", dev->name,
			cfg->vdd_up_uv / 1000U, diff.tx_uv / 1000U,
			((check & PN7160_PMU_CHECK_5V) != 0U)
				? "on for 5 V"
				: (((check & PN7160_PMU_CHECK_3V6) != 0U) ? "on for 3.6 V"
									  : "off"));
	}

	if (pass > 0U) {
		/* What pass 0 wrote must now be in place. */
		if ((diff.pmu != 0U) ||
		    (IS_ENABLED(CONFIG_NFC_STACK_PN7160_WRITE_CLOCK_CFG) && (diff.clock != 0U))) {
			log_diff(dev, diff.pmu | diff.clock, "still after the write");
			return -EIO;
		}
	}

	if ((diff.clock != 0U) && !IS_ENABLED(CONFIG_NFC_STACK_PN7160_WRITE_CLOCK_CFG)) {
		log_diff(dev, diff.clock,
			 "not written without CONFIG_NFC_STACK_PN7160_WRITE_CLOCK_CFG, and RF "
			 "may not start");
		diff.clock = 0U;
	}

	if ((pass == 0U) && ((diff.pmu | diff.clock) != 0U)) {
		ret = config_write(dev, diff.pmu | diff.clock, &diff.want);
		if (ret < 0) {
			return ret;
		}
		/* The values take effect after another reset and init. UM11495 chapter 11. */
		return NFCS_NCI_VENDOR_INIT_AGAIN;
	}

#if defined(CONFIG_NFC_STACK_PN7160_POLL_CFG_LOG)
	poll_cfg_log(dev);
#endif
	/* For the session this initialisation starts; never fatal (pn7160_priv.h). */
	(void)power_mode(dev, PN7160_POWER_MODE_STANDBY_OFF, "off");

	data->version_valid = true;

	return 0;
}

/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NXP UM11495 Rev 1.8 sections 5.3.5, 5.4.7, 6.1, 6.2, 6.3.1, 6.4, 6.5, 10.1, 10.4,
 *          10.5.1, 10.6.1, 10.6.2, 11 (preamble), 11.2.1, 11.3, Tables 14, 22, 34-38, 92-95, 98,
 *          99, 101; NXP
 * PN7160/PN7161 data sheet Rev 4.2 sections 6.1, 6.3, 11.4.3.1, 11.4.3.4, Tables 20, 30; NXP
 *          AN12988 Rev 1.6 section 7.5; NFC Forum NCI 2.0 sections 1.11, 4.3, 6.1, Tables 11,
 *          12, 13, 24, 46, 139
 */

/*
 * The PN7160's own initialisation steps, run by the NCI core after
 * CORE_INIT_RSP: the model and firmware from CORE_RESET_NTF, the
 * proprietary activation, and the clock and supply configuration.
 *
 * The configuration lives in the chip's EEPROM (UM11495 chapter 11
 * preamble): it is read and compared first, and only a value that differs
 * is written. The clock values are written only with
 * CONFIG_NFC_STACK_PN7160_WRITE_CLOCK_CFG. The discovery period, with
 * CONFIG_NFC_STACK_PN7160_TOTAL_DURATION_MS not 0. The time before Standby
 * (TO_BEFORE_STDBY_CFG) is always declared, by nxp,standby-timeout-ms. The
 * contactless interface blocks of UM11495 Table 101 (the antenna's, AN12988)
 * are read at every initialisation and logged with their length and checksum;
 * those the devicetree declares (nxp,rf-*) are written when they differ. So
 * are the low-power card detector and the poll settings of UM11495 Table 99
 * that it declares (nxp,tag-detector and the five properties that follow it
 * in the binding).
 *
 * Also the chip's power mode for the state of a session (CORE_SET_POWER_MODE):
 * session_state() and session_end(); with nxp,standby-disable, Standby mode
 * off at the end of every initialisation and never on again.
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

LOG_MODULE_DECLARE(nfcs_l0_pn7160, CONFIG_NFC_STACK_PN7160_LOG_LEVEL);

/* Lengths of the parameters' values. UM11495 Table 98. */
#define CLOCK_SEL_LEN 1U
#define PMU_LEN       11U
#define PLL_LEN       8U
#define STBY_LEN      2U
/* Longest value of the poll settings of UM11495 Table 99: GT_NFC-AP_CFG, 2 octets. */
#define DET_LEN_MAX   2U

/* Index of the crystal in the nxp,clock enum; the PLL inputs follow it. */
#define CLOCK_XTAL 0

/* Bytes of a parameter's tag and length: 0xA0, the tag, then Len. UM11495 Table 22. */
#define TLV_HDR_LEN 3U

/*
 * Most parameters read or written at once: CLOCK_SEL_CFG, PMU_CFG, PLL_SETTING,
 * DPLL_SETTING, TO_BEFORE_STDBY_CFG, and the poll settings of enum pn7160_det.
 */
#define CFG_PARAMS_MAX (5U + (unsigned int)PN7160_DET_COUNT)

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
	/*
	 * TO_BEFORE_STDBY_CFG, little endian (NCI 2.0 section 1.11): read this way on the bench,
	 * it gave the default 0x03e8 of UM11495 Table 98 (doc/status.md).
	 */
	uint8_t stby[STBY_LEN];
	/*
	 * The poll settings of enum pn7160_det, UM11495 Table 99, by that enum;
	 * GT_NFC-AP_CFG little endian as the other two-octet values.
	 */
	uint8_t det[PN7160_DET_COUNT][DET_LEN_MAX];
	/* Which of them the chip returned: BIT(tag index). */
	uint16_t have;
};

/* Tags and where each goes in struct cfg_now. */
enum cfg_param {
	PARAM_CLOCK_SEL,
	PARAM_PMU,
	PARAM_PLL,
	PARAM_DPLL,
	PARAM_STBY,
	/* The poll settings, in the order of enum pn7160_det. */
	PARAM_DET_FIRST,
};

/* The index of poll setting @p det of enum pn7160_det among the parameters. */
#define PARAM_DET(det) ((unsigned int)PARAM_DET_FIRST + (unsigned int)(det))

BUILD_ASSERT((PARAM_DET_FIRST + PN7160_DET_COUNT) == CFG_PARAMS_MAX);
BUILD_ASSERT(CFG_PARAMS_MAX <= 16U, "the masks of parameters are 16 bits");

static const uint8_t param_tag[CFG_PARAMS_MAX] = {
	[PARAM_CLOCK_SEL] = PN7160_CFG_CLOCK_SEL,
	[PARAM_PMU] = PN7160_CFG_PMU,
	[PARAM_PLL] = PN7160_CFG_PLL_SETTING,
	[PARAM_DPLL] = PN7160_CFG_DPLL_SETTING,
	[PARAM_STBY] = PN7160_CFG_TO_BEFORE_STDBY,
	[PARAM_DET(PN7160_DET_TAG_DETECTOR)] = PN7160_CFG_TAG_DETECTOR,
	[PARAM_DET(PN7160_DET_THRESHOLD)] = PN7160_CFG_TD_THRESHOLD,
	[PARAM_DET(PN7160_DET_FALLBACK)] = PN7160_CFG_TD_FALLBACK,
	[PARAM_DET(PN7160_DET_TECHDET)] = PN7160_CFG_TECHDET_AFTER_LPCD,
	[PARAM_DET(PN7160_DET_PROFILE)] = PN7160_CFG_POLL_PROFILE,
	[PARAM_DET(PN7160_DET_GUARD_TIME)] = PN7160_CFG_GT_NFCA,
};

static const uint8_t param_len[CFG_PARAMS_MAX] = {
	[PARAM_CLOCK_SEL] = CLOCK_SEL_LEN,
	[PARAM_PMU] = PMU_LEN,
	[PARAM_PLL] = PLL_LEN,
	[PARAM_DPLL] = PLL_LEN,
	[PARAM_STBY] = STBY_LEN,
	[PARAM_DET(PN7160_DET_TAG_DETECTOR)] = 1U,
	[PARAM_DET(PN7160_DET_THRESHOLD)] = 1U,
	[PARAM_DET(PN7160_DET_FALLBACK)] = 1U,
	[PARAM_DET(PN7160_DET_TECHDET)] = 1U,
	[PARAM_DET(PN7160_DET_PROFILE)] = 1U,
	[PARAM_DET(PN7160_DET_GUARD_TIME)] = 2U,
};

static const char *const param_name[CFG_PARAMS_MAX] = {
	[PARAM_CLOCK_SEL] = "CLOCK_SEL_CFG",
	[PARAM_PMU] = "PMU_CFG",
	[PARAM_PLL] = "PLL_SETTING",
	[PARAM_DPLL] = "DPLL_SETTING",
	[PARAM_STBY] = "TO_BEFORE_STDBY_CFG",
	[PARAM_DET(PN7160_DET_TAG_DETECTOR)] = "TAG_DETECTOR_CFG",
	[PARAM_DET(PN7160_DET_THRESHOLD)] = "TAG_DETECTOR_THRESHOLD_CFG",
	[PARAM_DET(PN7160_DET_FALLBACK)] = "TAG_DETECTOR_FALLBACK_CNT_CFG",
	[PARAM_DET(PN7160_DET_TECHDET)] = "TechDet_AFTER_LPCD_CFG",
	[PARAM_DET(PN7160_DET_PROFILE)] = "POLL_PROFILE_SEL_CFG",
	[PARAM_DET(PN7160_DET_GUARD_TIME)] = "GT_NFC-AP_CFG",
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
	case PARAM_STBY:
		return now->stby;
	case PARAM_DPLL:
		return now->dpll;
	default:
		return now->det[param - PARAM_DET_FIRST];
	}
}

/* One value of one or two octets, little endian (NCI 2.0 section 1.11). */
static unsigned int param_number(struct cfg_now *now, enum cfg_param param)
{
	const uint8_t *v = param_value(now, param);

	return (param_len[param] == 2U) ? sys_get_le16(v) : v[0];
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
static int config_read(const struct device *dev, uint16_t want, struct cfg_now *now)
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
				(void)memcpy(param_value(now, (enum cfg_param)i),
					     &data->rsp[at + 3U], vlen);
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
	uint16_t pmu;
	uint16_t clock;
	uint16_t stby;
	/* The declared poll settings that differ. */
	uint16_t det;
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
 * sheet Rev 4.2 section 11.4.3.4, Table 20 note 1); for a VDD(UP) below 3.0 V
 * none is, and the lowest code, 2.7 V, is taken with no warning. It is at most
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

/* ENABLE_OTHER_NTF_CFG: 0x01 reports a retried crystal start-up kick. UM11495 Table 98. */
#define OTHER_NTF_TAG  0x6FU
#define OTHER_NTF_XTAL 0x01U
/*
 * Whether the firmware has the crystal start-up settings, 12.50.11 or later: the three bytes
 * compared as one version number, the ROM code version first.
 */
static bool fw_has_xtal_cfg(const struct pn7160_data *data)
{
	/*
	 * First firmware with ENABLE_OTHER_NTF_CFG and CLOCK_SEL_CFG b4: 12.50.11 (UM11495
	 * Table 98), as ROM code, FLASH major and FLASH minor version (UM11495 Table 35).
	 */
	static const uint8_t xtal_cfg_fw_min[3] = {0x12U, 0x50U, 0x11U};

	return memcmp(data->version.fw, xtal_cfg_fw_min, sizeof(xtal_cfg_fw_min)) >= 0;
}

/*
 * @p boost: CONFIG_NFC_STACK_PN7160_XTAL_KICK_BOOST on a firmware that has
 * it; a crystal named by nxp,clock then also gets CLOCK_SEL_CFG b4. The b4
 * alone does not count as a clock difference: xtal_cfg_apply() writes it.
 */
static void config_compare(const struct pn7160_config *cfg, struct cfg_now *now,
			   struct cfg_diff *diff, bool boost)
{
	diff->pmu = 0U;
	diff->clock = 0U;
	diff->stby = 0U;
	diff->det = 0U;
	diff->tx_uv = 0U;

	/* The declared poll settings: the octets as the chip takes them, compared with its own. */
	for (unsigned int i = 0U; i < (unsigned int)PN7160_DET_COUNT; i++) {
		unsigned int index = PARAM_DET(i);
		enum cfg_param param = (enum cfg_param)index;
		uint8_t *want = param_value(&diff->want, param);

		if ((cfg->det_declared & BIT(i)) == 0U) {
			continue;
		}
		if (param_len[param] == 2U) {
			sys_put_le16(cfg->det[i], want);
		} else {
			want[0] = (uint8_t)cfg->det[i];
		}
		if (memcmp(want, param_value(now, param), param_len[param]) != 0) {
			diff->det |= BIT(param);
		}
	}

	/* The time before Standby is always declared (the binding's default is the chip's). */
	sys_put_le16(cfg->standby_ms, diff->want.stby);
	if (memcmp(diff->want.stby, now->stby, STBY_LEN) != 0) {
		diff->stby = BIT(PARAM_STBY);
	}

	if ((cfg->txldo != 0U) || (cfg->vdd_up_uv != 0U)) {
		(void)memcpy(diff->want.pmu, now->pmu, PMU_LEN);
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
		if (xtal && boost) {
			diff->want.clock_sel |= (uint8_t)PN7160_CLOCK_SEL_KICK_BOOST;
		}
		if (((diff->want.clock_sel ^ now->clock_sel) &
		     (uint8_t)~PN7160_CLOCK_SEL_KICK_BOOST) != 0U) {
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
static int config_write(const struct device *dev, uint16_t which, struct cfg_now *want)
{
	struct pn7160_data *data = dev->data;
	uint8_t cmd[1U + (CFG_PARAMS_MAX * TLV_HDR_LEN) + CLOCK_SEL_LEN + PMU_LEN + (2U * PLL_LEN) +
		    STBY_LEN + ((unsigned int)PN7160_DET_COUNT * DET_LEN_MAX)];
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
		(void)memcpy(&cmd[cmd_len + TLV_HDR_LEN], param_value(want, (enum cfg_param)i),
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

static void log_diff(const struct device *dev, uint16_t which, const char *what)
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
	/*
	 * NCI 2.0 Table 24 (tag 0x09, Table 139): how many NFC-A targets one poll resolves;
	 * UM11495 Table 14: default 0x02.
	 */
	{0x09U, false, "PA_DEVICES_LIMIT"},
	/* UM11495 section 11.2.1, Table 99. */
	{0x40U, true, "TAG_DETECTOR_CFG"},
	{0x41U, true, "TAG_DETECTOR_THRESHOLD_CFG"},
	{0x43U, true, "TAG_DETECTOR_FALLBACK_CNT_CFG"},
	{0x44U, true, "POLL_PROFILE_SEL_CFG"},
	{0x47U, true, "GT_NFC-AP_CFG"},
	{0x61U, true, "TechDet_AFTER_LPCD_CFG"},
	/* UM11495 section 11.1, Table 98: read only, never written here. */
	{0xA7U, true, "XTAL_SETTINGS_CFG"},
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
	} else if (vlen == 4U) {
		/* XTAL_SETTINGS_CFG: kick, start (LSB, MSB), stop, us. UM11495 Table 98. */
		LOG_INF("%s: stored %s = %02x %02x %02x %02x", dev->name, name, v[0], v[1], v[2],
			v[3]);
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

#if CONFIG_NFC_STACK_PN7160_TOTAL_DURATION_MS > 0
/* TOTAL_DURATION: an NCI tag of one octet, 2 octets of value, ms. NCI 2.0 Table 46. */
#define TOTAL_DURATION_TAG 0x00U
#define TOTAL_DURATION_LEN 2U

/*
 * Reads TOTAL_DURATION and, in pass 0, writes @p want to it if the chip holds
 * another value. NCI 2.0 Tables 11 to 13; the value is little endian
 * (section 1.11). It is an NCI parameter, so the two-octet tag helpers above
 * do not serve.
 *
 * A written TOTAL_DURATION is not given a reset and init of its own: the
 * UM11495 chapter 11 preamble asks for one only for the proprietary
 * parameters of that chapter, and TOTAL_DURATION is one of the [NCI]
 * parameters of section 5.3.5, Table 14, which the preamble names only for
 * its EEPROM write cycle. The value is written before RF_DISCOVER_CMD, so the
 * discovery that follows starts with it (not confirmed on a chip). In pass 1
 * (after the reset for the PMU or clock write) a value that still differs is
 * an error, as for those parameters.
 */
static int total_duration_apply(const struct device *dev, uint16_t want, unsigned int pass)
{
	struct pn7160_data *data = dev->data;
	uint8_t get[2] = {1U, TOTAL_DURATION_TAG};
	uint8_t set[2U + TOTAL_DURATION_LEN + 1U] = {1U, TOTAL_DURATION_TAG, TOTAL_DURATION_LEN};
	size_t len = 0U;
	uint16_t now;
	int ret;

	ret = nfcs_nci_cmd(dev, NFCS_NCI_GID_CORE, NFCS_NCI_OID_CORE_GET_CONFIG, get, sizeof(get),
			   data->rsp, sizeof(data->rsp), &len);
	if (ret < 0) {
		return ret;
	}
	/* Status, Number of Parameters, then tag, Len, Val. NCI 2.0 Table 13. */
	if ((len < (4U + TOTAL_DURATION_LEN)) || (data->rsp[0] != NFCS_NCI_STATUS_OK) ||
	    (data->rsp[1] != 1U) || (data->rsp[2] != TOTAL_DURATION_TAG) ||
	    (data->rsp[3] != TOTAL_DURATION_LEN)) {
		LOG_ERR("%s: CORE_GET_CONFIG_RSP for TOTAL_DURATION: status 0x%02x", dev->name,
			(len > 0U) ? data->rsp[0] : 0xFFU);
		return -EIO;
	}

	now = sys_get_le16(&data->rsp[4]);
	LOG_INF("%s: TOTAL_DURATION %u ms, wanted %u ms", dev->name, (unsigned int)now,
		(unsigned int)want);
	if (now == want) {
		return 0;
	}
	if (pass > 0U) {
		LOG_ERR("%s: TOTAL_DURATION differs still after the write", dev->name);
		return -EIO;
	}

	LOG_WRN("%s: writing TOTAL_DURATION to the chip's EEPROM", dev->name);
	sys_put_le16(want, &set[3]);
	ret = nfcs_nci_cmd(dev, NFCS_NCI_GID_CORE, NFCS_NCI_OID_CORE_SET_CONFIG, set, sizeof(set),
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
#endif /* CONFIG_NFC_STACK_PN7160_TOTAL_DURATION_MS > 0 */

#if defined(CONFIG_NFC_STACK_PN7160_XTAL_RETRY_NTF) ||                                             \
	defined(CONFIG_NFC_STACK_PN7160_XTAL_KICK_BOOST)
/*
 * Reads the one-octet parameter 0xA0 @p tag and, in pass 0, writes it with
 * the bits of @p mask set to @p bits if the chip holds another value; the
 * other bits keep what the chip holds. Nothing is written when the stored
 * value lacks a bit of @p only_if. 1 after a write (it takes effect after a
 * reset and init, UM11495 chapter 11), 0 when in place or not applicable,
 * -EIO when still different in pass 1, or the code of nfcs_nci_cmd().
 */
static int prop_byte_apply(const struct device *dev, uint8_t tag, const char *name, uint8_t mask,
			   uint8_t bits, uint8_t only_if, unsigned int pass)
{
	struct pn7160_data *data = dev->data;
	uint8_t get[3] = {1U, PN7160_CFG_TAG_PREFIX, tag};
	uint8_t set[5] = {1U, PN7160_CFG_TAG_PREFIX, tag, 1U, 0U};
	size_t len = 0U;
	uint8_t want;
	int ret;

	ret = nfcs_nci_cmd(dev, NFCS_NCI_GID_CORE, NFCS_NCI_OID_CORE_GET_CONFIG, get, sizeof(get),
			   data->rsp, sizeof(data->rsp), &len);
	if (ret < 0) {
		return ret;
	}
	/* Status, Number of Parameters, 0xA0, tag, Len, Val. NCI 2.0 Table 13, UM11495 5.4.7. */
	if ((len < 6U) || (data->rsp[0] != NFCS_NCI_STATUS_OK) || (data->rsp[1] != 1U) ||
	    (data->rsp[2] != get[1]) || (data->rsp[3] != get[2]) || (data->rsp[4] != 1U)) {
		LOG_ERR("%s: CORE_GET_CONFIG_RSP for %s: status 0x%02x", dev->name, name,
			(len > 0U) ? data->rsp[0] : 0xFFU);
		return -EIO;
	}
	if ((data->rsp[5] & only_if) != only_if) {
		LOG_INF("%s: stored %s = 0x%02x, left as it is", dev->name, name, data->rsp[5]);
		return 0;
	}
	want = (uint8_t)((data->rsp[5] & (uint8_t)~mask) | (bits & mask));
	LOG_INF("%s: stored %s = 0x%02x, wanted 0x%02x", dev->name, name, data->rsp[5], want);
	if (data->rsp[5] == want) {
		return 0;
	}
	if (pass > 0U) {
		LOG_ERR("%s: %s differs still after the write", dev->name, name);
		return -EIO;
	}

	LOG_WRN("%s: writing %s to the chip's EEPROM", dev->name, name);
	set[4] = want;
	ret = nfcs_nci_cmd(dev, NFCS_NCI_GID_CORE, NFCS_NCI_OID_CORE_SET_CONFIG, set, sizeof(set),
			   data->rsp, sizeof(data->rsp), &len);
	if (ret < 0) {
		return ret;
	}
	if ((len < 1U) || (data->rsp[0] != NFCS_NCI_STATUS_OK)) {
		LOG_ERR("%s: CORE_SET_CONFIG_RSP status 0x%02x", dev->name,
			(len > 0U) ? data->rsp[0] : 0xFFU);
		return -EIO;
	}

	return 1;
}

/*
 * The crystal start-up settings of the Kconfig options, each read first and
 * written only when it differs. 1 after a write, 0, or a negative code of
 * prop_byte_apply(). Nothing on firmware before 12.50.11.
 */
static int xtal_cfg_apply(const struct device *dev, unsigned int pass)
{
	bool written = false;
	int ret;

	if (!fw_has_xtal_cfg(dev->data)) {
		LOG_INF("%s: crystal start-up settings not sent: firmware before 12.50.11",
			dev->name);
		return 0;
	}

#if defined(CONFIG_NFC_STACK_PN7160_XTAL_RETRY_NTF)
	/*
	 * The whole octet, not its one bit: any other notification it enabled is switched off
	 * (UM11495 Table 98; the option's help says so).
	 */
	ret = prop_byte_apply(dev, OTHER_NTF_TAG, "ENABLE_OTHER_NTF_CFG", 0xFFU, OTHER_NTF_XTAL, 0U,
			      pass);
	if (ret < 0) {
		return ret;
	}
	written = written || (ret > 0);
#endif
#if defined(CONFIG_NFC_STACK_PN7160_XTAL_KICK_BOOST)
	/*
	 * Only b4, and only in XTAL mode (b3); the rest keeps what the chip
	 * holds. With nxp,clock naming the crystal, config_compare() asks for b4
	 * as well, so that both writes of a pass agree.
	 */
	ret = prop_byte_apply(
		dev, PN7160_CFG_CLOCK_SEL, "CLOCK_SEL_CFG", (uint8_t)PN7160_CLOCK_SEL_KICK_BOOST,
		(uint8_t)PN7160_CLOCK_SEL_KICK_BOOST, (uint8_t)PN7160_CLOCK_SEL_XTAL, pass);
	if (ret < 0) {
		return ret;
	}
	written = written || (ret > 0);
#endif

	return written ? 1 : 0;
}
#endif /* CONFIG_NFC_STACK_PN7160_XTAL_RETRY_NTF || CONFIG_NFC_STACK_PN7160_XTAL_KICK_BOOST */

/*
 * The contactless interface blocks of UM11495 section 11.3, Table 101, that
 * CORE_GET_CONFIG_CMD reads; the order of enum pn7160_rf_block. Each is a
 * proprietary parameter: 0xA0, the tag, then its length. RF_TRANSITION_CFG
 * (A00Dh) is not here: Table 101's Note says the chip supports it with
 * CORE_SET_CONFIG_CMD only, and reads it back with RF_GET_TRANSITION_CMD, one
 * register of one transition at a time; the driver leaves it alone.
 */
static const struct {
	uint8_t tag;
	uint8_t len;
	const char *name;
} rf_block[PN7160_RF_BLOCKS] = {
	[PN7160_RF_DLMA_CTRL] = {0xAFU, 12U, "DLMA_CTRL (A0AFh)"},
	[PN7160_RF_DLMA_RSSI] = {0x34U, 148U, "DLMA_RSSI (A034h)"},
	[PN7160_RF_DLMA_TX] = {0xA9U, PN7160_RF_BLOCK_MAX, "DLMA_TX (A0A9h)"},
	[PN7160_RF_REXT_RSSI] = {0xAAU, 4U, "REXT_RSSI_CFG (A0AAh)"},
	[PN7160_RF_RFLD] = {0x1FU, 6U, "RFLD_CFG (A01Fh)"},
	[PN7160_RF_NFCLD] = {0x38U, 4U, "NFCLD (A038h)"},
	[PN7160_RF_DPC] = {0x0BU, 87U, "DPC_CONFIG (A00Bh)"},
};

/* Fletcher-16 of a block, the first sum in the low octet: the checksum the log gives. */
static uint16_t rf_checksum(const uint8_t *p, size_t n)
{
	uint32_t a = 0U;
	uint32_t b = 0U;

	for (size_t i = 0U; i < n; i++) {
		a = (a + p[i]) % 255U;
		b = (b + a) % 255U;
	}

	return (uint16_t)((b << 8) | a);
}

/*
 * CORE_GET_CONFIG_CMD for block @p i. 0 with its value at @p val, in the response;
 * -ENOENT when the chip does not give it (a Status other than STATUS_OK, or not
 * the length of Table 101): not an error of the initialisation; or the code of
 * nfcs_nci_cmd().
 */
static int rf_block_read(const struct device *dev, unsigned int i, const uint8_t **val)
{
	struct pn7160_data *data = dev->data;
	const uint8_t cmd[] = {1U, PN7160_CFG_TAG_PREFIX, rf_block[i].tag};
	size_t len = 0U;
	int ret;

	ret = nfcs_nci_cmd(dev, NFCS_NCI_GID_CORE, NFCS_NCI_OID_CORE_GET_CONFIG, cmd, sizeof(cmd),
			   data->rsp, sizeof(data->rsp), &len);
	if (ret < 0) {
		return ret;
	}
	/* Status, Number of Parameters, 0xA0, tag, Len, Val. NCI 2.0 Table 13, UM11495 5.4.7. */
	if ((len < 5U) || (data->rsp[0] != NFCS_NCI_STATUS_OK) || (data->rsp[1] != 1U) ||
	    (data->rsp[2] != cmd[1]) || (data->rsp[3] != cmd[2]) ||
	    (data->rsp[4] != rf_block[i].len) || (len < (5U + rf_block[i].len))) {
		LOG_DBG("%s: %s not given: status 0x%02x, %zu octets", dev->name, rf_block[i].name,
			(len > 0U) ? data->rsp[0] : 0xFFU, len);
		return -ENOENT;
	}
	*val = &data->rsp[5];

	return 0;
}

/* One block to the chip's EEPROM. CORE_SET_CONFIG_CMD, NCI 2.0 Table 11, UM11495 Table 22. */
static int rf_block_write(const struct device *dev, unsigned int i, const uint8_t *val)
{
	struct pn7160_data *data = dev->data;
	uint8_t cmd[1U + TLV_HDR_LEN + PN7160_RF_BLOCK_MAX] = {0};
	size_t len = 0U;
	int ret;

	cmd[0] = 1U;
	cmd[1] = PN7160_CFG_TAG_PREFIX;
	cmd[2] = rf_block[i].tag;
	cmd[3] = rf_block[i].len;

	(void)memcpy(&cmd[1U + TLV_HDR_LEN], val, rf_block[i].len);
	LOG_WRN("%s: writing %s to the chip's EEPROM", dev->name, rf_block[i].name);
	ret = nfcs_nci_cmd(dev, NFCS_NCI_GID_CORE, NFCS_NCI_OID_CORE_SET_CONFIG, cmd,
			   1U + TLV_HDR_LEN + rf_block[i].len, data->rsp, sizeof(data->rsp), &len);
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

/*
 * The contactless interface blocks: each read, in every pass; in pass 0 logged
 * with its length and checksum. The chip's stored values are in use unless a
 * block is declared (nxp,rf-* of the binding): that one is compared and, in
 * pass 0 and only when it differs, written, an EEPROM cycle (UM11495 chapter
 * 11 preamble); in pass 1 it must be in place. A block the chip does not give
 * is not compared and not written. 1 after a write (it takes effect after a
 * reset and init), 0, -EIO when a written block is still different, or the
 * code of nfcs_nci_cmd().
 */
static int rf_cfg_apply(const struct device *dev, unsigned int pass)
{
	const struct pn7160_config *cfg = dev->config;
	bool declared = false;
	bool written = false;

	for (unsigned int i = 0U; i < (unsigned int)PN7160_RF_BLOCKS; i++) {
		const struct pn7160_rf_decl *want = &cfg->rf[i];
		const uint8_t *now = NULL;
		int ret = rf_block_read(dev, i, &now);

		declared = declared || (want->len != 0U);
		if (ret == -ENOENT) {
			if (want->len != 0U) {
				LOG_WRN("%s: %s is declared and the chip does not give it: not "
					"written",
					dev->name, rf_block[i].name);
			}
			continue;
		}
		if (ret < 0) {
			return ret;
		}
		if (pass == 0U) {
			LOG_INF("%s: stored %s: %u octets, checksum 0x%04x", dev->name,
				rf_block[i].name, (unsigned int)rf_block[i].len,
				(unsigned int)rf_checksum(now, rf_block[i].len));
		}
		if ((want->len == 0U) || (memcmp(now, want->val, want->len) == 0)) {
			continue;
		}
		if (pass > 0U) {
			LOG_ERR("%s: %s differs still after the write", dev->name,
				rf_block[i].name);
			return -EIO;
		}
		ret = rf_block_write(dev, i, want->val);
		if (ret < 0) {
			return ret;
		}
		written = true;
	}
	if ((pass == 0U) && !declared) {
		LOG_INF("%s: no RF setting declared in the devicetree: the chip's stored values "
			"are "
			"in use",
			dev->name);
	}

	return written ? 1 : 0;
}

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

/*
 * Standby mode on or off, by CORE_SET_POWER_MODE_CMD, only when the chip is
 * not in that mode. A refusal leaves the mode unknown, so that the next call
 * sends the command again. The code of power_mode().
 */
static int standby_set(const struct device *dev, bool on)
{
	const struct pn7160_config *cfg = dev->config;
	struct pn7160_data *data = dev->data;
	/* nxp,standby-disable: never on again (the crystal restart, pn7160_priv.h). */
	bool set_on = on && !cfg->standby_disable;
	uint8_t want = set_on ? PN7160_STANDBY_ENABLED : PN7160_STANDBY_DISABLED;
	int ret;

	if (data->standby == want) {
		return 0;
	}
	ret = power_mode(dev, set_on ? PN7160_POWER_MODE_STANDBY_ON : PN7160_POWER_MODE_STANDBY_OFF,
			 set_on ? "on" : "off");
	data->standby = (ret == 0) ? want : (uint8_t)PN7160_STANDBY_UNKNOWN;

	return ret;
}

/*
 * nxp,standby-disable at the end of an initialisation: Mode 0x00, which a
 * reset does not keep (UM11495 section 10.6.1, note; Table 34). A refusing
 * Status is logged and the initialisation goes on, the mode not known; the
 * code of nfcs_nci_cmd() otherwise.
 */
static int standby_disable_at_init(const struct device *dev)
{
	struct pn7160_data *data = dev->data;
	uint8_t mode = PN7160_POWER_MODE_STANDBY_OFF;
	size_t len = 0U;
	int ret;

	ret = nfcs_nci_cmd(dev, NFCS_NCI_GID_PROPRIETARY, PN7160_OID_POWER_MODE, &mode, 1U,
			   data->rsp, sizeof(data->rsp), &len);
	if (ret < 0) {
		LOG_WRN("%s: Standby mode not switched off (%d)", dev->name, ret);
		return ret;
	}
	if ((len < 1U) || (data->rsp[0] != NFCS_NCI_STATUS_OK)) {
		LOG_WRN("%s: nxp,standby-disable: the firmware refused Standby mode off (Status "
			"0x%02x); asked again at the next session state",
			dev->name, (len > 0U) ? data->rsp[0] : 0xFFU);
		data->standby = PN7160_STANDBY_UNKNOWN;
		return 0;
	}
	data->standby = PN7160_STANDBY_DISABLED;
	LOG_INF("%s: Standby mode disabled (nxp,standby-disable)", dev->name);

	return 0;
}

int pn7160_session_state(const struct device *dev, enum nfcs_nci_session_state state)
{
	struct pn7160_data *data = dev->data;

	data->session_open = true;
	switch (state) {
	case NFCS_NCI_SESSION_LISTENING:
		/*
		 * Off, reported in RFST_IDLE before the listen discovery: once a reader has
		 * activated the card the chip refuses the mode command (STATUS_SEMANTIC_ERROR,
		 * UM11495 section 10.6.1, Table 95; seen on the bench on every activation),
		 * and in Standby it may NACK the host (section 4.2.3), which ended a card
		 * session with a failed read on the bench. Costs the listen-time Standby power.
		 */
		return standby_set(dev, false);
	case NFCS_NCI_SESSION_DISCOVERING:
		/*
		 * With the low-power option (every node declares the detector on) the
		 * controller sleeps in the pause of its own discovery loop, which
		 * lasts TOTAL_DURATION (UM11495 sections 10.6.2, 10.1, 10.4.1,
		 * Table 14), and the detector wakes it. Without the option the bench
		 * found targets late or missed after Standby in a polling session:
		 * every late or absent find was a crystal cold start, one for each
		 * pause of the discovery loop (doc/status.md); Standby is off.
		 */
		return standby_set(dev, IS_ENABLED(CONFIG_NFC_STACK_POLL_LPCD));
	case NFCS_NCI_SESSION_TARGET:
	case NFCS_NCI_SESSION_CARD_ACTIVE:
		/* A target or an activated card must not wait for the controller to wake. */
		return standby_set(dev, false);
	default:
		LOG_DBG("%s: session state %d unknown", dev->name, (int)state);
		return -EINVAL;
	}
}

int pn7160_session_end(const struct device *dev)
{
	struct pn7160_data *data = dev->data;

	/* Before the put that follows: device PM refuses to suspend a chip with a session. */
	data->session_open = false;
	if (!nfcs_nci_ready(dev)) {
		return 0;
	}
	if (pm_device_runtime_is_enabled(dev) && (pm_device_runtime_usage(dev) == 1)) {
		/* The session's is the only reference: the put that follows takes VEN low. */
		return 0;
	}
	return standby_set(dev, true);
}

int pn7160_vendor_init(const struct device *dev, const struct nfcs_nci_info *info,
		       unsigned int pass)
{
	const struct pn7160_config *cfg = dev->config;
	struct pn7160_data *data = dev->data;
	struct cfg_now now = {0};
	struct cfg_diff diff = {0};
	uint16_t want = 0U;
	bool again = false;
	int ret;

	/* Model and firmware. UM11495 section 6.2, Table 35; data sheet section 6.1. */
	if (info->mfr_info_len < PN7160_MFR_INFO_LEN) {
		LOG_ERR("%s: CORE_RESET_NTF carries %u manufacturer bytes, not %u", dev->name,
			info->mfr_info_len, PN7160_MFR_INFO_LEN);
		return -EIO;
	}
	data->version.model_id = info->mfr_info[0];
	(void)memcpy(data->version.fw, &info->mfr_info[1], sizeof(data->version.fw));
	LOG_INF("%s: model 0x%02x, firmware %02x.%02x.%02x", dev->name, data->version.model_id,
		data->version.fw[0], data->version.fw[1], data->version.fw[2]);

	/* The chip's Standby mode after a reset is enabled. UM11495 section 10.6.1, note. */
	data->standby = PN7160_STANDBY_ENABLED;

	ret = prop_act(dev);
	if (ret < 0) {
		return ret;
	}

	want |= BIT(PARAM_STBY);
	if ((cfg->txldo != 0U) || (cfg->vdd_up_uv != 0U)) {
		want |= BIT(PARAM_PMU);
	}
	if (cfg->clock >= 0) {
		want |= BIT(PARAM_CLOCK_SEL);
		if (cfg->clock != CLOCK_XTAL) {
			want |= BIT(PARAM_PLL) | BIT(PARAM_DPLL);
		}
	}

	/* The declared poll settings follow the others in enum cfg_param. */
	want |= (uint16_t)((unsigned int)cfg->det_declared << (unsigned int)PARAM_DET_FIRST);

	ret = config_read(dev, want, &now);
	if (ret < 0) {
		return ret;
	}
	config_compare(cfg, &now, &diff,
		       IS_ENABLED(CONFIG_NFC_STACK_PN7160_XTAL_KICK_BOOST) &&
			       fw_has_xtal_cfg(data));
	if (pass == 0U) {
		LOG_INF("%s: stored TO_BEFORE_STDBY_CFG %u ms, wanted %u ms", dev->name,
			(unsigned int)sys_get_le16(now.stby), (unsigned int)cfg->standby_ms);
		for (unsigned int i = 0U; i < (unsigned int)PN7160_DET_COUNT; i++) {
			unsigned int index = PARAM_DET(i);
			enum cfg_param param = (enum cfg_param)index;

			if ((cfg->det_declared & BIT(i)) != 0U) {
				LOG_INF("%s: stored %s 0x%02x, wanted 0x%02x", dev->name,
					param_name[param], param_number(&now, param),
					param_number(&diff.want, param));
			}
		}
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
		if ((diff.pmu != 0U) || (diff.stby != 0U) || (diff.det != 0U) ||
		    (IS_ENABLED(CONFIG_NFC_STACK_PN7160_WRITE_CLOCK_CFG) && (diff.clock != 0U))) {
			log_diff(dev, diff.pmu | diff.clock | diff.stby | diff.det,
				 "still after the write");
			return -EIO;
		}
	}

	if ((diff.clock != 0U) && !IS_ENABLED(CONFIG_NFC_STACK_PN7160_WRITE_CLOCK_CFG)) {
		log_diff(dev, diff.clock,
			 "not written without CONFIG_NFC_STACK_PN7160_WRITE_CLOCK_CFG, and RF "
			 "may not start");
		diff.clock = 0U;
	}

#if CONFIG_NFC_STACK_PN7160_TOTAL_DURATION_MS > 0
	/* Before the reset the PMU or clock write asks for, so that one reset serves all. */
	ret = total_duration_apply(dev, (uint16_t)CONFIG_NFC_STACK_PN7160_TOTAL_DURATION_MS, pass);
	if (ret < 0) {
		return ret;
	}
#endif

#if defined(CONFIG_NFC_STACK_PN7160_XTAL_RETRY_NTF) ||                                             \
	defined(CONFIG_NFC_STACK_PN7160_XTAL_KICK_BOOST)
	ret = xtal_cfg_apply(dev, pass);
	if (ret < 0) {
		return ret;
	}
	again = (ret > 0);
#endif

	ret = rf_cfg_apply(dev, pass);
	if (ret < 0) {
		return ret;
	}
	again = again || (ret > 0);

	if ((pass == 0U) && ((diff.pmu | diff.clock | diff.stby | diff.det) != 0U)) {
		ret = config_write(dev, diff.pmu | diff.clock | diff.stby | diff.det, &diff.want);
		if (ret < 0) {
			return ret;
		}
		again = true;
	}

	if (again) {
		/* The values take effect after another reset and init. UM11495 chapter 11. */
		return NFCS_NCI_VENDOR_INIT_AGAIN;
	}

	if (cfg->standby_disable) {
		/* After the last CORE_RESET_CMD and CORE_INIT_CMD: every pass that returns 0. */
		ret = standby_disable_at_init(dev);
		if (ret < 0) {
			return ret;
		}
	}

#if defined(CONFIG_NFC_STACK_PN7160_POLL_CFG_LOG)
	poll_cfg_log(dev);
#endif
	data->version_valid = true;

	return 0;
}

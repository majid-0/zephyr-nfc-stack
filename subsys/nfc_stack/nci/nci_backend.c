/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum NCI 2.0 sections 5.2, 6.2, 7.1-7.3, 8.2, 8.3, Tables 20, 48, 49, 66-68,
 *          77-81, 95, 97, 129, 131, 133, 134 (proprietary ranges included), 139; NFC Forum
 *          Digital Protocol 2.3 (2021-08-03) section 6.9 (Table 21), Table 17, Reqs 12.3.1.1
 *          and 12.4.1.1 (4-bit ACK); NFC Forum Digital Protocol 1.0 (2010-11-17) Table 55
 *          (ACK value); NCI 2.0 sections 4.3, 5.2.6, 5.2.7, 6.1.8, 6.1.9, 6.1.12, 6.3.2, 8.3.3,
 *          Tables 10-12, 33-37, 42, 43, 49-55, 59, 98, 99, 116, 130, 132, 138 (listen side);
 *          NFC Forum Digital Protocol 2.3 section 7.6.2, Tables 28, 30, 31, 35, 36 (the Protocol
 *          Info of SENSB_RES), Table 10 (the NFCID1 size bits of SENS_RES); NCI 2.0
 *          sections 4.1, 8.3.2.4, Table 129 (the Status codes of nci_status_to_errno() and
 *          the proprietary range; CORE_RESET_CMD starts the controller's reset procedure)
 */

/* The NCI backend; see nci_backend.h. */

#include <errno.h>
#include <stdio.h>
#include <string.h>

#include <zephyr/device.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/pm/device_runtime.h>
#include <zephyr/sys/util.h>
#if defined(CONFIG_PM_DEVICE)
/* The PM state, kept only with device PM. */
#include <zephyr/pm/device.h>
#endif

#include <nfc_stack/ce.h>
#include <nfc_stack/rf.h>
#include <nfc_stack/rw.h>
#include <nfc_stack/stack.h>
#include <nfc_stack/xfer.h>

#include "backend.h"
#include "nci.h"
#include "nci_backend.h"
#include "nci_trace.h"
#include "power.h"

LOG_MODULE_REGISTER(nfcs_l2_nci_backend, CONFIG_NFC_STACK_NCI_BACKEND_LOG_LEVEL);

/* Group Identifiers. NCI 2.0 Table 139. */
#define GID_CORE 0x0U
#define GID_RF   0x1U

/* Opcodes of the Core group. NCI 2.0 Table 139. */
#define OID_CORE_RESET           0x00U
#define OID_CORE_GENERIC_ERROR   0x07U
#define OID_CORE_INTERFACE_ERROR 0x08U

/* Opcodes of the RF Management group. NCI 2.0 Table 139. */
#define OID_RF_DISCOVER_MAP    0x00U
#define OID_RF_DISCOVER        0x03U
#define OID_RF_DISCOVER_SELECT 0x04U
#define OID_RF_INTF_ACTIVATED  0x05U
#define OID_RF_DEACTIVATE      0x06U
#define OID_RF_NAK_PRESENCE    0x10U

/* Status codes. NCI 2.0 Table 129. */
#define ST_OK                    0x00U
#define ST_REJECTED              0x01U
#define ST_FRAME_CORRUPTED       0x02U
#define ST_SYNTAX_ERROR          0x05U
#define ST_SEMANTIC_ERROR        0x06U
#define ST_INVALID_PARAM         0x09U
#define ST_MESSAGE_SIZE_EXCEEDED 0x0AU
#define ST_OK_1_BIT              0x11U
#define ST_OK_7_BIT              0x17U
#define ST_ALREADY_STARTED       0xA0U
#define ST_ACTIVATION_FAILED     0xA1U
#define ST_TRANSMISSION_EXC      0xB0U
#define ST_PROTOCOL_EXC          0xB1U
#define ST_TIMEOUT_EXC           0xB2U
#define ST_UNEXPECTED_DATA       0xB3U

/* First Status of the range left to proprietary use, E0h to FFh. NCI 2.0 Table 129. */
#define ST_PROPRIETARY_FIRST 0xE0U

/* RF Protocols. NCI 2.0 Table 133. */
#define PROTO_UNDETERMINED 0x00U
#define PROTO_T2T          0x02U
#define PROTO_T3T          0x03U

/*
 * NFCID2 length; LEN of an NFC-F frame, counting itself, at most 255.
 * Digital 2.3 Table 45, Req 8.4.1.3.
 */
#define NFCF_NFCID2_LEN    8U
#define NFCF_LEN_MAX       255U
/* SENSF_REQ and SENSF_RES codes, SENSF_REQ length with LEN. Digital 2.3 Tables 42, 45. */
#define SENSF_REQ_CODE     0x00U
#define SENSF_RES_CODE     0x01U
#define SENSF_REQ_LEN      6U
/* RF_T3T_POLLING. NCI 2.0 Table 139. */
#define OID_RF_T3T_POLLING 0x08U
/* STATUS_FAILED. NCI 2.0 Table 129. */
#define ST_FAILED          0x03U
#define PROTO_ISO_DEP      0x04U
#define PROTO_T5T          0x06U

/* NFC_A_PASSIVE_POLL_MODE. NCI 2.0 Table 131. */
#define MODE_A_POLL 0x00U
/* NFC_B_PASSIVE_POLL_MODE. NCI 2.0 Table 131. */
#define MODE_B_POLL 0x01U
/* NFC_F_PASSIVE_POLL_MODE. NCI 2.0 Table 131. */
#define MODE_F_POLL 0x02U
/* NFC_V_PASSIVE_POLL_MODE. NCI 2.0 Table 131. */
#define MODE_V_POLL 0x06U

/*
 * NFC-B Poll Mode parameters: SENSB_RES Response Length (11 or 12), then the
 * SENSB_RES from its byte 2, NFCID0 first. NCI 2.0 Table 70; Digital 2.3 Table 28.
 */
#define NFCB_NFCID0_LEN     4U
/*
 * NFC-V Poll Mode parameters: RES_FLAG, DSFID, UID (8 octets, as INVENTORY_RES
 * carries it). NCI 2.0 Table 74.
 */
#define NFCV_PARAMS_LEN     10U
#define NFCV_UID_AT         2U
#define NFCV_UID_LEN        8U
/*
 * The largest command of an NFC-V target: the NFCC takes a Payload_Data of at
 * least 64 octets (Max NFC-V RF Frame Size, NCI 2.0 Table 8). CHOSEN: that
 * minimum, which the chip's own value in CORE_INIT_RSP would raise.
 */
#define NFCV_MAX_XFER       64U
/*
 * The DH sets High Data Rate and clears Single Subcarrier in the REQ_FLAG of
 * every NFC-V command it sends. NCI 2.0 section 8.2.1.1; T5T 1.0 Table 15.
 */
#define NFCV_REQ_SUBCARRIER BIT(0)
#define NFCV_REQ_HIGH_RATE  BIT(1)

/* Mode octet of a mapping: Poll Mode, b0. NCI 2.0 Table 49. */
#define MAP_MODE_POLL 0x01U

/* Discovery Frequency: every period. NCI 2.0 Table 66. */
#define DISCOVER_EVERY_PERIOD 0x01U

/* Notification Type 2: more RF_DISCOVER_NTFs follow. NCI 2.0 Table 66. */
#define NTF_TYPE_MORE 0x02U

/* Deactivation Types and Reasons. NCI 2.0 Tables 80, 81. */
#define DEACT_IDLE       0x00U
#define DEACT_SLEEP      0x01U
#define DEACT_DISCOVERY  0x03U
#define REASON_DH        0x00U
#define REASON_DH_FAILED 0x04U

/* RF_INTF_ACTIVATED_NTF octets. NCI 2.0 Table 78. */
#define ACT_ID          0U
#define ACT_INTF        1U
#define ACT_PROTO       2U
#define ACT_MODE        3U
#define ACT_MAX_PAYLOAD 4U
#define ACT_TECH_LEN    6U
#define ACT_TECH        7U
/* After the technology parameters: data mode, two bit rates, the length of the rest. */
#define ACT_TAIL_LEN    4U

/* RF_DISCOVER_NTF octets. NCI 2.0 Table 66. */
#define DISC_ID       0U
#define DISC_PROTO    1U
#define DISC_MODE     2U
#define DISC_TECH_LEN 3U
#define DISC_TECH     4U

/*
 * NFC-A Poll Mode parameters: SENS_RES (2), NFCID1 Length, NFCID1, SEL_RES
 * Response Length, SEL_RES Response (0 or 1). NCI 2.0 Table 68.
 */
#define TECH_A_SENS_RES   0U
#define TECH_A_NFCID1_LEN 2U
#define TECH_A_NFCID1     3U

/*
 * Activation Parameters of the ISO-DEP RF Interface, NFC-A Poll Mode: RATS
 * Response Length (n), then the RATS Response from its byte 2 (T0) on.
 * NCI 2.0 section 8.3.2.2, Table 95.
 */
#define ACT_PARAM_RATS_LEN 0U
#define ACT_PARAM_RATS     1U

/*
 * The same, NFC-B Poll Mode: ATTRIB Response Length (n), then the ATTRIB
 * Response. NCI 2.0 Table 96.
 */
#define ACT_PARAM_ATTRIB_LEN 0U
#define ACT_PARAM_ATTRIB     1U

/* RF_DEACTIVATE_NTF: Deactivation Type, Deactivation Reason. NCI 2.0 Table 79. */
#define DEACT_NTF_LEN 2U

/* ACK: Ah in 4 bits. Digital 1.0 Table 55; Digital 2.3 Reqs 12.3.1.1, 12.4.1.1. */
#define T2T_ACK      0x0AU
#define T2T_ACK_BITS 4U

/* nfcid10 of a single-size NFCID1: 08h random, xFh fixed non-unique. Digital 2.3 Table 17. */
#define NFCID10_RANDOM         0x08U
#define NFCID10_NONUNIQUE_MASK 0x0FU

/* SLP_REQ, 50h 00h. Digital 2.3 section 6.9, Table 21. */
static const uint8_t slp_req[] = {0x50U, 0x00U};

BUILD_ASSERT(NFCS_TARGET_ID_MAX >= NFCS_NCI_BACKEND_NFCID1_MAX, "an NFCID1 must fit a target id");

static const struct device *dev_of(const struct nfcs_backend *be)
{
	const struct nfcs_nci_backend_config *cfg = be->config;

	return cfg->dev;
}

static const struct nfcs_nci_chip_desc *desc_of(const struct device *dev)
{
	const struct nfcs_nci_config *nci = dev->config;

	return nci->desc;
}

/*
 * Tells the chip part the state of the session, once for each change
 * (nci_backend.h, Power): the power-relevant state @p s stands for, none for
 * IDLE. Not while a reset is owed (the controller is not trusted) or without a
 * session. A failure is logged and not returned: the session runs on, with the
 * power mode the chip is in.
 */
static void session_report(struct nfcs_nci_backend_data *d, enum nfcs_nci_backend_state s)
{
	enum nfcs_nci_session_state st;
	int ret;

	switch (s) {
	case NFCS_NCI_BE_DISCOVERY:
		st = NFCS_NCI_SESSION_DISCOVERING;
		break;
	case NFCS_NCI_BE_CANDIDATES:
	case NFCS_NCI_BE_SELECTING:
	case NFCS_NCI_BE_ACTIVE:
	case NFCS_NCI_BE_SLEPT:
		st = NFCS_NCI_SESSION_TARGET;
		break;
	case NFCS_NCI_BE_LISTEN:
		st = NFCS_NCI_SESSION_LISTENING;
		break;
	case NFCS_NCI_BE_LISTEN_ACTIVE:
		st = NFCS_NCI_SESSION_CARD_ACTIVE;
		break;
	default:
		return;
	}
	if (!d->pm_held || d->reset_owed || (d->reported == ((uint8_t)st + 1U))) {
		return;
	}
	d->reported = (uint8_t)st + 1U;
	ret = nfcs_nci_session_state(d->dev, st);
	if (ret < 0) {
		LOG_DBG("session state %d: %d", (int)st, ret);
	}
}

static void set_state(struct nfcs_nci_backend_data *d, enum nfcs_nci_backend_state s)
{
	if ((s == NFCS_NCI_BE_DISCOVERY) || (s == NFCS_NCI_BE_IDLE)) {
		/* The held activation (nci_backend.h, Manual selection) ends with its list. */
		d->held_valid = false;
	}
	if (d->state != (uint8_t)s) {
		LOG_DBG("state %u -> %u", d->state, s);
		nfcs_nci_tracef("backend: state %u -> %u", d->state, s);
		if (s == NFCS_NCI_BE_DISCOVERY) {
			/* A new series starts: RF Discovery IDs are valid within one (NCI 2.0 7.1).
			 */
			d->cand_count = 0U;
			d->report_count = 0U;
		}
	}
	d->state = (uint8_t)s;
	session_report(d, s);
}

/* Remember what showed an -EIO, for fault() (backend.h) to hand on. */
static void fault_note(struct nfcs_nci_backend_data *d, int cause, uint32_t detail)
{
	d->fault = (struct nfcs_fault){.layer = NFCS_FAULT_NCI, .cause = cause, .detail = detail};
}

/*
 * The one place an NCI Status becomes a code of the table (errors.h). NCI 2.0
 * Table 129. STATUS_OK and STATUS_OK_n_BIT are 0. A Status of a failure of the
 * RF link is the code of the link failure (NCI 2.0 section 8.3.2.4); a message
 * too long for the controller is -EMSGSIZE; a discovery already running is
 * -EALREADY; a target whose activation failed is -ENOTCONN. Every other Status
 * is a chip fault, -EIO: that includes STATUS_REJECTED, SYNTAX_ERROR,
 * SEMANTIC_ERROR and INVALID_PARAM, since this backend builds every command
 * from arguments the core has checked, so a refusal means host and controller
 * disagree and the caller can change nothing; and an RFU or proprietary Status
 * (E0h to FFh).
 */
static int nci_status_to_errno(uint8_t st)
{
	if ((st == ST_OK) || ((st >= ST_OK_1_BIT) && (st <= ST_OK_7_BIT))) {
		return 0;
	}
	switch (st) {
	case ST_MESSAGE_SIZE_EXCEEDED:
		return -EMSGSIZE;
	case ST_ALREADY_STARTED:
		return -EALREADY;
	case ST_ACTIVATION_FAILED:
		return -ENOTCONN;
	case ST_FRAME_CORRUPTED:
	case ST_TRANSMISSION_EXC:
		return -EBADMSG;
	case ST_PROTOCOL_EXC:
	case ST_UNEXPECTED_DATA:
		return -EPROTO;
	case ST_TIMEOUT_EXC:
		return -ETIMEDOUT;
	default:
		/*
		 * REJECTED, SYNTAX_ERROR, SEMANTIC_ERROR, INVALID_PARAM, FAILED,
		 * NOT_INITIALIZED, DISCOVERY_TEAR_DOWN, NFCEE, RFU, proprietary.
		 */
		return -EIO;
	}
}

/*
 * A Status that is not STATUS_OK where the call expects it: its code, and for
 * -EIO the fault record. A STATUS_OK_n_BIT there is not an answer of the
 * command: -EIO.
 */
static int status_fail(struct nfcs_nci_backend_data *d, uint8_t st)
{
	int code = nci_status_to_errno(st);

	if (code == 0) {
		code = -EIO;
	}
	if (code == -EIO) {
		fault_note(d, -EIO, st);
	}

	return code;
}

/*
 * A code of the NCI core, as this backend returns it (nci_backend.h): the ones
 * the table has for the call keep their meaning, the rest is a chip fault.
 */
static int core_err(struct nfcs_nci_backend_data *d, int ret)
{
	switch (ret) {
	case -ECANCELED:
	case -ETIMEDOUT:
	case -EMSGSIZE:
	case -EAGAIN:
		return ret;
	default:
		fault_note(d, ret, 0U);
		return -EIO;
	}
}

/*
 * One RF Management command and its Status. Returns the Status (0 to 255),
 * or a negative code.
 */
static int rf_cmd_status(const struct nfcs_backend *be, uint8_t oid, const uint8_t *p, size_t len)
{
	struct nfcs_nci_backend_data *d = be->data;
	size_t rlen = 0U;
	int ret;

	ret = nfcs_nci_cmd(dev_of(be), GID_RF, oid, p, len, d->rsp, sizeof(d->rsp), &rlen);
	if (ret < 0) {
		LOG_DBG("RF command 0x%02x: %d", oid, ret);
		return core_err(d, ret);
	}
	if (oid == OID_RF_DEACTIVATE) {
		/* The floor runs from the response (nci.h, rf_discover_floor_ms). */
		d->discover_not_before =
			sys_timepoint_calc(K_MSEC(desc_of(dev_of(be))->rf_discover_floor_ms));
	}
	if (rlen < 1U) {
		LOG_DBG("RF command 0x%02x: response without a Status", oid);
		fault_note(d, -EIO, 0U);
		return -EIO;
	}

	return d->rsp[0];
}

/* As rf_cmd_status(), STATUS_OK required. */
static int rf_cmd(const struct nfcs_backend *be, uint8_t oid, const uint8_t *p, size_t len)
{
	int st = rf_cmd_status(be, oid, p, len);

	if (st < 0) {
		return st;
	}
	if (st != (int)ST_OK) {
		LOG_DBG("RF command 0x%02x: Status 0x%02x", oid, st);
		return status_fail(be->data, (uint8_t)st);
	}

	return 0;
}

/*
 * RF_DISCOVER_CMD, a passive poll of each technology asked for (NFC-A, -B, -F,
 * -V), in every period. NCI 2.0 Table 66.
 */
static int discover(const struct nfcs_backend *be)
{
	struct nfcs_nci_backend_data *d = be->data;
	uint8_t cmd[1U + 2U * (size_t)NFCS_TECH_COUNT];
	size_t n = 1U;
	k_timeout_t floor_left = sys_timepoint_timeout(d->discover_not_before);
	int st;

	if (!K_TIMEOUT_EQ(floor_left, K_NO_WAIT)) {
		/* A discovery started too soon after a deactivation may not poll (nci.h). */
		LOG_DBG("discovery waits out the floor after the deactivation");
		nfcs_nci_tracef("backend: discovery waits out the floor after the deactivation");
		(void)k_sleep(floor_left);
	}
	if (d->poll_techs == 0U) {
		/* NFC-A, for a backend started before it knew any other. */
		d->poll_techs |= NFCS_TECH_BIT(NFCS_TECH_A);
	}
	if ((d->poll_techs & NFCS_TECH_BIT(NFCS_TECH_A)) != 0U) {
		cmd[n++] = MODE_A_POLL;
		cmd[n++] = DISCOVER_EVERY_PERIOD;
	}
	if ((d->poll_techs & NFCS_TECH_BIT(NFCS_TECH_B)) != 0U) {
		cmd[n++] = MODE_B_POLL;
		cmd[n++] = DISCOVER_EVERY_PERIOD;
	}
	if ((d->poll_techs & NFCS_TECH_BIT(NFCS_TECH_F)) != 0U) {
		cmd[n++] = MODE_F_POLL;
		cmd[n++] = DISCOVER_EVERY_PERIOD;
	}
	if ((d->poll_techs & NFCS_TECH_BIT(NFCS_TECH_V)) != 0U) {
		cmd[n++] = MODE_V_POLL;
		cmd[n++] = DISCOVER_EVERY_PERIOD;
	}
	cmd[0] = (uint8_t)((n - 1U) / 2U);
	st = rf_cmd_status(be, OID_RF_DISCOVER, cmd, n);

	if (st < 0) {
		return st;
	}
	if ((st != (int)ST_OK) && (st != (int)ST_ALREADY_STARTED)) {
		LOG_DBG("RF_DISCOVER_RSP Status 0x%02x", st);
		return status_fail(d, (uint8_t)st);
	}
	d->rf_idle = false;
	set_state(d, NFCS_NCI_BE_DISCOVERY);

	return 0;
}

/* The sleep list, for the trace (nci_trace.h): identifiers and times only. */
static void trace_slept(const struct nfcs_nci_backend_data *d, const char *when)
{
	if (!IS_ENABLED(CONFIG_NFC_STACK_NCI_TRACE)) {
		return;
	}
	nfcs_nci_tracef("backend: %s: sleep list, %u entries", when, d->slept_count);
	for (uint8_t i = 0U; i < d->slept_count; i++) {
		const struct nfcs_nci_backend_slept *e = &d->slept[i];
		char id[3U * NFCS_NCI_BACKEND_NFCID1_MAX + 1U];
		size_t at = 0U;

		id[0] = '\0';
		for (uint8_t k = 0U; (k < e->nfcid1_len) && ((at + 4U) <= sizeof(id)); k++) {
			at += (size_t)snprintf(&id[at], sizeof(id) - at, " %02x", e->nfcid1[k]);
		}
		nfcs_nci_tracef("backend:   entry %u: NFCID1%s, absent %u ms", i, id, e->absent_ms);
	}
}

/* The device's PM state for the trace: its name, or "no device PM". */
static const char *pm_state_name(const struct device *dev)
{
#if defined(CONFIG_PM_DEVICE)
	enum pm_device_state state;

	if (pm_device_state_get(dev, &state) == 0) {
		return pm_device_state_str(state);
	}
#else
	ARG_UNUSED(dev);
#endif
	return "no device PM";
}

/*
 * The start of a session: the runtime PM reference, which resumes the
 * device. 0 or -EIO.
 */
static int session_take(struct nfcs_nci_backend_data *d, const struct device *dev, const char *what)
{
	int ret;

	if (d->pm_held) {
		return 0;
	}
	d->vendor_ntf = 0U;
	ret = nfcs_power_get(dev);
	if (ret < 0) {
		LOG_DBG("%s: runtime PM get: %d", what, ret);
		fault_note(d, ret, 0U);
		return -EIO;
	}
	d->pm_held = true;
	d->dev = dev;
	d->reported = 0U;
	nfcs_nci_tracef("backend: %s: %s runtime PM get (%s): device %s", what, dev->name,
			pm_device_runtime_is_enabled(dev) ? "runtime PM on" : "runtime PM off",
			pm_state_name(dev));
	return 0;
}

/*
 * The end of a session: the chip part's session end (nfcs_nci_session_end()),
 * then the runtime PM reference given back at once, which suspends the device
 * when it was the last one. A failed session end is logged, not returned. 0,
 * or -EIO if the put failed; the record of the reference is then kept, as the
 * count is (a failed suspend keeps it), so the next take adds none and the next
 * give retries.
 */
static int session_give(struct nfcs_nci_backend_data *d, const struct device *dev, const char *what)
{
	int ret;

	if (!d->pm_held) {
		return 0;
	}
	ret = nfcs_nci_session_end(dev);
	if (ret < 0) {
		LOG_DBG("%s: session end: %d", what, ret);
	}
	ret = nfcs_power_put_now(dev);
	if ((ret == 0) || (ret == -EALREADY)) {
		/* -EALREADY: no reference is counted for the backend now. */
		d->pm_held = false;
	}
	/* Another failure keeps the reference counted (power.h): kept, for the next give. */
	d->reported = 0U;
	nfcs_nci_tracef("backend: %s: %s runtime PM put: %d; device %s", what, dev->name, ret,
			pm_state_name(dev));
	if (ret < 0) {
		LOG_DBG("%s: runtime PM put: %d", what, ret);
		fault_note(d, ret, 0U);
		return -EIO;
	}
	return 0;
}

/*
 * The controller initialised and in RFST_IDLE, with d->info what it reported,
 * for a start. After a power loss, a start or a stop that left the RF state
 * unknown, or a reset the controller made itself: the reset and
 * initialisation of nfcs_nci_init() (Reset Type 0x00, Keep Configuration, NCI
 * 2.0 Table 5), hardware reset included. A controller that stayed powered and
 * was left in RFST_IDLE by the last stop: nothing is sent, since a CORE_RESET_CMD
 * starts the controller's reset procedure (NCI 2.0 section 4.1), its clock
 * included, for no gain. The RF state leaves idle with the start, so d->idle_ok is cleared
 * either way. The code of nfcs_nci_init().
 */
static bool is_warm(const struct nfcs_nci_backend_data *d, const struct device *dev)
{
	return d->idle_ok && nfcs_nci_ready(dev);
}

static int controller_up(struct nfcs_nci_backend_data *d, const struct device *dev,
			 const char *what)
{
	int ret;

	if (is_warm(d, dev)) {
		d->idle_ok = false;
		nfcs_nci_tracef("backend: %s: %s still initialised, RF idle: no reset", what,
				dev->name);
		return 0;
	}
	d->idle_ok = false;
	nfcs_nci_tracef("backend: %s: %s reset (keep configuration) and initialised", what,
			dev->name);
	ret = nfcs_nci_init(dev, true, &d->info);
	/*
	 * The reset starts the controller afresh: no deactivation counts any more.
	 * A start that skipped it keeps the floor of the deactivation of the stop.
	 */
	d->discover_not_before = sys_timepoint_calc(K_NO_WAIT);

	return ret;
}

/* From RFST_W4_HOST_SELECT: Idle Mode, then discovery again (nci_backend.h, Restart). */
static int restart(const struct nfcs_backend *be, const char *why)
{
	static const uint8_t idle[] = {DEACT_IDLE};
	struct nfcs_nci_backend_data *d = be->data;
	int ret;

	LOG_DBG("discovery started again");
	nfcs_nci_tracef("backend: discovery started again: %s", why);
	trace_slept(d, "discovery again");
	d->cand_count = 0U;
	d->report_count = 0U;
	ret = rf_cmd(be, OID_RF_DEACTIVATE, idle, sizeof(idle));
	if (ret < 0) {
		return ret;
	}

	return discover(be);
}

/*
 * A CORE_GENERIC_ERROR_NTF or CORE_INTERFACE_ERROR_NTF @p m, as it is read.
 * What the callers give a meaning is left to them: a generic error with a
 * proprietary Status (E0h to FFh, NCI 2.0 Table 129) is information whose
 * meaning only the controller's documentation gives, so it is counted per
 * session with its Status kept and logged at debug level; an activation that
 * failed is the state machine's (NCI 2.0 sections 5.2.2, 5.2.4), and an
 * interface error while an answer is awaited is that exchange's error. Any
 * other is logged once with its Status and counted, and the caller goes on.
 */
static void note_error_ntf(struct nfcs_nci_backend_data *d, const struct nfcs_nci_msg *m)
{
	uint8_t st;

	if ((m->mt != NFCS_NCI_MT_NTF) || (m->gid != GID_CORE)) {
		return;
	}
	st = (m->len >= 1U) ? m->payload[0] : 0U;
	if (m->oid == OID_CORE_GENERIC_ERROR) {
		if (st >= ST_PROPRIETARY_FIRST) {
			d->vendor_ntf++;
			d->vendor_status = st;
			LOG_DBG("generic error notification, proprietary Status %02xh", st);
			return;
		}
		if (st == ST_ACTIVATION_FAILED) {
			return;
		}
	} else if (m->oid == OID_CORE_INTERFACE_ERROR) {
		if (d->awaiting) {
			return;
		}
	} else {
		return;
	}
	d->unhandled_ntf++;
	d->unhandled_status = st;
	LOG_WRN("%s, Status 0x%02x, not handled",
		(m->oid == OID_CORE_GENERIC_ERROR) ? "CORE_GENERIC_ERROR_NTF"
						   : "CORE_INTERFACE_ERROR_NTF",
		st);
}

/*
 * Next message from the controller. -EAGAIN, -ECANCELED or -EMSGSIZE as the
 * NCI core gave them; any other failure, and a controller that reset itself,
 * is -EIO with the fault record.
 */
static int next_msg(const struct nfcs_backend *be, struct nfcs_nci_msg *m, k_timeout_t timeout)
{
	struct nfcs_nci_backend_data *d = be->data;
	int ret;

	m->payload = d->rx;
	m->cap = sizeof(d->rx);
	ret = nfcs_nci_wait_msg(dev_of(be), m, timeout);
	if (ret == 0) {
		if ((m->mt == NFCS_NCI_MT_NTF) && (m->gid == GID_CORE) &&
		    (m->oid == OID_CORE_RESET)) {
			LOG_DBG("the controller reset itself");
			fault_note(d, -EIO, 0U);
			return -EIO;
		}
		note_error_ntf(d, m);
		return 0;
	}
	if (ret != -EAGAIN) {
		LOG_DBG("wait for a message: %d", ret);
	}

	return core_err(d, ret);
}

/*
 * The next message for a wait loop that ends at @p end. Every pass but the
 * first first asks whether @p end has passed, so that a controller that keeps
 * sending messages the loop drops cannot hold the loop past it: -EAGAIN, as
 * from next_msg(). The first pass always runs, so that K_NO_WAIT polls once.
 * @p again is false before the first pass.
 */
static int next_msg_until(const struct nfcs_backend *be, struct nfcs_nci_msg *m, k_timepoint_t end,
			  bool *again)
{
	if (*again && sys_timepoint_expired(end)) {
		LOG_DBG("deadline passed while messages kept coming");
		return -EAGAIN;
	}
	*again = true;

	return next_msg(be, m, sys_timepoint_timeout(end));
}

static bool is_ntf(const struct nfcs_nci_msg *m, uint8_t gid, uint8_t oid)
{
	return (m->mt == NFCS_NCI_MT_NTF) && (m->gid == gid) && (m->oid == oid);
}

/*
 * The controller deactivated the active target on its own: it is in
 * RFST_DISCOVERY, or after an Idle Mode deactivation in RFST_IDLE.
 */
static void lost(struct nfcs_nci_backend_data *d, const struct nfcs_nci_msg *m)
{
	uint8_t type = (m->len >= 1U) ? m->payload[0] : DEACT_DISCOVERY;

	LOG_DBG("target deactivated by the controller, type %u reason %u", type,
		(m->len >= DEACT_NTF_LEN) ? m->payload[1] : 0U);
	nfcs_nci_tracef("backend: deactivated by the controller, type %u reason %u", type,
			(m->len >= DEACT_NTF_LEN) ? m->payload[1] : 0U);
	d->rf_idle = (type == DEACT_IDLE);
	set_state(d, NFCS_NCI_BE_DISCOVERY);
}

/*
 * Reads and drops what the controller already offers, at most
 * NFCS_NCI_DRAIN_PKTS_MAX messages (the core's own bound, nci.h). Returns 0,
 * -ENOTCONN after an RF_DEACTIVATE_NTF (the target is gone), -EIO if the
 * controller still offers after that many, or an error.
 */
static int drain(const struct nfcs_backend *be)
{
	struct nfcs_nci_backend_data *d = be->data;
	struct nfcs_nci_msg m;
	int ret;

	for (size_t count = 0U; count < NFCS_NCI_DRAIN_PKTS_MAX; count++) {
		ret = next_msg(be, &m, K_NO_WAIT);
		if (ret == -EAGAIN) {
			return 0;
		}
		if (ret == -EMSGSIZE) {
			continue;
		}
		if (ret < 0) {
			return ret;
		}
		if (is_ntf(&m, GID_RF, OID_RF_DEACTIVATE)) {
			lost(d, &m);
			return -ENOTCONN;
		}
		LOG_DBG("dropped: MT %u GID %u OID 0x%02x, %zu bytes", m.mt, m.gid, m.oid, m.len);
		nfcs_nci_tracef("backend: dropped: MT %u GID %u OID 0x%02x", m.mt, m.gid, m.oid);
	}
	LOG_DBG("the controller still offers after %zu messages", NFCS_NCI_DRAIN_PKTS_MAX);

	return -EIO;
}

/*
 * Waits up to the response time for the RF_DEACTIVATE_NTF that answers the
 * host's RF_DEACTIVATE_CMD. Returns its type, with its reason at @p reason,
 * or -EAGAIN, or an error.
 *
 * One that follows the command carries DH_Request, or "DH request failed
 * due to error" for a Sleep Mode that failed (NCI 2.0 section 7.3.2, below
 * Table 81). Any other reason is the controller's own, sent before it took
 * the command: it had left RFST_POLL_ACTIVE already, took the command in
 * RFST_DISCOVERY and is in RFST_IDLE with the response only (section
 * 5.2.2). That is returned as DEACT_IDLE, so that discovery is started
 * again.
 */
static int wait_deactivate_ntf(const struct nfcs_backend *be, uint8_t *reason)
{
	const struct nfcs_nci_chip_desc *desc = desc_of(dev_of(be));
	k_timepoint_t end = sys_timepoint_calc(K_MSEC(desc->rsp_timeout_ms));
	struct nfcs_nci_msg m;
	bool again = false;
	int ret;

	for (;;) {
		ret = next_msg_until(be, &m, end, &again);
		if (ret == -EMSGSIZE) {
			continue;
		}
		if (ret < 0) {
			return ret;
		}
		if (is_ntf(&m, GID_RF, OID_RF_DEACTIVATE)) {
			if (m.len < DEACT_NTF_LEN) {
				LOG_DBG("RF_DEACTIVATE_NTF of %zu bytes", m.len);
				return -EIO;
			}
			*reason = m.payload[1];
			if ((*reason != REASON_DH) && (*reason != REASON_DH_FAILED)) {
				LOG_DBG("RF_DEACTIVATE_NTF type %u reason %u from before the "
					"command: RFST_IDLE",
					m.payload[0], *reason);
				nfcs_nci_tracef("backend: deactivated before the command, reason "
						"%u: idle",
						*reason);
				return DEACT_IDLE;
			}
			return m.payload[0];
		}
		LOG_DBG("dropped while deactivating: MT %u GID %u OID 0x%02x", m.mt, m.gid, m.oid);
		nfcs_nci_tracef("backend: dropped while deactivating: MT %u GID %u OID 0x%02x",
				m.mt, m.gid, m.oid);
	}
}

/*
 * From POLL_ACTIVE to DISCOVERY: RF_DEACTIVATE_CMD (Discovery) and its
 * notification. A controller that had already left RFST_POLL_ACTIVE sends
 * none and is in RFST_IDLE (NCI 2.0 section 5.2.2): discovery is started
 * again.
 */
static int to_discovery(const struct nfcs_backend *be)
{
	static const uint8_t cmd[] = {DEACT_DISCOVERY};
	struct nfcs_nci_backend_data *d = be->data;
	uint8_t reason = 0U;
	int ret;

	ret = rf_cmd(be, OID_RF_DEACTIVATE, cmd, sizeof(cmd));
	if (ret < 0) {
		return ret;
	}
	ret = wait_deactivate_ntf(be, &reason);
	if (ret == -EAGAIN) {
		LOG_DBG("no RF_DEACTIVATE_NTF: the controller was not active");
		return discover(be);
	}
	if (ret < 0) {
		return ret;
	}
	d->rf_idle = (ret == (int)DEACT_IDLE);
	set_state(d, NFCS_NCI_BE_DISCOVERY);
	if (d->rf_idle) {
		return discover(be);
	}

	return 0;
}

/* ---- The sleep list ---- */

static bool nfcid1_eq(const uint8_t *a, uint8_t alen, const uint8_t *b, uint8_t blen)
{
	return (alen == blen) && (memcmp(a, b, alen) == 0);
}

static void slept_remove(struct nfcs_nci_backend_data *d, uint8_t i)
{
	(void)memmove(&d->slept[i], &d->slept[i + 1U],
		      (size_t)(d->slept_count - i - 1U) * sizeof(d->slept[0]));
	d->slept_count--;
}

static void slept_add(struct nfcs_nci_backend_data *d, const struct nfcs_nci_backend_cand *c)
{
	struct nfcs_nci_backend_slept *s;

	if ((c->nfcid1_len == 4U) && ((c->nfcid1[0] == NFCID10_RANDOM) ||
				      ((c->nfcid1[0] & NFCID10_NONUNIQUE_MASK) == 0x0FU))) {
		LOG_DBG("NFCID1 %02x... cannot be recognised; not remembered", c->nfcid1[0]);
		return;
	}
	for (uint8_t i = 0U; i < d->slept_count; i++) {
		if (nfcid1_eq(d->slept[i].nfcid1, d->slept[i].nfcid1_len, c->nfcid1,
			      c->nfcid1_len)) {
			d->slept[i].absent_ms = 0U;
			return;
		}
	}
	if (d->slept_count == NFCS_NCI_BACKEND_SLEPT_MAX) {
		LOG_DBG("sleep list full; the oldest entry is forgotten");
		slept_remove(d, 0U);
	}
	s = &d->slept[d->slept_count++];
	(void)memcpy(s->nfcid1, c->nfcid1, c->nfcid1_len);
	s->nfcid1_len = c->nfcid1_len;
	s->absent_ms = 0U;
	LOG_DBG("remembered NFCID1 %02x..., %u in the list", c->nfcid1[0], d->slept_count);
}

/* True when @p c is remembered and is not to be reported; renews or forgets it. */
static bool slept_hides(const struct nfcs_backend *be, const struct nfcs_nci_backend_cand *c)
{
	struct nfcs_nci_backend_data *d = be->data;
	uint32_t forget =
		desc_of(dev_of(be))->discovery_period_ms * NFCS_NCI_BACKEND_SLEPT_FORGET_PERIODS;

	if (c->tech != (uint8_t)NFCS_TECH_A) {
		/* The sleep list holds NFCID1s of NFC-A; another technology's id is not one. */
		return false;
	}
	for (uint8_t i = 0U; i < d->slept_count; i++) {
		if (!nfcid1_eq(d->slept[i].nfcid1, d->slept[i].nfcid1_len, c->nfcid1,
			       c->nfcid1_len)) {
			continue;
		}
		if (d->slept[i].absent_ms > forget) {
			LOG_DBG("NFCID1 %02x... back after %u ms: forgotten", c->nfcid1[0],
				d->slept[i].absent_ms);
			slept_remove(d, i);
			return false;
		}
		d->slept[i].absent_ms = 0U;
		return true;
	}

	return false;
}

static void slept_absent(struct nfcs_nci_backend_data *d, uint32_t ms)
{
	for (uint8_t i = 0U; i < d->slept_count; i++) {
		d->slept[i].absent_ms =
			(uint32_t)MIN((uint64_t)d->slept[i].absent_ms + ms, (uint64_t)UINT32_MAX);
	}
}

/* ---- Parsing ---- */

/* NFCID1 from NFC-A Poll Mode parameters (NCI 2.0 Table 68). */
static int parse_tech_a(const uint8_t *t, size_t tl, struct nfcs_nci_backend_cand *c)
{
	uint8_t n;

	if (tl < TECH_A_NFCID1) {
		return -EIO;
	}
	n = t[TECH_A_NFCID1_LEN];
	if (tl < (size_t)TECH_A_NFCID1 + n) {
		LOG_DBG("NFC-A parameters: NFCID1 of %u bytes in %zu", n, tl);
		return -EIO;
	}
	if ((n != 4U) && (n != 7U) && (n != 10U)) {
		/*
		 * Whole, but an NFCID1 length that Digital 2.3 section 6.7.2 does not give: a
		 * target the backend cannot describe, as one of a mode it does not poll (out of
		 * range, not reportable()), not a fault.
		 */
		LOG_DBG("NFC-A target with an NFCID1 of %u bytes: not reported", n);
		c->tech = NFCS_TECH_COUNT;
		c->nfcid1_len = 0U;
		return 0;
	}
	(void)memcpy(c->nfcid1, &t[TECH_A_NFCID1], n);
	c->nfcid1_len = n;
	(void)memcpy(c->sens_res, &t[TECH_A_SENS_RES], sizeof(c->sens_res));
	/* SEL_RES Response Length 1 and its octet; 0 for a Type 1 Tag (Table 68). */
	c->sel_res = 0U;
	if ((tl >= (size_t)TECH_A_NFCID1 + n + 2U) && (t[TECH_A_NFCID1 + n] == 1U)) {
		c->sel_res = t[TECH_A_NFCID1 + n + 1U];
	}

	return 0;
}

/*
 * NFCID2 from NFC-F Poll Mode parameters (NCI 2.0 Table 72): Bit Rate,
 * SENSF_RES Response Length (16 or 18), SENSF_RES from its byte 2, the
 * NFCID2 first.
 */
static int parse_tech_f(const uint8_t *t, size_t tl, struct nfcs_nci_backend_cand *c)
{
	if ((tl < 2U) || ((t[1] != 16U) && (t[1] != 18U)) || (tl < 2U + (size_t)t[1])) {
		LOG_DBG("NFC-F parameters of %zu bytes", tl);
		return -EIO;
	}
	(void)memcpy(c->nfcid1, &t[2], NFCF_NFCID2_LEN);
	c->nfcid1_len = NFCF_NFCID2_LEN;
	(void)memset(c->sens_res, 0, sizeof(c->sens_res));
	c->sel_res = 0U;

	return 0;
}

/*
 * SENSB_RES Response from NFC-B Poll Mode parameters (NCI 2.0 Table 70): the
 * length (0Bh or 0Ch), the Response; its first 4 octets are the NFCID0.
 */
static int parse_tech_b(const uint8_t *t, size_t tl, struct nfcs_nci_backend_cand *c)
{
	if ((tl < 1U) || ((t[0] != 11U) && (t[0] != 12U)) || (tl < 1U + (size_t)t[0])) {
		LOG_DBG("NFC-B parameters of %zu bytes", tl);
		return -EIO;
	}
	(void)memcpy(c->sensb_res, &t[1], t[0]);
	c->sensb_res_len = t[0];
	(void)memcpy(c->nfcid1, c->sensb_res, NFCB_NFCID0_LEN);
	c->nfcid1_len = NFCB_NFCID0_LEN;

	return 0;
}

/* The UID from NFC-V Poll Mode parameters: RES_FLAG, DSFID, UID (NCI 2.0 Table 74). */
static int parse_tech_v(const uint8_t *t, size_t tl, struct nfcs_nci_backend_cand *c)
{
	if (tl < NFCV_PARAMS_LEN) {
		LOG_DBG("NFC-V parameters of %zu bytes", tl);
		return -EIO;
	}
	(void)memcpy(c->nfcid1, &t[NFCV_UID_AT], NFCV_UID_LEN);
	c->nfcid1_len = NFCV_UID_LEN;

	return 0;
}

/*
 * The technology-specific parameters of @p mode into @p c, which has its RF
 * Protocol already. 0, or -EIO. Those of NFC-B and NFC-V are read for the
 * protocols that are reported with them, ISO-DEP or none (PROTOCOL_UNDETERMINED,
 * NCI 2.0 Table 133) and T5T (reportable()); any
 * other target of those technologies is not reported and its parameters are
 * not looked at.
 */
static int parse_tech(uint8_t mode, const uint8_t *t, size_t tl, struct nfcs_nci_backend_cand *c)
{
	/* A mode this backend does not poll leaves the technology out of range: no target. */
	c->tech = NFCS_TECH_COUNT;
	/* What a technology does not give is zero, not what the candidate held before. */
	(void)memset(c->sens_res, 0, sizeof(c->sens_res));
	c->sel_res = 0U;
	c->sensb_res_len = 0U;
	c->attrib_res_len = 0U;
	if (mode == MODE_A_POLL) {
		c->tech = NFCS_TECH_A;
		return parse_tech_a(t, tl, c);
	}
	if (mode == MODE_F_POLL) {
		c->tech = NFCS_TECH_F;
		return parse_tech_f(t, tl, c);
	}
	if (mode == MODE_B_POLL) {
		c->tech = NFCS_TECH_B;
		return ((c->protocol == PROTO_ISO_DEP) || (c->protocol == PROTO_UNDETERMINED))
			       ? parse_tech_b(t, tl, c)
			       : 0;
	}
	if (mode == MODE_V_POLL) {
		c->tech = NFCS_TECH_V;
		return (c->protocol == PROTO_T5T) ? parse_tech_v(t, tl, c) : 0;
	}

	return 0;
}

/* RF_DISCOVER_NTF (NCI 2.0 Table 66). Returns its Notification Type, or -EIO. */
static int parse_discover(const struct nfcs_nci_msg *m, struct nfcs_nci_backend_cand *c)
{
	const uint8_t *p = m->payload;
	size_t tl;

	if (m->len < (DISC_TECH + 1U)) {
		return -EIO;
	}
	tl = p[DISC_TECH_LEN];
	if (m->len < (DISC_TECH + tl + 1U)) {
		return -EIO;
	}
	c->disc_id = p[DISC_ID];
	c->protocol = p[DISC_PROTO];
	c->nfcid1_len = 0U;
	c->open = false;
	c->foreign = false;
	if (parse_tech(p[DISC_MODE], &p[DISC_TECH], tl, c) < 0) {
		return -EIO;
	}

	return p[DISC_TECH + tl];
}

/*
 * The RATS Response of the Activation Parameters (Table 95) at @p a, @p al
 * bytes, into @p out: from T0 on, cut to NFCS_ISO_DEP_ATS_MAX (stack.h).
 * -EIO when the parameters are shorter than they say.
 */
static int parse_rats(const uint8_t *a, size_t al, struct nfcs_iso_dep_params *out)
{
	size_t n;

	if (al < ACT_PARAM_RATS) {
		LOG_DBG("ISO-DEP activation parameters: none");
		return -EIO;
	}
	n = a[ACT_PARAM_RATS_LEN];
	if (al < (ACT_PARAM_RATS + n)) {
		LOG_DBG("ISO-DEP activation parameters: RATS Response of %zu in %zu", n, al);
		return -EIO;
	}
	out->ats_len = (uint8_t)MIN(n, (size_t)NFCS_ISO_DEP_ATS_MAX);
	(void)memcpy(out->ats, &a[ACT_PARAM_RATS], out->ats_len);

	return 0;
}

/*
 * The ATTRIB Response of the Activation Parameters (Table 96) at @p a, @p al
 * bytes, into @p c, cut to NFCS_NFCB_ATTRIB_RES_MAX (stack.h). -EIO when the
 * parameters are shorter than they say.
 */
static int parse_attrib(const uint8_t *a, size_t al, struct nfcs_nci_backend_cand *c)
{
	size_t n;

	if (al < ACT_PARAM_ATTRIB) {
		LOG_DBG("ISO-DEP activation parameters on NFC-B: none");
		return -EIO;
	}
	n = a[ACT_PARAM_ATTRIB_LEN];
	if (al < (ACT_PARAM_ATTRIB + n)) {
		LOG_DBG("ISO-DEP activation parameters: ATTRIB Response of %zu in %zu", n, al);
		return -EIO;
	}
	c->attrib_res_len = (uint8_t)MIN(n, (size_t)NFCS_NFCB_ATTRIB_RES_MAX);
	(void)memcpy(c->attrib_res, &a[ACT_PARAM_ATTRIB], c->attrib_res_len);

	return 0;
}

/* The RF Protocol @p c has is the one this backend reports with its technology. */
static bool proto_fits_tech(const struct nfcs_nci_backend_cand *c)
{
	switch (c->tech) {
	case NFCS_TECH_A:
		return true;
	case NFCS_TECH_B:
		return (c->protocol == PROTO_ISO_DEP) || (c->protocol == PROTO_UNDETERMINED);
	case NFCS_TECH_F:
		return c->protocol == PROTO_T3T;
	case NFCS_TECH_V:
		return c->protocol == PROTO_T5T;
	default:
		return false;
	}
}

/*
 * RF_INTF_ACTIVATED_NTF (NCI 2.0 Table 78): its interface, or -EIO. On the
 * ISO-DEP RF Interface in NFC-A Poll Mode, the RATS Response goes to @p ats;
 * in NFC-B Poll Mode, the ATTRIB Response to @p c.
 */
static int parse_activated(const struct nfcs_nci_msg *m, struct nfcs_nci_backend_cand *c,
			   uint8_t *max_payload, struct nfcs_iso_dep_params *ats)
{
	const uint8_t *p = m->payload;
	size_t tl;
	size_t al;

	if (m->len < (ACT_TECH + ACT_TAIL_LEN)) {
		LOG_DBG("RF_INTF_ACTIVATED_NTF of %zu bytes", m->len);
		return -EIO;
	}
	tl = p[ACT_TECH_LEN];
	if (m->len < (ACT_TECH + tl + ACT_TAIL_LEN)) {
		LOG_DBG("RF_INTF_ACTIVATED_NTF of %zu bytes, technology length %zu", m->len, tl);
		return -EIO;
	}
	c->disc_id = p[ACT_ID];
	c->protocol = p[ACT_PROTO];
	c->nfcid1_len = 0U;
	c->open = false;
	*max_payload = p[ACT_MAX_PAYLOAD];
	if (parse_tech(p[ACT_MODE], &p[ACT_TECH], tl, c) < 0) {
		return -EIO;
	}
	/* A technology and protocol this backend does not report: not a target of it. */
	c->foreign = !proto_fits_tech(c);
	(void)memset(ats, 0, sizeof(*ats));
	if ((c->protocol == PROTO_ISO_DEP) && (p[ACT_INTF] == NFCS_NCI_RF_INTF_ISO_DEP)) {
		/* Data Exchange Mode and two Bit Rates, then the Activation Parameters Length. */
		al = p[ACT_TECH + tl + ACT_TAIL_LEN - 1U];
		if (m->len < (ACT_TECH + tl + ACT_TAIL_LEN + al)) {
			LOG_DBG("RF_INTF_ACTIVATED_NTF of %zu bytes, activation parameters %zu",
				m->len, al);
			return -EIO;
		}
		if (c->tech == (uint8_t)NFCS_TECH_B) {
			if (parse_attrib(&p[ACT_TECH + tl + ACT_TAIL_LEN], al, c) < 0) {
				return -EIO;
			}
		} else if (parse_rats(&p[ACT_TECH + tl + ACT_TAIL_LEN], al, ats) < 0) {
			return -EIO;
		} else {
			/* ISO-DEP over NFC-A: the ATS parsed. */
		}
	}

	return p[ACT_INTF];
}

/* The mapped vendor RF interface of RF Protocol @p proto; NULL for none. */
static const struct nfcs_nci_vendor_intf *vendor_of(const struct nfcs_backend *be, uint8_t proto)
{
	const struct nfcs_nci_backend_data *d = be->data;
	const struct nfcs_nci_chip_desc *desc = desc_of(dev_of(be));
	uint8_t n = MIN(desc->vendor_intf_count, NFCS_NCI_VENDOR_INTF_MAX);

	if (desc->vendor_intfs == NULL) {
		return NULL;
	}
	for (uint8_t i = 0U; i < n; i++) {
		if (((d->vnd_mapped & BIT(i)) != 0U) && (desc->vendor_intfs[i].protocol == proto)) {
			return &desc->vendor_intfs[i];
		}
	}

	return NULL;
}

/*
 * Whether @p c is reported: T2T and ISO-DEP on NFC-A; ISO-DEP, or none (PROTOCOL_UNDETERMINED,
 * NCI 2.0 Table 133, on the Frame RF Interface), on NFC-B, T3T on
 * NFC-F and T5T on NFC-V, each when that technology is polled; and the
 * protocol of a vendor RF interface.
 */
static bool reportable(const struct nfcs_backend *be, const struct nfcs_nci_backend_cand *c)
{
	const struct nfcs_nci_backend_data *d = be->data;
	bool polled;

	if ((c->tech >= (uint8_t)NFCS_TECH_COUNT) || c->foreign) {
		/* A mode this backend does not poll: no target, whatever its protocol. */
		return false;
	}
	polled = (d->poll_techs & NFCS_TECH_BIT(c->tech)) != 0U;
	if (vendor_of(be, c->protocol) != NULL) {
		return true;
	}
	switch (c->tech) {
	case NFCS_TECH_A:
		return (c->protocol == PROTO_T2T) ||
		       ((c->protocol == PROTO_ISO_DEP) && d->isodep_intf);
	case NFCS_TECH_B:
		return polled && (((c->protocol == PROTO_ISO_DEP) && d->isodep_intf) ||
				  (c->protocol == PROTO_UNDETERMINED));
	case NFCS_TECH_F:
		return polled && (c->protocol == PROTO_T3T);
	case NFCS_TECH_V:
		return polled && (c->protocol == PROTO_T5T);
	default:
		return false;
	}
}

static uint8_t intf_for(const struct nfcs_backend *be, uint8_t proto)
{
	const struct nfcs_nci_vendor_intf *v = vendor_of(be, proto);

	if (v != NULL) {
		return v->intf;
	}

	return (proto == PROTO_ISO_DEP) ? NFCS_NCI_RF_INTF_ISO_DEP : NFCS_NCI_RF_INTF_FRAME;
}

/*
 * The protocol the stack reports for @p c: a T3T for an NFC-F target, a T5T
 * for an NFC-V one, the vendor protocol for a mapped vendor RF Protocol, else
 * ISO-DEP or T2T. NCI 2.0 Table 133.
 */
static enum nfcs_protocol proto_of(const struct nfcs_backend *be,
				   const struct nfcs_nci_backend_cand *c)
{
	if (c->tech == (uint8_t)NFCS_TECH_F) {
		return NFCS_PROTO_T3T;
	}
	if (c->tech == (uint8_t)NFCS_TECH_V) {
		return NFCS_PROTO_T5T;
	}
	if (vendor_of(be, c->protocol) != NULL) {
		return NFCS_PROTO_VENDOR;
	}

	if ((c->tech == (uint8_t)NFCS_TECH_B) && (c->protocol == PROTO_UNDETERMINED)) {
		/* No protocol above the technology: its frames go as they are. */
		return NFCS_PROTO_NONE;
	}

	return (c->protocol == PROTO_ISO_DEP) ? NFCS_PROTO_ISO_DEP : NFCS_PROTO_T2T;
}

/* ---- Events ---- */

/* The open candidates not remembered as DISCOVERED; 0 when there are none. */
static int report_open(const struct nfcs_backend *be, struct nfcs_backend_event *evt)
{
	struct nfcs_nci_backend_data *d = be->data;

	d->report_count = 0U;
	for (uint8_t i = 0U; i < d->cand_count; i++) {
		struct nfcs_nci_backend_cand *c = &d->cands[i];

		if (!c->open) {
			continue;
		}
		if (!reportable(be, c) || slept_hides(be, c)) {
			LOG_DBG("candidate %u (protocol 0x%02x) not reported", c->disc_id,
				c->protocol);
			nfcs_nci_tracef("backend: candidate %u (protocol 0x%02x) not reported",
					c->disc_id, c->protocol);
			c->open = false;
			continue;
		}
		d->report[d->report_count++] = i;
	}
	if (d->report_count == 0U) {
		return 0;
	}
	evt->type = NFCS_BE_EVT_DISCOVERED;
	evt->count = d->report_count;
	set_state(d, NFCS_NCI_BE_CANDIDATES);
	LOG_DBG("%u candidates reported", d->report_count);

	return 1;
}

/*
 * The activation @p act, with its Max Data Packet Payload Size and, on the
 * ISO-DEP RF Interface, its RATS Response, as the active target: returns 1 with
 * ACTIVATED in @p evt.
 */
static int hand_out(const struct nfcs_backend *be, const struct nfcs_nci_backend_cand *act,
		    uint8_t max_payload, const struct nfcs_iso_dep_params *ats,
		    struct nfcs_backend_event *evt)
{
	struct nfcs_nci_backend_data *d = be->data;
	const struct nfcs_nci_backend_cand c = *act;
	const struct nfcs_nci_vendor_intf *vnd = vendor_of(be, c.protocol);
	uint8_t overhead = (vnd != NULL) ? vnd->xchg_overhead : 0U;

	d->active = c;
	d->isodep = c.protocol == PROTO_ISO_DEP;
	d->isodep_broken = false;
	d->t2t_ss_started = false;
	d->vnd = vnd;
	d->vnd_owed = false;
	(void)memset(&d->target, 0, sizeof(d->target));
	d->target.tech = (enum nfcs_tech)c.tech;
	d->target.protocol = proto_of(be, &c);
	if (c.tech == (uint8_t)NFCS_TECH_F) {
		/* The data messages carry LEN, which an exchange does not (header, Scope). */
		d->target.max_xfer = (uint16_t)(MIN(max_payload, NFCF_LEN_MAX) - 1U);
	} else if (c.tech == (uint8_t)NFCS_TECH_V) {
		/* The Frame RF Interface carries the request as it is (nci_backend.h, Scope). */
		d->target.max_xfer = MIN((uint16_t)max_payload, (uint16_t)NFCV_MAX_XFER);
	} else if (vnd != NULL) {
		d->target.max_xfer = (uint16_t)max_payload - (uint16_t)overhead;
	} else {
		d->target.max_xfer = d->isodep ? NFCS_NCI_BACKEND_APDU_MAX : max_payload;
	}
	(void)memcpy(d->target.id, c.nfcid1, c.nfcid1_len);
	d->target.id_len = c.nfcid1_len;
	evt->type = NFCS_BE_EVT_ACTIVATED;
	evt->target = d->target;
	(void)memcpy(evt->nfca.sens_res, c.sens_res, sizeof(evt->nfca.sens_res));
	evt->nfca.sel_res = c.sel_res;
	if (c.tech != (uint8_t)NFCS_TECH_A) {
		evt->nfca = (struct nfcs_nfca_params){0};
	}
	evt->nfcb = (struct nfcs_nfcb_params){0};
	if (c.tech == (uint8_t)NFCS_TECH_B) {
		(void)memcpy(evt->nfcb.sensb_res, c.sensb_res, c.sensb_res_len);
		evt->nfcb.sensb_res_len = c.sensb_res_len;
		(void)memcpy(evt->nfcb.attrib_res, c.attrib_res, c.attrib_res_len);
		evt->nfcb.attrib_res_len = c.attrib_res_len;
	}
	evt->iso_dep = d->isodep ? *ats : (struct nfcs_iso_dep_params){0};
	evt->vendor = (vnd != NULL) ? (struct nfcs_vendor_params){.protocol = vnd->protocol,
								  .intf = vnd->intf}
				    : (struct nfcs_vendor_params){0};
	LOG_DBG("activated: protocol 0x%02x, NFCID1 of %u bytes, max_xfer %u", c.protocol,
		c.nfcid1_len, d->target.max_xfer);
	nfcs_nci_tracef("backend: activated and reported: protocol 0x%02x, NFCID1 of %u bytes",
			c.protocol, c.nfcid1_len);

	return 1;
}

/*
 * Manual selection, one target: the controller activated it by itself (no
 * RF_DISCOVER_NTF series). Keeps it as a list of one, with its one protocol, and
 * reports DISCOVERED; select(0) with that protocol hands it out.
 */
static int hold(struct nfcs_nci_backend_data *d, const struct nfcs_nci_backend_cand *c,
		uint8_t intf, uint8_t max_payload, const struct nfcs_iso_dep_params *ats,
		struct nfcs_backend_event *evt)
{
	d->cands[0] = *c;
	d->cands[0].open = true;
	d->cand_count = 1U;
	d->report[0] = 0U;
	d->report_count = 1U;
	d->held = (struct nfcs_nci_backend_held){
		.intf = intf, .max_payload = max_payload, .ats = *ats};
	set_state(d, NFCS_NCI_BE_CANDIDATES);
	d->held_valid = true;
	evt->type = NFCS_BE_EVT_DISCOVERED;
	evt->count = 1U;
	LOG_DBG("activation of protocol 0x%02x held as the one candidate", c->protocol);
	nfcs_nci_tracef("backend: activation held as one candidate: protocol 0x%02x", c->protocol);

	return 1;
}

/*
 * An RF_INTF_ACTIVATED_NTF. Returns 1 with ACTIVATED (DISCOVERED in manual
 * discovery, unless the target was selected), 0 when the target is not reported.
 */
static int on_activated(const struct nfcs_backend *be, const struct nfcs_nci_msg *m,
			struct nfcs_backend_event *evt, bool selected)
{
	struct nfcs_nci_backend_data *d = be->data;
	struct nfcs_nci_backend_cand c;
	struct nfcs_iso_dep_params ats;
	const struct nfcs_nci_vendor_intf *vnd;
	uint8_t max_payload = 0U;
	uint8_t overhead;
	int intf;
	int ret;

	intf = parse_activated(m, &c, &max_payload, &ats);
	if (intf < 0) {
		return intf;
	}
	set_state(d, NFCS_NCI_BE_ACTIVE);
	vnd = vendor_of(be, c.protocol);
	overhead = (vnd != NULL) ? vnd->xchg_overhead : 0U;
	if (!reportable(be, &c) || (intf != (int)intf_for(be, c.protocol)) ||
	    (max_payload <= overhead) || (!selected && slept_hides(be, &c))) {
		LOG_DBG("activation of protocol 0x%02x on interface 0x%02x not reported",
			c.protocol, intf);
		nfcs_nci_tracef(
			"backend: activation not reported: protocol 0x%02x, interface 0x%02x, "
			"max payload %u, selected %d, sleep list %u",
			c.protocol, intf, max_payload, selected, d->slept_count);
		ret = to_discovery(be);
		return (ret < 0) ? ret : 0;
	}
	if (d->manual && !selected) {
		return hold(d, &c, (uint8_t)intf, max_payload, &ats, evt);
	}

	return hand_out(be, &c, max_payload, &ats, evt);
}

/* One message in DISCOVERY or SELECTING. Returns 1 with an event, 0 to go on, or an error. */
static int on_msg(const struct nfcs_backend *be, const struct nfcs_nci_msg *m,
		  struct nfcs_backend_event *evt)
{
	struct nfcs_nci_backend_data *d = be->data;
	struct nfcs_nci_backend_cand c;
	int type;

	if (is_ntf(m, GID_RF, OID_RF_INTF_ACTIVATED)) {
		return on_activated(be, m, evt, d->state == (uint8_t)NFCS_NCI_BE_SELECTING);
	}
	if ((d->state == (uint8_t)NFCS_NCI_BE_DISCOVERY) && is_ntf(m, GID_RF, OID_RF_DISCOVER)) {
		type = parse_discover(m, &c);
		if (type < 0) {
			LOG_DBG("RF_DISCOVER_NTF of %zu bytes", m->len);
			return -EIO;
		}
		if (d->cand_count < NFCS_NCI_BACKEND_CANDIDATES_MAX) {
			c.open = true;
			d->cands[d->cand_count++] = c;
		} else {
			LOG_DBG("candidate %u dropped: list full", c.disc_id);
		}
		if (type == (int)NTF_TYPE_MORE) {
			return 0;
		}
		/* The last of the series: RFST_W4_HOST_SELECT. NCI 2.0 section 5.2.3. */
		if (report_open(be, evt) > 0) {
			return 1;
		}
		return restart(be, "no candidate of the series to report");
	}
	if ((d->state == (uint8_t)NFCS_NCI_BE_SELECTING) &&
	    is_ntf(m, GID_CORE, OID_CORE_GENERIC_ERROR) && (m->len >= 1U) &&
	    (m->payload[0] == ST_ACTIVATION_FAILED)) {
		/* Still RFST_W4_HOST_SELECT. NCI 2.0 section 5.2.4. */
		LOG_DBG("activation of the selected target failed");
		return restart(be, "activation of the selected target failed");
	}
	if ((d->state == (uint8_t)NFCS_NCI_BE_DISCOVERY) &&
	    is_ntf(m, GID_CORE, OID_CORE_GENERIC_ERROR) && (m->len >= 1U) &&
	    (m->payload[0] == ST_ACTIVATION_FAILED)) {
		/* Still RFST_DISCOVERY, nothing to report. NCI 2.0 section 5.2.2. */
		LOG_WRN("a target answered and its activation failed; discovery goes on");
	}
	LOG_DBG("dropped: MT %u GID %u OID 0x%02x, %zu bytes", m->mt, m->gid, m->oid, m->len);
	nfcs_nci_tracef("backend: dropped in state %u: MT %u GID %u OID 0x%02x, %zu bytes, first "
			"0x%02x",
			d->state, m->mt, m->gid, m->oid, m->len,
			(m->len > 0U) ? m->payload[0] : 0U);

	return 0;
}

/* ---- Listen (nci_backend.h, Listen) ---- */

/* RF_SET_LISTEN_MODE_ROUTING. NCI 2.0 Table 139. */
#define OID_RF_SET_ROUTING 0x01U

/* NFC_A_PASSIVE_LISTEN_MODE, NFC_B_PASSIVE_LISTEN_MODE. NCI 2.0 Table 131. */
#define MODE_A_LISTEN 0x80U
#define MODE_B_LISTEN 0x81U

/* Mode octet of a mapping: Listen Mode, b1. NCI 2.0 Table 49. */
#define MAP_MODE_LISTEN 0x02U

/* NFC_RF_TECHNOLOGY_A, _B. NCI 2.0 Table 130. */
#define TECH_A 0x00U
#define TECH_B 0x01U

/* Qualifier-Type of a technology- and a protocol-based entry. NCI 2.0 Tables 52, 53. */
#define ROUTE_TECH        0x00U
#define ROUTE_PROTO       0x01U
/* Value of either: Route, Power State, Technology or Protocol. NCI 2.0 Tables 54, 55. */
#define ROUTE_VALUE_LEN   3U
/* DH-NFCEE. NCI 2.0 Table 116. */
#define NFCEE_DH          0x00U
/* Power State: Switched On, b0. NCI 2.0 Table 59. */
#define POWER_SWITCHED_ON 0x01U
/* NFCC Features octet 1: b1 technology-based, b2 protocol-based routing. NCI 2.0 Table 10. */
#define FEAT_ROUTING      1U
#define FEAT_ROUTE_TECH   BIT(1)
#define FEAT_ROUTE_PROTO  BIT(2)

/* Configuration parameters. NCI 2.0 Table 138. */
#define CFG_LA_BIT_FRAME_SDD   0x30U
#define CFG_LA_PLATFORM_CONFIG 0x31U
#define CFG_LA_SEL_INFO        0x32U
#define CFG_LA_NFCID1          0x33U
#define CFG_LB_SENSB_INFO      0x38U
#define CFG_LB_NFCID0          0x39U
#define CFG_LB_APP_DATA        0x3AU
#define CFG_LB_SFGI            0x3BU
#define CFG_LB_FWI_ADC_FO      0x3CU
#define CFG_LB_BIT_RATE        0x3EU
#define CFG_LI_A_RATS_TB1      0x58U
#define CFG_LI_A_RATS_TC1      0x5CU
#define CFG_LI_A_HIST_BY       0x59U
#define CFG_LI_A_BIT_RATE      0x5BU

/* Bits the host sets. NCI 2.0 Tables 33 (SDD b4-b0, platform b3-b0), 34, 36, 37, 43. */
#define SDD_MASK        0x1FU
/*
 * And b7-b6 of LA_BIT_FRAME_SDD, the NFCID1 size of SENS_RES byte 1 (Digital 2.3 Table 10):
 * chosen. Table 33 gives the host b4-b0 only, but a controller does not form the size bits from
 * LA_NFCID1 (bench, 2026-11-27: a 7-byte NFCID1 under SENS_RES x4h), so the host writes them.
 * b5, RFU, stays the controller's.
 */
#define SDD_SIZE_MASK   0xC0U
#define SDD_SIZE_DOUBLE 0x40U
#define SDD_SIZE_TRIPLE 0x80U
#define SDD_HOST_MASK   (SDD_MASK | SDD_SIZE_MASK)
#define NFCID1_DOUBLE   7U
#define NFCID1_TRIPLE   10U
#define PLATFORM_MASK   0x0FU
/* LA_SEL_INFO: b6 NFC-DEP, b5 ISO-DEP (Table 34), as SEL_RES b7 and b6 (Digital 2.3 Table 20). */
#define SEL_INFO_MASK   0x60U
#define SENSB_ISO_DEP   0x01U
/* LI_A_RATS_TC1 b1, DID supported; set, as the stack's own ISO-DEP sends TC(1) (ce.h). */
#define TC1_DID         0x02U
/*
 * LB_FWI_ADC_FO (Table 37): FWI b7-b4, b3 of ADC at b2, DID at b0; b3 and b1 the controller's.
 * The same bits as in byte 3 of Protocol Info (Digital 2.3 Tables 30, 35, 36).
 */
#define FWI_ADC_FO_MASK 0xF5U

/* NFCID0 and Application Data: 4 octets each. NCI 2.0 Table 35; Digital 2.3 Table 28. */
#define LB_ID_LEN 4U

/* Protocol Info of SENSB_RES: its bytes and lengths. Digital 2.3 Tables 28, 30. */
#define PI_BIT_RATES     0U
#define PI_FWI_ADC_FO    2U
#define PI_SFGI          3U
#define PI_LEN           3U
#define PI_LEN_EXT       4U
/* SFGI, b8-b5 of byte 4. Digital 2.3 section 7.6.2. */
#define PI_SFGI_SHIFT    4U
/* Bit_Rate_Capability: a divisor offered either way, b7 or b3, b6 or b2, b5 or b1. Table 31. */
#define PI_RATE_D8       0x44U
#define PI_RATE_D4       0x22U
#define PI_RATE_D2       0x11U
/* Bit Rates. NCI 2.0 Table 132. */
#define NFC_BIT_RATE_106 0x00U
#define NFC_BIT_RATE_212 0x01U
#define NFC_BIT_RATE_424 0x02U
#define NFC_BIT_RATE_848 0x03U

/* Status and Number of Parameters of CORE_GET_CONFIG_RSP. NCI 2.0 Table 12. */
#define CFG_RSP_HDR      2U
/*
 * The listen parameters, at most: those of an NFC-A card, four of Listen A, six of Listen B and
 * four of Listen ISO-DEP (LI_A_RATS_TC1, LI_A_RATS_TB1, LI_A_HIST_BY, LI_A_BIT_RATE); an NFC-B
 * card has the six of Listen B only.
 */
#define LISTEN_PARAMS_LA 4U
#define LISTEN_PARAMS_LB 6U
#define LISTEN_PARAMS_LI 4U
#define LISTEN_PARAMS    (LISTEN_PARAMS_LA + LISTEN_PARAMS_LB + LISTEN_PARAMS_LI)
/* The longest value: the historical bytes (15, Digital 2.3 section 14.6.2), then an NFCID1 (10). */
#define LISTEN_VAL_MAX   MAX(NFCS_CE_HIST_MAX, NFCS_NCI_BACKEND_NFCID1_MAX)
/*
 * Their values together, at most, the worst case listen_params_of() can give: LA_BIT_FRAME_SDD,
 * LA_PLATFORM_CONFIG and LA_SEL_INFO 1 octet each and LA_NFCID1 10; LB_SENSB_INFO, LB_SFGI,
 * LB_FWI_ADC_FO and LB_BIT_RATE 1 each, LB_NFCID0 and LB_APPLICATION_DATA 4 each; LI_A_RATS_TC1,
 * LI_A_RATS_TB1 and LI_A_BIT_RATE 1 each and LI_A_HIST_BY 15 (NCI 2.0 Tables 33 to 37, 42, 43).
 */
#define LISTEN_VALS_LA   ((LISTEN_PARAMS_LA - 1U) + NFCS_NCI_BACKEND_NFCID1_MAX)
#define LISTEN_VALS_LB   ((LISTEN_PARAMS_LB - 2U) + 2U * LB_ID_LEN)
#define LISTEN_VALS_LI   ((LISTEN_PARAMS_LI - 1U) + NFCS_CE_HIST_MAX)
#define LISTEN_VALS      (LISTEN_VALS_LA + LISTEN_VALS_LB + LISTEN_VALS_LI)
BUILD_ASSERT(LISTEN_VAL_MAX >= LB_ID_LEN, "a Listen B identifier must fit a listen value");
/* Count, then each parameter's ID, Len and value (NCI 2.0 Table 11), in one control packet. */
BUILD_ASSERT((1U + LISTEN_PARAMS * 2U + LISTEN_VALS) <= NFCS_NCI_CTRL_PAYLOAD_MAX,
	     "the listen CORE_SET_CONFIG_CMD must fit one control packet");

/*
 * One listen parameter: what the host wants in the bits of @c mask; for an NFCID1 or the
 * historical bytes, all of it.
 */
struct listen_param {
	uint8_t id;
	uint8_t mask;
	uint8_t len;
	uint8_t val[LISTEN_VAL_MAX];
	/*
	 * As read; @c seen: the response carried it; @c cur_long: longer than @c cur holds. A
	 * value not seen or too long is not what the host wants.
	 */
	bool absent;
	bool seen;
	bool cur_long;
	uint8_t cur_len;
	uint8_t cur[LISTEN_VAL_MAX];
};

/* The profile's ATS bytes are ones ce.h takes (nfcs_ce_ats_of()). */
static bool ats_ok(const struct nfcs_ce_profile *prof)
{
	uint8_t ta1;
	const uint8_t *hist;
	size_t hist_len;

	return nfcs_ce_ats_of(prof, &ta1, &hist, &hist_len) == 0;
}

static bool listening(const struct nfcs_nci_backend_data *d)
{
	return (d->state == (uint8_t)NFCS_NCI_BE_LISTEN) ||
	       (d->state == (uint8_t)NFCS_NCI_BE_LISTEN_ACTIVE);
}

/* Parameter @p id with @p len octets from @p v, compared and written in the bits of @p mask. */
static void param_of(struct listen_param *p, uint8_t id, uint8_t mask, const uint8_t *v,
		     uint8_t len)
{
	*p = (struct listen_param){.id = id, .mask = mask, .len = len};
	if (len != 0U) {
		(void)memcpy(p->val, v, MIN(len, sizeof(p->val)));
	}
}

/*
 * LB_BIT_RATE from Bit_Rate_Capability (Digital 2.3 Table 31), and LI_A_BIT_RATE from TA(1)
 * (Table 61), whose divisor bits sit at the same places: the highest divisor offered, either way
 * (chosen); the controller builds byte 1, or TA(1), from that maximum and may lower it (NCI 2.0
 * Tables 35, 42). Table 132 coding.
 */
static uint8_t lb_bit_rate(uint8_t cap)
{
	if ((cap & PI_RATE_D8) != 0U) {
		return NFC_BIT_RATE_848;
	}
	if ((cap & PI_RATE_D4) != 0U) {
		return NFC_BIT_RATE_424;
	}
	return ((cap & PI_RATE_D2) != 0U) ? NFC_BIT_RATE_212 : NFC_BIT_RATE_106;
}

/* LA_BIT_FRAME_SDD of @p a: its SDD bits, and the size bits its NFCID1 length gives. */
static uint8_t la_sdd_of(const struct nfcs_listen_a *a)
{
	uint8_t size = 0x00U;

	if (a->nfcid1_len == NFCID1_TRIPLE) {
		size = SDD_SIZE_TRIPLE;
	} else if (a->nfcid1_len == NFCID1_DOUBLE) {
		size = SDD_SIZE_DOUBLE;
	} else {
		/* Single size, 00b. */
	}
	return (uint8_t)((a->sens_res[0] & SDD_MASK) | size);
}

/*
 * The parameters a listen start compares and writes for @p prof (nci_backend.h, Listen), into
 * @p p; returns how many. An NFC-A card: its Listen A identity, the Listen B parameters back to
 * their defaults (NCI 2.0 Table 35, or @p def, the chip's), LI_A_RATS_TC1 with DID, LI_A_RATS_TB1
 * where its ATS states one. An NFC-B
 * card: the Listen B parameters only, from its identity, and where its Protocol Info does not
 * state a field from the defaults. A parameter with no value to go back to (@p def NULL) is
 * left out.
 */
static uint8_t listen_params_of(const struct nfcs_ce_profile *prof,
				const struct nfcs_nci_listen_b_defaults *def,
				struct listen_param *p)
{
	static const uint8_t app_default[LB_ID_LEN] = {0x00U, 0x00U, 0x00U, 0x00U};
	const struct nfcs_listen_b *b =
		(prof->tech == (uint8_t)NFCS_TECH_B) ? prof->listen_b : NULL;
	const uint8_t pi_len = (b != NULL) ? b->protocol_info_len : 0U;
	const uint8_t iso_dep = SENSB_ISO_DEP;
	uint8_t v;
	uint8_t n = 0U;

	(void)memset(p, 0, LISTEN_PARAMS * sizeof(*p));
	if (b == NULL) {
		const struct nfcs_listen_a *a = prof->listen_a;

		v = la_sdd_of(a);
		param_of(&p[n++], CFG_LA_BIT_FRAME_SDD, SDD_HOST_MASK, &v, 1U);
		v = a->sens_res[1] & PLATFORM_MASK;
		param_of(&p[n++], CFG_LA_PLATFORM_CONFIG, PLATFORM_MASK, &v, 1U);
		v = a->sel_res & SEL_INFO_MASK;
		param_of(&p[n++], CFG_LA_SEL_INFO, SEL_INFO_MASK, &v, 1U);
		param_of(&p[n++], CFG_LA_NFCID1, 0U, a->nfcid1, a->nfcid1_len);
	}
	param_of(&p[n++], CFG_LB_SENSB_INFO, SENSB_ISO_DEP, &iso_dep, 1U);
	if (b != NULL) {
		param_of(&p[n++], CFG_LB_NFCID0, 0U, b->nfcid0, LB_ID_LEN);
	} else if (def != NULL) {
		param_of(&p[n++], CFG_LB_NFCID0, 0U, def->nfcid0, LB_ID_LEN);
	} else {
		/* No default to go back to: the controller keeps what it holds (nci.h). */
	}
	param_of(&p[n++], CFG_LB_APP_DATA, 0U, (b != NULL) ? b->application_data : app_default,
		 LB_ID_LEN);
	if (pi_len == PI_LEN_EXT) {
		v = (uint8_t)(b->protocol_info[PI_SFGI] >> PI_SFGI_SHIFT);
		param_of(&p[n++], CFG_LB_SFGI, 0U, &v, 1U);
	} else if (def != NULL) {
		param_of(&p[n++], CFG_LB_SFGI, 0U, &def->sfgi, 1U);
	} else {
		/* As LB_NFCID0. */
	}
	if (pi_len >= PI_LEN) {
		v = b->protocol_info[PI_FWI_ADC_FO] & FWI_ADC_FO_MASK;
		param_of(&p[n++], CFG_LB_FWI_ADC_FO, FWI_ADC_FO_MASK, &v, 1U);
	} else if (def != NULL) {
		v = def->fwi_adc_fo & FWI_ADC_FO_MASK;
		param_of(&p[n++], CFG_LB_FWI_ADC_FO, FWI_ADC_FO_MASK, &v, 1U);
	} else {
		/* As LB_NFCID0. */
	}
	v = (pi_len >= PI_LEN) ? lb_bit_rate(b->protocol_info[PI_BIT_RATES]) : NFC_BIT_RATE_106;
	param_of(&p[n++], CFG_LB_BIT_RATE, 0U, &v, 1U);
	if (b == NULL) {
		uint8_t ta1 = 0x00U;
		const uint8_t *hist = NULL;
		size_t hist_len = 0U;

		v = TC1_DID;
		param_of(&p[n++], CFG_LI_A_RATS_TC1, TC1_DID, &v, 1U);
		/*
		 * The TB(1) the profile's ATS states, as given (NCI 2.0 Table 42), with no FWI
		 * floor: the controller terminates ISO-DEP and keeps its own reply time (ce.h,
		 * Controller; chosen). None stated (0): not written, the controller keeps its own.
		 */
		if (prof->ats_given && (prof->ats != NULL) && (prof->ats->tb1 != 0U)) {
			param_of(&p[n++], CFG_LI_A_RATS_TB1, 0U, &prof->ats->tb1, 1U);
		}
		/*
		 * The profile's ATS (ce.h, Controller): its historical bytes, none for one without
		 * (the Type 4 tag included), and the highest bit rate its TA(1) offers, 106 kbit/s
		 * without one; the controller forms TA(1) itself and may lower the rate (NCI 2.0
		 * section 6.1.12, Table 42). Checked by listen_start().
		 */
		(void)nfcs_ce_ats_of(prof, &ta1, &hist, &hist_len);
		param_of(&p[n++], CFG_LI_A_HIST_BY, 0U, hist, (uint8_t)hist_len);
		v = lb_bit_rate(ta1);
		param_of(&p[n++], CFG_LI_A_BIT_RATE, 0U, &v, 1U);
	}
	return n;
}

/* The value read equals what the host wants, in the host's bits. */
static bool listen_param_ok(const struct listen_param *p)
{
	if (!p->seen || p->cur_long) {
		return false;
	}
	if (p->mask == 0U) {
		return (p->cur_len == p->len) && (memcmp(p->cur, p->val, p->len) == 0);
	}
	return (p->cur_len == 1U) && ((p->cur[0] & p->mask) == p->val[0]);
}

/*
 * CORE_GET_CONFIG_CMD of @p count parameters from @p p (NCI 2.0 Table 12); on
 * STATUS_OK their values. Returns the Status, or a negative code.
 */
static int listen_cfg_get(const struct nfcs_backend *be, struct listen_param *p, uint8_t count)
{
	struct nfcs_nci_backend_data *d = be->data;
	uint8_t cmd[1U + LISTEN_PARAMS];
	size_t rlen = 0U;
	size_t at = CFG_RSP_HDR;
	int ret;

	cmd[0] = count;
	for (uint8_t i = 0U; i < count; i++) {
		cmd[1U + i] = p[i].id;
	}
	ret = nfcs_nci_cmd(dev_of(be), GID_CORE, NFCS_NCI_OID_CORE_GET_CONFIG, cmd, 1U + count,
			   d->rsp, sizeof(d->rsp), &rlen);
	if (ret < 0) {
		LOG_DBG("listen: CORE_GET_CONFIG: %d", ret);
		return core_err(d, ret);
	}
	if (rlen < CFG_RSP_HDR) {
		LOG_DBG("listen: CORE_GET_CONFIG_RSP of %zu bytes", rlen);
		return -EIO;
	}
	if (d->rsp[0] != ST_OK) {
		return d->rsp[0];
	}
	for (uint8_t k = 0U; (k < d->rsp[1]) && ((at + 2U) <= rlen); k++) {
		uint8_t id = d->rsp[at];
		uint8_t n = d->rsp[at + 1U];

		if ((at + 2U + n) > rlen) {
			LOG_DBG("listen: CORE_GET_CONFIG_RSP cut short");
			return -EIO;
		}
		for (uint8_t i = 0U; i < count; i++) {
			if (p[i].id != id) {
				continue;
			}
			/* A value longer than any the host writes differs from it: written. */
			p[i].seen = true;
			p[i].cur_long = n > sizeof(p[i].cur);
			p[i].cur_len = p[i].cur_long ? 0U : n;
			(void)memcpy(p[i].cur, &d->rsp[at + 2U], p[i].cur_len);
		}
		at += 2U + (size_t)n;
	}

	return ST_OK;
}

/*
 * The parameters' values, in one CORE_GET_CONFIG_CMD. A controller that does
 * not have one of them answers STATUS_INVALID_PARAM and none of the others
 * (NCI 2.0 section 4.3.2): then they are read one by one, and one it does not
 * have is marked absent, to be left out.
 */
static int listen_cfg_read(const struct nfcs_backend *be, struct listen_param *p, uint8_t count)
{
	int st = listen_cfg_get(be, p, count);

	if (st == (int)ST_INVALID_PARAM) {
		LOG_DBG("listen: a parameter is not available: read one by one");
		for (uint8_t i = 0U; i < count; i++) {
			st = listen_cfg_get(be, &p[i], 1U);
			if (st == (int)ST_INVALID_PARAM) {
				LOG_DBG("listen: parameter 0x%02x not available: left out",
					p[i].id);
				nfcs_nci_tracef("backend: listen: parameter 0x%02x not available",
						p[i].id);
				p[i].absent = true;
				st = ST_OK;
			}
			if (st != (int)ST_OK) {
				break;
			}
		}
	}
	if (st < 0) {
		return st;
	}
	if (st != (int)ST_OK) {
		LOG_DBG("listen: CORE_GET_CONFIG_RSP Status 0x%02x", st);
		return status_fail(be->data, (uint8_t)st);
	}

	return 0;
}

/*
 * Read, compare, and one CORE_SET_CONFIG_CMD of what differs (NCI 2.0
 * section 4.3; nci_backend.h, Listen). Returns how many it wrote, or an error.
 */
static int listen_cfg(const struct nfcs_backend *be, const struct nfcs_ce_profile *prof)
{
	struct nfcs_nci_backend_data *d = be->data;
	struct listen_param p[LISTEN_PARAMS];
	/* Count, then each parameter's ID, Len and value. NCI 2.0 Table 11. */
	uint8_t cmd[1U + LISTEN_PARAMS * 2U + LISTEN_VALS];
	size_t n = 1U;
	size_t rlen = 0U;
	uint8_t count = 0U;
	uint8_t params;
	int ret;

	params = listen_params_of(prof, desc_of(dev_of(be))->listen_b_defaults, p);
	ret = listen_cfg_read(be, p, params);
	if (ret < 0) {
		return ret;
	}
	for (uint8_t i = 0U; i < params; i++) {
		if (p[i].absent || listen_param_ok(&p[i])) {
			continue;
		}
		if ((n + 2U + p[i].len) > sizeof(cmd)) {
			/* Not reached: the sizes above bound every value (nfcid1_len checked). */
			LOG_DBG("listen: CORE_SET_CONFIG_CMD too long");
			return -EIO;
		}
		cmd[n++] = p[i].id;
		cmd[n++] = p[i].len;
		if (p[i].mask == 0U) {
			(void)memcpy(&cmd[n], p[i].val, p[i].len);
		} else {
			/* The controller's own bits as it reported them. NCI 2.0 Tables 34, 36, 43.
			 */
			cmd[n] = (uint8_t)(((p[i].cur_len == 1U)
						    ? (uint8_t)(p[i].cur[0] & (uint8_t)~p[i].mask)
						    : 0U) |
					   p[i].val[0]);
		}
		n += p[i].len;
		count++;
		LOG_DBG("listen: parameter 0x%02x differs: written", p[i].id);
		nfcs_nci_tracef("backend: listen: parameter 0x%02x differs: written", p[i].id);
	}
	if (count == 0U) {
		nfcs_nci_tracef("backend: listen: configuration as wanted, nothing written");
		return 0;
	}
	cmd[0] = count;
	ret = nfcs_nci_cmd(dev_of(be), GID_CORE, NFCS_NCI_OID_CORE_SET_CONFIG, cmd, n, d->rsp,
			   sizeof(d->rsp), &rlen);
	if (ret < 0) {
		LOG_DBG("listen: CORE_SET_CONFIG: %d", ret);
		return core_err(d, ret);
	}
	if (rlen < 1U) {
		LOG_DBG("listen: CORE_SET_CONFIG_RSP without a Status");
		fault_note(d, -EIO, 0U);
		return -EIO;
	}
	if (d->rsp[0] != ST_OK) {
		LOG_DBG("listen: CORE_SET_CONFIG_RSP Status 0x%02x", d->rsp[0]);
		return status_fail(d, d->rsp[0]);
	}

	return count;
}

/*
 * RF_SET_LISTEN_MODE_ROUTING_CMD, as the controller announces routing, for a card on NFC-A alone
 * or, @p b_only, on NFC-B alone. NCI 2.0 section 6.3.2.
 */
static int listen_route(const struct nfcs_backend *be, const struct nfcs_nci_info *info,
			bool b_only)
{
	uint8_t cmd[2U + 2U + ROUTE_VALUE_LEN];
	uint8_t feat = info->features[FEAT_ROUTING];
	size_t n = 2U;

	if ((feat & FEAT_ROUTE_PROTO) != 0U) {
		/* ISO-DEP to the DH, on the technologies listened on. NCI 2.0 Table 55. */
		const uint8_t e[] = {ROUTE_PROTO, ROUTE_VALUE_LEN, NFCEE_DH, POWER_SWITCHED_ON,
				     PROTO_ISO_DEP};

		(void)memcpy(&cmd[n], e, sizeof(e));
		n += sizeof(e);
	} else if ((feat & FEAT_ROUTE_TECH) != 0U) {
		/* The card's technology alone to the DH. NCI 2.0 Table 54. */
		const uint8_t e[] = {ROUTE_TECH, ROUTE_VALUE_LEN, NFCEE_DH, POWER_SWITCHED_ON,
				     b_only ? TECH_B : TECH_A};

		(void)memcpy(&cmd[n], e, sizeof(e));
		n += sizeof(e);
	} else {
		LOG_DBG("listen: the controller announces no routing; none sent");
		return 0;
	}
	if ((n - 2U) >= info->max_routing_table) {
		/* Smaller than Max Routing Table Size. NCI 2.0 section 6.3.2. */
		LOG_DBG("listen: routing of %zu octets, table of %u", n - 2U,
			info->max_routing_table);
		return -ENOTSUP;
	}
	/* More 0x00: the last; one entry. NCI 2.0 Tables 50, 51. */
	cmd[0] = 0x00U;
	cmd[1] = 1U;

	return rf_cmd(be, OID_RF_SET_ROUTING, cmd, n);
}

/*
 * RF_DISCOVER_CMD, NFC-A passive listen alone or, @p b_only, NFC-B alone, in every period: a card
 * on one technology answers no poll of the other. NCI 2.0 Table 66.
 */
static int listen_discover(const struct nfcs_backend *be, bool b_only)
{
	static const uint8_t a[] = {1U, MODE_A_LISTEN, DISCOVER_EVERY_PERIOD};
	static const uint8_t b[] = {1U, MODE_B_LISTEN, DISCOVER_EVERY_PERIOD};
	struct nfcs_nci_backend_data *d = be->data;
	int ret = b_only ? rf_cmd(be, OID_RF_DISCOVER, b, sizeof(b))
			 : rf_cmd(be, OID_RF_DISCOVER, a, sizeof(a));

	if (ret < 0) {
		return ret;
	}
	d->rf_idle = false;
	set_state(d, NFCS_NCI_BE_LISTEN);

	return 0;
}

static int listen_start(const struct nfcs_backend *be, const struct nfcs_discovery_cfg *cfg)
{
	static const uint8_t map[] = {1U, PROTO_ISO_DEP, MAP_MODE_LISTEN, NFCS_NCI_RF_INTF_ISO_DEP};
	struct nfcs_nci_backend_data *d = be->data;
	const struct device *dev = dev_of(be);
	const struct nfcs_ce_profile *prof = cfg->listen;
	const struct nfcs_listen_a *a = prof->listen_a;
	const bool b_only = prof->tech == (uint8_t)NFCS_TECH_B;
	bool isodep = false;
	int ret;

	if (cfg->poll_techs != 0U) {
		LOG_DBG("listen: poll and listen at once not supported");
		return -ENOTSUP;
	}
	if (b_only ? ((prof->listen_b == NULL) ||
		      ((prof->listen_b->protocol_info_len != 0U) &&
		       (prof->listen_b->protocol_info_len != PI_LEN) &&
		       (prof->listen_b->protocol_info_len != PI_LEN_EXT)))
		   : ((prof->tech != (uint8_t)NFCS_TECH_A) || (a == NULL) ||
		      (a->nfcid1_len > NFCS_NCI_BACKEND_NFCID1_MAX) || !ats_ok(prof))) {
		return -EINVAL;
	}
	if (d->state != (uint8_t)NFCS_NCI_BE_IDLE) {
		return -EBUSY;
	}
	if (!device_is_ready(dev)) {
		LOG_DBG("listen: %s not ready", dev->name);
		return -ENODEV;
	}
	ret = session_take(d, dev, "listen");
	if (ret < 0) {
		return ret;
	}

	/* Reset Type 0x00, Keep Configuration: what is written once stays. NCI 2.0 Table 5. */
	ret = controller_up(d, dev, "listen");
	for (uint8_t i = 0U; (ret == 0) && (i < d->info.rf_interface_count); i++) {
		isodep = isodep || (d->info.rf_interfaces[i] == NFCS_NCI_RF_INTF_ISO_DEP);
	}
	if ((ret == 0) && !isodep) {
		LOG_DBG("listen: no ISO-DEP RF Interface");
		ret = -ENOTSUP;
		goto fail;
	}
	if (ret == 0) {
		/* The first state of the session, before any command of it. */
		session_report(d, NFCS_NCI_BE_LISTEN);
		ret = listen_cfg(be, prof);
	}
	if ((ret > 0) && desc_of(dev)->config_nonvolatile) {
		/* Stored values take effect at the next reset (nfcs_nci_chip_desc). */
		ret = nfcs_nci_init(dev, true, &d->info);
		if (ret == 0) {
			/* The reset put the chip back as it boots: the state is reported again. */
			d->reported = 0U;
			session_report(d, NFCS_NCI_BE_LISTEN);
		}
	}
	if (ret < 0) {
		LOG_DBG("listen: initialisation or configuration: %d", ret);
		ret = (ret == -ENOTSUP) ? ret : core_err(d, ret);
		goto fail;
	}
	ret = rf_cmd(be, OID_RF_DISCOVER_MAP, map, sizeof(map));
	if (ret == 0) {
		ret = listen_route(be, &d->info, b_only);
	}
	if (ret == 0) {
		d->listen_b = b_only;
		ret = listen_discover(be, b_only);
	}
	if (ret < 0) {
		goto fail;
	}
	LOG_DBG("listening on %s, ISO-DEP RF Interface", b_only ? "NFC-B" : "NFC-A");
	nfcs_nci_tracef("backend: listen: ISO-DEP to ISO-DEP in Listen Mode; %s passive listen, "
			"every period",
			b_only ? "NFC-B" : "NFC-A");

	return 0;

fail:
	(void)session_give(d, dev, "start failed");
	set_state(d, NFCS_NCI_BE_IDLE);

	return ret;
}

/* One message in LISTEN or LISTEN_ACTIVE. Returns 1 with an event, 0 to go on, or an error. */
static int listen_on_msg(const struct nfcs_backend *be, const struct nfcs_nci_msg *m,
			 struct nfcs_backend_event *evt)
{
	struct nfcs_nci_backend_data *d = be->data;
	const uint8_t *p = m->payload;

	if (is_ntf(m, GID_RF, OID_RF_INTF_ACTIVATED)) {
		if ((m->len > ACT_MODE) && (p[ACT_INTF] == NFCS_NCI_RF_INTF_ISO_DEP) &&
		    (p[ACT_PROTO] == PROTO_ISO_DEP) &&
		    ((p[ACT_MODE] == MODE_A_LISTEN) || (p[ACT_MODE] == MODE_B_LISTEN))) {
			set_state(d, NFCS_NCI_BE_LISTEN_ACTIVE);
			evt->type = NFCS_BE_EVT_LISTEN_ACTIVATED;
			LOG_DBG("listen: activated on NFC-%c",
				(p[ACT_MODE] == MODE_A_LISTEN) ? 'A' : 'B');
			nfcs_nci_tracef("backend: listen: activated, mode 0x%02x", p[ACT_MODE]);
			return 1;
		}
		/*
		 * Not this backend's (the mapping names the ISO-DEP RF Interface only): not
		 * reported, its data dropped; the controller ends it when the reader leaves
		 * (NCI 2.0 section 5.2.6).
		 */
		LOG_DBG("listen: activation of %zu bytes not served", m->len);
		nfcs_nci_tracef("backend: listen: activation not served");
		return 0;
	}
	if ((m->mt == NFCS_NCI_MT_DATA) && (d->state == (uint8_t)NFCS_NCI_BE_LISTEN_ACTIVE)) {
		evt->type = NFCS_BE_EVT_LISTEN_DATA;
		evt->rx_len = m->len;
		evt->rx_overflow = (evt->rx == NULL) || (m->len > evt->rx_cap);
		if (!evt->rx_overflow) {
			(void)memcpy(evt->rx, m->payload, m->len);
		}
		LOG_HEXDUMP_DBG(m->payload, MIN(m->len, evt->rx_cap), "listen: command");
		return 1;
	}
	if (is_ntf(m, GID_RF, OID_RF_DEACTIVATE)) {
		bool was_active = d->state == (uint8_t)NFCS_NCI_BE_LISTEN_ACTIVE;
		uint8_t type = (m->len >= 1U) ? p[0] : DEACT_DISCOVERY;
		uint8_t reason = (m->len >= DEACT_NTF_LEN) ? p[1] : 0xFFU;

		LOG_DBG("listen: deactivated, type %u", type);
		nfcs_nci_tracef("backend: listen: deactivated, type %u reason %u", type, reason);
		set_state(d, NFCS_NCI_BE_LISTEN);
		/*
		 * In Listen Mode the controller goes on its own only to RFST_LISTEN_SLEEP or
		 * RFST_DISCOVERY, where it listens on (NCI 2.0 sections 5.2.6, 5.2.7); to RFST_IDLE
		 * only at the host's RF_DEACTIVATE_CMD. One that went there of its own all the same
		 * listens again only after RF_DISCOVER_CMD (section 5.2.1): sent here. One with the
		 * host's reason answers a command of before, not of this run: the controller is
		 * still discovering, and nothing is sent.
		 */
		if ((type == DEACT_IDLE) && (reason != REASON_DH) && (reason != REASON_DH_FAILED)) {
			int ret;

			LOG_DBG("listen: the controller went to RFST_IDLE: discovery again");
			d->rf_idle = true;
			ret = listen_discover(be, d->listen_b);
			if (ret < 0) {
				return ret;
			}
		}
		if (was_active) {
			evt->type = NFCS_BE_EVT_DEACTIVATED;
			return 1;
		}
		return 0;
	}
	LOG_DBG("listen: dropped: MT %u GID %u OID 0x%02x, %zu bytes", m->mt, m->gid, m->oid,
		m->len);
	nfcs_nci_tracef("backend: listen: dropped: MT %u GID %u OID 0x%02x", m->mt, m->gid, m->oid);

	return 0;
}

static int listen_wait(const struct nfcs_backend *be, struct nfcs_backend_event *evt,
		       k_timeout_t timeout)
{
	struct nfcs_nci_backend_data *d = be->data;
	k_timepoint_t end = sys_timepoint_calc(timeout);
	struct nfcs_nci_msg m;
	bool again = false;
	int ret;

	evt->rx_overflow = false;
	for (;;) {
		ret = next_msg_until(be, &m, end, &again);
		if ((ret == -EMSGSIZE) && (m.mt == NFCS_NCI_MT_DATA) &&
		    (d->state == (uint8_t)NFCS_NCI_BE_LISTEN_ACTIVE)) {
			LOG_DBG("listen: command of %zu bytes or more dropped: too long", m.len);
			evt->type = NFCS_BE_EVT_LISTEN_DATA;
			evt->rx_len = m.len;
			evt->rx_overflow = true;
			return 0;
		}
		if (ret == -EMSGSIZE) {
			continue;
		}
		if (ret < 0) {
			return ret;
		}
		ret = listen_on_msg(be, &m, evt);
		if (ret != 0) {
			return (ret > 0) ? 0 : ret;
		}
	}
}

static int listen_send(const struct nfcs_backend *be, const uint8_t *tx, size_t tx_len)
{
	struct nfcs_nci_backend_data *d = be->data;
	int ret;

	if (d->state != (uint8_t)NFCS_NCI_BE_LISTEN_ACTIVE) {
		return -ENOTCONN;
	}
	LOG_HEXDUMP_DBG(tx, tx_len, "listen: response");
	ret = nfcs_nci_data_send(dev_of(be), tx, tx_len);
	if (ret == -ENOTCONN) {
		/* Closed by an RF_DEACTIVATE_NTF the core read: the reader left. */
		LOG_DBG("listen: the reader left before the response");
		set_state(d, NFCS_NCI_BE_LISTEN);
		return -ENOTCONN;
	}

	return (ret < 0) ? core_err(d, ret) : 0;
}

/* ---- Ops ---- */

static int nci_get_caps(const struct nfcs_backend *be, struct nfcs_backend_caps *caps)
{
	const struct nfcs_nci_chip_desc *desc = desc_of(dev_of(be));

	/*
	 * What NCI 2.0 gives a controller to poll: NFC-A, -B, -F and -V (Table 131). CORE_INIT_RSP
	 * lists no technology, so a controller that refuses one answers its RF_DISCOVER_CMD.
	 */
	caps->poll_techs = NFCS_TECH_MASK;
	caps->listen_techs = NFCS_TECH_BIT(NFCS_TECH_A) | NFCS_TECH_BIT(NFCS_TECH_B);
	caps->max_xfer = NFCS_NCI_BACKEND_APDU_MAX;
	caps->max_targets = CLAMP(desc->poll_devices_max, 1U, NFCS_NCI_BACKEND_CANDIDATES_MAX);

	return 0;
}

/* Both values in the proprietary ranges of NCI 2.0 Tables 133, 134; ops complete. */
static bool vendor_valid(const struct nfcs_nci_vendor_intf *v)
{
	return (v->protocol >= NFCS_NCI_RF_PROTO_PROP_FIRST) &&
	       (v->protocol <= NFCS_NCI_RF_PROTO_PROP_LAST) &&
	       (v->intf >= NFCS_NCI_RF_INTF_PROP_FIRST) &&
	       (v->intf <= NFCS_NCI_RF_INTF_PROP_LAST) && (v->ops != NULL) &&
	       (v->ops->xchg_wrap != NULL) && (v->ops->xchg_unwrap != NULL) &&
	       (v->ops->op_wrap != NULL) && (v->ops->op_unwrap != NULL);
}

/* The controller lists RF Interface @p intf in CORE_INIT_RSP. */
static bool intf_listed(const struct nfcs_nci_info *info, uint8_t intf)
{
	for (uint8_t i = 0U; i < info->rf_interface_count; i++) {
		if (info->rf_interfaces[i] == intf) {
			return true;
		}
	}

	return false;
}

static int nci_discovery_start(const struct nfcs_backend *be, const struct nfcs_discovery_cfg *cfg)
{
	struct nfcs_nci_backend_data *d = be->data;
	const struct device *dev = dev_of(be);
	const struct nfcs_nci_chip_desc *desc = desc_of(dev);
	/* T2T, T3T, T5T and ISO-DEP, and the vendor interfaces: 3 octets each. */
	uint8_t map[1U + (4U + NFCS_NCI_VENDOR_INTF_MAX) * 3U];
	size_t n = 1U;
	int ret;

	if (cfg == NULL) {
		return -EINVAL;
	}
	/*
	 * A new session: a reset owed by a start that failed, or by a stop that
	 * failed, is no longer owed, since no stop() followed to make it and this
	 * start resets the controller instead: the RF state is not known, so
	 * controller_up() runs the full initialisation.
	 */
	if (d->reset_owed) {
		d->idle_ok = false;
	}
	d->reset_owed = false;
	if (cfg->listen != NULL) {
		return listen_start(be, cfg);
	}
	if ((cfg->poll_techs == 0U) || ((cfg->poll_techs & ~NFCS_TECH_MASK) != 0U)) {
		LOG_DBG("start: poll techs 0x%x not supported", cfg->poll_techs);
		return -ENOTSUP;
	}
	if (d->state != (uint8_t)NFCS_NCI_BE_IDLE) {
		return -EBUSY;
	}
	if (!device_is_ready(dev)) {
		LOG_DBG("start: %s not ready", dev->name);
		return -ENODEV;
	}
	d->manual = (cfg->flags & NFCS_DISCOVERY_SELECT_MANUAL) != 0U;
	ret = session_take(d, dev, "start");
	if (ret < 0) {
		return ret;
	}

	/*
	 * A start that finds the controller powered down, or in an RF state it
	 * does not know, resets it, with Keep Configuration (NCI 2.0 Table 5):
	 * what a listen start wrote stays, so that a controller that stores its
	 * configuration is not written again at every switch between reader and
	 * card mode. One that stayed powered and was left in RFST_IDLE by the
	 * last stop is not reset (controller_up()). The mapping is sent below;
	 * nothing else of a listen start's configuration is used in Poll Mode.
	 */
	ret = controller_up(d, dev, "start");
	if (ret < 0) {
		LOG_DBG("start: initialisation: %d", ret);
		ret = core_err(d, ret);
		goto fail;
	}
	/* The first state of the session, before any command of it (see session_report()). */
	session_report(d, NFCS_NCI_BE_DISCOVERY);
	d->isodep_intf = false;
	for (uint8_t i = 0U; i < d->info.rf_interface_count; i++) {
		if (d->info.rf_interfaces[i] == NFCS_NCI_RF_INTF_ISO_DEP) {
			d->isodep_intf = true;
		}
	}
	/* Mapping configurations: RF Protocol, Mode, RF Interface. NCI 2.0 Table 48. */
	d->poll_techs = (uint8_t)cfg->poll_techs;
	map[n++] = PROTO_T2T;
	map[n++] = MAP_MODE_POLL;
	map[n++] = NFCS_NCI_RF_INTF_FRAME;
	if ((d->poll_techs & NFCS_TECH_BIT(NFCS_TECH_F)) != 0U) {
		map[n++] = PROTO_T3T;
		map[n++] = MAP_MODE_POLL;
		map[n++] = NFCS_NCI_RF_INTF_FRAME;
	}
	if ((d->poll_techs & NFCS_TECH_BIT(NFCS_TECH_V)) != 0U) {
		map[n++] = PROTO_T5T;
		map[n++] = MAP_MODE_POLL;
		map[n++] = NFCS_NCI_RF_INTF_FRAME;
	}
	if (d->isodep_intf) {
		map[n++] = PROTO_ISO_DEP;
		map[n++] = MAP_MODE_POLL;
		map[n++] = NFCS_NCI_RF_INTF_ISO_DEP;
	}
	d->vnd_mapped = 0U;
	for (uint8_t i = 0U; (desc->vendor_intfs != NULL) &&
			     (i < MIN(desc->vendor_intf_count, NFCS_NCI_VENDOR_INTF_MAX));
	     i++) {
		const struct nfcs_nci_vendor_intf *v = &desc->vendor_intfs[i];

		if (!vendor_valid(v) || !intf_listed(&d->info, v->intf)) {
			LOG_DBG("start: vendor protocol 0x%02x, interface 0x%02x not mapped",
				v->protocol, v->intf);
			continue;
		}
		map[n++] = v->protocol;
		map[n++] = MAP_MODE_POLL;
		map[n++] = v->intf;
		d->vnd_mapped |= (uint8_t)BIT(i);
	}
	map[0] = (uint8_t)((n - 1U) / 3U);
	ret = rf_cmd(be, OID_RF_DISCOVER_MAP, map, n);
	if (ret == 0) {
		ret = discover(be);
	}
	if (ret < 0) {
		goto fail;
	}
	LOG_DBG("discovery started, ISO-DEP RF Interface %s", d->isodep_intf ? "mapped" : "absent");
	nfcs_nci_tracef(
		"backend: discovery: map T2T to Frame%s%s%s; polls 0x%02x (NFC-A, -B, -F, "
		"-V as bits 0 to 3), every period; period %u ms (chip default, not written)",
		((d->poll_techs & NFCS_TECH_BIT(NFCS_TECH_F)) != 0U) ? ", T3T to Frame" : "",
		((d->poll_techs & NFCS_TECH_BIT(NFCS_TECH_V)) != 0U) ? ", T5T to Frame" : "",
		d->isodep_intf ? ", ISO-DEP to ISO-DEP" : "", d->poll_techs,
		desc_of(dev)->discovery_period_ms);
	trace_slept(d, "discovery start");

	return 0;

fail:
	(void)session_give(d, dev, "start failed");
	set_state(d, NFCS_NCI_BE_IDLE);

	return ret;
}

static int nci_wait_event(const struct nfcs_backend *be, struct nfcs_backend_event *evt,
			  k_timeout_t timeout)
{
	struct nfcs_nci_backend_data *d = be->data;
	k_timepoint_t end = sys_timepoint_calc(timeout);
	struct nfcs_nci_msg m;
	bool again = false;
	int ret;

	if (listening(d)) {
		return listen_wait(be, evt, timeout);
	}
	if ((d->state == (uint8_t)NFCS_NCI_BE_IDLE) || (d->state == (uint8_t)NFCS_NCI_BE_ACTIVE)) {
		return -EBUSY;
	}
	if (d->state == (uint8_t)NFCS_NCI_BE_SLEPT) {
		if (report_open(be, evt) > 0) {
			return 0;
		}
		ret = restart(be, "after Sleep Mode, no candidate to report");
		if (ret < 0) {
			return ret;
		}
	}
	if ((d->state == (uint8_t)NFCS_NCI_BE_SELECTING) && d->held_valid) {
		/* The controller activated it already: select() sent nothing. */
		d->held_valid = false;
		set_state(d, NFCS_NCI_BE_ACTIVE);
		(void)hand_out(be, &d->cands[0], d->held.max_payload, &d->held.ats, evt);
		return 0;
	}
	if (d->state == (uint8_t)NFCS_NCI_BE_CANDIDATES) {
		/* select() was not called: the candidates are no longer valid (backend.h). */
		if (d->held_valid) {
			/* RFST_POLL_ACTIVE: back to RFST_DISCOVERY. NCI 2.0 section 5.2.5. */
			ret = to_discovery(be);
		} else {
			ret = restart(be, "candidates not selected");
		}
		if (ret < 0) {
			return ret;
		}
	}

	for (;;) {
		bool discovering = d->state == (uint8_t)NFCS_NCI_BE_DISCOVERY;
		int64_t t0 = k_uptime_get();

		ret = next_msg_until(be, &m, end, &again);
		if (discovering) {
			slept_absent(d, (uint32_t)MIN(k_uptime_get() - t0, (int64_t)UINT32_MAX));
		}
		if (ret == -EMSGSIZE) {
			continue;
		}
		if (ret < 0) {
			return ret;
		}
		ret = on_msg(be, &m, evt);
		if (ret < 0) {
			return ret;
		}
		if (ret > 0) {
			return 0;
		}
	}
}

static int nci_candidates(const struct nfcs_backend *be, struct nfcs_candidate *out, uint8_t cap,
			  uint8_t *count)
{
	const struct nfcs_nci_backend_data *d = be->data;

	if (d->state != (uint8_t)NFCS_NCI_BE_CANDIDATES) {
		LOG_DBG("candidates: state %d is not CANDIDATES", d->state);
		return -EBUSY;
	}
	for (uint8_t i = 0U; i < MIN(cap, d->report_count); i++) {
		const struct nfcs_nci_backend_cand *c = &d->cands[d->report[i]];

		out[i] = (struct nfcs_candidate){
			.tech = (enum nfcs_tech)c->tech,
			.id_len = c->nfcid1_len,
			.protocols = (uint8_t)BIT(proto_of(be, c)),
		};
		(void)memcpy(out[i].id, c->nfcid1, c->nfcid1_len);
		if (c->tech == (uint8_t)NFCS_TECH_A) {
			(void)memcpy(out[i].nfca.sens_res, c->sens_res,
				     sizeof(out[i].nfca.sens_res));
			out[i].nfca.sel_res = c->sel_res;
		} else if (c->tech == (uint8_t)NFCS_TECH_B) {
			(void)memcpy(out[i].nfcb.sensb_res, c->sensb_res, c->sensb_res_len);
			out[i].nfcb.sensb_res_len = c->sensb_res_len;
		} else {
			/* NFC-F and NFC-V: the identifier only. */
		}
	}
	*count = d->report_count;

	return 0;
}

static int nci_select(const struct nfcs_backend *be, uint8_t index, enum nfcs_protocol protocol)
{
	struct nfcs_nci_backend_data *d = be->data;
	struct nfcs_nci_backend_cand *c;
	uint8_t cmd[3];
	int ret;

	if (d->state != (uint8_t)NFCS_NCI_BE_CANDIDATES) {
		LOG_DBG("select: state %d is not CANDIDATES", d->state);
		return -EBUSY;
	}
	if (index >= d->report_count) {
		LOG_DBG("select: index %u of %u candidates", index, d->report_count);
		return -EINVAL;
	}
	c = &d->cands[d->report[index]];
	if (proto_of(be, c) != protocol) {
		LOG_DBG("select: candidate %u is protocol %d, not %d", index, proto_of(be, c),
			protocol);
		return -EINVAL;
	}
	if (!d->held_valid) {
		/* RF Discovery ID, RF Protocol, RF Interface. NCI 2.0 Table 77. */
		cmd[0] = c->disc_id;
		cmd[1] = c->protocol;
		cmd[2] = intf_for(be, c->protocol);
		ret = rf_cmd(be, OID_RF_DISCOVER_SELECT, cmd, sizeof(cmd));
		if (ret < 0) {
			return ret;
		}
	}
	c->open = false;
	set_state(d, NFCS_NCI_BE_SELECTING);

	return 0;
}

/* The answer of the Frame RF Interface in @p m. NCI 2.0 section 8.2.1.2. */
static int frame_answer(struct nfcs_nci_backend_data *d, const struct nfcs_nci_msg *m,
			struct nfcs_xfer *xfer)
{
	uint8_t st;
	size_t n;

	if (m->len < 1U) {
		LOG_DBG("Frame answer without its Status");
		return -EIO;
	}
	st = m->payload[m->len - 1U];
	n = m->len - 1U;
	LOG_HEXDUMP_DBG(m->payload, m->len, "frame answer, Status last");
	if (st == ST_FRAME_CORRUPTED) {
		return -EBADMSG;
	}
	if ((st >= ST_OK_1_BIT) && (st <= ST_OK_7_BIT)) {
		uint8_t bits = (uint8_t)(st - ST_OK_1_BIT + 1U);
		uint8_t v;

		if (n != 1U) {
			LOG_DBG("short frame in %zu octets", n);
			return -EIO;
		}
		v = m->payload[0] & (uint8_t)BIT_MASK(bits);
		if ((d->target.protocol == NFCS_PROTO_T2T) && (bits == T2T_ACK_BITS) &&
		    (v != T2T_ACK)) {
			/* A 4-bit answer other than ACK: a NACK (subsys/nfc_stack/tag/t2t.h). */
			LOG_DBG("4-bit answer %x: NACK", v);
			return -EPROTO;
		}
		xfer->rx[0] = v;
		xfer->rx_len = 1U;
		xfer->rx_last_bits = bits;
		return 0;
	}
	if (st != ST_OK) {
		LOG_DBG("Frame answer with Status 0x%02x", st);
		return status_fail(d, st);
	}
	if (n > xfer->rx_cap) {
		LOG_DBG("answer of %zu bytes, room for %zu", n, xfer->rx_cap);
		return -EMSGSIZE;
	}
	(void)memcpy(xfer->rx, m->payload, n);
	xfer->rx_len = n;
	xfer->rx_last_bits = 0U;

	return 0;
}

/* CORE_INTERFACE_ERROR_NTF on the Static RF Connection. NCI 2.0 Table 20, section 8.3.2.4. */
static int interface_error(struct nfcs_nci_backend_data *d, const struct nfcs_nci_msg *m)
{
	uint8_t st = (m->len >= 1U) ? m->payload[0] : 0U;

	LOG_DBG("interface error, Status 0x%02x", st);

	return status_fail(d, st);
}

/* The frame tap, when one is set (nci_backend.h, Tap). */
static void tap(const struct nfcs_nci_backend_data *d, bool tx, const uint8_t *data, size_t len,
		uint32_t rx_status)
{
	if (d->tap != NULL) {
		d->tap(d->tap_user, tx, data, len * 8U, rx_status);
	}
}

/* A Frame RF Interface answer, @p m, to the tap: Status octet off (NCI 2.0 section 8.2.1.2). */
static void tap_frame_answer(const struct nfcs_nci_backend_data *d, const struct nfcs_nci_msg *m)
{
	uint8_t st;

	if ((d->tap == NULL) || (m->len < 1U)) {
		return;
	}
	st = m->payload[m->len - 1U];
	if ((st >= ST_OK_1_BIT) && (st <= ST_OK_7_BIT)) {
		d->tap(d->tap_user, false, m->payload, ((size_t)st - ST_OK_1_BIT + 1U), 0U);
	} else if ((st == ST_OK) || (st == ST_FRAME_CORRUPTED)) {
		d->tap(d->tap_user, false, m->payload, (m->len - 1U) * 8U,
		       (st == ST_OK) ? 0U : NFCS_RF_RX_CRC_ERR);
	} else {
		/* Any other status: nothing to tap. */
	}
}

/*
 * Sends @p tx as one data message and, unless @p no_rx, waits up to
 * @p timeout for the data message that answers it, left in @p m (payload
 * in d->rx). Returns 0, -ENOTCONN (deactivated), -ETIMEDOUT (no answer in
 * time, and then *@p silent is set when @p silent is not NULL), -EMSGSIZE
 * (an answer too long for d->rx, dropped), the code of a
 * CORE_INTERFACE_ERROR_NTF, or an error of the core.
 */
static int roundtrip_wait(const struct nfcs_backend *be, k_timepoint_t end, struct nfcs_nci_msg *m,
			  bool *silent);

static int roundtrip(const struct nfcs_backend *be, const uint8_t *tx, size_t tx_len, bool no_rx,
		     k_timeout_t timeout, struct nfcs_nci_msg *m, bool *silent)
{
	struct nfcs_nci_backend_data *d = be->data;
	k_timepoint_t end;
	int ret;

	ret = drain(be);
	if (ret < 0) {
		return ret;
	}
	LOG_HEXDUMP_DBG(tx, tx_len, "command");
	ret = nfcs_nci_data_send(dev_of(be), tx, tx_len);
	if (ret == -ENOTCONN) {
		/* Closed by an RF_DEACTIVATE_NTF the core read meanwhile. */
		ret = drain(be);
		set_state(d, NFCS_NCI_BE_DISCOVERY);
		return (ret < 0) && (ret != -ENOTCONN) ? ret : -ENOTCONN;
	}
	if (ret < 0) {
		return core_err(d, ret);
	}
	tap(d, true, tx, tx_len, 0U);
	if (no_rx) {
		return 0;
	}

	end = sys_timepoint_calc(timeout);
	d->awaiting = true;
	ret = roundtrip_wait(be, end, m, silent);
	d->awaiting = false;

	return ret;
}

/* The wait of roundtrip() for the answer, until @p end. */
static int roundtrip_wait(const struct nfcs_backend *be, k_timepoint_t end, struct nfcs_nci_msg *m,
			  bool *silent)
{
	struct nfcs_nci_backend_data *d = be->data;
	bool again = false;
	int ret;

	for (;;) {
		ret = next_msg_until(be, m, end, &again);
		if (ret == -EAGAIN) {
			LOG_DBG("no answer in time");
			if (silent != NULL) {
				*silent = true;
			}
			return -ETIMEDOUT;
		}
		if ((ret == -EMSGSIZE) && (m->mt == NFCS_NCI_MT_DATA)) {
			LOG_DBG("answer of %zu bytes dropped: too long", m->len);
			return -EMSGSIZE;
		}
		if (ret == -EMSGSIZE) {
			continue;
		}
		if (ret < 0) {
			return ret;
		}
		if (m->mt == NFCS_NCI_MT_DATA) {
			return 0;
		}
		if (is_ntf(m, GID_RF, OID_RF_DEACTIVATE)) {
			lost(d, m);
			return -ENOTCONN;
		}
		if (is_ntf(m, GID_CORE, OID_CORE_INTERFACE_ERROR)) {
			return interface_error(d, m);
		}
		LOG_DBG("dropped: MT %u GID %u OID 0x%02x, %zu bytes", m->mt, m->gid, m->oid,
			m->len);
		nfcs_nci_tracef("backend: dropped: MT %u GID %u OID 0x%02x", m->mt, m->gid, m->oid);
	}
}

/*
 * NFC-F: one frame with LEN first, which @p xfer does not carry (header,
 * Scope); the answer's LEN checked against its length and taken off.
 */
static int xfer_run_f(const struct nfcs_backend *be, struct nfcs_xfer *xfer)
{
	struct nfcs_nci_backend_data *d = be->data;
	bool no_rx = (xfer->flags & NFCS_XFER_NO_RX) != 0U;
	struct nfcs_xfer inner = *xfer;
	uint8_t ans[NFCF_LEN_MAX];
	struct nfcs_nci_msg m;
	int ret;

	if (xfer->tx_len + 1U > MIN(sizeof(d->vtx), (size_t)NFCF_LEN_MAX)) {
		return -EMSGSIZE;
	}
	d->vtx[0] = (uint8_t)(xfer->tx_len + 1U);
	(void)memcpy(&d->vtx[1], xfer->tx, xfer->tx_len);
	ret = roundtrip(be, d->vtx, xfer->tx_len + 1U, no_rx, xfer->timeout, &m, NULL);
	if ((ret < 0) || no_rx) {
		return ret;
	}
	tap_frame_answer(d, &m);
	inner.rx = ans;
	inner.rx_cap = sizeof(ans);
	ret = frame_answer(d, &m, &inner);
	if (ret < 0) {
		return ret;
	}
	if ((inner.rx_len == 0U) || (ans[0] != inner.rx_len) || (inner.rx_last_bits != 0U)) {
		LOG_DBG("NFC-F answer of %zu bytes with LEN %u", inner.rx_len,
			(inner.rx_len > 0U) ? ans[0] : 0U);
		return -EPROTO;
	}
	if (inner.rx_len - 1U > xfer->rx_cap) {
		return -EMSGSIZE;
	}
	(void)memcpy(xfer->rx, &ans[1], inner.rx_len - 1U);
	xfer->rx_len = inner.rx_len - 1U;
	xfer->rx_last_bits = 0U;

	return 0;
}

static int xfer_run(const struct nfcs_backend *be, struct nfcs_xfer *xfer)
{
	struct nfcs_nci_backend_data *d = be->data;
	bool no_rx = (xfer->flags & NFCS_XFER_NO_RX) != 0U;
	struct nfcs_nci_msg m;
	int ret;

	ret = roundtrip(be, xfer->tx, xfer->tx_len, no_rx, xfer->timeout, &m, NULL);
	if ((ret < 0) || no_rx) {
		return ret;
	}
	if (!d->isodep) {
		tap_frame_answer(d, &m);
		return frame_answer(d, &m, xfer);
	}
	tap(d, false, m.payload, m.len, 0U);
	if (m.len > xfer->rx_cap) {
		LOG_DBG("APDU of %zu bytes, room for %zu", m.len, xfer->rx_cap);
		return -EMSGSIZE;
	}
	LOG_HEXDUMP_DBG(m.payload, m.len, "APDU answer");
	(void)memcpy(xfer->rx, m.payload, m.len);
	xfer->rx_len = m.len;
	xfer->rx_last_bits = 0U;

	return 0;
}

/*
 * NFC-V: one request from its REQ_FLAG on, which the DH sets to High Data Rate
 * and a single sub-carrier before it goes (NCI 2.0 section 8.2.1.1); the
 * answer from its response flags on, as the Frame RF Interface gives it.
 */
static int xfer_run_v(const struct nfcs_backend *be, struct nfcs_xfer *xfer)
{
	struct nfcs_nci_backend_data *d = be->data;
	struct nfcs_xfer inner = *xfer;
	int ret;

	if ((xfer->tx_len == 0U) || (xfer->tx_len > sizeof(d->vtx))) {
		return -EINVAL;
	}
	(void)memcpy(d->vtx, xfer->tx, xfer->tx_len);
	d->vtx[0] = (uint8_t)((d->vtx[0] | NFCV_REQ_HIGH_RATE) & ~NFCV_REQ_SUBCARRIER);
	inner.tx = d->vtx;
	ret = xfer_run(be, &inner);
	if (ret == 0) {
		xfer->rx_len = inner.rx_len;
		xfer->rx_last_bits = inner.rx_last_bits;
	}

	return ret;
}

/*
 * One request on a vendor RF interface: d->vtx, @p len bytes, and its
 * answering data message in @p m. A request left without an answer makes
 * the answer owed (nci_backend.h, Vendor RF interfaces).
 */
static int vendor_roundtrip(const struct nfcs_backend *be, size_t len, k_timeout_t timeout,
			    struct nfcs_nci_msg *m)
{
	struct nfcs_nci_backend_data *d = be->data;
	bool silent = false;
	int ret = roundtrip(be, d->vtx, len, false, timeout, m, &silent);

	if (ret == 0) {
		tap(d, false, m->payload, m->len, 0U);
	}

	if (silent) {
		LOG_DBG("vendor interface: answer owed until release");
		d->vnd_owed = true;
	}

	return ret;
}

static int vendor_xfer(const struct nfcs_backend *be, struct nfcs_xfer *xfer)
{
	struct nfcs_nci_backend_data *d = be->data;
	struct nfcs_nci_msg m;
	size_t len = 0U;
	int ret;

	if ((xfer->flags & NFCS_XFER_NO_RX) != 0U) {
		return -EINVAL;
	}
	if (d->vnd_owed) {
		LOG_DBG("vendor interface: an answer is owed; nothing sent");
		return -EPROTO;
	}
	ret = d->vnd->ops->xchg_wrap(xfer->tx, xfer->tx_len, d->vtx, sizeof(d->vtx), &len);
	if (ret < 0) {
		return ret;
	}
	ret = vendor_roundtrip(be, len, xfer->timeout, &m);
	if (ret < 0) {
		return ret;
	}
	LOG_HEXDUMP_DBG(m.payload, m.len, "vendor answer");
	ret = d->vnd->ops->xchg_unwrap(m.payload, m.len, xfer->rx, xfer->rx_cap, &len);
	if (ret == 0) {
		xfer->rx_len = len;
		xfer->rx_last_bits = 0U;
	}
	/* The length and the last octet only: the rest may be a card's content. */
	if ((ret == -EIO) && (m.len > 0U)) {
		LOG_WRN("vendor answer not understood: %u octets, last 0x%02x", (unsigned int)m.len,
			m.payload[m.len - 1U]);
	} else if (ret == -EIO) {
		LOG_WRN("vendor answer not understood: 0 octets");
	} else {
		/* The answer was understood. */
	}

	return ret;
}

static int nci_reactivate(const struct nfcs_backend *be, struct nfcs_backend_event *evt);

/* Type 2 commands (T2TOP Tables 3 to 5; Digital 1.0 Tables 51, 54, 56). */
#define T2T_CMD_READ   0x30U
#define T2T_READ_LEN   2U
#define T2T_CMD_WRITE  0xA2U
#define T2T_WRITE_LEN  6U
#define T2T_CMD_SECSEL 0xC2U
#define T2T_SECSEL_ARG 0xFFU
#define T2T_SECSEL_LEN 2U

/* Whether @p xfer is a Type 2 READ or WRITE; the others are not sent again. */
static bool t2t_read_or_write(const struct nfcs_xfer *xfer)
{
	return ((xfer->tx_len == T2T_READ_LEN) && (xfer->tx[0] == T2T_CMD_READ)) ||
	       ((xfer->tx_len == T2T_WRITE_LEN) && (xfer->tx[0] == T2T_CMD_WRITE));
}

/*
 * Digital 2.3 Req 12.6.1.2, first option: after a Timeout Error to a READ or WRITE the reader
 * activates the tag again and does the Data Exchange again, once. The tag is then in sector 0, so
 * the command is sent again only while no SECTOR SELECT packet 1 was sent since the activation
 * that gave the sector; otherwise the first error is the result and nothing more is sent: a WRITE
 * sent again could land in another sector and succeed (as the digital backend, digital_backend.h).
 * -EIO and -ECANCELED of the activation are returned as they are; a target that did not come back
 * is released, -ENOTCONN.
 */
static int t2t_timeout_recover(const struct nfcs_backend *be, struct nfcs_xfer *xfer, int first)
{
	struct nfcs_nci_backend_data *d = be->data;
	struct nfcs_backend_event evt = {0};
	int ret;

	if (d->t2t_ss_started || !t2t_read_or_write(xfer)) {
		return first;
	}
	LOG_DBG("T2T: no answer, activating the tag again");
	ret = nci_reactivate(be, &evt);
	if (ret < 0) {
		return ret;
	}

	return xfer_run(be, xfer);
}

static int nci_exchange(const struct nfcs_backend *be, struct nfcs_xfer *xfer)
{
	struct nfcs_nci_backend_data *d = be->data;
	bool t2t;
	int ret;

	if (xfer == NULL) {
		return -EINVAL;
	}
	/* Every exchange has a deadline: K_FOREVER has none, K_NO_WAIT leaves no time. */
	if (K_TIMEOUT_EQ(xfer->timeout, K_FOREVER) || K_TIMEOUT_EQ(xfer->timeout, K_NO_WAIT)) {
		return -EINVAL;
	}
	if (d->state != (uint8_t)NFCS_NCI_BE_ACTIVE) {
		return -ENOTCONN;
	}
	if (xfer->tx_len > d->target.max_xfer) {
		return -EMSGSIZE;
	}
	if (d->vnd != NULL) {
		return vendor_xfer(be, xfer);
	}
	if (d->isodep && ((xfer->flags & NFCS_XFER_NO_RX) != 0U)) {
		return -EINVAL;
	}
	if (d->isodep && d->isodep_broken) {
		LOG_DBG("ISO-DEP session failed earlier; nothing sent");
		return -EPROTO;
	}

	t2t = (d->target.protocol == NFCS_PROTO_T2T) && (d->target.tech == NFCS_TECH_A) &&
	      !d->isodep;
	if (t2t && (xfer->tx_len == T2T_SECSEL_LEN) && (xfer->tx[0] == T2T_CMD_SECSEL) &&
	    (xfer->tx[1] == T2T_SECSEL_ARG)) {
		d->t2t_ss_started = true;
	}
	if (d->target.tech == NFCS_TECH_F) {
		ret = xfer_run_f(be, xfer);
	} else if (d->target.tech == NFCS_TECH_V) {
		ret = xfer_run_v(be, xfer);
	} else {
		ret = xfer_run(be, xfer);
	}
	if (t2t && (ret == -ETIMEDOUT)) {
		ret = t2t_timeout_recover(be, xfer, ret);
	}
	if (d->isodep && ((ret == -ETIMEDOUT) || (ret == -EBADMSG) || (ret == -EPROTO))) {
		LOG_DBG("ISO-DEP session failed: %d", ret);
		d->isodep_broken = true;
	}

	return ret;
}

static int nci_vendor(const struct nfcs_backend *be, uint32_t op, const void *in, size_t in_len,
		      void *out, size_t out_cap, size_t *out_len, k_timeout_t timeout)
{
	struct nfcs_nci_backend_data *d = be->data;
	struct nfcs_nci_msg m;
	size_t len = 0U;
	int ret;

	if (d->state != (uint8_t)NFCS_NCI_BE_ACTIVE) {
		return -ENOTCONN;
	}
	if (d->vnd == NULL) {
		return -ENOTSUP;
	}
	ret = d->vnd->ops->op_wrap(op, in, in_len, d->vtx, sizeof(d->vtx), &len);
	if (ret < 0) {
		LOG_DBG("vendor primitive %u not built: %d", op, ret);
		return ret;
	}
	if (d->vnd_owed) {
		LOG_DBG("vendor interface: an answer is owed; nothing sent");
		return -EPROTO;
	}
	ret = vendor_roundtrip(be, len, timeout, &m);
	if (ret < 0) {
		return ret;
	}
	LOG_HEXDUMP_DBG(m.payload, m.len, "vendor primitive answer");
	ret = d->vnd->ops->op_unwrap(op, m.payload, m.len, out, out_cap, &len);
	if (ret == 0) {
		*out_len = len;
	}

	return ret;
}

static int nci_send(const struct nfcs_backend *be, const uint8_t *tx, size_t tx_len,
		    k_timeout_t timeout)
{
	if (listening(be->data)) {
		return listen_send(be, tx, tx_len);
	}
	ARG_UNUSED(be);
	ARG_UNUSED(tx);
	ARG_UNUSED(tx_len);
	ARG_UNUSED(timeout);

	return -ENOTSUP;
}

/* The active target was put to sleep or released: forget it as a candidate. */
static void close_active(struct nfcs_nci_backend_data *d)
{
	for (uint8_t i = 0U; i < d->cand_count; i++) {
		if (nfcid1_eq(d->cands[i].nfcid1, d->cands[i].nfcid1_len, d->active.nfcid1,
			      d->active.nfcid1_len)) {
			d->cands[i].open = false;
		}
	}
}

static int sleep_active(const struct nfcs_backend *be)
{
	static const uint8_t cmd[] = {DEACT_SLEEP};
	struct nfcs_nci_backend_data *d = be->data;
	uint8_t reason = 0U;
	int ret;

	if (!d->isodep && (d->vnd == NULL)) {
		/* The host deactivates the tag on the Frame RF Interface. NCI 2.0 8.2.3.3. */
		ret = nfcs_nci_data_send(dev_of(be), slp_req, sizeof(slp_req));
		if ((ret < 0) && (ret != -ENOTCONN)) {
			return core_err(d, ret);
		}
		if (ret == 0) {
			tap(d, true, slp_req, sizeof(slp_req), 0U);
		}
	}
	ret = rf_cmd(be, OID_RF_DEACTIVATE, cmd, sizeof(cmd));
	if (ret < 0) {
		return ret;
	}
	ret = wait_deactivate_ntf(be, &reason);
	if (ret == -EAGAIN) {
		LOG_DBG("no RF_DEACTIVATE_NTF after Sleep Mode");
		return -EIO;
	}
	if (ret < 0) {
		return ret;
	}
	if ((ret == (int)DEACT_SLEEP) && (reason == REASON_DH)) {
		set_state(d, NFCS_NCI_BE_SLEPT);
		return 0;
	}
	if (ret == (int)DEACT_SLEEP) {
		/* Failed: the interface stays active. NCI 2.0 section 5.2.5. */
		LOG_DBG("Sleep Mode failed, reason %u; Discovery instead", reason);
		return to_discovery(be);
	}
	set_state(d, NFCS_NCI_BE_DISCOVERY);
	if (ret == (int)DEACT_IDLE) {
		return discover(be);
	}

	return 0;
}

/*
 * NFCS_RELEASE_FIELD_RESET: Idle Mode, in which the controller has no field
 * (NCI 2.0 section 5.2.1), for at least tFIELD_OFF, then discovery again.
 */
static int field_reset(const struct nfcs_backend *be)
{
	static const uint8_t idle[] = {DEACT_IDLE};
	struct nfcs_nci_backend_data *d = be->data;
	uint8_t reason = 0U;
	int ret;

	ret = rf_cmd(be, OID_RF_DEACTIVATE, idle, sizeof(idle));
	if (ret < 0) {
		return ret;
	}
	ret = wait_deactivate_ntf(be, &reason);
	if ((ret < 0) && (ret != -EAGAIN)) {
		return ret;
	}
	/* RFST_IDLE either way: after the notification, or without one from RFST_DISCOVERY. */
	d->rf_idle = true;
	set_state(d, NFCS_NCI_BE_DISCOVERY);
	(void)k_sleep(K_USEC(NFCS_NCI_BACKEND_FIELD_RESET_US));

	return discover(be);
}

static int nci_deactivate(const struct nfcs_backend *be, enum nfcs_release mode)
{
	struct nfcs_nci_backend_data *d = be->data;
	int ret;

	if ((mode != NFCS_RELEASE_SLEEP) && (mode != NFCS_RELEASE_DROP) &&
	    (mode != NFCS_RELEASE_FIELD_RESET)) {
		return -EINVAL;
	}
	if (listening(d)) {
		/* No polled target. */
		return -ENOTCONN;
	}
	if (d->state == (uint8_t)NFCS_NCI_BE_ACTIVE) {
		ret = drain(be);
		if ((ret < 0) && (ret != -ENOTCONN)) {
			return ret;
		}
	}
	if (d->state != (uint8_t)NFCS_NCI_BE_ACTIVE) {
		/* The controller has deactivated it already. */
		if ((mode == NFCS_RELEASE_SLEEP) && (d->active.tech == (uint8_t)NFCS_TECH_A)) {
			slept_add(d, &d->active);
		}
		if ((d->state == (uint8_t)NFCS_NCI_BE_DISCOVERY) && d->rf_idle) {
			return discover(be);
		}
		return 0;
	}

	if ((mode == NFCS_RELEASE_DROP) ||
	    ((mode == NFCS_RELEASE_SLEEP) && (d->target.tech != NFCS_TECH_A))) {
		/*
		 * NFC-F and NFC-V have no sleep state, and the sleep list holds NFC-A ids
		 * only: SLEEP as DROP (header, Scope). On NFC-B the controller deselects
		 * an ISO-DEP card before RF_DEACTIVATE_NTF (NCI 2.0 section 8.3.2.3).
		 */
		ret = to_discovery(be);
	} else if (mode == NFCS_RELEASE_FIELD_RESET) {
		ret = field_reset(be);
	} else {
		ret = sleep_active(be);
		if (ret == 0) {
			slept_add(d, &d->active);
		}
	}
	if (ret == 0) {
		close_active(d);
		LOG_DBG("released, mode %d", mode);
	}

	return ret;
}

/*
 * The active target again, in place (nci_backend.h, reactivate()): Sleep
 * Mode, then RF_DISCOVER_SELECT_CMD with its RF Discovery ID (NCI 2.0
 * sections 5.2.5, 5.2.4, 7.2), and its RF_INTF_ACTIVATED_NTF or
 * CORE_GENERIC_ERROR_NTF DISCOVERY_TARGET_ACTIVATION_FAILED.
 */
static int nci_reactivate(const struct nfcs_backend *be, struct nfcs_backend_event *evt)
{
	struct nfcs_nci_backend_data *d = be->data;
	struct nfcs_nci_backend_cand was;
	k_timepoint_t end;
	struct nfcs_nci_msg m;
	bool again = false;
	uint8_t cmd[3];
	int ret;

	if (listening(d)) {
		return -ENOTCONN;
	}
	if (d->state == (uint8_t)NFCS_NCI_BE_ACTIVE) {
		ret = drain(be);
		if ((ret < 0) && (ret != -ENOTCONN)) {
			return ret;
		}
	}
	if (d->state != (uint8_t)NFCS_NCI_BE_ACTIVE) {
		/* The controller let it go already: released, discovery on. */
		if (d->rf_idle) {
			ret = discover(be);
			if (ret < 0) {
				return ret;
			}
		}
		return -ENOTCONN;
	}

	if (d->target.tech != NFCS_TECH_A) {
		return -ENOTSUP;
	}
	was = d->active;
	ret = sleep_active(be);
	if (ret < 0) {
		return ret;
	}
	if (d->state != (uint8_t)NFCS_NCI_BE_SLEPT) {
		LOG_DBG("reactivate: Sleep Mode failed, released");
		return -ENOTCONN;
	}

	/* RF Discovery ID, RF Protocol, RF Interface. NCI 2.0 Table 77. */
	cmd[0] = was.disc_id;
	cmd[1] = was.protocol;
	cmd[2] = intf_for(be, was.protocol);
	ret = rf_cmd_status(be, OID_RF_DISCOVER_SELECT, cmd, sizeof(cmd));
	if (ret < 0) {
		return ret;
	}
	if (ret != (int)ST_OK) {
		LOG_DBG("reactivate: RF_DISCOVER_SELECT_RSP Status 0x%02x, released", ret);
		ret = restart(be, "reactivation refused");
		return (ret < 0) ? ret : -ENOTCONN;
	}
	set_state(d, NFCS_NCI_BE_SELECTING);

	end = sys_timepoint_calc(K_MSEC(NFCS_NCI_BACKEND_REACTIVATE_TIMEOUT_MS));
	for (;;) {
		ret = next_msg_until(be, &m, end, &again);
		if (ret == -EMSGSIZE) {
			continue;
		}
		if (ret == -EAGAIN) {
			LOG_DBG("reactivate: no activation in time");
			return -EIO;
		}
		if (ret < 0) {
			return ret;
		}
		ret = on_msg(be, &m, evt);
		if (ret < 0) {
			return ret;
		}
		if ((ret > 0) && (evt->type == NFCS_BE_EVT_ACTIVATED)) {
			if (!nfcid1_eq(d->active.nfcid1, d->active.nfcid1_len, was.nfcid1,
				       was.nfcid1_len)) {
				LOG_DBG("reactivate: another NFCID1 came back");
				return -EIO;
			}
			LOG_DBG("reactivate: active again");
			return 0;
		}
		if (d->state != (uint8_t)NFCS_NCI_BE_SELECTING) {
			/* Activation failed: discovery started again (on_msg()). */
			LOG_DBG("reactivate: the target did not come back, released");
			return -ENOTCONN;
		}
	}
}

static int nci_presence(const struct nfcs_backend *be)
{
	struct nfcs_nci_backend_data *d = be->data;
	k_timepoint_t end;
	struct nfcs_nci_msg m;
	bool again = false;
	int ret;

	if (d->state != (uint8_t)NFCS_NCI_BE_ACTIVE) {
		return -ENOTCONN;
	}
	if (!d->isodep) {
		return -EAGAIN;
	}
	ret = drain(be);
	if (ret < 0) {
		return ret;
	}
	ret = rf_cmd(be, OID_RF_NAK_PRESENCE, NULL, 0U);
	if (ret < 0) {
		return ret;
	}
	end = sys_timepoint_calc(K_MSEC(NFCS_NCI_BACKEND_PRESENCE_TIMEOUT_MS));
	for (;;) {
		ret = next_msg_until(be, &m, end, &again);
		if (ret == -EAGAIN) {
			LOG_DBG("no RF_ISO_DEP_NAK_PRESENCE_NTF");
			return -EIO;
		}
		if (ret == -EMSGSIZE) {
			continue;
		}
		if (ret < 0) {
			return ret;
		}
		if (is_ntf(&m, GID_RF, OID_RF_NAK_PRESENCE) && (m.len >= 1U)) {
			bool here = m.payload[0] == desc_of(dev_of(be))->nak_presence_ok;

			LOG_DBG("presence: 0x%02x, %s", m.payload[0], here ? "present" : "gone");
			return here ? 0 : -ENOTCONN;
		}
		if (is_ntf(&m, GID_RF, OID_RF_DEACTIVATE)) {
			lost(d, &m);
			return -ENOTCONN;
		}
		LOG_DBG("dropped: MT %u GID %u OID 0x%02x", m.mt, m.gid, m.oid);
	}
}

static void nci_abort(const struct nfcs_backend *be)
{
	nfcs_nci_abort(dev_of(be));
}

/*
 * Resets the controller: nfcs_nci_init() resets it by hardware and runs
 * CORE_RESET (with Keep Configuration, as every start does), which leaves it
 * initialised in RFST_IDLE with its field off (NCI 2.0 sections 4.1, 5.2.1).
 * The reference it needs is taken if the backend holds none. 0, or -EIO.
 */
static int chip_reset(const struct nfcs_backend *be)
{
	struct nfcs_nci_backend_data *d = be->data;
	const struct device *dev = dev_of(be);
	bool took = !d->pm_held;
	int ret = 0;

	if (took) {
		ret = session_take(d, dev, "reset");
		if (ret < 0) {
			return ret;
		}
	}
	d->idle_ok = false;
	ret = nfcs_nci_init(dev, true, &d->info);
	if (ret < 0) {
		LOG_DBG("stop: reset: %d", ret);
		fault_note(d, ret, 0U);
		ret = -EIO;
	} else {
		/* Initialised, RF idle, afresh: no deactivation counts any more. */
		d->idle_ok = true;
		d->discover_not_before = sys_timepoint_calc(K_NO_WAIT);
	}
	if (took && (session_give(d, dev, "reset") < 0)) {
		ret = -EIO;
	}
	nfcs_nci_tracef("backend: the controller reset after a fault: %d", ret);

	return ret;
}

static int nci_stop(const struct nfcs_backend *be)
{
	static const uint8_t idle[] = {DEACT_IDLE};
	struct nfcs_nci_backend_data *d = be->data;
	const struct device *dev = dev_of(be);
	uint8_t reason = 0U;
	bool was_idle = d->state == (uint8_t)NFCS_NCI_BE_IDLE;
	bool reset_done = false;
	bool confirmed = true;
	int ret = 0;
	int r;

	nfcs_nci_abort_clear(dev);
	/* A note no fault() took is not this stop's: only the stop's own failures count. */
	d->fault = (struct nfcs_fault){.layer = NFCS_FAULT_NONE};
	/* After a fault the controller is not asked to deactivate: it is reset. */
	if ((d->state != (uint8_t)NFCS_NCI_BE_IDLE) && !d->rf_idle && !d->reset_owed) {
		r = rf_cmd(be, OID_RF_DEACTIVATE, idle, sizeof(idle));
		if ((r == 0) &&
		    ((d->state == (uint8_t)NFCS_NCI_BE_ACTIVE) ||
		     (d->state == (uint8_t)NFCS_NCI_BE_LISTEN_ACTIVE) || d->held_valid)) {
			r = wait_deactivate_ntf(be, &reason);
			if (r == -EAGAIN) {
				/* The stop goes on, but RFST_IDLE is not confirmed. */
				confirmed = false;
				r = 0;
			}
		}
		if (r < 0) {
			LOG_DBG("stop: deactivation: %d", r);
			if (d->fault.layer == NFCS_FAULT_NONE) {
				fault_note(d, r, 0U);
			}
			ret = -EIO;
		}
	}
	if (d->reset_owed) {
		if (chip_reset(be) < 0) {
			ret = -EIO;
		} else {
			reset_done = true;
		}
	}
	if (session_give(d, dev, "stop") < 0) {
		ret = -EIO;
	}
	/*
	 * The controller is in RFST_IDLE, initialised, when the deactivation was
	 * confirmed (the response and, from an active state, the notification) or
	 * the controller deactivated itself, or the reset above did; a stop of a
	 * backend that was idle already changes nothing. A notification that did
	 * not come leaves the RF state unknown: the next start resets.
	 */
	if (!was_idle || reset_done) {
		d->idle_ok = (ret == 0) && confirmed;
	}
	/* The one place the reset is no longer owed. */
	d->reset_owed = false;
	nfcs_nci_tracef("backend: stop in state %u: %d; sleep list of %u emptied", d->state, ret,
			d->slept_count);
	d->cand_count = 0U;
	d->report_count = 0U;
	d->slept_count = 0U;
	d->rf_idle = false;
	d->isodep_broken = false;
	d->t2t_ss_started = false;
	d->vnd = NULL;
	d->vnd_owed = false;
	d->manual = false;
	set_state(d, NFCS_NCI_BE_IDLE);

	return ret;
}

/* One Response of RF_T3T_POLLING_NTF, @p m bytes at @p r, to the tap as its SENSF_RES. */
static void tap_sensf_res(const struct nfcs_nci_backend_data *d, const uint8_t *r, uint8_t m)
{
	uint8_t f[2U + 18U];

	if (d->tap == NULL) {
		return;
	}
	f[0] = (uint8_t)(m + 2U);
	f[1] = SENSF_RES_CODE;
	(void)memcpy(&f[2], r, m);
	d->tap(d->tap_user, false, f, (m + 2U) * 8U, 0U);
}

/* RF_T3T_POLLING_NTF @p m into @p res (nci_backend.h, t3t_poll()). */
static int t3t_poll_ntf(struct nfcs_nci_backend_data *d, const struct nfcs_nci_msg *m, uint8_t *res,
			size_t res_cap, size_t *res_count)
{
	const uint8_t *p = m->payload;
	size_t at = 2U;

	if ((m->len >= 1U) && (p[0] == ST_FAILED)) {
		return 0;
	}
	if ((m->len < 2U) || (p[0] != ST_OK)) {
		LOG_DBG("RF_T3T_POLLING_NTF of %zu bytes, Status 0x%02x", m->len,
			(m->len > 0U) ? p[0] : 0U);
		return (m->len > 0U) && (p[0] != ST_OK) ? status_fail(d, p[0]) : -EIO;
	}
	for (uint8_t i = 0U; i < p[1]; i++) {
		uint8_t len;

		if (at >= m->len) {
			return -EIO;
		}
		len = p[at];
		if (at + 1U + len > m->len) {
			return -EIO;
		}
		/* Length 10h or 12h; others RFU. NCI 2.0 Table 93. */
		if (((len == 16U) || (len == 18U)) && (*res_count < res_cap)) {
			uint8_t *r = &res[*res_count * NFCS_T3T_POLL_RES_LEN];

			(void)memcpy(r, &p[at + 1U], len);
			if (len == 16U) {
				r[NFCS_T3T_POLL_RD] = 0xFFU;
				r[NFCS_T3T_POLL_RD + 1U] = 0xFFU;
			}
			tap_sensf_res(d, &p[at + 1U], len);
			(*res_count)++;
		}
		at += 1U + (size_t)len;
	}

	return 0;
}

static int nci_t3t_poll(const struct nfcs_backend *be, uint16_t sc, uint8_t rc, uint8_t tsn,
			uint8_t *res, size_t res_cap, size_t *res_count)
{
	struct nfcs_nci_backend_data *d = be->data;
	/* Bytes 2 to 5 of SENSF_REQ. NCI 2.0 Table 93; Digital 2.3 Table 42. */
	const uint8_t cmd[4] = {(uint8_t)(sc >> 8), (uint8_t)sc, rc, tsn};
	const uint8_t req[SENSF_REQ_LEN] = {SENSF_REQ_LEN, SENSF_REQ_CODE, cmd[0],
					    cmd[1],        cmd[2],         cmd[3]};
	struct nfcs_nci_msg m;
	k_timepoint_t end;
	bool again = false;
	int ret;

	*res_count = 0U;
	if (d->state != (uint8_t)NFCS_NCI_BE_ACTIVE) {
		return -ENOTCONN;
	}
	if (d->target.tech != NFCS_TECH_F) {
		return -ENOTSUP;
	}
	ret = drain(be);
	if (ret < 0) {
		return ret;
	}
	ret = rf_cmd(be, OID_RF_T3T_POLLING, cmd, sizeof(cmd));
	if (ret < 0) {
		return ret;
	}
	tap(d, true, req, sizeof(req), 0U);
	end = sys_timepoint_calc(K_MSEC(NFCS_NCI_BACKEND_T3T_POLL_TIMEOUT_MS));
	for (;;) {
		ret = next_msg_until(be, &m, end, &again);
		if (ret == -EMSGSIZE) {
			continue;
		}
		if (ret == -EAGAIN) {
			LOG_DBG("no RF_T3T_POLLING_NTF");
			return -EIO;
		}
		if (ret < 0) {
			return ret;
		}
		if (is_ntf(&m, GID_RF, OID_RF_T3T_POLLING)) {
			ret = t3t_poll_ntf(d, &m, res, res_cap, res_count);
			LOG_DBG("T3T poll: SC %04x RC %u TSN %02x: %d, %zu responses", sc, rc, tsn,
				ret, *res_count);
			return ret;
		}
		if (is_ntf(&m, GID_RF, OID_RF_DEACTIVATE)) {
			lost(d, &m);
			return -ENOTCONN;
		}
		LOG_DBG("dropped: MT %u GID %u OID 0x%02x", m.mt, m.gid, m.oid);
	}
}

/* Only while no discovery runs (backend.h). */
static int nci_set_tap(const struct nfcs_backend *be, nfcs_frame_tap tap_fn, void *user)
{
	struct nfcs_nci_backend_data *d = be->data;

	d->tap = tap_fn;
	d->tap_user = user;

	return 0;
}

/*
 * backend.h, fault(): hand on and clear what showed the -EIO an op just
 * returned (the controller's own -EIO, no Status, when no place noted a
 * cause), and owe the controller the reset that the next stop makes.
 */
static int nci_fault(const struct nfcs_backend *be, struct nfcs_fault *out)
{
	struct nfcs_nci_backend_data *d = be->data;

	d->reset_owed = true;
	if (d->fault.layer == NFCS_FAULT_NONE) {
		fault_note(d, -EIO, 0U);
	}
	*out = d->fault;
	d->fault = (struct nfcs_fault){.layer = NFCS_FAULT_NONE};

	return 0;
}

const struct nfcs_backend_api nfcs_nci_backend_api = {
	.get_caps = nci_get_caps,
	.discovery_start = nci_discovery_start,
	.wait_event = nci_wait_event,
	.select = nci_select,
	.candidates = nci_candidates,
	.exchange = nci_exchange,
	.send = nci_send,
	.deactivate = nci_deactivate,
	.presence = nci_presence,
	.abort = nci_abort,
	.stop = nci_stop,
	.vendor = nci_vendor,
	.set_tap = nci_set_tap,
	.reactivate = nci_reactivate,
	.t3t_poll = nci_t3t_poll,
	.fault = nci_fault,
};

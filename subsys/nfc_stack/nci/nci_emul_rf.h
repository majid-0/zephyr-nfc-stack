/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum NCI 2.0 sections 5.2, 6.2, 7.1-7.3, 8.2, 8.3, Tables 20, 48, 66-68, 77-81,
 *          95, 97, 129, 131, 133, 134, 139; NFC Forum Digital Protocol 2.3 (2021-08-03)
 *          section 6.9, Table 21 (SLP_REQ)
 */

/*
 * The RF side of the generic emulated NCI 2.0 controller (nci_emul.h), for
 * tests: remote NFC-A targets in its field, and what an NFCC does with them
 * in Poll Mode, written from the controller's side of NCI 2.0.
 *
 * - RF_DISCOVER_MAP_CMD in RFST_IDLE: the mapping of PROTOCOL_ISO_DEP in
 *   Poll Mode is kept (Frame or ISO-DEP RF Interface; section 6.2), and so
 *   is the Poll Mode mapping of each RF Protocol of the proprietary range
 *   (0x80 to 0xFE, Table 133), up to NFCS_NCI_EMUL_RF_PROP_MAPS; every
 *   other protocol is on the Frame RF Interface.
 * - RF_DISCOVER_CMD in RFST_IDLE with NFC_A_PASSIVE_POLL_MODE: STATUS_OK,
 *   RFST_DISCOVERY; any other state DISCOVERY_ALREADY_STARTED (section 7.1).
 * - A poll, once per period (nfcs_nci_emul_rf_config()) in RFST_DISCOVERY,
 *   reports the targets in the field, in slot order, up to the device limit:
 *   none, the next poll comes when a target enters the field; one, it is
 *   activated (RF_INTF_ACTIVATED_NTF,
 *   RFST_POLL_ACTIVE); more, one RF_DISCOVER_NTF each, Notification Type 2
 *   but the last, 0 or, when targets were left out at the limit, 1
 *   (RFST_W4_HOST_SELECT). RF Discovery ID: the slot plus 1. Every target
 *   powers up at the start of a poll: the field went off in the period
 *   before (section 7.1, Idle Duration).
 * - RF_DISCOVER_SELECT_CMD in RFST_W4_HOST_SELECT: STATUS_OK, then the
 *   activation on the interface it names, or CORE_GENERIC_ERROR_NTF
 *   DISCOVERY_TARGET_ACTIVATION_FAILED for a target no longer in the field
 *   (section 5.2.4); an unknown RF Discovery ID is STATUS_REJECTED (7.2).
 * - Activation: Table 78 with the Table 68 parameters and, on the ISO-DEP
 *   RF Interface, the RATS response of Table 95. The ISO-DEP protocol is
 *   run inside the controller: the host sees APDUs.
 * - RF_DEACTIVATE_CMD (section 5.2, Table 80): from RFST_DISCOVERY and
 *   RFST_W4_HOST_SELECT, its type ignored, STATUS_OK and RFST_IDLE; from
 *   RFST_POLL_ACTIVE, STATUS_OK and RF_DEACTIVATE_NTF: Idle Mode to
 *   RFST_IDLE, Discovery to RFST_DISCOVERY (the next poll a period later),
 *   Sleep Mode to RFST_W4_HOST_SELECT, Sleep_AF Mode on the ISO-DEP RF
 *   Interface STATUS_REJECTED (section 8.3.2.3). On the ISO-DEP RF Interface
 *   a card that has left makes the deactivation fail: reason "DH request
 *   failed due to error", and a failed Sleep Mode stays in RFST_POLL_ACTIVE
 *   (section 5.2.5). On the Frame RF Interface the controller sends nothing
 *   to the target (section 8.2.3.3).
 * - A target of a proprietary protocol (NFCS_NCI_EMUL_RF_PROP) is
 *   activated on the interface its protocol is mapped to, Frame when none;
 *   RF_DISCOVER_SELECT_CMD also takes that interface for it. Data on a
 *   proprietary RF Interface (0x80 to 0xFE, Table 134) goes whole to the
 *   target's prop_data hook, and its answer comes back whole as one data
 *   message: the chip's emulator, which sets the hook, gives the interface
 *   its payloads.
 * - Data on the Static RF Connection in RFST_POLL_ACTIVE: on the Frame RF
 *   Interface one frame to the target and its answer with the Status octet
 *   (section 8.2.1): STATUS_OK, STATUS_OK_n_BIT for a short frame,
 *   RF_FRAME_CORRUPTED, nothing for silence (section 8.2.3.4). On the
 *   ISO-DEP RF Interface one APDU and its answer, or CORE_INTERFACE_ERROR_NTF
 *   with RF_TIMEOUT_EXCEPTION, RF_TRANSMISSION_EXCEPTION or
 *   RF_PROTOCOL_EXCEPTION (section 8.3.2.4). Data in another state is
 *   ignored, so that the core's own tests, which open the connection with
 *   nfcs_nci_emul_activate(), are served as before.
 * - RF_ISO_DEP_NAK_PRESENCE_CMD (section 8.3.2.5): in RFST_POLL_ACTIVE on
 *   the ISO-DEP RF Interface STATUS_OK and its notification with the
 *   configured octet for "answered" or "did not"; otherwise
 *   STATUS_SEMANTIC_ERROR.
 * - A reset (CORE_RESET_CMD, a hard reset, power off): RFST_IDLE.
 *
 * Faults a test can script per target: silence, a corrupted answer, a
 * protocol error, no notification at all, and a target that leaves the
 * field after a number of exchanges; and a link loss of the active target
 * (RF_DEACTIVATE_NTF, Discovery, RF_Link_Loss).
 *
 * Context. Every function may be called from a thread; polls run on the
 * system work queue, whose stack then holds a poll and the queueing of its
 * notifications (a suite sets CONFIG_SYSTEM_WORKQUEUE_STACK_SIZE for it). The model takes its own
 * spin lock; the target hooks are called with it held and must not call this header.
 */

#ifndef NFC_STACK_NCI_EMUL_RF_H_
#define NFC_STACK_NCI_EMUL_RF_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/kernel.h>
#include <zephyr/spinlock.h>

#ifdef __cplusplus
extern "C" {
#endif

struct nfcs_nci_emul;

/** Targets the field holds. Test sizing. */
#define NFCS_NCI_EMUL_RF_TARGETS_MAX 4U

/** Longest NFCID1. NCI 2.0 Table 68. */
#define NFCS_NCI_EMUL_RF_NFCID1_MAX 10U

/** Longest RATS response kept, from its byte 2. Test sizing. */
#define NFCS_NCI_EMUL_RF_RATS_MAX 20U

/** Longest frame or APDU the model hands to a target, and answer it takes. Test sizing. */
#define NFCS_NCI_EMUL_RF_FRAME_MAX 320U

/** Proprietary protocol mappings the model keeps. Test sizing. */
#define NFCS_NCI_EMUL_RF_PROP_MAPS 2U

/** What a target is. */
enum nfcs_nci_emul_rf_kind {
	/** A Type 2 tag: PROTOCOL_T2T (NCI 2.0 Table 133), frames. */
	NFCS_NCI_EMUL_RF_T2T,
	/** An ISO-DEP card: PROTOCOL_ISO_DEP, APDUs through the controller. */
	NFCS_NCI_EMUL_RF_ISO_DEP,
	/**
	 * A target of the proprietary RF Protocol @c protocol: frames on the
	 * Frame RF Interface, the prop_data hook on a proprietary interface.
	 */
	NFCS_NCI_EMUL_RF_PROP,
};

/** How a target answered one frame or APDU. */
enum nfcs_nci_emul_rf_result {
	/** An answer, in the hook's @c ans. */
	NFCS_NCI_EMUL_RF_ANSWER,
	/** No answer. */
	NFCS_NCI_EMUL_RF_SILENT,
	/** An answer damaged on air. */
	NFCS_NCI_EMUL_RF_CORRUPT,
	/** ISO-DEP: an answer that breaks the protocol. */
	NFCS_NCI_EMUL_RF_PROTOCOL,
};

/** What happened to a target, for its hook. */
enum nfcs_nci_emul_rf_event {
	/** The field came on: the target powers up. */
	NFCS_NCI_EMUL_RF_EV_POWER_UP,
	/** The controller activated it: commands for it follow. */
	NFCS_NCI_EMUL_RF_EV_ACTIVATED,
	/** It was deactivated: sleep, idle or the end of its activation. */
	NFCS_NCI_EMUL_RF_EV_DEACTIVATED,
};

/** A fault of the model, ahead of the target's own answer. */
enum nfcs_nci_emul_rf_fault {
	NFCS_NCI_EMUL_RF_FAULT_NONE,
	/** Frame: no answer. ISO-DEP: CORE_INTERFACE_ERROR_NTF, RF_TIMEOUT_EXCEPTION. */
	NFCS_NCI_EMUL_RF_FAULT_SILENT,
	/** Frame: RF_FRAME_CORRUPTED. ISO-DEP: RF_TRANSMISSION_EXCEPTION. */
	NFCS_NCI_EMUL_RF_FAULT_CORRUPT,
	/** ISO-DEP: RF_PROTOCOL_EXCEPTION. Frame: as SILENT. */
	NFCS_NCI_EMUL_RF_FAULT_PROTOCOL,
	/** Nothing at all comes back, on either interface. */
	NFCS_NCI_EMUL_RF_FAULT_NO_NTF,
};

/** One remote NFC-A target. The hooks run with the model's lock held. */
struct nfcs_nci_emul_rf_target {
	enum nfcs_nci_emul_rf_kind kind;
	/** SENS_RES. NCI 2.0 Table 68. */
	uint8_t sens_res[2];
	/** NFCID1, nfcid10 first, 4, 7 or 10 bytes. */
	uint8_t nfcid1[NFCS_NCI_EMUL_RF_NFCID1_MAX];
	uint8_t nfcid1_len;
	/** SEL_RES. */
	uint8_t sel_res;
	/** ISO-DEP: the RATS response from its byte 2 (NCI 2.0 Table 95). */
	uint8_t rats_res[NFCS_NCI_EMUL_RF_RATS_MAX];
	uint8_t rats_res_len;
	/**
	 * One frame (T2T, CRC_A not included) or one APDU (ISO-DEP) for the
	 * target. Fills @p ans with up to @p cap bytes, @p ans_len, and for a
	 * frame @p last_bits (0 for whole bytes, 1 to 7 for a short frame).
	 */
	enum nfcs_nci_emul_rf_result (*frame)(void *ctx, const uint8_t *cmd, size_t len,
					      uint8_t *ans, size_t cap, size_t *ans_len,
					      uint8_t *last_bits);
	/** What happened to the target; optional. */
	void (*event)(void *ctx, enum nfcs_nci_emul_rf_event ev);
	/** NFCS_NCI_EMUL_RF_PROP: its RF Protocol, 0x80 to 0xFE (NCI 2.0 Table 133). */
	uint8_t protocol;
	/**
	 * NFCS_NCI_EMUL_RF_PROP: one data message of the host on proprietary
	 * RF Interface @p intf. Fills @p ans with the whole data message to
	 * send back, up to @p cap bytes, and @p ans_len; returns
	 * NFCS_NCI_EMUL_RF_ANSWER, or NFCS_NCI_EMUL_RF_SILENT to send nothing.
	 * Mandatory for that kind.
	 */
	enum nfcs_nci_emul_rf_result (*prop_data)(void *ctx, uint8_t intf, const uint8_t *msg,
						  size_t len, uint8_t *ans, size_t cap,
						  size_t *ans_len);
	void *ctx;
};

/** What the model counted since its restart. */
struct nfcs_nci_emul_rf_stats {
	uint32_t polls;
	uint32_t discover_cmds;
	uint32_t map_cmds;
	uint32_t select_cmds;
	/** RF_DEACTIVATE_CMD by Deactivation Type, 0 to 3. NCI 2.0 Table 80. */
	uint32_t deactivate_cmds[4];
	/** The type of the last RF_DEACTIVATE_CMD. */
	uint8_t last_deactivate;
	uint32_t activations;
	uint32_t discover_ntfs;
	/** Data messages handed to a target (frames or APDUs). */
	uint32_t exchanges;
	/** SLP_REQ frames (50h 00h, Digital 2.3 Table 21) the host sent on the Frame RF Interface.
	 */
	uint32_t slp_reqs;
	uint32_t presence_cmds;
};

/** @cond INTERNAL: the model's state; tests use the functions below. */
struct nfcs_nci_emul_rf {
	struct k_spinlock lock;
	struct nfcs_nci_emul *emul;
	struct k_work_delayable poll_work;
	/* Configuration. */
	uint8_t devices_limit;
	uint32_t period_us;
	uint8_t presence_ok;
	uint8_t presence_gone;
	uint8_t max_payload;
	uint8_t credits;
	uint32_t answer_delay_us;
	/* Field. */
	struct nfcs_nci_emul_rf_target targets[NFCS_NCI_EMUL_RF_TARGETS_MAX];
	bool present[NFCS_NCI_EMUL_RF_TARGETS_MAX];
	enum nfcs_nci_emul_rf_fault fault[NFCS_NCI_EMUL_RF_TARGETS_MAX];
	uint32_t fault_skip[NFCS_NCI_EMUL_RF_TARGETS_MAX];
	uint32_t fault_count[NFCS_NCI_EMUL_RF_TARGETS_MAX];
	bool leave_armed[NFCS_NCI_EMUL_RF_TARGETS_MAX];
	uint32_t leave_left[NFCS_NCI_EMUL_RF_TARGETS_MAX];
	/* RF state. */
	uint8_t state;
	uint8_t isodep_intf;
	/* Proprietary protocol mappings, protocol and interface. */
	uint8_t prop_map[NFCS_NCI_EMUL_RF_PROP_MAPS][2];
	uint8_t prop_map_count;
	/* Slots reported by the last RF_DISCOVER_NTF series, a bit each. */
	uint8_t series;
	uint8_t active;
	uint8_t active_intf;
	struct nfcs_nci_emul_rf_stats stats;
	uint8_t ans[NFCS_NCI_EMUL_RF_FRAME_MAX + 1U];
};
/** @endcond */

/**
 * @brief Set the model up and attach it to @p emul. Once, after
 * nfcs_nci_emul_init(). Its defaults: device limit 4, a period of 5 ms,
 * presence octets STATUS_OK and STATUS_FAILED (NCI 2.0 section 8.3.2.5),
 * Max Data Packet Payload Size 255 and 1 credit for each activation, no
 * delay of answers; an empty field; RFST_IDLE.
 */
void nfcs_nci_emul_rf_init(struct nfcs_nci_emul_rf *rf, struct nfcs_nci_emul *emul);

/** @brief Back to the state after nfcs_nci_emul_rf_init(). */
void nfcs_nci_emul_rf_restart(struct nfcs_nci_emul *emul);

/**
 * @brief What a chip's controller does differently.
 *
 * @param emul          The controller.
 * @param devices_limit Targets one poll reports at most, 1 to
 *                      NFCS_NCI_EMUL_RF_TARGETS_MAX.
 * @param period_us     One discovery period.
 * @param presence_ok   Octet of RF_ISO_DEP_NAK_PRESENCE_NTF: the card answered.
 * @param presence_gone Octet of it: the card did not.
 * @param max_payload   Max Data Packet Payload Size of an activation.
 * @param credits       Initial Number of Credits of an activation.
 */
void nfcs_nci_emul_rf_config(struct nfcs_nci_emul *emul, uint8_t devices_limit, uint32_t period_us,
			     uint8_t presence_ok, uint8_t presence_gone, uint8_t max_payload,
			     uint8_t credits);

/**
 * @brief Put a target in the field at @p slot.
 *
 * @retval 0 or -EINVAL for a slot or NFCID1 length out of range.
 */
int nfcs_nci_emul_rf_add(struct nfcs_nci_emul *emul, uint8_t slot,
			 const struct nfcs_nci_emul_rf_target *target);

/** @brief Take the target at @p slot out of the field (it stays defined). */
void nfcs_nci_emul_rf_remove(struct nfcs_nci_emul *emul, uint8_t slot);

/** @brief Put the target at @p slot, defined earlier, back in the field. */
void nfcs_nci_emul_rf_return(struct nfcs_nci_emul *emul, uint8_t slot);

/**
 * @brief Play @p fault on the target at @p slot: let @p skip exchanges
 * through, then fault the next @p count (0 counts as 1).
 */
void nfcs_nci_emul_rf_fault(struct nfcs_nci_emul *emul, uint8_t slot,
			    enum nfcs_nci_emul_rf_fault fault, uint32_t skip, uint32_t count);

/** @brief The target at @p slot leaves the field at its exchange number @p n, counted from 0. */
void nfcs_nci_emul_rf_leave_after(struct nfcs_nci_emul *emul, uint8_t slot, uint32_t n);

/** @brief Delay every answer to a data message by @p us. */
void nfcs_nci_emul_rf_answer_delay(struct nfcs_nci_emul *emul, uint32_t us);

/**
 * @brief The link to the active target is lost: RF_DEACTIVATE_NTF with
 * Discovery and RF_Link_Loss (NCI 2.0 Tables 80, 81), RFST_DISCOVERY.
 *
 * @retval 0, or -ENOTCONN outside RFST_POLL_ACTIVE.
 */
int nfcs_nci_emul_rf_link_loss(struct nfcs_nci_emul *emul);

/** @brief RF state: 0 RFST_IDLE, 1 DISCOVERY, 2 W4_HOST_SELECT, 3 POLL_ACTIVE. */
uint8_t nfcs_nci_emul_rf_state(struct nfcs_nci_emul *emul);

/** RF states nfcs_nci_emul_rf_state() returns. NCI 2.0 section 5.2. */
enum nfcs_nci_emul_rf_state {
	NFCS_NCI_EMUL_RFST_IDLE,
	NFCS_NCI_EMUL_RFST_DISCOVERY,
	NFCS_NCI_EMUL_RFST_W4_HOST_SELECT,
	NFCS_NCI_EMUL_RFST_POLL_ACTIVE,
};

/** @brief The counters. */
void nfcs_nci_emul_rf_stats_get(struct nfcs_nci_emul *emul, struct nfcs_nci_emul_rf_stats *stats);

/* ---- Called by the generic controller (nci_emul.c) only ---- */

/** A complete RF Management command, the controller initialised; it answers. */
void nfcs_nci_emul_rf_cmd(struct nfcs_nci_emul *emul, uint8_t oid, const uint8_t *payload,
			  size_t len);

/** A complete data message of the host on the Static RF Connection. */
void nfcs_nci_emul_rf_data(struct nfcs_nci_emul *emul, const uint8_t *payload, size_t len);

/** The controller was reset: RFST_IDLE. */
void nfcs_nci_emul_rf_reset(struct nfcs_nci_emul *emul);

#ifdef __cplusplus
}
#endif

#endif /* NFC_STACK_NCI_EMUL_RF_H_ */

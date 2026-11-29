/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum NCI 2.0 sections 5.2, 6.2, 7.1-7.3, 8.2, 8.3, Tables 20, 48, 66-68, 77-81,
 *          95, 97, 129, 131, 133, 134, 139; NFC Forum Digital Protocol 2.3 (2021-08-03)
 *          section 6.9, Table 21 (SLP_REQ); NCI 2.0 sections 5.2.2, 5.2.6, 5.2.7, 6.1.8, 6.1.9,
 *          6.3, 8.3.3, Tables 10, 33-36, 49-55, 59, 69, 71, 98, 99, 116, 130, 138 (listen side);
 *          NCI 2.0 Tables 70, 74, 96, 132 (NFC-B and NFC-V in Poll Mode)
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
 * - NFC-F (NFCS_NCI_EMUL_RF_T3T): RF_DISCOVER_CMD may name
 *   NFC_F_PASSIVE_POLL_MODE (Table 131), with or without NFC-A poll; a poll
 *   reports each target of the technologies named, an NFC-F one with the
 *   parameters of Table 72 at 212 kbit/s and PROTOCOL_T3T on the Frame RF
 *   Interface. Its data messages carry LEN first both ways (section 8.2.1).
 *   RF_T3T_POLLING_CMD (section 8.2.2.2, Table 93) in RFST_POLL_ACTIVE with
 *   a PROTOCOL_T3T target on the Frame RF Interface: STATUS_OK, then
 *   RF_T3T_POLLING_NTF with the answer of each NFC-F target in the field, in
 *   slot order, or STATUS_FAILED and nothing else when none answered;
 *   otherwise STATUS_SEMANTIC_ERROR and no notification.
 * - NFC-B (NFCS_NCI_EMUL_RF_ISO_DEP_B) and NFC-V (NFCS_NCI_EMUL_RF_T5T):
 *   RF_DISCOVER_CMD may name NFC_B_PASSIVE_POLL_MODE and NFC_V_PASSIVE_POLL_MODE
 *   (Table 131), each with or without the others; a poll reports each target of
 *   the technologies named. An NFC-B one carries the parameters of Table 70 and
 *   PROTOCOL_ISO_DEP, on the ISO-DEP RF Interface when that is mapped, with
 *   its ATTRIB Response as Activation Parameters (Table 96); an NFC-V one the
 *   parameters of Table 74 and PROTOCOL_T5T on the Frame RF Interface, data
 *   exchanged at 26 kbit/s (Table 132). An NFC-B target the controller found no
 *   protocol for (NFCS_NCI_EMUL_RF_FRAME_B) is reported with the same
 *   parameters, PROTOCOL_UNDETERMINED and the Frame RF Interface.
 * - A reset (CORE_RESET_CMD, a hard reset, power off): RFST_IDLE.
 *
 * Listen side: a remote reader (struct nfcs_nci_emul_rf_reader) that finds
 * the controller in Listen Mode and talks ISO-DEP to it, the controller
 * running ISO-DEP and handing the host the APDUs (section 8.3.3).
 * - RF_DISCOVER_CMD may name NFC_A_PASSIVE_LISTEN_MODE and
 *   NFC_B_PASSIVE_LISTEN_MODE (Table 131), with or without NFC-A poll; the
 *   targets of the field are polled only when NFC-A poll is named.
 * - RF_DISCOVER_MAP_CMD keeps the mapping of PROTOCOL_ISO_DEP in Listen Mode
 *   (Table 49, b1); RF_SET_LISTEN_MODE_ROUTING_CMD in RFST_IDLE (section
 *   6.3.2) keeps technology- and protocol-based entries to the DH-NFCEE
 *   (Table 116, 0x00) for the Switched On state (Table 59, b0). An entry of a
 *   type CORE_INIT_RSP does not announce (Table 10, octet 1), or a table not
 *   smaller than Max Routing Table Size, is STATUS_FAILED and empties the
 *   table, and counts as a breach. Both are lost on a CORE_RESET_CMD with
 *   Reset Type 0x01 and kept otherwise.
 * - The reader is served on technology A or B only when discovery listens on
 *   it, PROTOCOL_ISO_DEP is mapped to the ISO-DEP RF Interface in Listen
 *   Mode, a route takes ISO-DEP or that technology to the DH, and the
 *   configuration announces ISO-DEP: LA_SEL_INFO b5 (Table 34) or
 *   LB_SENSB_INFO b0 (Table 36), parameters a chip emulator defines. Then:
 *   RF_INTF_ACTIVATED_NTF (Listen Mode, ISO-DEP RF Interface, Tables 69, 71,
 *   98, 99), RFST_LISTEN_ACTIVE; its commands one data message each; each
 *   data message of the host is the answer to the last and is kept; after the
 *   last answer the reader stays, deselects the card (RF_DEACTIVATE_NTF Sleep
 *   Mode, Endpoint_Request, RFST_LISTEN_SLEEP, section 8.3.3.3) or switches
 *   its field off (Discovery, RF_Link_Loss, RFST_DISCOVERY, section 5.2.6).
 *   From RFST_LISTEN_SLEEP a reader started again wakes the card (5.2.7).
 * - RF_DEACTIVATE_CMD in RFST_LISTEN_ACTIVE: Idle Mode or Discovery,
 *   STATUS_OK and RF_DEACTIVATE_NTF; Sleep and Sleep_AF STATUS_REJECTED
 *   (section 8.3.3.3). In RFST_LISTEN_SLEEP: Idle Mode, STATUS_OK and
 *   RFST_IDLE (section 5.2.7); any other STATUS_SEMANTIC_ERROR.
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
	/**
	 * A Type 3 tag on NFC-F at 212 kbit/s: PROTOCOL_T3T, frames on the
	 * Frame RF Interface with LEN first (NCI 2.0 sections 8.2.1.1,
	 * 8.2.1.2), found by an NFC_F_PASSIVE_POLL_MODE discovery with the
	 * parameters of Table 72, answering RF_T3T_POLLING_CMD through its
	 * @c sensf hook.
	 */
	NFCS_NCI_EMUL_RF_T3T,
	/**
	 * An ISO-DEP card on NFC-B: PROTOCOL_ISO_DEP, found by an
	 * NFC_B_PASSIVE_POLL_MODE discovery with the parameters of Table 70 (its
	 * @c sensb_res), activated on the ISO-DEP RF Interface with the ATTRIB
	 * Response of Table 96 (its @c attrib_res), APDUs through the controller as
	 * for NFCS_NCI_EMUL_RF_ISO_DEP.
	 */
	NFCS_NCI_EMUL_RF_ISO_DEP_B,
	/**
	 * A Type 5 tag on NFC-V: PROTOCOL_T5T, found by an NFC_V_PASSIVE_POLL_MODE
	 * discovery with the parameters of Table 74 (its @c res_flag, @c dsfid and,
	 * as @c nfcid1 of 8 bytes, its UID in the order of INVENTORY_RES), frames
	 * on the Frame RF Interface from REQ_FLAG on (NCI 2.0 section 8.2.1).
	 */
	NFCS_NCI_EMUL_RF_T5T,
	/**
	 * A target on NFC-B the controller found no protocol for: found as
	 * NFCS_NCI_EMUL_RF_ISO_DEP_B is, with the parameters of Table 70 (its
	 * @c sensb_res), but PROTOCOL_UNDETERMINED (Table 133, section 8.2.4.2) and
	 * activated on the Frame RF Interface, the default mapping (section 6.2),
	 * with no Activation Parameters (section 8.2.3.2); frames from the payload
	 * on, the CRC_B left to the controller (section 8.2.1).
	 */
	NFCS_NCI_EMUL_RF_FRAME_B,
};

/** Bytes of SENSB_RES Response, from its byte 2 on (NCI 2.0 Table 70): 11 or 12. */
#define NFCS_NCI_EMUL_RF_SENSB_RES_MAX 12U

/** Bytes of the UID of an NFC-V target (NCI 2.0 Table 74). */
#define NFCS_NCI_EMUL_RF_V_UID_LEN 8U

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
	/**
	 * NFCS_NCI_EMUL_RF_T3T: bytes 2 to 17 of the SENSF_RES it answers the
	 * controller's discovery with, NFCID2 first (NCI 2.0 Table 72), 16
	 * bytes.
	 */
	uint8_t sensf_res[16];
	/**
	 * NFCS_NCI_EMUL_RF_ISO_DEP_B: SENSB_RES Response, bytes 2 on, NFCID0
	 * first (NCI 2.0 Table 70), @c sensb_res_len of them, 11 or 12.
	 */
	uint8_t sensb_res[NFCS_NCI_EMUL_RF_SENSB_RES_MAX];
	uint8_t sensb_res_len;
	/**
	 * NFCS_NCI_EMUL_RF_ISO_DEP_B: the ATTRIB Response (NCI 2.0 Table 96),
	 * @c attrib_res_len bytes, at most NFCS_NCI_EMUL_RF_RATS_MAX.
	 */
	uint8_t attrib_res[NFCS_NCI_EMUL_RF_RATS_MAX];
	uint8_t attrib_res_len;
	/** NFCS_NCI_EMUL_RF_T5T: RES_FLAG and DSFID of INVENTORY_RES (NCI 2.0 Table 74). */
	uint8_t res_flag;
	uint8_t dsfid;
	/**
	 * NFCS_NCI_EMUL_RF_T3T: the SENSF_REQ of an RF_T3T_POLLING_CMD,
	 * @p req its bytes 2 to 5 (SC, RC, TSN; NCI 2.0 Table 93). Fills
	 * @p res with bytes 2 to 17 or 19 of its SENSF_RES and returns their
	 * number, 16 or 18; 0 for no answer. Optional: NULL answers no poll.
	 */
	size_t (*sensf)(void *ctx, const uint8_t req[4], uint8_t *res, size_t cap);
	void *ctx;
};

/** Commands one reader sends. Test sizing. */
#define NFCS_NCI_EMUL_RF_READER_CMDS_MAX 8U

/** Longest answer of the host a reader keeps. Test sizing. */
#define NFCS_NCI_EMUL_RF_READER_RSP_MAX 260U

/** Longest activation parameter of a reader (RATS PARAM, or ATTRIB from byte 2). Test sizing. */
#define NFCS_NCI_EMUL_RF_READER_ACT_MAX 16U

/** What a reader does after the host's answer to its last command. */
enum nfcs_nci_emul_rf_reader_end {
	/** Nothing: the card stays activated. */
	NFCS_NCI_EMUL_RF_READER_STAY,
	/** S(DESELECT): RF_DEACTIVATE_NTF, Sleep Mode, Endpoint_Request. NCI 2.0 8.3.3.3. */
	NFCS_NCI_EMUL_RF_READER_DESELECT,
	/** Field off: RF_DEACTIVATE_NTF, Discovery, RF_Link_Loss. NCI 2.0 5.2.6. */
	NFCS_NCI_EMUL_RF_READER_FIELD_OFF,
	/** As FIELD_OFF, but right after its last command, before the host answers it. */
	NFCS_NCI_EMUL_RF_READER_LEAVE,
	/**
	 * The controller deactivates on its own to RFST_IDLE: RF_DEACTIVATE_NTF, Idle Mode,
	 * RF_Link_Loss. Outside NCI 2.0 section 5.2.6, which gives a controller in Listen Mode
	 * only Sleep and Discovery of its own: a controller that does not keep to it.
	 */
	NFCS_NCI_EMUL_RF_READER_IDLE,
};

/** One command of a reader, an APDU. */
struct nfcs_nci_emul_rf_apdu {
	const uint8_t *data;
	uint16_t len;
};

/** A remote reader for the listen side. The pointers stay valid while it runs. */
struct nfcs_nci_emul_rf_reader {
	/** RF Technology: 0x00 NFC-A, 0x01 NFC-B. NCI 2.0 Table 130. */
	uint8_t tech;
	/**
	 * Activation Parameters as the controller reports them: NFC-A the RATS
	 * PARAM byte (Table 98); NFC-B the ATTRIB command from its byte 2
	 * (Table 99).
	 */
	uint8_t act[NFCS_NCI_EMUL_RF_READER_ACT_MAX];
	uint8_t act_len;
	/** Its commands, sent one after the other answer; 0 to READER_CMDS_MAX. */
	const struct nfcs_nci_emul_rf_apdu *cmds;
	uint8_t count;
	enum nfcs_nci_emul_rf_reader_end end;
};

/** What happened to the reader. */
struct nfcs_nci_emul_rf_reader_state {
	/** The controller activated the card for it. */
	uint32_t activations;
	/** Answers of the host kept. */
	uint8_t answers;
	/** Its last command answered and its end done. */
	bool done;
	/** Why the controller did not serve it, at the last try; NULL if it did. */
	const char *refused;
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
	/** RF_T3T_POLLING_CMD received, and those answered with STATUS_OK. */
	uint32_t t3t_poll_cmds;
	uint32_t t3t_poll_ok;
	/** RF_SET_LISTEN_MODE_ROUTING_CMD received. */
	uint32_t routing_cmds;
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
	/* nfcs_nci_emul_rf_link_loss_before_deactivate() is armed. */
	bool loss_before_deact;
	/* Milliseconds after an RF_DEACTIVATE_RSP in which a discovery does not poll; 0 for none.
	 */
	uint32_t discover_floor_ms;
	/*
	 * Uptime tick before which an RF_DISCOVER_CMD does not poll (the last
	 * RF_DEACTIVATE_RSP plus discover_floor_ms); 0 for none.
	 */
	int64_t discover_floor_end;
	/* The discovery runs, but polling is not executed (see above). */
	bool no_polling;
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
	/* Listen side. */
	bool poll_a;
	/* NFC_F_PASSIVE_POLL_MODE in the discovery. */
	bool poll_f;
	/* NFC_B_PASSIVE_POLL_MODE and NFC_V_PASSIVE_POLL_MODE in the discovery. */
	bool poll_b;
	bool poll_v;
	/* Listen modes of RF_DISCOVER_CMD, a bit per RF Technology (Table 130). */
	uint8_t listen_techs;
	uint8_t isodep_listen_intf;
	bool route_isodep;
	uint8_t route_techs;
	bool pend_isodep;
	uint8_t pend_techs;
	uint16_t pend_size;
	bool pend_bad;
	struct nfcs_nci_emul_rf_reader reader;
	bool reader_armed;
	uint8_t reader_next;
	struct nfcs_nci_emul_rf_reader_state reader_st;
	uint16_t reader_len[NFCS_NCI_EMUL_RF_READER_CMDS_MAX];
	uint8_t reader_rsp[NFCS_NCI_EMUL_RF_READER_CMDS_MAX][NFCS_NCI_EMUL_RF_READER_RSP_MAX];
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
 * @brief A rule of a chip: an RF_DISCOVER_CMD sent less than @p ms milliseconds
 * after an RF_DEACTIVATE_RSP is answered STATUS_OK and does not poll. Default
 * 0, none; the rule of a controller is given again after every
 * nfcs_nci_emul_rf_restart().
 *
 * @param emul The controller.
 * @param ms   The floor.
 */
void nfcs_nci_emul_rf_discover_floor(struct nfcs_nci_emul *emul, uint32_t ms);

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

/**
 * @brief Once: the link is lost just before the next RF_DEACTIVATE_CMD is
 * taken in RFST_POLL_ACTIVE, as nfcs_nci_emul_rf_link_loss() does, so that
 * its RF_DEACTIVATE_NTF goes out ahead of the response and the command is
 * answered from RFST_DISCOVERY (response only, RFST_IDLE; NCI 2.0 section
 * 5.2.2).
 */
void nfcs_nci_emul_rf_link_loss_before_deactivate(struct nfcs_nci_emul *emul);

/**
 * @brief Start a reader: it is served at once when the controller listens
 * as it needs, or as soon as it does (see the listen side above).
 *
 * @retval 0, or -EINVAL for a technology, command count or activation length out of range.
 */
int nfcs_nci_emul_rf_reader_start(struct nfcs_nci_emul *emul,
				  const struct nfcs_nci_emul_rf_reader *reader);

/** @brief What happened to the reader started last. */
void nfcs_nci_emul_rf_reader_state(struct nfcs_nci_emul *emul,
				   struct nfcs_nci_emul_rf_reader_state *st);

/**
 * @brief The host's answer to command @p index of the reader.
 *
 * @retval 0, -ENOENT if none came, -ENOMEM if @p cap is too small.
 */
int nfcs_nci_emul_rf_reader_answer(struct nfcs_nci_emul *emul, uint8_t index, uint8_t *buf,
				   size_t cap, size_t *len);

/** @brief RF state: 0 RFST_IDLE, 1 DISCOVERY, 2 W4_HOST_SELECT, 3 POLL_ACTIVE. */
uint8_t nfcs_nci_emul_rf_state(struct nfcs_nci_emul *emul);

/** RF states nfcs_nci_emul_rf_state() returns. NCI 2.0 section 5.2. */
enum nfcs_nci_emul_rf_state {
	NFCS_NCI_EMUL_RFST_IDLE,
	NFCS_NCI_EMUL_RFST_DISCOVERY,
	NFCS_NCI_EMUL_RFST_W4_HOST_SELECT,
	NFCS_NCI_EMUL_RFST_POLL_ACTIVE,
	NFCS_NCI_EMUL_RFST_LISTEN_ACTIVE,
	NFCS_NCI_EMUL_RFST_LISTEN_SLEEP,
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

/**
 * CORE_RESET_CMD with Reset Type 0x01: the listen mapping and the routing
 * table are lost (NCI 2.0 section 4.1; they are configuration).
 */
void nfcs_nci_emul_rf_config_reset(struct nfcs_nci_emul *emul);

#ifdef __cplusplus
}
#endif

#endif /* NFC_STACK_NCI_EMUL_RF_H_ */

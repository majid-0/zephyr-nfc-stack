/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum NCI 2.0 sections 5.2, 6.1.1, 6.2, 7.1-7.3, 8.2, 8.3, Tables 20, 24, 48, 49,
 *          66-68, 77-81, 95, 97, 129-134, 139; NFC Forum Digital Protocol 2.3 (2021-08-03)
 *          section 6.9 (SLP_REQ, Table 21), Table 17 (nfcid10) and Table 114 (FWT);
 *          NFC Forum Type 4 Tag Operation 3.0 (2014-01-23) sections 4.2.1, 4.2.2, Tables 2, 3;
 *          NCI 2.0 sections 4.3, 5.2.6, 5.2.7, 6.1.8, 6.1.9, 6.1.12, 6.3, 8.3.3, Tables 10, 33-37,
 *          42, 43, 50-55, 59, 98, 99, 116, 130, 132 (listen side); Digital Protocol 2.3
 *          section 7.6.2, Tables 30, 31 (Protocol Info); NCI 2.0 section 4.1 (CORE_RESET_CMD
 *          starts the controller's reset procedure); NCI 2.0 sections 8.2.1.1, 8.3.2.2, Tables 8,
 *          70, 74, 96, 131, 133 (NFC-B and NFC-V in Poll Mode); NFC Forum Type 5 Tag 1.0
 *          Table 15 (request flags)
 */

/**
 * @file
 * @brief The NCI backend: struct nfcs_backend_api over the NCI core, for
 * any NFC controller with an NCI 2.0 chip part.
 *
 * Internal to the stack. The controller runs discovery, collision
 * resolution, activation and, on the ISO-DEP RF Interface, the ISO-DEP
 * protocol; the backend tells it what to do with NCI commands sent through
 * nfcs_nci_cmd() and reads what it reports with nfcs_nci_wait_msg()
 * (nci.h). It names no chip: what differs from one controller to the next
 * is read from the chip part's struct nfcs_nci_chip_desc (the fields
 * marked "Backend") and from the controller's own CORE_INIT_RSP.
 *
 * Scope: poll, NFC-A at 106 kbit/s, and NFC-B, NFC-F and NFC-V below. A Type 2 tag (PROTOCOL_T2T)
 * on the Frame RF Interface, an ISO-DEP card (PROTOCOL_ISO_DEP) on the ISO-DEP RF Interface, and a
 * target on a vendor RF interface that the chip part declares. NFC-F, when asked for
 * (NFC_F_PASSIVE_POLL_MODE at the controller's PF_BIT_RATE, Table 27): a Type 3 tag (PROTOCOL_T3T)
 * on the Frame RF Interface, its identifier the NFCID2 of Table 72, exchanges carrying a command
 * and an answer without LEN, which the backend adds and takes off (the data messages carry it,
 * sections 8.2.1.1, 8.2.1.2), and Type 3 polling (t3t_poll()); released with SLEEP as with DROP,
 * NFC-F having no sleep state (chosen, as the digital backend does), and never on the sleep list.
 * NFC-B, when asked for (NFC_B_PASSIVE_POLL_MODE, Table 66): an ISO-DEP card on the ISO-DEP RF
 * Interface, its identifier its NFCID0, its SENSB_RES (Table 70) and ATTRIB Response (Table 96) in
 * the event; released with SLEEP as with DROP (the controller deselects the card, section
 * 8.3.2.3). An NFC-B device the controller found no protocol for (PROTOCOL_UNDETERMINED,
 * Table 133) is reported with NFCS_PROTO_NONE, its NFCID0 and SENSB_RES in the event, activated on
 * the Frame RF Interface (the default mapping, section 6.2); its exchanges are Frame RF Interface
 * data, the controller adding and checking the CRC_B (section 8.2.1), at most the Max Data Packet
 * Payload Size of the activation (CHOSEN: as for a Type 2 tag); released with SLEEP as with DROP.
 * NFC-B is polled without the ISO-DEP RF Interface too: only such devices are reported then.
 * NFC-V, when asked for
 * (NFC_V_PASSIVE_POLL_MODE): a Type 5 tag (PROTOCOL_T5T) on the Frame RF
 * Interface, its identifier its UID as INVENTORY_RES carries it (Table 74);
 * an exchange carries the request from its REQ_FLAG on and the answer from
 * its response flags on, the backend setting High Data Rate and clearing
 * Single Subcarrier in the request (section 8.2.1.1), at most
 * 64 octets (the Max NFC-V RF Frame Size Table 8 guarantees); released with SLEEP as with DROP,
 * NFC-V having no sleep state here. Also a target on a
 * vendor RF interface (struct nfcs_nci_vendor_intf of nci.h: a proprietary RF Protocol mapped to a
 * proprietary RF Interface, NCI 2.0 Tables 133, 134). No other protocol: a target of any other
 * protocol is deactivated and not reported. Listen: host card emulation of an ISO-DEP card on NFC-A
 * and NFC-B over the ISO-DEP RF Interface (Listen, below). Not done here: the Type 2 error recovery
 * of Digital Protocol 2.3 section 12.6 (a damaged, refused or missing answer is returned as it is,
 * the command is not sent again).
 *
 * Vendor RF interfaces. The backend knows of them only what the chip part's
 * description gives: the protocol and interface values, and the functions
 * that build and read their data messages. It reports such a target with
 * NFCS_PROTO_VENDOR and the two values (stack.h), sends each raw exchange
 * and each vendor primitive as one data message and takes one data message
 * as its answer. One request at a time: after a request got no answer at
 * all within its timeout (no data message and no CORE_INTERFACE_ERROR_NTF),
 * the answer is owed, and every exchange and primitive
 * returns -EPROTO and sends nothing until the target is released.
 *
 * Run context. No thread of its own: everything runs inside the ops, in
 * the caller's thread (the core guarantees one at a time). Only abort()
 * may come from another thread or an interrupt; it calls nfcs_nci_abort()
 * and nothing else. Every op that talks to the controller blocks; each
 * states its bound below.
 *
 * Cancel. abort() makes every blocked call of the NCI core return
 * -ECANCELED, and every later one, until stop() clears it. A blocked op
 * then returns -ECANCELED. An op that the controller already answered in
 * part (a command whose response is owed, a data message whose answer is
 * still to come) leaves that to stop() and to the next nfcs_nci_init().
 *
 * Power (the rule of rf.h, "Power"). A session runs from
 * discovery_start() to stop(). discovery_start() takes one runtime PM
 * reference on the controller (nfcs_power_get(), the core's one helper),
 * which resumes it, and brings the controller to RFST_IDLE, initialised, one
 * of two ways:
 * - After a power loss (VEN low, the chip's state is gone), a start or a stop
 *   that left the RF state unknown, or a reset the controller made itself:
 *   nfcs_nci_init(), that is hard reset, CORE_RESET, CORE_INIT and the chip
 *   part's vendor_init(), then the commands of the op.
 * - After a stop that left the controller powered, initialised and in
 *   RFST_IDLE (nfcs_nci_ready()), as without runtime PM: no hard reset and no
 *   CORE_RESET_CMD, since a reset starts the controller's reset procedure
 *   (NCI 2.0 section 4.1), with its clock, for no gain. The backend keeps
 *   what the last initialisation reported (RF interfaces, features, routing
 *   table size) and uses it; the commands of the op follow. The explicit
 *   reset after a fault (stop() after fault(), below) always resets.
 * While the session runs the backend tells the chip part its state through
 * nfcs_nci_session_state(), once for each change: DISCOVERY is
 * NFCS_NCI_SESSION_DISCOVERING; CANDIDATES, SELECTING, ACTIVE and SLEPT are
 * NFCS_NCI_SESSION_TARGET; LISTEN is NFCS_NCI_SESSION_LISTENING; LISTEN_ACTIVE is
 * NFCS_NCI_SESSION_CARD_ACTIVE. The chip part sets its power mode for it
 * (its driver header says which mode each state gets); LISTENING is reported in
 * RFST_IDLE, before the listen discovery, and again after the reset that follows
 * a listen configuration write, which puts the chip back as it boots. stop() deactivates RF (field
 * off, RFST_IDLE), ends the session on the controller with nfcs_nci_session_end() (the chip part
 * gives its saving mode back where the device stays powered), and gives the
 * reference back at once (nfcs_power_put_now()), so that the controller is
 * in its lowest-power mode when stop() returns. A start that fails after the
 * get ends the same way, and the next start then initialises the controller.
 * With runtime PM the chip part then powers the controller down, and the
 * next start brings it up from a reset; without it the controller stays
 * initialised in RFST_IDLE with its field off (NCI 2.0 section 5.2.1). With
 * CONFIG_NFC_STACK_NCI_TRACE the get and the put are traced with the device's
 * PM state after them.
 *
 * States (@c state), and the RF state of NCI 2.0 section 5.2 each matches:
 *
 * | State      | RF state (NCI 2.0 5.2)   | Entered by                          |
 * |------------|--------------------------|-------------------------------------|
 * | IDLE       | RFST_IDLE, or not set up | definition, stop()                  |
 * | DISCOVERY  | RFST_DISCOVERY           | discovery_start(), deactivate()     |
 * | CANDIDATES | RFST_W4_HOST_SELECT      | wait_event() reporting DISCOVERED   |
 * | SELECTING  | RFST_W4_HOST_SELECT      | select()                            |
 * | ACTIVE     | RFST_POLL_ACTIVE         | wait_event() reporting ACTIVATED    |
 * | SLEPT      | RFST_W4_HOST_SELECT      | deactivate() with NFCS_RELEASE_SLEEP|
 *
 * Manual selection. With NFCS_DISCOVERY_SELECT_MANUAL (stack.h) wait_event() reports
 * DISCOVERED, with a count of 1 or more, and never ACTIVATED before select(), so
 * that an application sees one shape. Several targets are the controller's
 * RF_DISCOVER_NTF series and the choice is RF_DISCOVER_SELECT_CMD (NCI 2.0 sections
 * 5.2.3, 7.2, 7.3). One target is activated by the controller itself, with no
 * series (RF_INTF_ACTIVATED_NTF in RFST_DISCOVERY, sections 5.2.2, 7.3): it is held
 * as a list of one, with its one protocol, and a select() of index 0 with that
 * protocol sends nothing and lets the next wait_event() hand it out. A choice not
 * made by the next wait_event() returns the controller to discovery: RF_DEACTIVATE_CMD
 * (Idle Mode) from RFST_W4_HOST_SELECT, RF_DEACTIVATE_CMD (Discovery) and its
 * notification from the held activation (RFST_POLL_ACTIVE, section 5.2.5). A target
 * the controller activated whose protocol or interface is not reported is
 * deactivated as in automatic mode and is not listed.
 *
 * Restart. Where the controller waits for the host to select a target
 * (RFST_W4_HOST_SELECT) and the backend has none to report, it sends
 * RF_DEACTIVATE_CMD (Idle Mode) and RF_DISCOVER_CMD again (NCI 2.0 section
 * 5.2.4: from that state a deactivation goes to RFST_IDLE whatever its
 * type), and so is back in DISCOVERY.
 *
 * The floor. A controller may not poll for an RF_DISCOVER_CMD sent soon after the
 * response to an RF_DEACTIVATE_CMD; the chip part gives the least time in the
 * description's rf_discover_floor_ms (nci.h; 0 for none). The backend keeps it where
 * every discovery after a deactivation starts, in the one place that sends
 * RF_DISCOVER_CMD (Restart, the return to discovery, sleep, deactivate,
 * reactivate, field reset): it waits out what is left, in the caller's thread
 * and without regard to abort(), so each of those ops lasts up to that time
 * longer than the bounds below say. A session start that resets the controller
 * waits for none; one that finds it still initialised in RFST_IDLE (Power) waits
 * out what is left of the floor of the deactivation of the stop before.
 *
 * The sleep list. NFCS_RELEASE_SLEEP (stack.h) keeps a target from being
 * reported again while it stays in the field, but the controller switches
 * its field off between discovery periods (NCI 2.0 section 7.1, Idle
 * Duration), and a target woken by the next period answers again. So the
 * backend remembers the NFCID1 of every target released with SLEEP (at
 * most NFCS_NCI_BACKEND_SLEPT_MAX, the oldest dropped first) and how long
 * the controller has been discovering since it last reported it. Only time
 * spent in DISCOVERY inside wait_event() counts: while another target is
 * active, or no thread waits, the controller does not poll. A remembered
 * target that the controller reports again is not reported: its time is
 * set back to 0, and it is deactivated (an activated one with
 * RF_DEACTIVATE_CMD, Discovery) or left out of the candidates. A target in
 * the field is reported by the controller at least once per discovery
 * period (discovery_period_ms of the description); one not reported for
 * NFCS_NCI_BACKEND_SLEPT_FORGET_PERIODS periods of discovering counts as
 * absent for a complete poll, and when it is reported after that it is
 * forgotten and reported. A single-size NFCID1 with nfcid10 08h
 * (random) or xFh (fixed, non-unique, Digital 2.3 Table 17) is not
 * remembered. NFCS_RELEASE_DROP remembers nothing; stop() forgets all.
 *
 * Listen. discovery_start() with a profile (cfg->listen; include/nfc_stack/ce.h)
 * makes the controller answer a reader as an ISO-DEP card, on NFC-A alone for
 * a profile on NFC-A, on NFC-B alone for one on NFC-B (chosen: listening on
 * both, the controller answered a reader's NFC-B poll for an NFC-A card and the
 * reader's NFC-A session then failed; doc/status.md); the controller runs
 * collision resolution, RATS or ATTRIB and the ISO-DEP blocks, and the host
 * sees one command APDU per data message and sends one response APDU per data
 * message (NCI 2.0 section 8.3.3). A profile on NFC-A gives the NFC-A identity
 * (its struct nfcs_listen_a), LA_BIT_FRAME_SDD with the NFCID1 size bits its
 * nfcid1_len gives beside its SDD bits (Digital 2.3 Table 10; chosen: NCI 2.0
 * Table 33 gives the host b4-b0 only, and a controller does not form the size
 * bits itself), and LI_A_RATS_TC1 with DID offered (Table 43), as the stack's
 * own ISO-DEP sends TC(1) (ce.h), and LI_A_RATS_TB1 the TB(1) its struct
 * nfcs_ce_ats states, as given (Table 42; no FWI floor: the controller keeps
 * its own reply time, chosen). Where it states none LI_A_RATS_TB1 is neither
 * read nor written: the controller keeps what it holds, a TB(1) an earlier
 * card wrote included (no default to go back to: its manual gives 04h,
 * the controller has presented 40h). The Listen B parameters, not listened on, still
 * go back to their defaults so that nothing of an NFC-B card started before
 * stays in the controller: LB_APPLICATION_DATA 00000000h and
 * LB_BIT_RATE 106 kbit/s as NCI 2.0 Table 35 gives them, LB_NFCID0, LB_SFGI and
 * the host's bits of LB_FWI_ADC_FO as the chip's description gives them
 * (listen_b_defaults, nci.h), left as they are when it gives none; only the
 * ISO-DEP bit of LB_SENSB_INFO is set. A profile on NFC-B gives LB_NFCID0 and
 * LB_APPLICATION_DATA, and from a Protocol Info it states (struct nfcs_listen_b)
 * LB_BIT_RATE (the highest divisor byte 1 offers either way, chosen; Digital
 * 2.3 Table 31, NCI 2.0 Table 132), the host's bits of LB_FWI_ADC_FO (byte 3:
 * FWI, b3 of ADC, DID; Table 37) and, with 4 bytes, LB_SFGI (b8-b5 of byte 4, as
 * the integer, chosen: Table 35 names the SFGI, not a byte of Protocol Info);
 * a field it does not state goes back to its default as above. Its Listen A
 * parameters and those of Listen ISO-DEP on NFC-A are neither read nor
 * written. A profile on NFC-A gives the ATS bytes of Listen ISO-DEP (NCI 2.0
 * section 6.1.12, Table 42; ce.h, Controller): LI_A_HIST_BY its historical
 * bytes, empty for a profile without any (a Type 4 tag included), and
 * LI_A_BIT_RATE the highest divisor its TA(1) offers either way (chosen;
 * Digital 2.3 Table 61, NCI 2.0 Table 132), 106 kbit/s for a profile without
 * a TA(1) of its own; the controller forms TA(1) from it and may lower it.
 * For a profile without either these are the defaults of Table 42 (empty,
 * 106 kbit/s), so that nothing of a card started before is presented.
 * Configuration writes are kept to what differs: a controller may store
 * every CORE_SET_CONFIG_CMD in non-volatile memory (config_nonvolatile of
 * its description), so the backend reads the parameters it needs with
 * CORE_GET_CONFIG_CMD, compares, and writes only those that differ, and
 * every start, poll or listen, resets with Reset Type 0x00 (Keep
 * Configuration, NCI 2.0 Table 5), so that a value written once stays: after
 * the first listen start, switching between reader and card mode writes
 * nothing. A parameter the controller does not have (STATUS_INVALID_PARAM,
 * NCI 2.0 section 4.3.2) is found by reading them one by one, and left out. Only the bits a
 * parameter gives the host are compared and written; the controller's own bits are written back as
 * read (NCI 2.0 Tables 34, 36, 43).
 *
 * | State         | RF state (NCI 2.0 5.2)               | Entered by                   |
 * |---------------|--------------------------------------|------------------------------|
 * | LISTEN        | RFST_DISCOVERY or RFST_LISTEN_SLEEP  | discovery_start(), the end of|
 * |               |                                      | an activation                |
 * | LISTEN_ACTIVE | RFST_LISTEN_ACTIVE                   | wait_event() reporting       |
 * |               |                                      | LISTEN_ACTIVATED             |
 *
 * Tap. set_tap() keeps the frame tap of stack.h. It is called with each
 * data message sent to the active target once the core has taken it (the
 * SLP_REQ of a release included), and with each data message that answers
 * one: on the Frame RF Interface without its Status octet, a short frame
 * with the bit count of its STATUS_OK_n_BIT, RF_FRAME_CORRUPTED as
 * NFCS_RF_RX_CRC_ERR; on the ISO-DEP and on a vendor RF interface the whole
 * message. A CORE_INTERFACE_ERROR_NTF or no answer gives no call.
 *
 * Logging: log module nfcs_l2_nci_backend, registered in nci_backend.c.
 * A debug line at every state change and every error return, with the
 * cause. Nothing is logged in abort().
 */

#ifndef NFC_STACK_NCI_BACKEND_H_
#define NFC_STACK_NCI_BACKEND_H_

#include <stdbool.h>
#include <stdint.h>

#include <zephyr/device.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/util.h>

#include "backend.h"
#include "nci.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Largest command of an ISO-DEP target, in bytes: a C-APDU with short length
 * fields, CLA INS P1 P2, Lc, 255 data bytes and Le (Type 4 Tag Operation 3.0
 * section 4.2.1, Table 2). CHOSEN: the ISO-DEP RF Interface chains as long a
 * message as the host sends (NCI 2.0 section 8.3.1.1), so its activation
 * parameters set no limit; the stack sends short length fields only. Also
 * caps.max_xfer.
 */
#define NFCS_NCI_BACKEND_APDU_MAX (4U + 1U + 255U + 1U)

/**
 * Largest message the backend takes from the controller, in bytes:
 * CONFIG_NFC_STACK_NCI_BACKEND_RX_BUF_SIZE (see there for its bounds). At
 * least 255, the longest Control Message payload (NCI 2.0 section 3.2), which
 * holds every notification the backend reads, and the longest Frame RF
 * answer, 254 bytes and its Status octet (NCI 2.0 section 8.2.1.2, Figure
 * 15). With ISO-DEP its default holds a command of a reader in listen, up to
 * NFCS_NCI_BACKEND_APDU_MAX, and the R-APDU of 256 data bytes, SW1 and SW2
 * (Type 4 Tag Operation 3.0 section 4.2.2, Table 3, a short Le of 00h). A
 * longer message is dropped and reported as too long.
 */
#define NFCS_NCI_BACKEND_RX_MAX ((size_t)CONFIG_NFC_STACK_NCI_BACKEND_RX_BUF_SIZE)

/**
 * Candidates one discovery holds: CONFIG_NFC_STACK_TARGETS_MAX (1 to 4, 4 by
 * default); a controller's further RF_DISCOVER_NTFs of one series are dropped.
 */
#define NFCS_NCI_BACKEND_CANDIDATES_MAX ((uint8_t)CONFIG_NFC_STACK_TARGETS_MAX)

/**
 * NFCID1s the sleep list holds. CHOSEN: room for more than the PA_DEVICES_LIMIT
 * of the controllers the stack has (2 or more), and not smaller whatever
 * CONFIG_NFC_STACK_TARGETS_MAX is, since NFCS_RELEASE_SLEEP needs it.
 */
#define NFCS_NCI_BACKEND_SLEPT_MAX 4U

/**
 * Discovery periods a remembered target may go unseen while it is still
 * taken to be in the field (file comment, the sleep list). CHOSEN: one
 * period of slack over the period in which the controller reports it.
 */
#define NFCS_NCI_BACKEND_SLEPT_FORGET_PERIODS 2U

/**
 * Longest wait for RF_ISO_DEP_NAK_PRESENCE_NTF, in ms. CHOSEN: longer than
 * the longest frame waiting time a card may ask for, FWI 14, 4096 x 2^14 fc =
 * 4.95 s (Digital Protocol 2.3 Table 114), which the controller waits for
 * the answer to its R(NAK).
 */
#define NFCS_NCI_BACKEND_PRESENCE_TIMEOUT_MS 5000U

/** Longest NFCID1, in bytes. NCI 2.0 Table 68. */
#define NFCS_NCI_BACKEND_NFCID1_MAX 10U

/**
 * tFIELD_OFF, Poll Mode, 5.1 ms: how long a field reset keeps the controller
 * in RFST_IDLE, without a field, before discovery again. Activity 2.3 Req
 * 7.1.1.1, Appendix C Table 26.
 */
#define NFCS_NCI_BACKEND_FIELD_RESET_US 5100U

/**
 * CHOSEN, not from a document: how long reactivate() waits for the
 * activation after RF_DISCOVER_SELECT_RSP; NCI 2.0 section 7.2 bounds it
 * nowhere. Beyond it the controller is taken to misbehave (-EIO).
 */
#define NFCS_NCI_BACKEND_REACTIVATE_TIMEOUT_MS 1000U

/**
 * CHOSEN, not from a document: how long t3t_poll() waits for
 * RF_T3T_POLLING_NTF after its response; NCI 2.0 section 8.2.2.2 bounds it
 * nowhere, and the SENSF_REQ itself lasts at most TDELAY + 16 slots, under
 * 6 ms (Digital 2.3 section 8.7.1). Beyond it the controller is taken to
 * misbehave (-EIO).
 */
#define NFCS_NCI_BACKEND_T3T_POLL_TIMEOUT_MS 1000U

/**
 * Longest data message the backend builds for a vendor RF interface, in
 * bytes. CHOSEN: one data packet, whose payload length is one octet (NCI 2.0
 * section 3.4.3).
 */
#define NFCS_NCI_BACKEND_VENDOR_MSG_MAX 255U

/** Backend states; see the table in the file comment. */
enum nfcs_nci_backend_state {
	NFCS_NCI_BE_IDLE,
	NFCS_NCI_BE_DISCOVERY,
	NFCS_NCI_BE_CANDIDATES,
	NFCS_NCI_BE_SELECTING,
	NFCS_NCI_BE_ACTIVE,
	NFCS_NCI_BE_SLEPT,
	NFCS_NCI_BE_LISTEN,
	NFCS_NCI_BE_LISTEN_ACTIVE,
};

/**
 * An activation the controller made by itself, which manual discovery holds as a
 * list of one (file comment, Manual selection): what on_activated() needs to hand
 * it out after select().
 */
struct nfcs_nci_backend_held {
	/** RF Interface of the activation. NCI 2.0 Table 78. */
	uint8_t intf;
	/** Max Data Packet Payload Size of the activation. NCI 2.0 Table 78. */
	uint8_t max_payload;
	/** The RATS Response of an ISO-DEP activation; zero otherwise. */
	struct nfcs_iso_dep_params ats;
};

/** Constant part of an NCI backend. */
struct nfcs_nci_backend_config {
	/** The NCI controller: a chip part's device (nci.h, Instance). */
	const struct device *dev;
};

/** One remote NFC endpoint of an RF_DISCOVER_NTF series or of an activation. */
struct nfcs_nci_backend_cand {
	/** RF Discovery ID. NCI 2.0 Table 67. */
	uint8_t disc_id;
	/** RF Protocol. NCI 2.0 Table 133. */
	uint8_t protocol;
	/**
	 * NFCID1, nfcid10 first (NCI 2.0 Table 68); of an NFC-F target its
	 * NFCID2, bytes 2 to 9 of its SENSF_RES (Table 72).
	 */
	uint8_t nfcid1[NFCS_NCI_BACKEND_NFCID1_MAX];
	/** Bytes of @c nfcid1: 4, 7 or 10; 8 for an NFCID2. */
	uint8_t nfcid1_len;
	/**
	 * The technology it was found with: NFCS_TECH_A, _B, _F or _V (NCI 2.0
	 * Table 131), an enum nfcs_tech. Of an NFC-B target the identifier is its
	 * NFCID0, the first 4 octets of its SENSB_RES; of an NFC-V target its UID,
	 * 8 octets in the order of INVENTORY_RES (NCI 2.0 Table 74).
	 */
	uint8_t tech;
	/** SENS_RES Response, byte 1 first. NCI 2.0 Table 68. */
	uint8_t sens_res[2];
	/** SEL_RES Response; 0 when the controller gave none. NCI 2.0 Table 68. */
	uint8_t sel_res;
	/** NFC-B: SENSB_RES Response, byte 2 on, @c sensb_res_len octets. NCI 2.0 Table 70. */
	uint8_t sensb_res[NFCS_NFCB_SENSB_RES_MAX];
	uint8_t sensb_res_len;
	/**
	 * NFC-B on the ISO-DEP RF Interface: the ATTRIB Response of the activation
	 * (NCI 2.0 Table 96), cut to NFCS_NFCB_ATTRIB_RES_MAX octets.
	 */
	uint8_t attrib_res[NFCS_NFCB_ATTRIB_RES_MAX];
	uint8_t attrib_res_len;
	/** Reported in the last DISCOVERED and not yet selected or put to sleep. */
	bool open;
	/**
	 * An activation whose technology and RF Protocol this backend does not report
	 * together: not a target of it. Apart from @c protocol, which can be
	 * PROTOCOL_UNDETERMINED (0x00, NCI 2.0 Table 133) on NFC-B.
	 */
	bool foreign;
};

/** One NFCID1 of the sleep list. */
struct nfcs_nci_backend_slept {
	uint8_t nfcid1[NFCS_NCI_BACKEND_NFCID1_MAX];
	uint8_t nfcid1_len;
	/** Time spent discovering, in ms, since the controller last reported it. */
	uint32_t absent_ms;
};

/** Mutable part of an NCI backend. Private to the backend. */
struct nfcs_nci_backend_data {
	/** An enum nfcs_nci_backend_state. */
	uint8_t state;
	/**
	 * In DISCOVERY: the controller deactivated the active target on its own
	 * to RFST_IDLE; deactivate() sends RF_DISCOVER_CMD, stop() sends nothing.
	 */
	bool rf_idle;
	/** The backend holds one runtime PM reference on the controller. */
	bool pm_held;
	/** The controller of the session; set with the reference. */
	const struct device *dev;
	/**
	 * The last session state told to the chip part in this session, as the
	 * enum nfcs_nci_session_state value plus 1; 0 for none yet.
	 */
	uint8_t reported;
	/**
	 * @c info is what the last initialisation reported, and the controller
	 * has been left in RFST_IDLE since: by that initialisation, or by a stop
	 * whose deactivation succeeded. False after a start, a stop or a fault
	 * that left the RF state unknown. A start needs no reset and initialisation
	 * only while this holds and nfcs_nci_ready() is true.
	 */
	bool idle_ok;
	/** What the last initialisation reported; valid while @c idle_ok. */
	struct nfcs_nci_info info;
	/** The controller lists the ISO-DEP RF Interface in CORE_INIT_RSP. */
	bool isodep_intf;
	/** The active target is on the ISO-DEP RF Interface. */
	bool isodep;
	/** Listening on NFC-B alone, not NFC-A; set by a listen start. */
	bool listen_b;
	/** Technologies discovery_start() was asked to poll: NFCS_TECH_BIT() values. */
	uint8_t poll_techs;
	/**
	 * The time before which no RF_DISCOVER_CMD goes out: the response to the last
	 * RF_DEACTIVATE_CMD plus the description's rf_discover_floor_ms (nci.h). Set by
	 * every RF_DEACTIVATE_CMD, reset at a session start; discover() waits it out.
	 */
	k_timepoint_t discover_not_before;
	/** discovery_start() was given NFCS_DISCOVERY_SELECT_MANUAL. */
	bool manual;
	/**
	 * CANDIDATES holds one activation the controller made by itself (RFST_POLL_ACTIVE,
	 * no RF_DISCOVER_NTF series): its list is @c cands[0] and @c held. Cleared by
	 * select(), by the return to discovery and by stop().
	 */
	bool held_valid;
	/** The held activation. */
	struct nfcs_nci_backend_held held;
	/**
	 * ISO-DEP: an exchange failed with -ETIMEDOUT, -EBADMSG or -EPROTO
	 * since the target was activated (xfer.h).
	 */
	bool isodep_broken;
	/**
	 * T2T: a SECTOR SELECT packet 1 was sent since the target was activated, so its
	 * sector is not known (the activation puts it in sector 0).
	 */
	bool t2t_ss_started;
	/** Entries of the description's vendor_intfs that were mapped: BIT(index). */
	uint8_t vnd_mapped;
	/** The vendor interface the active target is on; NULL for none. */
	const struct nfcs_nci_vendor_intf *vnd;
	/**
	 * Vendor interface: a request got no answer in time, which is still
	 * owed; nothing more is sent until the target is released.
	 */
	bool vnd_owed;
	/**
	 * What showed an -EIO, noted where it was raised, until fault() hands it
	 * on (backend.h); layer NFCS_FAULT_NONE when nothing is noted. Cleared by
	 * fault() and at the start of stop().
	 */
	struct nfcs_fault fault;
	/**
	 * fault() was called since the last stop: the controller is not
	 * trusted, and stop() resets it instead of deactivating RF. Set by
	 * fault() only; cleared by stop(), and by discovery_start(), which begins
	 * a new session after a start or a stop that failed.
	 */
	bool reset_owed;
	/**
	 * A data message awaits its answer: a CORE_INTERFACE_ERROR_NTF then is that
	 * exchange's error, not an unhandled notification.
	 */
	bool awaiting;
	/**
	 * CORE_GENERIC_ERROR_NTF and CORE_INTERFACE_ERROR_NTF that no op gave a
	 * meaning: each logged once, with its Status, and counted here.
	 */
	uint32_t unhandled_ntf;
	/** The Status of the last of them. */
	uint8_t unhandled_status;
	/**
	 * CORE_GENERIC_ERROR_NTF with a Status of the proprietary range (E0h to
	 * FFh, NCI 2.0 Table 129) in this session: information, whose meaning
	 * the controller's own documentation gives (its driver header). Reset at
	 * every session start.
	 */
	uint32_t vendor_ntf;
	/** The Status of the last of them. */
	uint8_t vendor_status;
	/** The frame tap of set_tap() (stack.h, nfcs_frame_tap); NULL for none. */
	nfcs_frame_tap tap;
	void *tap_user;
	/**
	 * Entries of @c cands from the last RF_DISCOVER_NTF series; emptied
	 * whenever the backend enters DISCOVERY, where a new series starts.
	 */
	uint8_t cand_count;
	/** Indexes in @c cands of the candidates reported, in the reported order. */
	uint8_t report[NFCS_NCI_BACKEND_CANDIDATES_MAX];
	/** Entries of @c report. */
	uint8_t report_count;
	/** Entries of @c slept, oldest first. */
	uint8_t slept_count;
	/** The active target, as reported. */
	struct nfcs_target target;
	/** The active target's NCI identity (its RF Discovery ID, protocol, NFCID1). */
	struct nfcs_nci_backend_cand active;
	/** Candidates of the last RF_DISCOVER_NTF series. */
	struct nfcs_nci_backend_cand cands[NFCS_NCI_BACKEND_CANDIDATES_MAX];
	/** The sleep list. */
	struct nfcs_nci_backend_slept slept[NFCS_NCI_BACKEND_SLEPT_MAX];
	/**
	 * Every message read from the controller; in listen also a command
	 * APDU of the reader. NFCS_NCI_BACKEND_RX_MAX bytes.
	 */
	uint8_t rx[NFCS_NCI_BACKEND_RX_MAX];
	/**
	 * Every response read from the controller: of the RF commands, whose
	 * payload is a Status, and of the listen configuration, up to 255 bytes
	 * (NCI 2.0 section 3.2), so it keeps its size.
	 */
	uint8_t rsp[NFCS_NCI_CTRL_PAYLOAD_MAX];
	/**
	 * The data message the backend builds for a target: a request of an NFC-F
	 * target (one length octet and up to 254 bytes) or of a vendor RF
	 * interface, one data packet at most (NCI 2.0 section 3.4.3). Used with
	 * or without a vendor tier, so it keeps its size.
	 */
	uint8_t vtx[NFCS_NCI_BACKEND_VENDOR_MSG_MAX];
};

/** The operations; every instance points at them. */
extern const struct nfcs_backend_api nfcs_nci_backend_api;

/**
 * @brief Define an NCI backend instance for an NCI controller.
 *
 * Defines `const struct nfcs_backend _name` (not static) with its config and
 * data in static storage. At file scope.
 *
 * @param _name Name of the backend object.
 * @param _dev  Expression for the controller's `const struct device *`.
 */
#define NFCS_NCI_BACKEND_DEFINE(_name, _dev) Z_NFCS_NCI_BACKEND_DEFINE(_name, _dev)

/** @cond INTERNAL_HIDDEN */
/* A second level, so that a macro given as @p _name is expanded before it is pasted onto. */
#define Z_NFCS_NCI_BACKEND_DEFINE(_name, _dev)                                                     \
	static const struct nfcs_nci_backend_config _name##_config = {.dev = (_dev)};              \
	static struct nfcs_nci_backend_data _name##_data;                                          \
	extern const struct nfcs_backend _name;                                                    \
	const struct nfcs_backend _name = {                                                        \
		.api = &nfcs_nci_backend_api,                                                      \
		.config = &_name##_config,                                                         \
		.data = &_name##_data,                                                             \
	}
/** @endcond */

/*
 * What each op does. Every op is thread only unless stated; none may be
 * called from an interrupt except abort(). "rsp" below is the response time
 * of the description, rsp_timeout_ms; every command waits at most that for
 * its response (nfcs_nci_cmd()), and the bound of a data message is that of
 * nfcs_nci_data_send(). Codes of the NCI core: -ECANCELED, -ETIMEDOUT,
 * -EMSGSIZE and -EAGAIN are returned as they are; any other failure of a
 * command or a read is -EIO (the controller did not behave; errors.h). A
 * Status of a response or of a CORE_INTERFACE_ERROR_NTF becomes the code of
 * nci_status_to_errno() (nci_backend.c, NCI 2.0 Table 129); only a Status the
 * table calls a chip fault is -EIO. Where an -EIO is raised with a cause, the
 * cause is noted (layer NFCS_FAULT_NCI, the cause, the Status as detail) for
 * fault() to hand on, and once fault() was called the stop that follows resets
 * the controller (hard reset, CORE_RESET) in place of deactivating RF. CORE_GENERIC_ERROR_NTF and
 * CORE_INTERFACE_ERROR_NTF that no op gives a meaning are logged once with
 * their Status and counted (unhandled_ntf); a CORE_GENERIC_ERROR_NTF with a
 * proprietary Status is counted per session instead, its last Status kept
 * (vendor_ntf, vendor_status).
 *
 * get_caps(be, caps)
 *   poll_techs NFC-A, -B, -F and -V (NFCS_TECH_MASK: NCI 2.0 gives a controller
 *   those four, and CORE_INIT_RSP lists none), listen_techs
 *   NFCS_TECH_BIT(NFCS_TECH_A) and NFCS_TECH_BIT(NFCS_TECH_B), max_xfer
 *   NFCS_NCI_BACKEND_APDU_MAX, max_targets the description's
 *   poll_devices_max, capped at NFCS_NCI_BACKEND_CANDIDATES_MAX. Touches
 *   nothing, does not block. Returns 0.
 *
 * discovery_start(be, cfg)
 *   IDLE only. The runtime PM reference (Power above), the reset and
 *   initialisation unless the controller is still initialised in RFST_IDLE,
 *   with Reset Type 0x00 (Keep Configuration: what a listen start wrote
 *   stays, Listen above);
 *   RF_DISCOVER_MAP_CMD with PROTOCOL_T2T to the
 *   Frame RF Interface, PROTOCOL_T3T when NFC-F is polled and PROTOCOL_T5T when
 *   NFC-V is polled, both to it too, and, when CORE_INIT_RSP lists the ISO-DEP RF
 *   Interface, PROTOCOL_ISO_DEP to it (NFC-A and NFC-B both), then each vendor RF interface of the
 *   description (at most NFCS_NCI_VENDOR_INTF_MAX, both values in 0x80 to
 *   0xFE) whose interface CORE_INIT_RSP lists, its protocol to it, all in
 *   Poll Mode only (NCI 2.0 section 6.2, Tables 48, 49); RF_DISCOVER_CMD
 *   with a configuration for each technology of cfg->poll_techs
 *   (NFC_A_, NFC_B_, NFC_F_, NFC_V_PASSIVE_POLL_MODE), each in every period
 *   (Table 66). -> DISCOVERY.
 *   Bound: that of nfcs_nci_init() and two waits of rsp.
 *   0          started.
 *   -EINVAL    @p cfg is NULL.
 *   -ENOTSUP   cfg->poll_techs is 0 or has a bit that is no technology
 *              (NFCS_TECH_MASK).
 *   With cfg->flags NFCS_DISCOVERY_SELECT_MANUAL the backend activates nothing by
 *   itself (Manual selection above).
 *   -ENODEV    the controller's device is not ready.
 *   -EBUSY     not IDLE.
 *   -ECANCELED cancelled.
 *   -EIO       the controller did not initialise or refused a command.
 *   On error the reference is given back and the state is IDLE.
 *
 *   With cfg->listen set (Listen above), IDLE only: the runtime PM reference,
 *   the reset and initialisation with Reset Type 0x00 unless the controller
 *   is still initialised in RFST_IDLE; CORE_GET_CONFIG_CMD, for a profile on
 *   NFC-A, of LA_BIT_FRAME_SDD (SENS_RES byte 1, b5-b1), LA_PLATFORM_CONFIG
 *   (byte 2, b4-b1), LA_SEL_INFO (b7 and b6 of SEL_RES), LA_NFCID1, the Listen
 *   B parameters below, LI_A_RATS_TC1 (b1 set: DID supported, as the
 *   stack's own ISO-DEP offers it; the controller runs ISO-DEP),
 *   LI_A_RATS_TB1 when the profile's ATS states one, LI_A_HIST_BY and
 *   LI_A_BIT_RATE (Listen above);
 *   for one on NFC-B of the Listen B parameters only:
 *   LB_SENSB_INFO (b0, ISO-DEP), LB_NFCID0, LB_APPLICATION_DATA, LB_SFGI,
 *   LB_FWI_ADC_FO (b7-b4, b2, b0) and LB_BIT_RATE, each with the value Listen
 *   above gives it, LB_NFCID0, LB_SFGI and LB_FWI_ADC_FO left out where it gives
 *   none (NCI 2.0 Tables 33-37, 42, 43, 138), then one CORE_SET_CONFIG_CMD of those that
 *   differ, and when it wrote any to a controller whose description says
 *   config_nonvolatile, nfcs_nci_init() with Reset Type 0x00 again so that
 *   they take effect (chosen: such a controller may apply a stored value at
 *   its next reset only); RF_DISCOVER_MAP_CMD with PROTOCOL_ISO_DEP to the
 *   ISO-DEP RF Interface in Listen Mode (Tables 48, 49);
 *   RF_SET_LISTEN_MODE_ROUTING_CMD with ISO-DEP to the DH-NFCEE in the Switched
 *   On state when CORE_INIT_RSP announces protocol-based routing,
 *   else NFC-A alone (NFC-B alone for a profile on NFC-B) to it when it
 *   announces technology-based routing, else none (NCI 2.0 section 6.3.2,
 *   Tables 10, 50-55, 59, 116); RF_DISCOVER_CMD with NFC_A_PASSIVE_LISTEN_MODE
 *   alone, or NFC_B_PASSIVE_LISTEN_MODE alone for a profile on NFC-B, every
 *   period (Tables 66, 131). -> LISTEN.
 *   Bound: twice that of nfcs_nci_init() and five waits of rsp (one of them
 *   config_rsp_timeout_ms of a non-volatile controller).
 *   On STATUS_INVALID_PARAM to CORE_GET_CONFIG_CMD the parameters are read
 *   one by one, and one the controller does not have is neither compared nor
 *   written (up to eleven more waits of rsp).
 *   -EINVAL    the profile has no identity of its technology, is on another
 *              technology than NFC-A or NFC-B, or states a Protocol Info of
 *              another length than 3 or 4 bytes.
 *   -ENOTSUP   cfg->poll_techs is set too; CORE_INIT_RSP lists no ISO-DEP RF
 *              Interface; the routing does not fit the Max Routing Table
 *              Size (NCI 2.0 section 6.3.2: smaller than it).
 *   -ENODEV, -EBUSY, -ECANCELED, -EIO as above; -EIO also for a Status other
 *   than STATUS_OK of CORE_GET_CONFIG_RSP or CORE_SET_CONFIG_RSP.
 *
 * wait_event(be, evt, timeout)
 *   Reads the controller's notifications until one gives an event, or until
 *   @p timeout (K_NO_WAIT and K_FOREVER allowed). evt->rx and evt->rx_cap
 *   are not used. By state:
 *   - DISCOVERY: RF_DISCOVER_NTF entries are kept (NCI 2.0 section 7.1,
 *     Tables 66, 68) until the last of the series (Notification Type 0 or
 *     1). Of those, the ones of protocol T2T, or ISO-DEP when mapped, on NFC-A
 *     whose NFCID1 is not remembered (sleep list), ISO-DEP or no protocol on NFC-B, T3T on
 *     NFC-F and T5T on NFC-V (each of a technology polled) are reported:
 *     DISCOVERED, count their number, -> CANDIDATES; none: Restart.
 *     RF_INTF_ACTIVATED_NTF (Table 78) of an NFC-A poll, a T2T target on the
 *     Frame RF Interface or an ISO-DEP target on the ISO-DEP RF Interface, not
 *     remembered, or of one of those NFC-B, NFC-F and NFC-V ones: ACTIVATED,
 *     -> ACTIVE; any other: RF_DEACTIVATE_CMD (Discovery) and the wait goes
 *     on. Technology parameters of an NFC-B or NFC-V target that report too
 *     few octets for Table 70 or 74 are -EIO. Other notifications and data
 *     messages are dropped.
 *     In manual discovery an RF_INTF_ACTIVATED_NTF not selected is held, not
 *     reported as ACTIVATED: DISCOVERED, count 1, -> CANDIDATES.
 *   - CANDIDATES (select() was not called): Restart, then as DISCOVERY; for a held
 *     activation RF_DEACTIVATE_CMD (Discovery) and its notification instead.
 *   - SELECTING a held activation: ACTIVATED, -> ACTIVE; nothing is read.
 *   - SELECTING: RF_INTF_ACTIVATED_NTF: ACTIVATED, -> ACTIVE.
 *     CORE_GENERIC_ERROR_NTF (DISCOVERY_TARGET_ACTIVATION_FAILED, NCI 2.0
 *     section 5.2.4): Restart, then as DISCOVERY.
 *   - SLEPT: the candidates of the last series not yet selected or put to
 *     sleep are reported again (DISCOVERED, -> CANDIDATES); none: Restart,
 *     then as DISCOVERY.
 *   A vendor protocol counts as T2T does above once it is mapped, and is
 *   reported when activated on its vendor interface.
 *   ACTIVATED fills target: tech NFCS_TECH_A, protocol NFCS_PROTO_T2T,
 *   NFCS_PROTO_ISO_DEP or NFCS_PROTO_VENDOR; tech NFCS_TECH_B with
 *   NFCS_PROTO_ISO_DEP (id the NFCID0, evt->nfcb the SENSB_RES and the ATTRIB
 *   Response), or NFCS_PROTO_NONE (id the NFCID0, evt->nfcb the SENSB_RES); NFCS_TECH_F with
 * NFCS_PROTO_T3T; NFCS_TECH_V with NFCS_PROTO_T5T (id the UID, max_xfer at most 64) (with
 * evt->vendor the two values; max_xfer the Max Data Packet Payload Size less the interface's
 *   xchg_overhead, and not reported when that leaves nothing), id the
 *   NFCID1 of Table 68, nfcid10 first; max_xfer for T2T the Max Data
 *   Packet Payload Size of the activation (octet 4, Table 78: one command,
 *   one data packet), for ISO-DEP NFCS_NCI_BACKEND_APDU_MAX. An
 *   RF_INTF_ACTIVATED_NTF too short for its own length fields is -EIO.
 *   Bound: @p timeout, plus the commands of a Restart or a deactivation
 *   (two waits of rsp each) for each target that is not reported.
 *   In LISTEN: RF_INTF_ACTIVATED_NTF of NFC_A_ or NFC_B_PASSIVE_LISTEN_MODE on
 *   the ISO-DEP RF Interface: LISTEN_ACTIVATED, -> LISTEN_ACTIVE; any other
 *   activation is not reported and its data are dropped (the controller ends
 *   it when the reader leaves, NCI 2.0 section 5.2.6). In
 *   LISTEN_ACTIVE: a data message is a command, LISTEN_DATA with it at
 *   evt->rx and its length in evt->rx_len, or evt->rx_overflow when it is
 *   longer than evt->rx_cap or than the backend holds (it is dropped and
 *   still wants its answer); RF_DEACTIVATE_NTF (the reader deselected the
 *   card or left, NCI 2.0 sections 5.2.6, 8.3.3.3): DEACTIVATED, -> LISTEN.
 *   One of Idle Mode in LISTEN or LISTEN_ACTIVE, with a reason that is not
 *   the host's (DH_Request, or DH request failed; Table 81), which section
 *   5.2.6 does not give a controller in Listen Mode: RF_DISCOVER_CMD as at
 *   the start, so that the card is heard again (section 5.2.1); its failure
 *   is the error returned. One with the host's reason answers a command of
 *   before: nothing is sent. Other messages, CORE_INTERFACE_ERROR_NTF included
 *   (the reader's protocol error, section 8.3.3.4; the reader recovers or
 *   leaves), are dropped.
 *   0          @p evt holds the event.
 *   -EAGAIN    @p timeout ended with nothing to report.
 *   -EBUSY     IDLE or ACTIVE.
 *   -ECANCELED cancelled.
 *   -EIO       the controller did not behave, or reset itself.
 *
 * candidates(be, out, cap, count)
 *   CANDIDATES only. The candidates reported, in the reported order: tech
 *   NFCS_TECH_A, _B, _F or _V as it was found; id the NFCID1 (the NFCID0 of an
 *   NFC-B target, the NFCID2 of an NFC-F one, the UID of an NFC-V one), nfca
 *   its SENS_RES and SEL_RES (NFC-A only; NCI 2.0 Table 68), nfcb its SENSB_RES
 *   (NFC-B only; Table 70), protocols the one bit of the protocol its RF Protocol
 *   maps to, as in ACTIVATED (NCI 2.0 Table 133). Only protocols the backend
 *   reports are listed, so none has no bit. At most @p cap are copied;
 *   *count is the number of candidates. Nothing is sent.
 *   0, -EBUSY (state).
 *
 * select(be, index, protocol)
 *   CANDIDATES only, @p index below the count reported, @p protocol the one
 *   that candidates() gives. RF_DISCOVER_SELECT_CMD with the candidate's RF
 *   Discovery ID, its protocol and its interface (Frame for T2T, ISO-DEP for
 *   ISO-DEP, its vendor interface for a vendor protocol; NCI 2.0 section 7.2,
 *   Table 77).
 *   -> SELECTING; the ACTIVATED event comes from wait_event(). Bound: one
 *   wait of rsp. A held activation (Manual selection) sends nothing.
 *   0, -EINVAL (@p index, or @p protocol is not the candidate's; nothing is
 *   sent), -EBUSY (state), -ECANCELED, -EIO (a Status other than STATUS_OK).
 *
 * exchange(be, xfer)
 *   ACTIVE only; -ENOTCONN otherwise (also for a target the controller
 *   deactivated on its own: RF_DEACTIVATE_NTF, any type, -> DISCOVERY).
 *   First every message the controller already offers is read and dropped
 *   (a late answer to an earlier exchange), a deactivation among them
 *   ending the call. The command goes out as one data message
 *   (nfcs_nci_data_send()). With NFCS_XFER_NO_RX the call returns then.
 *   - T2T, Frame RF Interface (NCI 2.0 section 8.2.1): the answer is a data
 *     message whose last octet is its Status. STATUS_OK: the bytes before
 *     it, rx_last_bits 0. STATUS_OK_n_BIT, one payload octet: a short frame
 *     of n bits in its low bits (section 8.2.1.2); with n = 4 and the low
 *     nibble Ah it is an ACK, rx_len 1, rx_last_bits 4, any other 4-bit
 *     value is a NACK, -EPROTO (as subsys/nfc_stack/tag/t2t.h wants
 *     them); other n: rx_len 1, rx_last_bits n. RF_FRAME_CORRUPTED:
 *     -EBADMSG. No answer within xfer->timeout: -ETIMEDOUT (the controller
 *     reports no error on this interface, section 8.2.3.4).
 *     Digital 2.3 Req 12.6.1.2, first option: after that timeout to a READ
 *     or WRITE the tag is activated again (reactivate() below) and the
 *     command sent once more, its result the call's result (a second
 *     timeout is -ETIMEDOUT); the tag is then in sector 0, so this is done
 *     only while no SECTOR SELECT packet 1 (C2h FFh) was sent since the
 *     target was activated: otherwise -ETIMEDOUT with nothing more sent,
 *     the sector being unknown. A failure of the activation is that of
 *     reactivate(): -EIO and -ECANCELED as they are, -ENOTCONN for a
 *     target that did not come back (released, discovery on). Any other
 *     command, and any other error, is not repeated. Bound: that of
 *     exchange() plus reactivate()'s and one exchange more.
 *   - ISO-DEP RF Interface (section 8.3.1): one APDU each way. After a
 *     failure (below) every exchange is -EPROTO and sends nothing until the
 *     target is released (xfer.h). NFCS_XFER_NO_RX is -EINVAL: an APDU is
 *     always answered. CORE_INTERFACE_ERROR_NTF on the Static RF Connection
 *     (Table 20, section 8.3.2.4): RF_TIMEOUT_EXCEPTION -ETIMEDOUT,
 *     RF_TRANSMISSION_EXCEPTION -EBADMSG, RF_PROTOCOL_EXCEPTION and
 *     RF_UNEXPECTED_DATA -EPROTO, any other Status -EIO. xfer->timeout is
 *     the budget of the whole answer: the controller answers every waiting
 *     time extension itself (section 8.3.2.4), so when it runs out the call
 *     returns -ETIMEDOUT and the session is failed; the answer that comes
 *     later is dropped, and release ends what the controller still does.
 *   - A vendor RF interface: NFCS_XFER_NO_RX is -EINVAL; while an answer
 *     is owed (file comment) -EPROTO, nothing sent. The command goes
 *     through the chip part's xchg_wrap() (-EMSGSIZE when it does not fit
 *     NFCS_NCI_BACKEND_VENDOR_MSG_MAX), the answering data message through
 *     its xchg_unwrap(), whose code is returned. No data message within
 *     xfer->timeout: -ETIMEDOUT, and the answer is owed.
 *   Bound: nfcs_nci_data_send() of the command, then xfer->timeout.
 *   0          the answer is in @p xfer.
 *   -EINVAL    @p xfer is NULL, or NO_RX on ISO-DEP.
 *   -ENOTCONN  no active target, or it was deactivated before or during
 *              the call.
 *   -EMSGSIZE  tx_len above the target's max_xfer (nothing sent), or the
 *              answer does not fit rx_cap (it is dropped; the target stays
 *              usable).
 *   -ETIMEDOUT, -EBADMSG, -EPROTO as above.
 *   -ECANCELED cancelled.
 *   -EIO       the controller did not behave: a data message with no Status
 *              octet, a short frame of more than one octet, an unknown
 *              Status, a credit that did not come back, a reset.
 *
 * send(be, tx, tx_len, timeout)
 *   LISTEN_ACTIVE: the response APDU as one data message
 *   (nfcs_nci_data_send(), whose bound it has; @p timeout is not used).
 *   0, -ECANCELED, -ENOTCONN (LISTEN: no reader activated the card, or the
 *   reader left before or during the call, -> LISTEN), -EIO. In any poll
 *   state -ENOTSUP.
 *
 * deactivate(be, mode)
 *   ACTIVE: with NFCS_RELEASE_DROP, RF_DEACTIVATE_CMD (Discovery) (NCI 2.0
 *   section 5.2.5, Table 80) -> DISCOVERY. With NFCS_RELEASE_SLEEP, on the
 *   Frame RF Interface (not on a vendor one, where a raw frame is not a
 *   request) first SLP_REQ (50h 00h, Digital 2.3 section 6.9,
 *   Table 21) as a data message with no answer: the host sends the
 *   deactivation commands of the Frame RF Interface itself (NCI 2.0 section
 *   8.2.3.3); then RF_DEACTIVATE_CMD (Sleep Mode), on the ISO-DEP RF
 *   Interface the controller deactivating the card (section 8.3.2.3), and
 *   its RF_DEACTIVATE_NTF is awaited for rsp: reason DH_Request -> SLEPT;
 *   "DH request failed due to error" (Table 81, the interface stays active,
 *   section 5.2.5): RF_DEACTIVATE_CMD (Discovery) -> DISCOVERY. The NFCID1
 *   goes on the sleep list either way. Not ACTIVE (the controller already
 *   deactivated the target): 0, nothing sent, whatever @p mode (with
 *   NFCS_RELEASE_FIELD_RESET no field reset either); from IDLE (an Idle Mode
 *   deactivation by the controller) discovery is started again with
 *   RF_DISCOVER_CMD. Messages left from the target are dropped. With
 *   NFCS_RELEASE_FIELD_RESET: RF_DEACTIVATE_CMD (Idle Mode) and its
 *   notification, RFST_IDLE, where the controller turns its field off (NCI
 *   2.0 section 5.2.1), for NFCS_NCI_BACKEND_FIELD_RESET_US, then
 *   RF_DISCOVER_CMD -> DISCOVERY; nothing goes on the sleep list.
 *   Bound: at most 3 commands and one data message, a wait of rsp each,
 *   plus one wait of rsp for the notification (with a field reset, plus
 *   NFCS_NCI_BACKEND_FIELD_RESET_US).
 *   0, -EINVAL (@p mode), -ECANCELED, -EIO (the target stays active).
 *   LISTEN or LISTEN_ACTIVE: -ENOTCONN, nothing sent; no polled target.
 *
 * reactivate(be, evt)
 *   ACTIVE: the Sleep Mode deactivation of deactivate() (SLP_REQ first on
 *   the Frame RF Interface), the NFCID1 not put on the sleep list, -> SLEPT;
 *   then RF_DISCOVER_SELECT_CMD with the active target's RF Discovery ID, RF
 *   Protocol and RF Interface (NCI 2.0 sections 5.2.5, 5.2.4, 7.2) ->
 *   SELECTING, and up to NFCS_NCI_BACKEND_REACTIVATE_TIMEOUT_MS for its
 *   RF_INTF_ACTIVATED_NTF -> ACTIVE, @p evt as for wait_event(); another
 *   NFCID1 is -EIO. CORE_GENERIC_ERROR_NTF DISCOVERY_TARGET_ACTIVATION_FAILED,
 *   a Status other than STATUS_OK in the response, or a failed Sleep Mode:
 *   the target is released, discovery started again (Restart), -ENOTCONN.
 *   Not ACTIVE (the controller let it go): -ENOTCONN. -ECANCELED when
 *   cancelled; -EIO otherwise. Bound: deactivate()'s for Sleep Mode, one
 *   command and NFCS_NCI_BACKEND_REACTIVATE_TIMEOUT_MS.
 *
 * t3t_poll(be, sc, rc, tsn, res, res_cap, res_count)
 *   ACTIVE NFC-F target (another -ENOTSUP, not ACTIVE -ENOTCONN):
 *   RF_T3T_POLLING_CMD with SC (most significant byte first), RC and TSN
 *   (NCI 2.0 section 8.2.2.2, Table 93), then up to
 *   NFCS_NCI_BACKEND_T3T_POLL_TIMEOUT_MS for RF_T3T_POLLING_NTF: with
 *   STATUS_OK each Response of 16 or 18 bytes is stored as rw.h says (RD
 *   FFh FFh for 16), up to @p res_cap, other lengths dropped; STATUS_FAILED
 *   is 0 responses. A response Status other than STATUS_OK, no notification
 *   in time, or a malformed one: -EIO. An RF_DEACTIVATE_NTF meanwhile:
 *   -ENOTCONN. The tap sees the SENSF_REQ and each SENSF_RES as Digital 2.3
 *   Tables 42 and 45 frame them, LEN first. Bound: rsp, plus the timeout.
 *
 * presence(be)
 *   ACTIVE ISO-DEP target: RF_ISO_DEP_NAK_PRESENCE_CMD (NCI 2.0 section
 *   8.3.2.5, Table 97), then its notification, awaited for
 *   NFCS_NCI_BACKEND_PRESENCE_TIMEOUT_MS: its octet equal to the
 *   description's nak_presence_ok is 0, any other -ENOTCONN. A Status other
 *   than STATUS_OK in the response is -EIO. An RF_DEACTIVATE_NTF meanwhile
 *   is -ENOTCONN. ACTIVE T2T target: -EAGAIN, nothing sent. Not ACTIVE:
 *   -ENOTCONN. -ECANCELED when cancelled.
 *
 * vendor(be, op, in, in_len, out, out_cap, out_len, timeout)
 *   ACTIVE only (-ENOTCONN otherwise, as exchange()); a target not on a
 *   vendor RF interface -ENOTSUP. The request is built by the chip part's
 *   op_wrap() (its -ENOTSUP, -EINVAL, -EMSGSIZE returned, nothing sent);
 *   then, while an answer is owed, -EPROTO, nothing sent; otherwise it is
 *   sent as one data message, and the
 *   answering data message read by its op_unwrap(), whose code is returned
 *   (-EACCES: refused). No data message within @p timeout: -ETIMEDOUT, the
 *   answer is owed. A deactivation meanwhile -ENOTCONN; interface errors
 *   as for exchange(). Bound: as exchange().
 *
 * abort(be)
 *   nfcs_nci_abort(). Any context, interrupts included. Does not block.
 *
 * stop(be)
 *   nfcs_nci_abort_clear(); outside IDLE, RF_DEACTIVATE_CMD (Idle Mode),
 *   and from ACTIVE and LISTEN_ACTIVE its RF_DEACTIVATE_NTF awaited for rsp
 *   (not from SELECTING: a notification of an activation under way is not
 *   awaited, the controller is counted idle all the same, and a late one is
 *   read by the next run); the candidates
 *   and the sleep list are forgotten; the session ended and the runtime PM
 *   reference given back at once (Power above). -> IDLE. Safe
 *   in IDLE. Bound: two waits of rsp (the command may first wait for a
 *   response an abort left owed, nci.h).
 *   0, or -EIO when the controller did not answer or the put failed: the
 *   backend is IDLE all the same.
 */

#ifdef __cplusplus
}
#endif

#endif /* NFC_STACK_NCI_BACKEND_H_ */

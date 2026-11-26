/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum NCI 2.0 sections 3.2-3.6, 4.1-4.3, 4.4.4, 7.3.1, 7.3.2, 12.2, 12.3.1,
 *          Tables 2, 3, 5-12, 15, 18, 78-81, 129, 134, 139
 */

/*
 * A generic emulated NCI 2.0 controller, for tests.
 *
 * It is the controller side of NCI 2.0, written from the specification and
 * not from the host core: it answers CORE_RESET_CMD, CORE_INIT_CMD,
 * CORE_GET_CONFIG_CMD and CORE_SET_CONFIG_CMD, joins the segments of the
 * host's commands and data messages and checks them, sends responses,
 * notifications and data messages in packets of any size, keeps the credits
 * of the Static RF Connection, and logs every packet the host sent. It has no
 * bus: a transport in front of it calls its packet face
 * (nfcs_nci_emul_host_write(), nfcs_nci_emul_pending(),
 * nfcs_nci_emul_host_read() or nfcs_nci_emul_head() and
 * nfcs_nci_emul_head_done()). The core's own suite puts a stub chip part with
 * no bus in front of it; a chip's emulator puts its bus, its pins and its own
 * commands in front of it through struct nfcs_nci_emul_ops.
 *
 * The RF side, remote targets and what the controller does with them, is
 * nci_emul_rf.h; a chip's emulator attaches it with nfcs_nci_emul_rf_init().
 *
 * Faults a test can script: no answer to a command, a late answer, an answer
 * in segments, an answer with bytes appended, any packets instead of an
 * answer, packets before an answer, refused writes, failed reads, a reset by
 * the controller itself, and credits withheld.
 *
 * Detectors a test can read (struct nfcs_nci_emul_stats): a packet written
 * while the controller had one waiting (NCI 2.0 section 12.3.1: the request
 * line is flow control), a read with none waiting, a command sent before the
 * response to the previous one was read (section 3.2.1), a data packet sent
 * without a credit (section 4.4.4), and every other breach of the host's
 * rules, with the first one named.
 *
 * Context. Every function may be called from a thread or an interrupt; the
 * emulator takes its own spin lock. The hooks are called without that lock
 * held and may call every function here.
 */

#ifndef NFC_STACK_NCI_EMUL_H_
#define NFC_STACK_NCI_EMUL_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/kernel.h>
#include <zephyr/spinlock.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Packet header length. NCI 2.0 sections 3.4.2, 3.4.3. */
#define NFCS_NCI_EMUL_HDR_LEN 3U

/** Longest packet: header and a 255-byte payload. NCI 2.0 sections 3.4.2, 3.4.3. */
#define NFCS_NCI_EMUL_PKT_MAX (NFCS_NCI_EMUL_HDR_LEN + 255U)

/** Packets the controller holds for the host. Test sizing. */
#define NFCS_NCI_EMUL_QUEUE_DEPTH 32U

/** Packets of the host kept in the log; older ones are dropped. Test sizing. */
#define NFCS_NCI_EMUL_LOG_DEPTH 32U

/**
 * Commands of the host kept, segments joined. Test sizing: the two passes of a
 * chip part's initialisation send about twenty when it reads its configuration
 * blocks, and a test counts the first reset among them.
 */
#define NFCS_NCI_EMUL_CMD_LOG_DEPTH 32U

/** Data messages of the host kept, segments joined. Test sizing. */
#define NFCS_NCI_EMUL_DATA_LOG_DEPTH 4U

/** Longest data message the log keeps whole. Test sizing. */
#define NFCS_NCI_EMUL_DATA_MAX 320U

/** Configuration parameters the controller can hold. Test sizing. */
#define NFCS_NCI_EMUL_CFG_MAX 32U

/** Longest configuration value the controller keeps. Test sizing. */
#define NFCS_NCI_EMUL_CFG_VAL_MAX 32U

/** Scripts waiting for their command. Test sizing. */
#define NFCS_NCI_EMUL_SCRIPT_MAX 6U

/** RF interfaces the emulated CORE_INIT_RSP can list. Test sizing. */
#define NFCS_NCI_EMUL_INTF_MAX 16U

/** Manufacturer Specific Information bytes CORE_RESET_NTF can carry. Test sizing. */
#define NFCS_NCI_EMUL_MFR_MAX 16U

/** Message Types. NCI 2.0 section 3.4.1, Table 2. */
#define NFCS_NCI_EMUL_MT_DATA 0x0U
/** See NFCS_NCI_EMUL_MT_DATA. */
#define NFCS_NCI_EMUL_MT_CMD  0x1U
/** See NFCS_NCI_EMUL_MT_DATA. */
#define NFCS_NCI_EMUL_MT_RSP  0x2U
/** See NFCS_NCI_EMUL_MT_DATA. */
#define NFCS_NCI_EMUL_MT_NTF  0x3U

/** Group identifiers. NCI 2.0 Table 139. */
#define NFCS_NCI_EMUL_GID_CORE 0x0U
/** See NFCS_NCI_EMUL_GID_CORE. */
#define NFCS_NCI_EMUL_GID_RF   0x1U
/** See NFCS_NCI_EMUL_GID_CORE. */
#define NFCS_NCI_EMUL_GID_PROP 0xFU

/** Opcodes of the Core group. NCI 2.0 Table 139. */
#define NFCS_NCI_EMUL_OID_RESET         0x00U
/** See NFCS_NCI_EMUL_OID_RESET. */
#define NFCS_NCI_EMUL_OID_INIT          0x01U
/** See NFCS_NCI_EMUL_OID_RESET. */
#define NFCS_NCI_EMUL_OID_SET_CONFIG    0x02U
/** See NFCS_NCI_EMUL_OID_RESET. */
#define NFCS_NCI_EMUL_OID_GET_CONFIG    0x03U
/** See NFCS_NCI_EMUL_OID_RESET. */
#define NFCS_NCI_EMUL_OID_CONN_CREDITS  0x06U
/** See NFCS_NCI_EMUL_OID_RESET. */
#define NFCS_NCI_EMUL_OID_GENERIC_ERROR 0x07U

/** Opcodes of the RF Management group. NCI 2.0 Table 139. */
#define NFCS_NCI_EMUL_OID_RF_DISCOVER_MAP   0x00U
/** See NFCS_NCI_EMUL_OID_RF_DISCOVER_MAP. */
#define NFCS_NCI_EMUL_OID_RF_INTF_ACTIVATED 0x05U
/** See NFCS_NCI_EMUL_OID_RF_DISCOVER_MAP. */
#define NFCS_NCI_EMUL_OID_RF_DEACTIVATE     0x06U

/** Status codes. NCI 2.0 Table 129. */
#define NFCS_NCI_EMUL_STATUS_OK              0x00U
/** See NFCS_NCI_EMUL_STATUS_OK. */
#define NFCS_NCI_EMUL_STATUS_REJECTED        0x01U
/** See NFCS_NCI_EMUL_STATUS_OK. */
#define NFCS_NCI_EMUL_STATUS_FAILED          0x03U
/** See NFCS_NCI_EMUL_STATUS_OK. */
#define NFCS_NCI_EMUL_STATUS_NOT_INITIALIZED 0x04U
/** See NFCS_NCI_EMUL_STATUS_OK. */
#define NFCS_NCI_EMUL_STATUS_SYNTAX_ERROR    0x05U
/** See NFCS_NCI_EMUL_STATUS_OK. */
#define NFCS_NCI_EMUL_STATUS_SEMANTIC_ERROR  0x06U
/** See NFCS_NCI_EMUL_STATUS_OK. */
#define NFCS_NCI_EMUL_STATUS_INVALID_PARAM   0x09U
/** See NFCS_NCI_EMUL_STATUS_OK. */
#define NFCS_NCI_EMUL_STATUS_MSG_SIZE        0x0AU

/** Reset Trigger: CORE_RESET_CMD received. NCI 2.0 Table 5. */
#define NFCS_NCI_EMUL_TRIGGER_CMD      0x02U
/** Reset Trigger: powered on. NCI 2.0 Table 5. */
#define NFCS_NCI_EMUL_TRIGGER_POWER_ON 0x01U
/** Reset Trigger: unrecoverable error. NCI 2.0 Table 5. */
#define NFCS_NCI_EMUL_TRIGGER_ERROR    0x00U

/** Initial Number of Credits meaning no flow control. NCI 2.0 Table 15. */
#define NFCS_NCI_EMUL_NO_FLOW_CONTROL 0xFFU

/** What the controller does with a scripted command. */
enum nfcs_nci_emul_mode {
	/** Handle it and answer as usual, with the script's changes. */
	NFCS_NCI_EMUL_DEFAULT,
	/** Ignore it: no effect, no answer. */
	NFCS_NCI_EMUL_SILENT,
	/** Handle it, but send the script's raw packets instead of the answer. */
	NFCS_NCI_EMUL_RAW,
};

/** One raw packet, header included. */
struct nfcs_nci_emul_pkt {
	const uint8_t *data;
	uint16_t len;
};

/**
 * A change to the controller's answer to one command. The packets it points
 * to must stay valid until the script is used or the emulator restarted.
 */
struct nfcs_nci_emul_script {
	/** Group and opcode of the command it applies to. */
	uint8_t gid;
	uint8_t oid;
	enum nfcs_nci_emul_mode mode;
	/**
	 * The first packet of the answer becomes visible this long after the
	 * command's last segment was written; the rest follow it.
	 */
	uint32_t delay_us;
	/** DEFAULT: response payload sent in packets of this size; 0 for whole. */
	uint8_t seg;
	/** DEFAULT: bytes (0xEE) appended to the response payload. */
	uint8_t extra;
	/** DEFAULT: packets sent before the response. */
	const struct nfcs_nci_emul_pkt *pre;
	uint8_t pre_count;
	/** RAW: packets sent instead of every packet the command would produce. */
	const struct nfcs_nci_emul_pkt *raw;
	uint8_t raw_count;
	/** Commands it applies to before it is used up; 0 counts as 1. */
	uint8_t times;
};

/** What CORE_RESET_NTF reports. NCI 2.0 Tables 5-7. */
struct nfcs_nci_emul_reset_info {
	/** Reset Trigger after CORE_RESET_CMD; NFCS_NCI_EMUL_TRIGGER_CMD normally. */
	uint8_t trigger;
	/**
	 * Configuration Status after Reset Type 0x00: 0x00 when the controller
	 * keeps its configuration. After Reset Type 0x01 it is 0x01 unless
	 * @p cfg_status_type1 is set.
	 */
	uint8_t cfg_status_keep;
	/** Override for Reset Type 0x01: -1 for none (0x01), else the value sent. */
	int16_t cfg_status_type1;
	/** NCI Version, 0x20 for NCI 2.0. Table 6. */
	uint8_t version;
	/** Manufacturer ID. */
	uint8_t mfr_id;
	/** Manufacturer Specific Information Length, as sent. */
	uint8_t mfr_len;
	/**
	 * Bytes of the information actually sent; a value below @p mfr_len
	 * makes the notification shorter than its own length field says.
	 */
	uint8_t mfr_sent;
	uint8_t mfr[NFCS_NCI_EMUL_MFR_MAX];
};

/** What CORE_INIT_RSP reports. NCI 2.0 Table 8. */
struct nfcs_nci_emul_init_info {
	uint8_t status;
	uint8_t features[4];
	uint8_t max_logical_conns;
	uint16_t max_routing_table;
	/** Max Control Packet Payload Size; the reassembly checks use it. */
	uint8_t max_ctrl_payload;
	uint8_t hci_max_data;
	uint8_t hci_credits;
	uint16_t max_nfcv_frame;
	uint8_t intf_count;
	/** Interfaces, each sent with no extensions. */
	uint8_t intf[NFCS_NCI_EMUL_INTF_MAX];
};

/** How the controller gives back credits of the Static RF Connection. NCI 2.0 section 4.4.4. */
enum nfcs_nci_emul_credit_mode {
	/** CORE_CONN_CREDITS_NTF with one credit after each data packet received. */
	NFCS_NCI_EMUL_CREDIT_NTF,
	/** Credits come back only when a test gives them. */
	NFCS_NCI_EMUL_CREDIT_WITHHOLD,
};

/** Counters of the detectors and of what happened. */
struct nfcs_nci_emul_stats {
	/** Every breach of the host's rules; nfcs_nci_emul_violation() names the first. */
	uint32_t violations;
	/** Packets written while the controller had one waiting (NCI 2.0 section 12.3.1). */
	uint32_t write_while_pending;
	/** Reads with no packet waiting. */
	uint32_t read_while_idle;
	/** Commands written before the response to the previous one was read (section 3.2.1). */
	uint32_t cmd_before_rsp;
	/** Data packets written with no credit (section 4.4.4). */
	uint32_t data_without_credit;
	/** Writes refused (nfcs_nci_emul_refuse(), boot, power off). */
	uint32_t writes_refused;
	/** Writes while the controller was booting or powered off. */
	uint32_t writes_not_ready;
	/** CORE_RESET_CMD handled. */
	uint32_t resets;
	/** nfcs_nci_emul_hard_reset() calls. */
	uint32_t hard_resets;
	/** CORE_SET_CONFIG_CMD handled: each is one configuration write. */
	uint32_t cfg_sets;
	/** Credits given back to the host. */
	uint32_t credits_given;
	/** Packets the host read. */
	uint32_t packets_read;
};

struct nfcs_nci_emul;
struct nfcs_nci_emul_rf;

/** What a chip's emulator adds in front of the generic controller. All optional. */
struct nfcs_nci_emul_ops {
	/**
	 * A complete command, before the generic handling. Return 0 when the
	 * chip's emulator handled it (and queued what it answers, with
	 * nfcs_nci_emul_reply()), -ENOENT to leave it to the generic handling.
	 * Called from the host's write, in its thread.
	 */
	int (*cmd)(struct nfcs_nci_emul *emul, uint8_t gid, uint8_t oid, const uint8_t *payload,
		   size_t len);
	/** Octets of a configuration parameter ID that starts with @p first (1 if NULL). */
	uint8_t (*cfg_id_len)(uint8_t first);
	/** A packet started or stopped waiting for the host. */
	void (*pending_changed)(struct nfcs_nci_emul *emul, bool pending);
};

/** A command of the host, segments joined. */
struct nfcs_nci_emul_cmd {
	uint8_t gid;
	uint8_t oid;
	/** Packets it came in. */
	uint8_t segments;
	uint16_t len;
	uint8_t payload[255];
	/** k_cycle_get_32() when its last segment was written. */
	uint32_t cyc;
};

/** One configuration parameter of the controller. */
struct nfcs_nci_emul_cfg {
	uint16_t id;
	uint8_t id_len;
	uint8_t len;
	uint8_t def_len;
	bool nonvolatile;
	/** SET_CONFIG answers OK but the value does not change. */
	bool frozen;
	uint32_t writes;
	uint8_t val[NFCS_NCI_EMUL_CFG_VAL_MAX];
	uint8_t def[NFCS_NCI_EMUL_CFG_VAL_MAX];
};

/** @cond INTERNAL: the emulator's state; tests use the functions below. */
struct nfcs_nci_emul_qitem {
	uint8_t buf[NFCS_NCI_EMUL_PKT_MAX];
	uint16_t len;
	/** Last packet of a response: reading it settles the outstanding command. */
	bool rsp_end;
	/** What reading it does: nothing, open or close the Static RF Connection. */
	uint8_t action;
	/** Credits it gives back (CORE_CONN_CREDITS_NTF or CR). */
	uint8_t credit_n;
	/** For an opening: Max Data Packet Payload Size and Initial Number of Credits. */
	uint8_t act_max;
	uint8_t act_credits;
	uint32_t ready_cyc;
};

struct nfcs_nci_emul_logpkt {
	uint8_t buf[NFCS_NCI_EMUL_PKT_MAX];
	uint16_t len;
	uint32_t cyc;
};

struct nfcs_nci_emul_datamsg {
	uint16_t len;
	uint8_t segments;
	uint8_t buf[NFCS_NCI_EMUL_DATA_MAX];
};

struct nfcs_nci_emul {
	struct k_spinlock lock;
	struct k_timer timer;
	const struct nfcs_nci_emul_ops *ops;
	void *ctx;
	/* The RF side (nci_emul_rf.h), or NULL; kept over a restart. */
	struct nfcs_nci_emul_rf *rf;

	/* Power and NCI state. */
	bool powered;
	uint32_t boot_end_cyc;
	bool booting;
	bool power_on_ntf;
	uint8_t nci_state;
	bool rsp_outstanding;

	/* Outbound queue. */
	struct nfcs_nci_emul_qitem queue[NFCS_NCI_EMUL_QUEUE_DEPTH];
	uint8_t q_head;
	uint8_t q_count;
	uint32_t head_since_cyc;
	bool notified;
	uint8_t ctrl_seg;
	uint8_t data_seg;
	uint32_t last_credit_cyc;

	/* Inbound reassembly of a command and of a data message. */
	uint8_t cmd_buf[255];
	uint16_t cmd_len;
	uint8_t cmd_hdr0;
	uint8_t cmd_oid;
	uint8_t cmd_segs;
	bool cmd_open;
	uint8_t data_buf[NFCS_NCI_EMUL_DATA_MAX];
	uint16_t data_len;
	uint8_t data_segs;
	bool data_open;

	/* Scripting. */
	struct nfcs_nci_emul_script scripts[NFCS_NCI_EMUL_SCRIPT_MAX];
	uint8_t script_times[NFCS_NCI_EMUL_SCRIPT_MAX];
	struct nfcs_nci_emul_script cur_script;
	const struct nfcs_nci_emul_script *cur;
	bool dispatching;
	bool suppress;
	uint32_t disp_ready_cyc;
	uint8_t disp_buf[255];
	uint32_t refuse;
	uint32_t fail_read;

	/* Identity. */
	struct nfcs_nci_emul_reset_info reset_info;
	struct nfcs_nci_emul_init_info init_info;
	uint8_t max_ctrl_in_use;

	/* Static RF Connection. */
	bool conn_open;
	uint8_t conn_max;
	uint8_t conn_credits;
	enum nfcs_nci_emul_credit_mode credit_mode;
	uint32_t credit_delay_us;

	/* Configuration. */
	struct nfcs_nci_emul_cfg cfg[NFCS_NCI_EMUL_CFG_MAX];
	uint8_t cfg_count;

	/* Logs. */
	struct nfcs_nci_emul_logpkt log[NFCS_NCI_EMUL_LOG_DEPTH];
	uint32_t log_count;
	struct nfcs_nci_emul_cmd cmds[NFCS_NCI_EMUL_CMD_LOG_DEPTH];
	uint32_t cmd_count;
	struct nfcs_nci_emul_datamsg data[NFCS_NCI_EMUL_DATA_LOG_DEPTH];
	uint32_t data_count;
	struct nfcs_nci_emul_stats stats;
	const char *violation;
};
/** @endcond */

/**
 * @brief Set the emulator up once, then restart it.
 *
 * @param emul The emulator's storage.
 * @param ops  The chip emulator's hooks, or NULL.
 * @param ctx  Anything for the hooks, read back with nfcs_nci_emul_ctx().
 */
void nfcs_nci_emul_init(struct nfcs_nci_emul *emul, const struct nfcs_nci_emul_ops *ops, void *ctx);

/** @brief The @p ctx given to nfcs_nci_emul_init(). */
void *nfcs_nci_emul_ctx(const struct nfcs_nci_emul *emul);

/**
 * @brief Back to the state after nfcs_nci_emul_init(): powered and booted,
 * not reset, nothing queued, no scripts, no faults, defaults of the identity
 * and of every configuration parameter (non-volatile ones too), the
 * parameter table emptied, logs and counters cleared.
 */
void nfcs_nci_emul_restart(struct nfcs_nci_emul *emul);

/* ---- Packet face, for the transport in front ---- */

/**
 * @brief The host writes one packet.
 *
 * @retval 0 if the controller took it (whatever it then made of it).
 * @retval -EAGAIN if it refused it: a scripted refusal, boot not finished,
 *         or powered off. The packet is not taken.
 */
int nfcs_nci_emul_host_write(struct nfcs_nci_emul *emul, const uint8_t *pkt, size_t len);

/** @brief Whether the next write would be refused; does not use the refusal up. */
bool nfcs_nci_emul_write_refused_next(struct nfcs_nci_emul *emul);

/** @brief Whether a packet waits for the host. */
bool nfcs_nci_emul_pending(struct nfcs_nci_emul *emul);

/**
 * @brief The host reads one whole packet.
 *
 * @retval 0 with the packet at @p buf.
 * @retval -EIO on a scripted read failure (nothing taken).
 * @retval -ENODATA if none waits (counted as a read while idle).
 * @retval -ENOMEM if @p cap is too small (nothing taken).
 */
int nfcs_nci_emul_host_read(struct nfcs_nci_emul *emul, uint8_t *buf, size_t cap, size_t *len);

/**
 * @brief The packet waiting for the host, for a transport that reads it in
 * parts; NULL if none waits. Valid until nfcs_nci_emul_head_done().
 */
const uint8_t *nfcs_nci_emul_head(struct nfcs_nci_emul *emul, size_t *len);

/**
 * @brief The host read the whole head packet: it is dropped, the request
 * falls, and rises again if another packet waits.
 */
void nfcs_nci_emul_head_done(struct nfcs_nci_emul *emul);

/**
 * @brief Count a breach of the host's rules found by the transport.
 *
 * Usable from the cmd() hook.
 */
void nfcs_nci_emul_violate(struct nfcs_nci_emul *emul, const char *reason);

/** @brief Count a read with no packet waiting, found by the transport. */
void nfcs_nci_emul_read_idle(struct nfcs_nci_emul *emul);

/* ---- Power ---- */

/**
 * @brief Reset by hardware: everything queued and half received is dropped,
 * the NCI state is "not reset", the Static RF Connection closed; writes are
 * refused for @p boot_us. Configuration is kept.
 */
void nfcs_nci_emul_hard_reset(struct nfcs_nci_emul *emul, uint32_t boot_us);

/** @brief Power off: as a hard reset, and every write is refused until the next hard reset. */
void nfcs_nci_emul_power_off(struct nfcs_nci_emul *emul);

/** @brief Whether the controller is powered. */
bool nfcs_nci_emul_powered(const struct nfcs_nci_emul *emul);

/**
 * @brief Send CORE_RESET_NTF with Reset Trigger 0x01 (NCI 2.0 Table 5) at the
 * end of every boot.
 */
void nfcs_nci_emul_power_on_ntf(struct nfcs_nci_emul *emul, bool on);

/* ---- Identity ---- */

/** @brief Copy of the reset report, to change and set back. */
void nfcs_nci_emul_reset_info_get(struct nfcs_nci_emul *emul,
				  struct nfcs_nci_emul_reset_info *info);
/** @brief Set what CORE_RESET_NTF reports from now on. */
void nfcs_nci_emul_reset_info_set(struct nfcs_nci_emul *emul,
				  const struct nfcs_nci_emul_reset_info *info);
/** @brief Copy of the initialisation report, to change and set back. */
void nfcs_nci_emul_init_info_get(struct nfcs_nci_emul *emul, struct nfcs_nci_emul_init_info *info);
/** @brief Set what CORE_INIT_RSP reports from now on. */
void nfcs_nci_emul_init_info_set(struct nfcs_nci_emul *emul,
				 const struct nfcs_nci_emul_init_info *info);

/* ---- Outbound ---- */

/**
 * @brief Queue a response the controller sends. Usable from the cmd() hook,
 * where the current command's script changes it.
 */
void nfcs_nci_emul_reply(struct nfcs_nci_emul *emul, uint8_t gid, uint8_t oid,
			 const uint8_t *payload, size_t len);

/**
 * @brief Queue a notification, in packets of the size set by
 * nfcs_nci_emul_seg_set(), visible @p delay_us from now. Usable from the
 * cmd() hook, where it follows the current answer.
 *
 * @retval 0 or -ENOMEM if the queue is full.
 */
int nfcs_nci_emul_queue_ntf(struct nfcs_nci_emul *emul, uint8_t gid, uint8_t oid,
			    const uint8_t *payload, size_t len, uint32_t delay_us);

/**
 * @brief Queue a data message on @p conn_id, in packets of the data size set
 * by nfcs_nci_emul_seg_set(), the last one carrying @p cr credits (NCI 2.0
 * section 3.4.3).
 *
 * @retval 0 or -ENOMEM if the queue is full.
 */
int nfcs_nci_emul_queue_data(struct nfcs_nci_emul *emul, uint8_t conn_id, uint8_t cr,
			     const uint8_t *payload, size_t len, uint32_t delay_us);

/**
 * @brief Queue one raw packet as it is, visible @p delay_us from now.
 *
 * @retval 0, -ENOMEM if the queue is full, -EINVAL if @p len is out of range.
 */
int nfcs_nci_emul_queue_pkt(struct nfcs_nci_emul *emul, const uint8_t *pkt, size_t len,
			    uint32_t delay_us);

/** @brief Packet payload size of queued notifications and data messages; 0 for 255. */
void nfcs_nci_emul_seg_set(struct nfcs_nci_emul *emul, uint8_t ctrl, uint8_t data);

/** @brief Packets queued, visible or not. */
size_t nfcs_nci_emul_queued(struct nfcs_nci_emul *emul);

/* ---- Scripts and faults ---- */

/**
 * @brief Change the answer to the next command(s) with the script's GID and
 * OID. Scripts for the same command apply in the order set.
 *
 * @retval 0 or -ENOMEM if all script slots are taken.
 */
int nfcs_nci_emul_script(struct nfcs_nci_emul *emul, const struct nfcs_nci_emul_script *script);

/** @brief Scripts not yet used up. */
size_t nfcs_nci_emul_scripts_left(struct nfcs_nci_emul *emul);

/** @brief Refuse the next @p count writes (-EAGAIN). */
void nfcs_nci_emul_refuse(struct nfcs_nci_emul *emul, uint32_t count);

/** @brief Fail the next @p count reads of nfcs_nci_emul_host_read() (-EIO). */
void nfcs_nci_emul_fail_read(struct nfcs_nci_emul *emul, uint32_t count);

/* ---- Static RF Connection ---- */

/**
 * @brief Queue RF_INTF_ACTIVATED_NTF (NCI 2.0 Table 78) for @p intf, with
 * Max Data Packet Payload Size @p max_payload and Initial Number of Credits
 * @p credits, and open the connection from the controller's side.
 *
 * @retval 0 or -ENOMEM.
 */
int nfcs_nci_emul_activate(struct nfcs_nci_emul *emul, uint8_t intf, uint8_t max_payload,
			   uint8_t credits, uint32_t delay_us);

/**
 * @brief Queue RF_INTF_ACTIVATED_NTF with the payload @p payload as it is
 * (NCI 2.0 Table 78), visible @p delay_us from now. Unless its RF Interface
 * (octet 1) is NFCEE Direct, reading it opens the connection from the
 * controller's side with its octets 4 and 5. Usable from the cmd() hook.
 *
 * @retval 0, -ENOMEM, or -EINVAL if @p len is below 6 or above 255.
 */
int nfcs_nci_emul_queue_activated(struct nfcs_nci_emul *emul, const uint8_t *payload, size_t len,
				  uint32_t delay_us);

/**
 * @brief Queue RF_DEACTIVATE_NTF (NCI 2.0 Table 79) and close the
 * connection from the controller's side.
 *
 * @retval 0 or -ENOMEM.
 */
int nfcs_nci_emul_deactivate(struct nfcs_nci_emul *emul, uint8_t type, uint8_t reason,
			     uint32_t delay_us);

/** @brief How credits come back; @p delay_us after the packet that used one. */
void nfcs_nci_emul_credit_mode(struct nfcs_nci_emul *emul, enum nfcs_nci_emul_credit_mode mode,
			       uint32_t delay_us);

/**
 * @brief Give @p n credits back with CORE_CONN_CREDITS_NTF (NCI 2.0 Table
 * 18), visible @p delay_us from now.
 *
 * @retval 0 or -ENOMEM.
 */
int nfcs_nci_emul_credits_give(struct nfcs_nci_emul *emul, uint8_t n, uint32_t delay_us);

/** @brief Credits the host has, as the controller counts them. */
uint8_t nfcs_nci_emul_credits(struct nfcs_nci_emul *emul);

/** @brief Whether the controller counts the Static RF Connection as open. */
bool nfcs_nci_emul_conn_open(struct nfcs_nci_emul *emul);

/** @brief k_cycle_get_32() when the last packet carrying a credit became visible. */
uint32_t nfcs_nci_emul_last_credit_cyc(struct nfcs_nci_emul *emul);

/* ---- Configuration ---- */

/**
 * @brief Add a configuration parameter with its default value. An ID above
 * 0xFF is two octets on the wire. Usable from the restart of a chip emulator.
 *
 * @retval 0, -ENOMEM if the table is full, -EINVAL if @p len is too long.
 */
int nfcs_nci_emul_cfg_define(struct nfcs_nci_emul *emul, uint16_t id, const uint8_t *def,
			     uint8_t len, bool nonvolatile);

/**
 * @brief Read a parameter's value.
 *
 * @retval 0, -ENOENT if not defined, -ENOMEM if @p cap is too small.
 */
int nfcs_nci_emul_cfg_get(struct nfcs_nci_emul *emul, uint16_t id, uint8_t *buf, size_t cap,
			  size_t *len);

/**
 * @brief Set a parameter's value as the board would have it stored; not
 * counted as a write.
 *
 * @retval 0, -ENOENT, -EINVAL.
 */
int nfcs_nci_emul_cfg_set(struct nfcs_nci_emul *emul, uint16_t id, const uint8_t *val, uint8_t len);

/** @brief Let SET_CONFIG answer OK for @p id without changing it. */
int nfcs_nci_emul_cfg_freeze(struct nfcs_nci_emul *emul, uint16_t id, bool frozen);

/** @brief SET_CONFIG writes that named @p id; 0 if not defined. */
uint32_t nfcs_nci_emul_cfg_writes(struct nfcs_nci_emul *emul, uint16_t id);

/* ---- Logs and detectors ---- */

/** @brief Packets the host wrote since the restart (refused ones not counted). */
uint32_t nfcs_nci_emul_pkt_count(struct nfcs_nci_emul *emul);

/**
 * @brief One packet the host wrote, by its number from 0.
 *
 * @retval 0, -ENOENT if not kept, -ENOMEM if @p cap is too small.
 */
int nfcs_nci_emul_pkt_get(struct nfcs_nci_emul *emul, uint32_t index, uint8_t *buf, size_t cap,
			  size_t *len, uint32_t *cyc);

/** @brief Commands the host completed since the restart. */
uint32_t nfcs_nci_emul_cmd_count(struct nfcs_nci_emul *emul);

/**
 * @brief One command, by its number from 0.
 *
 * @retval 0 or -ENOENT if not kept.
 */
int nfcs_nci_emul_cmd_get(struct nfcs_nci_emul *emul, uint32_t index,
			  struct nfcs_nci_emul_cmd *cmd);

/**
 * @brief Find the last command with @p gid and @p oid.
 *
 * @retval its number, or -ENOENT.
 */
int nfcs_nci_emul_cmd_find_last(struct nfcs_nci_emul *emul, uint8_t gid, uint8_t oid);

/** @brief Commands with @p gid and @p oid among those kept. */
uint32_t nfcs_nci_emul_cmd_count_of(struct nfcs_nci_emul *emul, uint8_t gid, uint8_t oid);

/** @brief Data messages the host completed on the Static RF Connection. */
uint32_t nfcs_nci_emul_data_count(struct nfcs_nci_emul *emul);

/**
 * @brief One data message of the host, by its number from 0.
 *
 * @retval 0, -ENOENT, -ENOMEM.
 */
int nfcs_nci_emul_data_get(struct nfcs_nci_emul *emul, uint32_t index, uint8_t *buf, size_t cap,
			   size_t *len, uint8_t *segments);

/** @brief The counters. */
void nfcs_nci_emul_stats_get(struct nfcs_nci_emul *emul, struct nfcs_nci_emul_stats *stats);

/** @brief The first breach counted, or "none". */
const char *nfcs_nci_emul_violation(struct nfcs_nci_emul *emul);

#ifdef __cplusplus
}
#endif

#endif /* NFC_STACK_NCI_EMUL_H_ */

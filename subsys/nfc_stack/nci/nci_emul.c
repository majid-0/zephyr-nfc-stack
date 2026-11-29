/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum NCI 2.0 sections 3.2-3.6, 4.1-4.3, 4.4.4, 7.3.1, 7.3.2, 12.2, 12.3.1,
 *          Tables 2, 3, 5-12, 15, 18, 78-81, 129, 133, 134, 139
 */

/*
 * The generic emulated NCI 2.0 controller (nci_emul.h), written from the
 * controller's side of the specification.
 *
 * Outbound packets wait in a queue, in order. Each has a time from which it
 * may be seen; the head is "pending" (the controller's request to read, NCI
 * 2.0 sections 12.2, 12.3.1) once its time has come. A timer wakes the
 * transport for a head whose time is still to come. Effects that the host
 * learns from a packet (a connection opened or closed, credits given) take
 * place when the host has read that packet.
 *
 * Commands are handled with the lock released, so that a chip emulator's
 * hook can call every function of the header; only the owner thread of the
 * host writes, so only one command is handled at a time.
 */

#include <errno.h>
#include <stddef.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/spinlock.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/util.h>

#include "nci_emul.h"
#include "nci_emul_rf.h"

/*
 * A packet that became visible less than this long before a write is not
 * counted as written over: the host may have checked the request just
 * before. Model tolerance, chosen; not a value of any controller.
 */
#define EMUL_PENDING_GRACE_US 100U

/* Header octet 0: MT bits 7-5, PBF bit 4, GID or Conn ID bits 3-0. NCI 2.0 sections 3.4.1-3.4.3. */
#define HDR_MT_SHIFT 5U
#define HDR_PBF      BIT(4)
#define HDR_LOW_MASK 0x0FU
/* Control header octet 1: RFU bits 7-6, OID bits 5-0. NCI 2.0 section 3.4.2. */
#define HDR_OID_MASK 0x3FU
/* Data header octet 1: RFU bits 7-2, CR bits 1-0. NCI 2.0 section 3.4.3. */
#define HDR_CR_MASK  0x03U

/* Reset Types of CORE_RESET_CMD. NCI 2.0 Table 5. */
#define RESET_KEEP  0x00U
#define RESET_RESET 0x01U

/* RF Protocols. NCI 2.0 Table 133. */
#define PROTOCOL_T2T     0x02U
#define PROTOCOL_ISO_DEP 0x04U
#define PROTOCOL_NFC_DEP 0x05U

/* RF Interfaces. NCI 2.0 Table 134. */
#define INTF_NFCEE_DIRECT 0x00U
#define INTF_ISO_DEP      0x02U
#define INTF_NFC_DEP      0x03U

/* NFC_A_PASSIVE_POLL_MODE. NCI 2.0 Table 131. */
#define MODE_A_POLL 0x00U

/* Byte appended by a script's "extra" bytes. Test value. */
#define EXTRA_BYTE 0xEEU

/* NCI state of the controller. NCI 2.0 sections 4.1, 4.2. */
enum {
	NCI_NONE,
	NCI_RESET,
	NCI_READY,
};

/* What reading a queued packet does to the controller's state. */
enum {
	ACT_NONE,
	ACT_OPEN,
	ACT_CLOSE,
};

static bool cyc_reached(uint32_t now, uint32_t t)
{
	uint32_t ahead = now - t;

	return (int32_t)ahead >= 0;
}

static uint32_t cyc_later(uint32_t a, uint32_t b)
{
	return cyc_reached(a, b) ? a : b;
}

static void violate_locked(struct nfcs_nci_emul *e, const char *reason)
{
	if (e->stats.violations == 0U) {
		e->violation = reason;
	}
	e->stats.violations++;
}

static struct nfcs_nci_emul_qitem *q_at(struct nfcs_nci_emul *e, uint8_t i)
{
	return &e->queue[(e->q_head + i) % NFCS_NCI_EMUL_QUEUE_DEPTH];
}

static bool head_visible_locked(struct nfcs_nci_emul *e, uint32_t now)
{
	return e->q_count > 0U && cyc_reached(now, q_at(e, 0)->ready_cyc);
}

/*
 * Brings the request in line with the queue: calls the hook on a change,
 * outside the lock, and arms the timer for a head still to come.
 */
static void notify(struct nfcs_nci_emul *e)
{
	k_spinlock_key_t key = k_spin_lock(&e->lock);
	uint32_t now = k_cycle_get_32();
	bool visible = head_visible_locked(e, now);
	bool changed = visible != e->notified;

	e->notified = visible;
	if (!visible && e->q_count > 0U) {
		uint32_t wait = q_at(e, 0)->ready_cyc - now;

		k_timer_start(&e->timer, K_USEC(k_cyc_to_us_ceil32(wait) + 1U), K_NO_WAIT);
	}
	k_spin_unlock(&e->lock, key);

	if (changed && e->ops != NULL && e->ops->pending_changed != NULL) {
		e->ops->pending_changed(e, visible);
	}
}

static void timer_expired(struct k_timer *timer)
{
	notify(CONTAINER_OF(timer, struct nfcs_nci_emul, timer));
}

/* Time from which a packet queued now may be seen. */
static uint32_t ready_at_locked(struct nfcs_nci_emul *e, uint32_t delay_us)
{
	uint32_t ready = k_cycle_get_32() + k_us_to_cyc_ceil32(delay_us);

	if (e->dispatching) {
		ready = cyc_later(ready, e->disp_ready_cyc);
	}

	return ready;
}

static int q_push_locked(struct nfcs_nci_emul *e, const uint8_t *pkt, size_t len, uint32_t ready,
			 const struct nfcs_nci_emul_qitem *meta)
{
	struct nfcs_nci_emul_qitem *it;

	if (e->suppress) {
		return 0;
	}
	if (e->q_count >= NFCS_NCI_EMUL_QUEUE_DEPTH) {
		violate_locked(e, "emulated controller queue full (test sizing)");
		return -ENOMEM;
	}
	it = q_at(e, e->q_count);
	(void)memset(it, 0, sizeof(*it));
	if (meta != NULL) {
		*it = *meta;
	}
	(void)memcpy(it->buf, pkt, len);
	it->len = (uint16_t)len;
	it->ready_cyc = ready;
	if (e->q_count == 0U) {
		e->head_since_cyc = k_cycle_get_32();
	}
	e->q_count++;

	return 0;
}

static void q_clear_locked(struct nfcs_nci_emul *e)
{
	e->q_head = 0U;
	e->q_count = 0U;
	k_timer_stop(&e->timer);
}

/* Queues a control message in packets of @p seg payload bytes; the last gets @p last_meta. */
static int q_ctrl_locked(struct nfcs_nci_emul *e, uint8_t mt, uint8_t gid, uint8_t oid,
			 const uint8_t *payload, size_t len, uint8_t seg, uint32_t ready,
			 const struct nfcs_nci_emul_qitem *last_meta)
{
	uint8_t pkt[NFCS_NCI_EMUL_PKT_MAX];
	size_t off = 0U;
	size_t step = (seg == 0U) ? (size_t)255U : (size_t)seg;
	size_t total = MIN(len, 255U);
	int ret;

	do {
		size_t n = MIN(step, total - off);
		bool last = (off + n) == total;

		pkt[0] = (uint8_t)((mt << HDR_MT_SHIFT) | (last ? 0U : HDR_PBF) |
				   (gid & HDR_LOW_MASK));
		pkt[1] = oid & HDR_OID_MASK;
		pkt[2] = (uint8_t)n;
		if (n > 0U) {
			(void)memcpy(&pkt[3], &payload[off], n);
		}
		ret = q_push_locked(e, pkt, NFCS_NCI_EMUL_HDR_LEN + n, ready,
				    last ? last_meta : NULL);
		if (ret != 0) {
			return ret;
		}
		off += n;
	} while (off < total);

	return 0;
}

static int q_data_locked(struct nfcs_nci_emul *e, uint8_t conn_id, uint8_t cr,
			 const uint8_t *payload, size_t len, uint32_t ready)
{
	uint8_t pkt[NFCS_NCI_EMUL_PKT_MAX];
	size_t off = 0U;
	size_t step = (e->data_seg == 0U) ? 255U : e->data_seg;
	int ret;

	do {
		size_t n = MIN(step, len - off);
		bool last = (off + n) == len;
		struct nfcs_nci_emul_qitem meta = {0};

		pkt[0] = (uint8_t)((NFCS_NCI_EMUL_MT_DATA << HDR_MT_SHIFT) | (last ? 0U : HDR_PBF) |
				   (conn_id & HDR_LOW_MASK));
		pkt[1] = last ? (cr & HDR_CR_MASK) : 0U;
		pkt[2] = (uint8_t)n;
		if (n > 0U) {
			(void)memcpy(&pkt[3], &payload[off], n);
		}
		if (last && conn_id == 0U) {
			meta.credit_n = cr & HDR_CR_MASK;
		}
		ret = q_push_locked(e, pkt, NFCS_NCI_EMUL_HDR_LEN + n, ready, &meta);
		if (ret != 0) {
			return ret;
		}
		off += n;
	} while (off < len);

	return 0;
}

static struct nfcs_nci_emul_cfg *cfg_find_locked(struct nfcs_nci_emul *e, uint16_t id)
{
	for (uint8_t i = 0U; i < e->cfg_count; i++) {
		if (e->cfg[i].id == id) {
			return &e->cfg[i];
		}
	}

	return NULL;
}

static uint8_t cfg_id_len(struct nfcs_nci_emul *e, uint8_t first)
{
	uint8_t n = 1U;

	if (e->ops != NULL && e->ops->cfg_id_len != NULL) {
		n = e->ops->cfg_id_len(first);
	}

	return (n == 2U) ? 2U : 1U;
}

/* ---- Generic command handling (lock released, owner thread) ---- */

static void reply_status(struct nfcs_nci_emul *e, uint8_t gid, uint8_t oid, uint8_t status)
{
	nfcs_nci_emul_reply(e, gid, oid, &status, 1U);
}

static void cmd_reset(struct nfcs_nci_emul *e, const uint8_t *p, size_t len)
{
	uint8_t ntf[5U + NFCS_NCI_EMUL_MFR_MAX];
	struct nfcs_nci_emul_reset_info ri;
	k_spinlock_key_t key;
	uint8_t status;
	size_t n;

	if (len < 1U || p[0] > RESET_RESET) {
		reply_status(e, NFCS_NCI_EMUL_GID_CORE, NFCS_NCI_EMUL_OID_RESET,
			     NFCS_NCI_EMUL_STATUS_SYNTAX_ERROR);
		return;
	}

	key = k_spin_lock(&e->lock);
	/* All buffered data and control packets are deleted. NCI 2.0 section 4.1. */
	e->data_open = false;
	e->data_len = 0U;
	e->conn_open = false;
	e->conn_credits = 0U;
	if (p[0] == RESET_RESET) {
		/* Configuration Parameters back to their defaults. NCI 2.0 section 4.1. */
		for (uint8_t i = 0U; i < e->cfg_count; i++) {
			if (!e->cfg[i].nonvolatile) {
				e->cfg[i].len = e->cfg[i].def_len;
				(void)memcpy(e->cfg[i].val, e->cfg[i].def, e->cfg[i].def_len);
			}
		}
	}
	e->stats.resets++;
	e->nci_state = NCI_RESET;
	ri = e->reset_info;
	k_spin_unlock(&e->lock, key);

	reply_status(e, NFCS_NCI_EMUL_GID_CORE, NFCS_NCI_EMUL_OID_RESET, NFCS_NCI_EMUL_STATUS_OK);

	if (p[0] == RESET_KEEP) {
		status = ri.cfg_status_keep;
	} else {
		status = (ri.cfg_status_type1 >= 0) ? (uint8_t)ri.cfg_status_type1 : 0x01U;
	}
	n = MIN(ri.mfr_sent, NFCS_NCI_EMUL_MFR_MAX);
	ntf[0] = ri.trigger;
	ntf[1] = status;
	ntf[2] = ri.version;
	ntf[3] = ri.mfr_id;
	ntf[4] = ri.mfr_len;
	(void)memcpy(&ntf[5], ri.mfr, n);
	(void)nfcs_nci_emul_queue_ntf(e, NFCS_NCI_EMUL_GID_CORE, NFCS_NCI_EMUL_OID_RESET, ntf,
				      5U + n, 0U);
}

static void cmd_init(struct nfcs_nci_emul *e, const uint8_t *p, size_t len)
{
	uint8_t rsp[14U + 2U * NFCS_NCI_EMUL_INTF_MAX];
	struct nfcs_nci_emul_init_info ii;
	k_spinlock_key_t key = k_spin_lock(&e->lock);
	bool after_reset = e->nci_state == NCI_RESET;
	size_t n = 0U;

	if (!after_reset) {
		/* Only following a successful reset. NCI 2.0 section 4.2. */
		violate_locked(e, "CORE_INIT_CMD not right after a reset");
	} else if (len != 2U) {
		violate_locked(e, "CORE_INIT_CMD payload not 2 octets");
	} else if (p[0] != 0U || p[1] != 0U) {
		/* Every Feature Enable bit is RFU. NCI 2.0 Table 9. */
		violate_locked(e, "CORE_INIT_CMD Feature Enable not 0x0000");
	} else {
		/* A valid CORE_INIT_CMD. */
	}
	ii = e->init_info;
	k_spin_unlock(&e->lock, key);

	if (!after_reset) {
		reply_status(e, NFCS_NCI_EMUL_GID_CORE, NFCS_NCI_EMUL_OID_INIT,
			     NFCS_NCI_EMUL_STATUS_SEMANTIC_ERROR);
		return;
	}
	if (len != 2U) {
		reply_status(e, NFCS_NCI_EMUL_GID_CORE, NFCS_NCI_EMUL_OID_INIT,
			     NFCS_NCI_EMUL_STATUS_SYNTAX_ERROR);
		return;
	}

	/* Field order of CORE_INIT_RSP. NCI 2.0 Table 8. */
	rsp[n++] = ii.status;
	(void)memcpy(&rsp[n], ii.features, 4U);
	n += 4U;
	rsp[n++] = ii.max_logical_conns;
	rsp[n++] = (uint8_t)(ii.max_routing_table & 0xFFU);
	rsp[n++] = (uint8_t)(ii.max_routing_table >> 8);
	rsp[n++] = ii.max_ctrl_payload;
	rsp[n++] = ii.hci_max_data;
	rsp[n++] = ii.hci_credits;
	rsp[n++] = (uint8_t)(ii.max_nfcv_frame & 0xFFU);
	rsp[n++] = (uint8_t)(ii.max_nfcv_frame >> 8);
	rsp[n++] = MIN(ii.intf_count, NFCS_NCI_EMUL_INTF_MAX);
	for (uint8_t i = 0U; i < MIN(ii.intf_count, NFCS_NCI_EMUL_INTF_MAX); i++) {
		rsp[n++] = ii.intf[i];
		rsp[n++] = 0U;
	}

	key = k_spin_lock(&e->lock);
	if (ii.status == NFCS_NCI_EMUL_STATUS_OK) {
		e->nci_state = NCI_READY;
		e->max_ctrl_in_use = ii.max_ctrl_payload;
	}
	k_spin_unlock(&e->lock, key);

	nfcs_nci_emul_reply(e, NFCS_NCI_EMUL_GID_CORE, NFCS_NCI_EMUL_OID_INIT, rsp, n);
}

/* Reads one parameter ID at @p p[*off]; false if the payload ends first. */
static bool read_id(struct nfcs_nci_emul *e, const uint8_t *p, size_t len, size_t *off,
		    uint16_t *id, uint8_t *id_len)
{
	if (*off >= len) {
		return false;
	}
	*id_len = cfg_id_len(e, p[*off]);
	if (*off + *id_len > len) {
		return false;
	}
	*id = (*id_len == 2U) ? sys_get_be16(&p[*off]) : p[*off];
	*off += *id_len;

	return true;
}

static size_t put_id(uint8_t *out, uint16_t id, uint8_t id_len)
{
	if (id_len == 2U) {
		out[0] = (uint8_t)(id >> 8);
		out[1] = (uint8_t)(id & 0xFFU);
		return 2U;
	}
	out[0] = (uint8_t)id;

	return 1U;
}

/* CORE_SET_CONFIG_CMD. NCI 2.0 section 4.3.1, Table 11. */
static void cmd_set_config(struct nfcs_nci_emul *e, const uint8_t *p, size_t len)
{
	uint8_t rsp[255];
	size_t rn = 2U;
	size_t off = 1U;
	uint8_t invalid = 0U;
	k_spinlock_key_t key;
	bool syntax = len < 1U;

	key = k_spin_lock(&e->lock);
	e->stats.cfg_sets++;
	for (uint8_t i = 0U; !syntax && i < p[0]; i++) {
		struct nfcs_nci_emul_cfg *c;
		uint16_t id;
		uint8_t id_len;
		uint8_t vlen;

		if (!read_id(e, p, len, &off, &id, &id_len) || off >= len) {
			syntax = true;
			break;
		}
		vlen = p[off++];
		if (off + vlen > len) {
			syntax = true;
			break;
		}
		c = cfg_find_locked(e, id);
		if (c == NULL || vlen > NFCS_NCI_EMUL_CFG_VAL_MAX) {
			invalid++;
			if (rn + id_len <= sizeof(rsp)) {
				rn += put_id(&rsp[rn], id, id_len);
			}
		} else {
			c->writes++;
			if (!c->frozen) {
				if (vlen == 0U) {
					/* Len 0: back to the default. Table 11. */
					c->len = c->def_len;
					(void)memcpy(c->val, c->def, c->def_len);
				} else {
					c->len = vlen;
					(void)memcpy(c->val, &p[off], vlen);
				}
			}
		}
		off += vlen;
	}
	k_spin_unlock(&e->lock, key);

	if (syntax) {
		reply_status(e, NFCS_NCI_EMUL_GID_CORE, NFCS_NCI_EMUL_OID_SET_CONFIG,
			     NFCS_NCI_EMUL_STATUS_SYNTAX_ERROR);
		return;
	}
	if (invalid == 0U) {
		rn = 2U;
	}
	rsp[0] = (invalid == 0U) ? NFCS_NCI_EMUL_STATUS_OK : NFCS_NCI_EMUL_STATUS_INVALID_PARAM;
	rsp[1] = invalid;
	nfcs_nci_emul_reply(e, NFCS_NCI_EMUL_GID_CORE, NFCS_NCI_EMUL_OID_SET_CONFIG, rsp, rn);
}

/* CORE_GET_CONFIG_CMD. NCI 2.0 section 4.3.2, Table 12. */
static void cmd_get_config(struct nfcs_nci_emul *e, const uint8_t *p, size_t len)
{
	uint8_t ok[255];
	uint8_t bad[255];
	size_t on = 2U;
	size_t bn = 2U;
	uint8_t okc = 0U;
	uint8_t badc = 0U;
	bool truncated = false;
	bool syntax = len < 1U;
	size_t off = 1U;
	k_spinlock_key_t key = k_spin_lock(&e->lock);

	for (uint8_t i = 0U; !syntax && i < p[0]; i++) {
		struct nfcs_nci_emul_cfg *c;
		uint16_t id;
		uint8_t id_len;

		if (!read_id(e, p, len, &off, &id, &id_len)) {
			syntax = true;
			break;
		}
		c = cfg_find_locked(e, id);
		if (c == NULL) {
			if (bn + id_len + 1U <= sizeof(bad)) {
				bn += put_id(&bad[bn], id, id_len);
				bad[bn++] = 0U;
				badc++;
			}
		} else if (on + id_len + 1U + c->len <= sizeof(ok)) {
			on += put_id(&ok[on], id, id_len);
			ok[on++] = c->len;
			(void)memcpy(&ok[on], c->val, c->len);
			on += c->len;
			okc++;
		} else {
			truncated = true;
		}
	}
	k_spin_unlock(&e->lock, key);

	if (syntax) {
		reply_status(e, NFCS_NCI_EMUL_GID_CORE, NFCS_NCI_EMUL_OID_GET_CONFIG,
			     NFCS_NCI_EMUL_STATUS_SYNTAX_ERROR);
	} else if (badc > 0U) {
		/* Only the unavailable IDs, Len 0. NCI 2.0 section 4.3.2. */
		bad[0] = NFCS_NCI_EMUL_STATUS_INVALID_PARAM;
		bad[1] = badc;
		nfcs_nci_emul_reply(e, NFCS_NCI_EMUL_GID_CORE, NFCS_NCI_EMUL_OID_GET_CONFIG, bad,
				    bn);
	} else {
		ok[0] = truncated ? NFCS_NCI_EMUL_STATUS_MSG_SIZE : NFCS_NCI_EMUL_STATUS_OK;
		ok[1] = okc;
		nfcs_nci_emul_reply(e, NFCS_NCI_EMUL_GID_CORE, NFCS_NCI_EMUL_OID_GET_CONFIG, ok,
				    on);
	}
}

static void cmd_generic(struct nfcs_nci_emul *e, uint8_t gid, uint8_t oid, const uint8_t *p,
			size_t len)
{
	k_spinlock_key_t key;
	uint8_t state;

	if (gid == NFCS_NCI_EMUL_GID_CORE && oid == NFCS_NCI_EMUL_OID_RESET) {
		cmd_reset(e, p, len);
		return;
	}
	if (gid == NFCS_NCI_EMUL_GID_CORE && oid == NFCS_NCI_EMUL_OID_INIT) {
		cmd_init(e, p, len);
		return;
	}

	key = k_spin_lock(&e->lock);
	state = e->nci_state;
	if (state != NCI_READY) {
		/* Nothing but CORE_RESET_CMD and CORE_INIT_CMD before. NCI 2.0 section 4.2. */
		violate_locked(e, "command before the controller was initialised");
	}
	k_spin_unlock(&e->lock, key);
	if (state != NCI_READY) {
		reply_status(e, gid, oid, NFCS_NCI_EMUL_STATUS_SEMANTIC_ERROR);
		return;
	}

	if (gid == NFCS_NCI_EMUL_GID_CORE && oid == NFCS_NCI_EMUL_OID_SET_CONFIG) {
		cmd_set_config(e, p, len);
	} else if (gid == NFCS_NCI_EMUL_GID_CORE && oid == NFCS_NCI_EMUL_OID_GET_CONFIG) {
		cmd_get_config(e, p, len);
	} else if (gid == NFCS_NCI_EMUL_GID_RF && e->rf != NULL) {
		nfcs_nci_emul_rf_cmd(e, oid, p, len);
	} else {
		/* Unknown command. NCI 2.0 section 3.2.2. */
		reply_status(e, gid, oid, NFCS_NCI_EMUL_STATUS_SYNTAX_ERROR);
	}
}

/* Takes the first script for (gid, oid), using one of its times. */
static bool script_take_locked(struct nfcs_nci_emul *e, uint8_t gid, uint8_t oid,
			       struct nfcs_nci_emul_script *out)
{
	for (uint8_t i = 0U; i < NFCS_NCI_EMUL_SCRIPT_MAX; i++) {
		if (e->script_times[i] > 0U && e->scripts[i].gid == gid &&
		    e->scripts[i].oid == oid) {
			*out = e->scripts[i];
			e->script_times[i]--;
			return true;
		}
	}

	return false;
}

static void dispatch(struct nfcs_nci_emul *e, uint8_t gid, uint8_t oid, const uint8_t *p,
		     size_t len, uint32_t cmd_cyc)
{
	struct nfcs_nci_emul_script s;
	k_spinlock_key_t key = k_spin_lock(&e->lock);
	bool scripted = script_take_locked(e, gid, oid, &s);
	int handled = -ENOENT;

	if (scripted && s.mode == NFCS_NCI_EMUL_SILENT) {
		/* No effect and no answer: the response stays outstanding. */
		e->rsp_outstanding = true;
		k_spin_unlock(&e->lock, key);
		return;
	}
	if (gid == NFCS_NCI_EMUL_GID_CORE && oid == NFCS_NCI_EMUL_OID_RESET) {
		/* Buffers are emptied by a reset. NCI 2.0 section 4.1. */
		q_clear_locked(e);
	}
	k_spin_unlock(&e->lock, key);
	if (gid == NFCS_NCI_EMUL_GID_CORE && oid == NFCS_NCI_EMUL_OID_RESET && e->rf != NULL) {
		/* RFST_IDLE after a reset. NCI 2.0 section 5.2. */
		nfcs_nci_emul_rf_reset(e);
		if ((len >= 1U) && (p[0] == RESET_RESET)) {
			/* The listen mapping and routing are configuration. NCI 2.0 section 4.1. */
			nfcs_nci_emul_rf_config_reset(e);
		}
	}
	key = k_spin_lock(&e->lock);
	e->rsp_outstanding = true;
	e->cur = scripted ? &e->cur_script : NULL;
	if (scripted) {
		e->cur_script = s;
	}
	e->dispatching = true;
	e->disp_ready_cyc = cmd_cyc + k_us_to_cyc_ceil32(scripted ? s.delay_us : 0U);
	if (scripted && s.mode == NFCS_NCI_EMUL_DEFAULT) {
		for (uint8_t i = 0U; i < s.pre_count; i++) {
			(void)q_push_locked(e, s.pre[i].data, s.pre[i].len, e->disp_ready_cyc,
					    NULL);
		}
	}
	e->suppress = scripted && s.mode == NFCS_NCI_EMUL_RAW;
	k_spin_unlock(&e->lock, key);

	if (e->ops != NULL && e->ops->cmd != NULL) {
		handled = e->ops->cmd(e, gid, oid, p, len);
	}
	if (handled == -ENOENT) {
		cmd_generic(e, gid, oid, p, len);
	}

	key = k_spin_lock(&e->lock);
	e->suppress = false;
	if (scripted && s.mode == NFCS_NCI_EMUL_RAW) {
		for (uint8_t i = 0U; i < s.raw_count; i++) {
			struct nfcs_nci_emul_qitem meta = {0};
			const uint8_t *d = s.raw[i].data;

			if (s.raw[i].len >= NFCS_NCI_EMUL_HDR_LEN &&
			    (d[0] >> HDR_MT_SHIFT) == NFCS_NCI_EMUL_MT_RSP &&
			    (d[0] & HDR_PBF) == 0U) {
				meta.rsp_end = true;
			}
			(void)q_push_locked(e, d, s.raw[i].len, e->disp_ready_cyc, &meta);
		}
	}
	e->dispatching = false;
	e->cur = NULL;
	k_spin_unlock(&e->lock, key);
}

/*
 * A data packet of the host. NCI 2.0 sections 3.3, 3.4.3, 3.6, 4.4.4.
 * Returns true when it completed a data message, in data_buf.
 */
static bool data_rx_locked(struct nfcs_nci_emul *e, const uint8_t *pkt, size_t len)
{
	uint8_t conn = pkt[0] & HDR_LOW_MASK;
	bool more = (pkt[0] & HDR_PBF) != 0U;
	size_t n = len - NFCS_NCI_EMUL_HDR_LEN;

	if ((pkt[1] & HDR_CR_MASK) != 0U) {
		violate_locked(e, "CR of a host data packet not 0");
	}
	if (conn != 0U) {
		violate_locked(e, "data on a connection other than the Static RF Connection");
		return false;
	}
	if (!e->conn_open) {
		violate_locked(e, "data while no RF interface is active");
		return false;
	}
	if (n > e->conn_max) {
		violate_locked(e, "data packet longer than Max Data Packet Payload Size");
	}
	if (e->conn_credits != NFCS_NCI_EMUL_NO_FLOW_CONTROL) {
		if (e->conn_credits == 0U) {
			e->stats.data_without_credit++;
			violate_locked(e, "data packet sent with no credit");
		} else {
			e->conn_credits--;
		}
		if (e->credit_mode == NFCS_NCI_EMUL_CREDIT_NTF) {
			/* One entry: Conn ID 0, one credit. NCI 2.0 Table 18. */
			static const uint8_t give[] = {0x01U, 0x00U, 0x01U};
			struct nfcs_nci_emul_qitem meta = {.credit_n = 1U};
			uint32_t ready = k_cycle_get_32() + k_us_to_cyc_ceil32(e->credit_delay_us);

			(void)q_ctrl_locked(e, NFCS_NCI_EMUL_MT_NTF, NFCS_NCI_EMUL_GID_CORE,
					    NFCS_NCI_EMUL_OID_CONN_CREDITS, give, sizeof(give), 0U,
					    ready, &meta);
		}
	}

	if (!e->data_open) {
		e->data_len = 0U;
		e->data_segs = 0U;
		e->data_open = true;
	}
	if (e->data_len + n > NFCS_NCI_EMUL_DATA_MAX) {
		violate_locked(e, "host data message longer than the log keeps (test sizing)");
		n = NFCS_NCI_EMUL_DATA_MAX - e->data_len;
	}
	(void)memcpy(&e->data_buf[e->data_len], &pkt[3], n);
	e->data_len += (uint16_t)n;
	e->data_segs++;
	if (!more) {
		struct nfcs_nci_emul_datamsg *m =
			&e->data[e->data_count % NFCS_NCI_EMUL_DATA_LOG_DEPTH];

		m->len = e->data_len;
		m->segments = e->data_segs;
		(void)memcpy(m->buf, e->data_buf, e->data_len);
		e->data_count++;
		e->data_open = false;
		return true;
	}

	return false;
}

/* ---- Public ---- */

void nfcs_nci_emul_init(struct nfcs_nci_emul *emul, const struct nfcs_nci_emul_ops *ops, void *ctx)
{
	emul->ops = ops;
	emul->ctx = ctx;
	emul->rf = NULL;
	k_timer_init(&emul->timer, timer_expired, NULL);
	nfcs_nci_emul_restart(emul);
}

void *nfcs_nci_emul_ctx(const struct nfcs_nci_emul *emul)
{
	return emul->ctx;
}

void nfcs_nci_emul_restart(struct nfcs_nci_emul *emul)
{
	k_spinlock_key_t key = k_spin_lock(&emul->lock);
	bool was = emul->notified;

	k_timer_stop(&emul->timer);
	(void)memset(&emul->powered, 0, sizeof(*emul) - offsetof(struct nfcs_nci_emul, powered));
	emul->powered = true;
	emul->nci_state = NCI_NONE;
	emul->violation = "none";
	emul->credit_mode = NFCS_NCI_EMUL_CREDIT_NTF;
	/* Test identity of a generic controller: NCI 2.0 (Table 6), no manufacturer. */
	emul->reset_info.trigger = NFCS_NCI_EMUL_TRIGGER_CMD;
	emul->reset_info.cfg_status_keep = 0x00U;
	emul->reset_info.cfg_status_type1 = -1;
	emul->reset_info.version = 0x20U;
	emul->reset_info.mfr_id = 0x00U;
	emul->reset_info.mfr_len = 2U;
	emul->reset_info.mfr_sent = 2U;
	emul->reset_info.mfr[0] = 0xC1U;
	emul->reset_info.mfr[1] = 0xC2U;
	emul->init_info.status = NFCS_NCI_EMUL_STATUS_OK;
	emul->init_info.max_ctrl_payload = 255U;
	/* At least 64. NCI 2.0 Table 8. */
	emul->init_info.max_nfcv_frame = 64U;
	emul->init_info.intf_count = 2U;
	emul->init_info.intf[0] = 0x01U;
	emul->init_info.intf[1] = 0x02U;
	emul->max_ctrl_in_use = 255U;
	k_spin_unlock(&emul->lock, key);

	if (was && emul->ops != NULL && emul->ops->pending_changed != NULL) {
		emul->ops->pending_changed(emul, false);
	}
}

int nfcs_nci_emul_host_write(struct nfcs_nci_emul *emul, const uint8_t *pkt, size_t len)
{
	struct nfcs_nci_emul *e = emul;
	k_spinlock_key_t key = k_spin_lock(&e->lock);
	uint32_t now = k_cycle_get_32();
	uint8_t mt;
	uint8_t gid;
	uint8_t oid;
	size_t n;

	if (!e->powered || (e->booting && !cyc_reached(now, e->boot_end_cyc))) {
		e->stats.writes_not_ready++;
		e->stats.writes_refused++;
		violate_locked(e, e->powered ? "write before the controller finished booting"
					     : "write while the controller is powered off");
		k_spin_unlock(&e->lock, key);
		return -EAGAIN;
	}
	e->booting = false;
	if (e->refuse > 0U) {
		e->refuse--;
		e->stats.writes_refused++;
		k_spin_unlock(&e->lock, key);
		return -EAGAIN;
	}
	if (head_visible_locked(e, now)) {
		uint32_t since = cyc_later(e->head_since_cyc, q_at(e, 0)->ready_cyc);

		if (cyc_reached(now, since + k_us_to_cyc_ceil32(EMUL_PENDING_GRACE_US))) {
			e->stats.write_while_pending++;
			violate_locked(e, "packet written while the controller had one waiting");
		}
	}
	if (pkt == NULL || len < NFCS_NCI_EMUL_HDR_LEN || len > NFCS_NCI_EMUL_PKT_MAX ||
	    len != NFCS_NCI_EMUL_HDR_LEN + pkt[2]) {
		violate_locked(e, "packet length differs from its header");
		k_spin_unlock(&e->lock, key);
		return 0;
	}

	{
		struct nfcs_nci_emul_logpkt *l = &e->log[e->log_count % NFCS_NCI_EMUL_LOG_DEPTH];

		(void)memcpy(l->buf, pkt, len);
		l->len = (uint16_t)len;
		l->cyc = now;
		e->log_count++;
	}

	mt = pkt[0] >> HDR_MT_SHIFT;
	if (mt == NFCS_NCI_EMUL_MT_DATA) {
		/* Only the owner thread writes, so data_buf stays as it is below. */
		bool done = data_rx_locked(e, pkt, len);

		k_spin_unlock(&e->lock, key);
		if (done && e->rf != NULL) {
			nfcs_nci_emul_rf_data(e, e->data_buf, e->data_len);
		}
		notify(e);
		return 0;
	}
	if (mt != NFCS_NCI_EMUL_MT_CMD) {
		/* A Response or Notification received by the NFCC is ignored (NCI 2.0 3.2.2). */
		violate_locked(e, "host sent a packet that is neither a command nor data");
		k_spin_unlock(&e->lock, key);
		return 0;
	}

	gid = pkt[0] & HDR_LOW_MASK;
	oid = pkt[1] & HDR_OID_MASK;
	n = pkt[2];
	if ((pkt[1] & ~HDR_OID_MASK) != 0U) {
		violate_locked(e, "RFU bits of a command header set");
	}
	if (e->nci_state == NCI_READY && n > e->max_ctrl_in_use) {
		/* NCI 2.0 section 3.5. */
		violate_locked(e, "command packet longer than Max Control Packet Payload Size");
	}
	if (e->cmd_open && ((pkt[0] & ~HDR_PBF) != e->cmd_hdr0 || oid != e->cmd_oid)) {
		/* Same MT, GID and OID in every segment. NCI 2.0 section 3.5. */
		violate_locked(e, "segments of one command differ in GID or OID");
		e->cmd_open = false;
	}
	if (!e->cmd_open) {
		e->cmd_hdr0 = pkt[0] & ~HDR_PBF;
		e->cmd_oid = oid;
		e->cmd_len = 0U;
		e->cmd_segs = 0U;
	}
	if (e->cmd_len + n > sizeof(e->cmd_buf)) {
		violate_locked(e, "command longer than 255 octets");
		n = sizeof(e->cmd_buf) - e->cmd_len;
	}
	(void)memcpy(&e->cmd_buf[e->cmd_len], &pkt[3], n);
	e->cmd_len += (uint16_t)n;
	e->cmd_segs++;

	if ((pkt[0] & HDR_PBF) != 0U) {
		if (e->nci_state != NCI_READY) {
			violate_locked(e, "command segmented before CORE_INIT_RSP");
		} else if (pkt[2] != e->max_ctrl_in_use) {
			/* Every segment but the last carries exactly that size (NCI 2.0 3.5). */
			violate_locked(e, "segment other than the last not of Max Control Packet "
					  "Payload Size");
		} else {
			/* A valid segment. */
		}
		e->cmd_open = true;
		k_spin_unlock(&e->lock, key);
		return 0;
	}

	e->cmd_open = false;
	if (e->rsp_outstanding) {
		/* NCI 2.0 section 3.2.1. */
		e->stats.cmd_before_rsp++;
		violate_locked(e, "command sent before the response to the previous one was read");
	}
	{
		struct nfcs_nci_emul_cmd *c = &e->cmds[e->cmd_count % NFCS_NCI_EMUL_CMD_LOG_DEPTH];

		c->gid = gid;
		c->oid = oid;
		c->segments = e->cmd_segs;
		c->len = e->cmd_len;
		(void)memcpy(c->payload, e->cmd_buf, e->cmd_len);
		c->cyc = now;
		e->cmd_count++;
		(void)memcpy(e->disp_buf, e->cmd_buf, e->cmd_len);
	}
	n = e->cmd_len;
	k_spin_unlock(&e->lock, key);

	dispatch(e, gid, oid, e->disp_buf, n, now);
	notify(e);

	return 0;
}

bool nfcs_nci_emul_write_refused_next(struct nfcs_nci_emul *emul)
{
	k_spinlock_key_t key = k_spin_lock(&emul->lock);
	bool refused = !emul->powered || emul->refuse > 0U ||
		       (emul->booting && !cyc_reached(k_cycle_get_32(), emul->boot_end_cyc));

	k_spin_unlock(&emul->lock, key);

	return refused;
}

bool nfcs_nci_emul_pending(struct nfcs_nci_emul *emul)
{
	k_spinlock_key_t key = k_spin_lock(&emul->lock);
	bool visible = head_visible_locked(emul, k_cycle_get_32());

	k_spin_unlock(&emul->lock, key);

	return visible;
}

const uint8_t *nfcs_nci_emul_head(struct nfcs_nci_emul *emul, size_t *len)
{
	k_spinlock_key_t key = k_spin_lock(&emul->lock);
	const uint8_t *p = NULL;

	if (head_visible_locked(emul, k_cycle_get_32())) {
		struct nfcs_nci_emul_qitem *it = q_at(emul, 0);

		p = it->buf;
		*len = it->len;
	}
	k_spin_unlock(&emul->lock, key);

	return p;
}

void nfcs_nci_emul_head_done(struct nfcs_nci_emul *emul)
{
	struct nfcs_nci_emul *e = emul;
	k_spinlock_key_t key = k_spin_lock(&e->lock);
	struct nfcs_nci_emul_qitem *it;
	bool was = e->notified;
	uint32_t now = k_cycle_get_32();

	if (e->q_count == 0U) {
		k_spin_unlock(&e->lock, key);
		return;
	}
	it = q_at(e, 0);
	if (it->rsp_end) {
		e->rsp_outstanding = false;
	}
	switch (it->action) {
	case ACT_OPEN:
		e->conn_open = true;
		e->conn_max = it->act_max;
		e->conn_credits = it->act_credits;
		break;
	case ACT_CLOSE:
		e->conn_open = false;
		break;
	default:
		break;
	}
	if (it->credit_n > 0U) {
		if (e->conn_open && e->conn_credits != NFCS_NCI_EMUL_NO_FLOW_CONTROL) {
			e->conn_credits = (uint8_t)MIN(0xFEU, e->conn_credits + it->credit_n);
		}
		e->stats.credits_given += it->credit_n;
		e->last_credit_cyc = cyc_later(e->head_since_cyc, it->ready_cyc);
	}
	e->stats.packets_read++;
	e->q_head = (uint8_t)((e->q_head + 1U) % NFCS_NCI_EMUL_QUEUE_DEPTH);
	e->q_count--;
	e->head_since_cyc = now;
	/* The request falls after every packet, and rises again for the next. */
	e->notified = false;
	k_spin_unlock(&e->lock, key);

	if (was && e->ops != NULL && e->ops->pending_changed != NULL) {
		e->ops->pending_changed(e, false);
	}
	notify(e);
}

int nfcs_nci_emul_host_read(struct nfcs_nci_emul *emul, uint8_t *buf, size_t cap, size_t *len)
{
	k_spinlock_key_t key = k_spin_lock(&emul->lock);
	struct nfcs_nci_emul_qitem *it;

	if (emul->fail_read > 0U) {
		emul->fail_read--;
		k_spin_unlock(&emul->lock, key);
		return -EIO;
	}
	if (!head_visible_locked(emul, k_cycle_get_32())) {
		emul->stats.read_while_idle++;
		violate_locked(emul, "read with no packet waiting");
		k_spin_unlock(&emul->lock, key);
		return -ENODATA;
	}
	it = q_at(emul, 0);
	if (cap < it->len) {
		k_spin_unlock(&emul->lock, key);
		return -ENOMEM;
	}
	(void)memcpy(buf, it->buf, it->len);
	*len = it->len;
	k_spin_unlock(&emul->lock, key);

	nfcs_nci_emul_head_done(emul);

	return 0;
}

void nfcs_nci_emul_violate(struct nfcs_nci_emul *emul, const char *reason)
{
	k_spinlock_key_t key = k_spin_lock(&emul->lock);

	violate_locked(emul, reason);
	k_spin_unlock(&emul->lock, key);
}

void nfcs_nci_emul_read_idle(struct nfcs_nci_emul *emul)
{
	k_spinlock_key_t key = k_spin_lock(&emul->lock);

	emul->stats.read_while_idle++;
	violate_locked(emul, "read with no packet waiting");
	k_spin_unlock(&emul->lock, key);
}

static void drop_state_locked(struct nfcs_nci_emul *e)
{
	q_clear_locked(e);
	e->nci_state = NCI_NONE;
	e->cmd_open = false;
	e->data_open = false;
	e->conn_open = false;
	e->conn_credits = 0U;
	e->rsp_outstanding = false;
	e->max_ctrl_in_use = 255U;
}

void nfcs_nci_emul_hard_reset(struct nfcs_nci_emul *emul, uint32_t boot_us)
{
	k_spinlock_key_t key = k_spin_lock(&emul->lock);
	bool was = emul->notified;

	drop_state_locked(emul);
	emul->notified = false;
	emul->powered = true;
	emul->booting = boot_us > 0U;
	emul->boot_end_cyc = k_cycle_get_32() + k_us_to_cyc_ceil32(boot_us);
	emul->stats.hard_resets++;
	if (emul->power_on_ntf) {
		/* Reset Trigger 0x01, configuration reset. NCI 2.0 Tables 5, 7. */
		uint8_t ntf[5U + NFCS_NCI_EMUL_MFR_MAX];
		size_t n = MIN(emul->reset_info.mfr_sent, NFCS_NCI_EMUL_MFR_MAX);

		ntf[0] = NFCS_NCI_EMUL_TRIGGER_POWER_ON;
		ntf[1] = 0x01U;
		ntf[2] = emul->reset_info.version;
		ntf[3] = emul->reset_info.mfr_id;
		ntf[4] = emul->reset_info.mfr_len;
		(void)memcpy(&ntf[5], emul->reset_info.mfr, n);
		(void)q_ctrl_locked(emul, NFCS_NCI_EMUL_MT_NTF, NFCS_NCI_EMUL_GID_CORE,
				    NFCS_NCI_EMUL_OID_RESET, ntf, 5U + n, 0U, emul->boot_end_cyc,
				    NULL);
	}
	k_spin_unlock(&emul->lock, key);

	if (emul->rf != NULL) {
		nfcs_nci_emul_rf_reset(emul);
	}
	if (was && emul->ops != NULL && emul->ops->pending_changed != NULL) {
		emul->ops->pending_changed(emul, false);
	}
	notify(emul);
}

void nfcs_nci_emul_power_off(struct nfcs_nci_emul *emul)
{
	k_spinlock_key_t key = k_spin_lock(&emul->lock);
	bool was = emul->notified;

	drop_state_locked(emul);
	emul->notified = false;
	emul->powered = false;
	emul->booting = false;
	k_spin_unlock(&emul->lock, key);

	if (emul->rf != NULL) {
		nfcs_nci_emul_rf_reset(emul);
	}

	if (was && emul->ops != NULL && emul->ops->pending_changed != NULL) {
		emul->ops->pending_changed(emul, false);
	}
}

bool nfcs_nci_emul_powered(const struct nfcs_nci_emul *emul)
{
	return emul->powered;
}

void nfcs_nci_emul_power_on_ntf(struct nfcs_nci_emul *emul, bool on)
{
	emul->power_on_ntf = on;
}

void nfcs_nci_emul_reset_info_get(struct nfcs_nci_emul *emul, struct nfcs_nci_emul_reset_info *info)
{
	k_spinlock_key_t key = k_spin_lock(&emul->lock);

	*info = emul->reset_info;
	k_spin_unlock(&emul->lock, key);
}

void nfcs_nci_emul_reset_info_set(struct nfcs_nci_emul *emul,
				  const struct nfcs_nci_emul_reset_info *info)
{
	k_spinlock_key_t key = k_spin_lock(&emul->lock);

	emul->reset_info = *info;
	k_spin_unlock(&emul->lock, key);
}

void nfcs_nci_emul_init_info_get(struct nfcs_nci_emul *emul, struct nfcs_nci_emul_init_info *info)
{
	k_spinlock_key_t key = k_spin_lock(&emul->lock);

	*info = emul->init_info;
	k_spin_unlock(&emul->lock, key);
}

void nfcs_nci_emul_init_info_set(struct nfcs_nci_emul *emul,
				 const struct nfcs_nci_emul_init_info *info)
{
	k_spinlock_key_t key = k_spin_lock(&emul->lock);

	emul->init_info = *info;
	k_spin_unlock(&emul->lock, key);
}

void nfcs_nci_emul_reply(struct nfcs_nci_emul *emul, uint8_t gid, uint8_t oid,
			 const uint8_t *payload, size_t len)
{
	uint8_t buf[255];
	k_spinlock_key_t key = k_spin_lock(&emul->lock);
	const struct nfcs_nci_emul_script *s = emul->cur;
	struct nfcs_nci_emul_qitem meta = {.rsp_end = true};
	size_t n = MIN(len, sizeof(buf));
	uint8_t seg = 0U;

	if (n > 0U) {
		(void)memcpy(buf, payload, n);
	}
	if (s != NULL && s->mode == NFCS_NCI_EMUL_DEFAULT) {
		size_t extra = MIN((size_t)s->extra, sizeof(buf) - n);

		(void)memset(&buf[n], EXTRA_BYTE, extra);
		n += extra;
		seg = s->seg;
	}
	(void)q_ctrl_locked(emul, NFCS_NCI_EMUL_MT_RSP, gid, oid, buf, n, seg,
			    ready_at_locked(emul, 0U), &meta);
	k_spin_unlock(&emul->lock, key);
}

int nfcs_nci_emul_queue_ntf(struct nfcs_nci_emul *emul, uint8_t gid, uint8_t oid,
			    const uint8_t *payload, size_t len, uint32_t delay_us)
{
	k_spinlock_key_t key = k_spin_lock(&emul->lock);
	int ret = q_ctrl_locked(emul, NFCS_NCI_EMUL_MT_NTF, gid, oid, payload, len, emul->ctrl_seg,
				ready_at_locked(emul, delay_us), NULL);
	bool in_cmd = emul->dispatching;

	k_spin_unlock(&emul->lock, key);
	if (!in_cmd) {
		notify(emul);
	}

	return ret;
}

int nfcs_nci_emul_queue_data(struct nfcs_nci_emul *emul, uint8_t conn_id, uint8_t cr,
			     const uint8_t *payload, size_t len, uint32_t delay_us)
{
	k_spinlock_key_t key = k_spin_lock(&emul->lock);
	int ret = q_data_locked(emul, conn_id, cr, payload, len, ready_at_locked(emul, delay_us));
	bool in_cmd = emul->dispatching;

	k_spin_unlock(&emul->lock, key);
	if (!in_cmd) {
		notify(emul);
	}

	return ret;
}

int nfcs_nci_emul_queue_pkt(struct nfcs_nci_emul *emul, const uint8_t *pkt, size_t len,
			    uint32_t delay_us)
{
	k_spinlock_key_t key;
	struct nfcs_nci_emul_qitem meta = {0};
	bool in_cmd;
	int ret;

	if (pkt == NULL || len < NFCS_NCI_EMUL_HDR_LEN || len > NFCS_NCI_EMUL_PKT_MAX) {
		return -EINVAL;
	}
	if ((pkt[0] >> HDR_MT_SHIFT) == NFCS_NCI_EMUL_MT_DATA && (pkt[0] & HDR_LOW_MASK) == 0U) {
		meta.credit_n = pkt[1] & HDR_CR_MASK;
	}
	key = k_spin_lock(&emul->lock);
	ret = q_push_locked(emul, pkt, len, ready_at_locked(emul, delay_us), &meta);
	in_cmd = emul->dispatching;
	k_spin_unlock(&emul->lock, key);
	if (!in_cmd) {
		notify(emul);
	}

	return ret;
}

void nfcs_nci_emul_seg_set(struct nfcs_nci_emul *emul, uint8_t ctrl, uint8_t data)
{
	k_spinlock_key_t key = k_spin_lock(&emul->lock);

	emul->ctrl_seg = ctrl;
	emul->data_seg = data;
	k_spin_unlock(&emul->lock, key);
}

size_t nfcs_nci_emul_queued(struct nfcs_nci_emul *emul)
{
	return emul->q_count;
}

int nfcs_nci_emul_script(struct nfcs_nci_emul *emul, const struct nfcs_nci_emul_script *script)
{
	k_spinlock_key_t key = k_spin_lock(&emul->lock);
	int ret = -ENOMEM;

	for (uint8_t i = 0U; i < NFCS_NCI_EMUL_SCRIPT_MAX; i++) {
		if (emul->script_times[i] == 0U) {
			emul->scripts[i] = *script;
			emul->script_times[i] = (script->times == 0U) ? 1U : script->times;
			ret = 0;
			break;
		}
	}
	k_spin_unlock(&emul->lock, key);

	return ret;
}

size_t nfcs_nci_emul_scripts_left(struct nfcs_nci_emul *emul)
{
	size_t n = 0U;

	for (uint8_t i = 0U; i < NFCS_NCI_EMUL_SCRIPT_MAX; i++) {
		n += (emul->script_times[i] > 0U) ? 1U : 0U;
	}

	return n;
}

void nfcs_nci_emul_refuse(struct nfcs_nci_emul *emul, uint32_t count)
{
	emul->refuse = count;
}

void nfcs_nci_emul_fail_read(struct nfcs_nci_emul *emul, uint32_t count)
{
	emul->fail_read = count;
}

int nfcs_nci_emul_activate(struct nfcs_nci_emul *emul, uint8_t intf, uint8_t max_payload,
			   uint8_t credits, uint32_t delay_us)
{
	/* RF_INTF_ACTIVATED_NTF fields in order. NCI 2.0 Table 78. */
	uint8_t p[11] = {0};
	struct nfcs_nci_emul_qitem meta = {0};
	k_spinlock_key_t key;
	int ret;

	p[0] = 0x01U; /* RF Discovery ID, test value (Table 67) */
	p[1] = intf;
	if (intf != INTF_NFCEE_DIRECT) {
		p[2] = (intf == INTF_ISO_DEP)   ? PROTOCOL_ISO_DEP
		       : (intf == INTF_NFC_DEP) ? PROTOCOL_NFC_DEP
						: PROTOCOL_T2T;
		p[3] = MODE_A_POLL;
		p[4] = max_payload;
		p[5] = credits;
		p[6] = 0U;          /* no RF Technology Specific Parameters */
		p[7] = MODE_A_POLL; /* Data Exchange RF Technology and Mode */
		p[8] = 0x00U;       /* 106 kbit/s, Table 132 */
		p[9] = 0x00U;
		p[10] = 0U; /* no Activation Parameters */
		meta.action = ACT_OPEN;
		meta.act_max = max_payload;
		meta.act_credits = credits;
	}
	key = k_spin_lock(&emul->lock);
	ret = q_ctrl_locked(emul, NFCS_NCI_EMUL_MT_NTF, NFCS_NCI_EMUL_GID_RF,
			    NFCS_NCI_EMUL_OID_RF_INTF_ACTIVATED, p, sizeof(p), emul->ctrl_seg,
			    ready_at_locked(emul, delay_us), &meta);
	k_spin_unlock(&emul->lock, key);
	notify(emul);

	return ret;
}

int nfcs_nci_emul_queue_activated(struct nfcs_nci_emul *emul, const uint8_t *payload, size_t len,
				  uint32_t delay_us)
{
	struct nfcs_nci_emul_qitem meta = {0};
	k_spinlock_key_t key;
	bool in_cmd;
	int ret;

	/* Octets 0-5 at least: Discovery ID to Initial Number of Credits. NCI 2.0 Table 78. */
	if (payload == NULL || len < 6U || len > 255U) {
		return -EINVAL;
	}
	if (payload[1] != INTF_NFCEE_DIRECT) {
		meta.action = ACT_OPEN;
		meta.act_max = payload[4];
		meta.act_credits = payload[5];
	}
	key = k_spin_lock(&emul->lock);
	ret = q_ctrl_locked(emul, NFCS_NCI_EMUL_MT_NTF, NFCS_NCI_EMUL_GID_RF,
			    NFCS_NCI_EMUL_OID_RF_INTF_ACTIVATED, payload, len, emul->ctrl_seg,
			    ready_at_locked(emul, delay_us), &meta);
	in_cmd = emul->dispatching;
	k_spin_unlock(&emul->lock, key);
	if (!in_cmd) {
		notify(emul);
	}

	return ret;
}

int nfcs_nci_emul_deactivate(struct nfcs_nci_emul *emul, uint8_t type, uint8_t reason,
			     uint32_t delay_us)
{
	/* RF_DEACTIVATE_NTF: Deactivation Type, Deactivation Reason. NCI 2.0 Tables 79-81. */
	uint8_t p[2] = {type, reason};
	struct nfcs_nci_emul_qitem meta = {.action = ACT_CLOSE};
	k_spinlock_key_t key = k_spin_lock(&emul->lock);
	int ret = q_ctrl_locked(emul, NFCS_NCI_EMUL_MT_NTF, NFCS_NCI_EMUL_GID_RF,
				NFCS_NCI_EMUL_OID_RF_DEACTIVATE, p, sizeof(p), emul->ctrl_seg,
				ready_at_locked(emul, delay_us), &meta);

	k_spin_unlock(&emul->lock, key);
	notify(emul);

	return ret;
}

void nfcs_nci_emul_credit_mode(struct nfcs_nci_emul *emul, enum nfcs_nci_emul_credit_mode mode,
			       uint32_t delay_us)
{
	k_spinlock_key_t key = k_spin_lock(&emul->lock);

	emul->credit_mode = mode;
	emul->credit_delay_us = delay_us;
	k_spin_unlock(&emul->lock, key);
}

int nfcs_nci_emul_credits_give(struct nfcs_nci_emul *emul, uint8_t n, uint32_t delay_us)
{
	/* One entry: Conn ID 0 (Static RF Connection), n credits. NCI 2.0 Table 18. */
	uint8_t p[3] = {0x01U, 0x00U, n};
	struct nfcs_nci_emul_qitem meta = {.credit_n = n};
	k_spinlock_key_t key = k_spin_lock(&emul->lock);
	int ret = q_ctrl_locked(emul, NFCS_NCI_EMUL_MT_NTF, NFCS_NCI_EMUL_GID_CORE,
				NFCS_NCI_EMUL_OID_CONN_CREDITS, p, sizeof(p), 0U,
				ready_at_locked(emul, delay_us), &meta);

	k_spin_unlock(&emul->lock, key);
	notify(emul);

	return ret;
}

uint8_t nfcs_nci_emul_credits(struct nfcs_nci_emul *emul)
{
	return emul->conn_credits;
}

bool nfcs_nci_emul_conn_open(struct nfcs_nci_emul *emul)
{
	return emul->conn_open;
}

uint32_t nfcs_nci_emul_last_credit_cyc(struct nfcs_nci_emul *emul)
{
	return emul->last_credit_cyc;
}

int nfcs_nci_emul_cfg_define(struct nfcs_nci_emul *emul, uint16_t id, const uint8_t *def,
			     uint8_t len, bool nonvolatile)
{
	k_spinlock_key_t key;
	struct nfcs_nci_emul_cfg *c;

	if (len > NFCS_NCI_EMUL_CFG_VAL_MAX) {
		return -EINVAL;
	}
	key = k_spin_lock(&emul->lock);
	c = cfg_find_locked(emul, id);
	if (c == NULL) {
		if (emul->cfg_count >= NFCS_NCI_EMUL_CFG_MAX) {
			k_spin_unlock(&emul->lock, key);
			return -ENOMEM;
		}
		c = &emul->cfg[emul->cfg_count++];
	}
	(void)memset(c, 0, sizeof(*c));
	c->id = id;
	c->id_len = (id > 0xFFU) ? 2U : 1U;
	c->len = len;
	c->def_len = len;
	c->nonvolatile = nonvolatile;
	(void)memcpy(c->val, def, len);
	(void)memcpy(c->def, def, len);
	k_spin_unlock(&emul->lock, key);

	return 0;
}

int nfcs_nci_emul_cfg_get(struct nfcs_nci_emul *emul, uint16_t id, uint8_t *buf, size_t cap,
			  size_t *len)
{
	k_spinlock_key_t key = k_spin_lock(&emul->lock);
	struct nfcs_nci_emul_cfg *c = cfg_find_locked(emul, id);
	int ret = 0;

	if (c == NULL) {
		ret = -ENOENT;
	} else if (cap < c->len) {
		ret = -ENOMEM;
	} else {
		(void)memcpy(buf, c->val, c->len);
		*len = c->len;
	}
	k_spin_unlock(&emul->lock, key);

	return ret;
}

int nfcs_nci_emul_cfg_set(struct nfcs_nci_emul *emul, uint16_t id, const uint8_t *val, uint8_t len)
{
	k_spinlock_key_t key;
	struct nfcs_nci_emul_cfg *c;
	int ret = 0;

	if (len > NFCS_NCI_EMUL_CFG_VAL_MAX) {
		return -EINVAL;
	}
	key = k_spin_lock(&emul->lock);
	c = cfg_find_locked(emul, id);
	if (c == NULL) {
		ret = -ENOENT;
	} else {
		c->len = len;
		(void)memcpy(c->val, val, len);
	}
	k_spin_unlock(&emul->lock, key);

	return ret;
}

int nfcs_nci_emul_cfg_freeze(struct nfcs_nci_emul *emul, uint16_t id, bool frozen)
{
	k_spinlock_key_t key = k_spin_lock(&emul->lock);
	struct nfcs_nci_emul_cfg *c = cfg_find_locked(emul, id);

	if (c != NULL) {
		c->frozen = frozen;
	}
	k_spin_unlock(&emul->lock, key);

	return (c == NULL) ? -ENOENT : 0;
}

uint32_t nfcs_nci_emul_cfg_writes(struct nfcs_nci_emul *emul, uint16_t id)
{
	k_spinlock_key_t key = k_spin_lock(&emul->lock);
	struct nfcs_nci_emul_cfg *c = cfg_find_locked(emul, id);
	uint32_t n = (c == NULL) ? 0U : c->writes;

	k_spin_unlock(&emul->lock, key);

	return n;
}

uint32_t nfcs_nci_emul_pkt_count(struct nfcs_nci_emul *emul)
{
	return emul->log_count;
}

int nfcs_nci_emul_pkt_get(struct nfcs_nci_emul *emul, uint32_t index, uint8_t *buf, size_t cap,
			  size_t *len, uint32_t *cyc)
{
	k_spinlock_key_t key = k_spin_lock(&emul->lock);
	const struct nfcs_nci_emul_logpkt *l = &emul->log[index % NFCS_NCI_EMUL_LOG_DEPTH];
	int ret = 0;

	if (index >= emul->log_count || emul->log_count - index > NFCS_NCI_EMUL_LOG_DEPTH) {
		ret = -ENOENT;
	} else if (cap < l->len) {
		ret = -ENOMEM;
	} else {
		(void)memcpy(buf, l->buf, l->len);
		*len = l->len;
		if (cyc != NULL) {
			*cyc = l->cyc;
		}
	}
	k_spin_unlock(&emul->lock, key);

	return ret;
}

uint32_t nfcs_nci_emul_cmd_count(struct nfcs_nci_emul *emul)
{
	return emul->cmd_count;
}

int nfcs_nci_emul_cmd_get(struct nfcs_nci_emul *emul, uint32_t index, struct nfcs_nci_emul_cmd *cmd)
{
	k_spinlock_key_t key = k_spin_lock(&emul->lock);
	int ret = 0;

	if (index >= emul->cmd_count || emul->cmd_count - index > NFCS_NCI_EMUL_CMD_LOG_DEPTH) {
		ret = -ENOENT;
	} else {
		*cmd = emul->cmds[index % NFCS_NCI_EMUL_CMD_LOG_DEPTH];
	}
	k_spin_unlock(&emul->lock, key);

	return ret;
}

int nfcs_nci_emul_cmd_find_last(struct nfcs_nci_emul *emul, uint8_t gid, uint8_t oid)
{
	k_spinlock_key_t key = k_spin_lock(&emul->lock);
	uint32_t kept = MIN(emul->cmd_count, NFCS_NCI_EMUL_CMD_LOG_DEPTH);
	int ret = -ENOENT;

	for (uint32_t k = 0U; k < kept; k++) {
		uint32_t i = emul->cmd_count - 1U - k;
		const struct nfcs_nci_emul_cmd *c = &emul->cmds[i % NFCS_NCI_EMUL_CMD_LOG_DEPTH];

		if (c->gid == gid && c->oid == oid) {
			ret = (int)i;
			break;
		}
	}
	k_spin_unlock(&emul->lock, key);

	return ret;
}

uint32_t nfcs_nci_emul_cmd_count_of(struct nfcs_nci_emul *emul, uint8_t gid, uint8_t oid)
{
	k_spinlock_key_t key = k_spin_lock(&emul->lock);
	uint32_t kept = MIN(emul->cmd_count, NFCS_NCI_EMUL_CMD_LOG_DEPTH);
	uint32_t n = 0U;

	for (uint32_t k = 0U; k < kept; k++) {
		const struct nfcs_nci_emul_cmd *c =
			&emul->cmds[(emul->cmd_count - 1U - k) % NFCS_NCI_EMUL_CMD_LOG_DEPTH];

		n += (c->gid == gid && c->oid == oid) ? 1U : 0U;
	}
	k_spin_unlock(&emul->lock, key);

	return n;
}

uint32_t nfcs_nci_emul_data_count(struct nfcs_nci_emul *emul)
{
	return emul->data_count;
}

int nfcs_nci_emul_data_get(struct nfcs_nci_emul *emul, uint32_t index, uint8_t *buf, size_t cap,
			   size_t *len, uint8_t *segments)
{
	k_spinlock_key_t key = k_spin_lock(&emul->lock);
	const struct nfcs_nci_emul_datamsg *m = &emul->data[index % NFCS_NCI_EMUL_DATA_LOG_DEPTH];
	int ret = 0;

	if (index >= emul->data_count || emul->data_count - index > NFCS_NCI_EMUL_DATA_LOG_DEPTH) {
		ret = -ENOENT;
	} else if (cap < m->len) {
		ret = -ENOMEM;
	} else {
		(void)memcpy(buf, m->buf, m->len);
		*len = m->len;
		if (segments != NULL) {
			*segments = m->segments;
		}
	}
	k_spin_unlock(&emul->lock, key);

	return ret;
}

void nfcs_nci_emul_stats_get(struct nfcs_nci_emul *emul, struct nfcs_nci_emul_stats *stats)
{
	k_spinlock_key_t key = k_spin_lock(&emul->lock);

	*stats = emul->stats;
	k_spin_unlock(&emul->lock, key);
}

const char *nfcs_nci_emul_violation(struct nfcs_nci_emul *emul)
{
	return emul->violation;
}

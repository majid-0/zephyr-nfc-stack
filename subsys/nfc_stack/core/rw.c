/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 9.5.2 and 9.6.2 (the NFC-V UID);
 *          ISO/IEC 15693-3:2019 clause 4.1 (UID)
 */

/* Reader/writer calls on the active target. Pump thread only. */

#include <errno.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include <nfc_stack/rw.h>

#include "stack_priv.h"
#include "t2t.h"
#include "t4t.h"
#include "t5t.h"
#include "xfer_check.h"

LOG_MODULE_DECLARE(nfcs_l3_core, CONFIG_NFC_STACK_LOG_LEVEL);

/*
 * The checks every reader/writer call makes after its arguments, in the order
 * of errors.h: the context (-EPERM); the state, one table lookup (-EBUSY for
 * a stack that is stopped, in FAULT or on a listen side; -ECANCELED once a stop
 * has begun); then the session (-ENOTCONN: a poll stack that has no active
 * target). 0 when a polled target is active on a started stack.
 */
static int rw_allowed(struct nfcs_stack *stack)
{
	int ret = nfcs_check_context(stack, true);

	if (ret != 0) {
		return ret;
	}
	if (!atomic_test_bit(&stack->flags, NFCS_FLAG_STARTED)) {
		LOG_DBG("reader/writer call: the stack is not started");
		return -EBUSY;
	}
	if (atomic_test_bit(&stack->flags, NFCS_FLAG_STOPPING)) {
		LOG_DBG("reader/writer call: the stack is stopping");
		return -ECANCELED;
	}
	if (!nfcs_state_allows(stack, NFCS_CALL_RW)) {
		LOG_DBG("reader/writer call: refused in state %d", (int)nfcs_state_get(stack));
		return -EBUSY;
	}
	if (nfcs_state_get(stack) != NFCS_STATE_ACTIVE) {
		LOG_DBG("reader/writer call: no active target");
		return -ENOTCONN;
	}

	return 0;
}

int nfcs_rw_exchange(struct nfcs_stack *stack, struct nfcs_xfer *xfer)
{
	const struct nfcs_backend *be;
	int ret;

	if ((stack == NULL) || (xfer == NULL)) {
		LOG_DBG("exchange: no stack or no exchange");
		return -EINVAL;
	}

	ret = rw_allowed(stack);
	if (ret != 0) {
		return ret;
	}

	ret = nfcs_xfer_check(xfer, stack->target.max_xfer);
	if (ret != 0) {
		LOG_DBG("exchange: refused by the checks of xfer.h: %d", ret);
		return ret;
	}

	ret = nfcs_backend_enter(stack);
	if (ret != 0) {
		return ret;
	}

	be = stack->backend;
	ret = be->api->exchange(be, xfer);

	nfcs_backend_leave(stack, ret);

	return nfcs_fault_on_eio(stack, ret);
}

#if defined(CONFIG_NFC_STACK_TAG_T2T) || defined(CONFIG_NFC_STACK_TAG_T4T) ||                      \
	defined(CONFIG_NFC_STACK_TAG_T5T)
/*
 * The exchange function of every tag layer: one checked exchange that enters
 * and leaves the backend on its own, as nfcs_rw_exchange() does, but with the
 * stop decided before the exchange instead of after it.
 *
 * The NDEF call found a target on entry, and only the pump thread, which is
 * inside this call, writes `target`; `state` is written by nfcs_state_set()
 * from the pump and from nfcs_stop(). So the only way the target
 * can be gone when the next exchange is due is a stop: STARTED is cleared by
 * nfcs_stop() only. That case is -ECANCELED, decided by nfcs_backend_enter()
 * before the backend is called, whether the stop is still running or has
 * finished. A target absent at entry was already refused with -ENOTCONN by
 * the NDEF call, before any exchange.
 *
 * No window between that decision and the exchange. nfcs_backend_enter()
 * increments `in_backend` and then reads the flags; nfcs_stop() sets
 * STOPPING, then waits for `in_backend` to be zero, and only then clears
 * STARTED (stack.c). So once the entry has succeeded, no stop can finish
 * until this exchange has left the backend: STARTED, and with it the target,
 * stay as they were, and the target check of nfcs_rw_exchange() is not
 * needed here. A stop that begins after the entry reaches the backend through
 * its abort; whatever the exchange then returns, -ENOTCONN from a backend that
 * lost the target included, is passed on unchanged, and the next exchange is
 * refused with -ECANCELED.
 */
static int tag_xfer(void *ctx, struct nfcs_xfer *xfer)
{
	struct nfcs_stack *stack = ctx;
	const struct nfcs_backend *be;
	int ret;

	ret = nfcs_backend_enter(stack);
	if (ret != 0) {
		if (ret == -ECANCELED) {
			LOG_DBG("NDEF: stack stopping or stopped, exchange not sent");
		} else {
			LOG_DBG("NDEF: backend not entered, %d", ret);
		}
		return ret;
	}

	ret = nfcs_xfer_check(xfer, stack->target.max_xfer);
	if (ret == 0) {
		be = stack->backend;
		ret = be->api->exchange(be, xfer);
	} else {
		LOG_DBG("NDEF: exchange refused by its check, %d", ret);
	}

	nfcs_backend_leave(stack, ret);

	return ret;
}
#endif

#ifdef CONFIG_NFC_STACK_TAG_T4T
/*
 * True when the active ISO-DEP target takes every command the Type 4 layer
 * builds: its longest, an UpdateBinary of NFCS_T4T_BUF_LEN bytes. With a
 * smaller limit a write would clear NLEN (a 7-byte command) and then fail to
 * send the message, leaving the tag empty, and a read would see the refused
 * command as an answer too long for its buffer (t4t.h, "Exchanges"). So every
 * NDEF call is refused before anything is sent, the length and range calls
 * too, whose own commands are shorter: one target passes this check for every
 * NDEF call or for none (rw.h).
 */
static bool t4t_fits(struct nfcs_stack *stack, const char *what)
{
	if (stack->target.max_xfer < NFCS_T4T_BUF_LEN) {
		LOG_DBG("%s NDEF: ISO-DEP target takes commands of %u bytes, Type 4 needs %u", what,
			stack->target.max_xfer, NFCS_T4T_BUF_LEN);
		return false;
	}

	return true;
}
#endif

#ifdef CONFIG_NFC_STACK_TAG_T5T
/*
 * True when the active NFC-V target can carry the Type 5 layer: its
 * identifier is the 8-byte UID in the order INVENTORY_RES carries it, least
 * significant byte first and E0h last (Digital 2.3 sections 9.5.2, Figure 34,
 * and 9.6.2, Table 52; ISO/IEC 15693-3:2019 clause 4.1), which the layer puts
 * in every addressed command as it is; and it takes the layer's longest
 * command, NFCS_T5T_CMD_MAX bytes (t5t.h). As for Type 4, every NDEF call is
 * refused before anything is sent when it does not.
 */
static bool t5t_fits(struct nfcs_stack *stack, const char *what)
{
	if ((stack->target.tech != NFCS_TECH_V) || (stack->target.id_len != NFCS_T5T_UID_LEN)) {
		LOG_DBG("%s NDEF: Type 5 needs an NFC-V target with an %u-byte UID", what,
			NFCS_T5T_UID_LEN);
		return false;
	}
	if (stack->target.max_xfer < NFCS_T5T_CMD_MAX) {
		LOG_DBG("%s NDEF: NFC-V target takes commands of %u bytes, Type 5 needs %u", what,
			stack->target.max_xfer, (unsigned int)NFCS_T5T_CMD_MAX);
		return false;
	}

	return true;
}
#endif

int nfcs_rw_read_ndef(struct nfcs_stack *stack, uint8_t *msg, size_t cap, size_t *len)
{
	int ret;

	if ((stack == NULL) || (msg == NULL) || (cap == 0U) || (len == NULL)) {
		LOG_DBG("read NDEF: bad argument");
		return -EINVAL;
	}

	ret = rw_allowed(stack);
	if (ret != 0) {
		LOG_DBG("read NDEF: no active target");
		return ret;
	}

#ifdef CONFIG_NFC_STACK_TAG_T2T
	if (stack->target.protocol == NFCS_PROTO_T2T) {
		return nfcs_fault_on_eio(stack, nfcs_t2t_read_ndef(tag_xfer, stack, msg, cap, len));
	}
#endif

#ifdef CONFIG_NFC_STACK_TAG_T4T
	if (stack->target.protocol == NFCS_PROTO_ISO_DEP) {
		if (!t4t_fits(stack, "read")) {
			return -ENOTSUP;
		}
		return nfcs_fault_on_eio(stack, nfcs_t4t_read_ndef(tag_xfer, stack, msg, cap, len));
	}
#endif

#ifdef CONFIG_NFC_STACK_TAG_T5T
	if (stack->target.protocol == NFCS_PROTO_T5T) {
		if (!t5t_fits(stack, "read")) {
			return -ENOTSUP;
		}
		return nfcs_fault_on_eio(
			stack,
			nfcs_t5t_read_ndef(tag_xfer, stack, stack->target.id, msg, cap, len));
	}
#endif

	LOG_DBG("read NDEF: no tag layer for protocol %d", stack->target.protocol);

	return -ENOTSUP;
}

int nfcs_rw_ndef_len(struct nfcs_stack *stack, size_t *len)
{
	int ret;

	if ((stack == NULL) || (len == NULL)) {
		LOG_DBG("NDEF length: bad argument");
		return -EINVAL;
	}

	ret = rw_allowed(stack);
	if (ret != 0) {
		LOG_DBG("NDEF length: no active target");
		return ret;
	}

#ifdef CONFIG_NFC_STACK_TAG_T2T
	if (stack->target.protocol == NFCS_PROTO_T2T) {
		return nfcs_fault_on_eio(stack, nfcs_t2t_ndef_len(tag_xfer, stack, len));
	}
#endif

#ifdef CONFIG_NFC_STACK_TAG_T4T
	if (stack->target.protocol == NFCS_PROTO_ISO_DEP) {
		if (!t4t_fits(stack, "length")) {
			return -ENOTSUP;
		}
		return nfcs_fault_on_eio(stack, nfcs_t4t_ndef_len(tag_xfer, stack, len));
	}
#endif

	LOG_DBG("NDEF length: no tag layer for protocol %d", stack->target.protocol);

	return -ENOTSUP;
}

int nfcs_rw_read_ndef_range(struct nfcs_stack *stack, size_t offset, uint8_t *buf, size_t cap,
			    size_t *len, size_t *msg_len)
{
	int ret;

	if ((stack == NULL) || (buf == NULL) || (cap == 0U) || (len == NULL)) {
		LOG_DBG("read NDEF range: bad argument");
		return -EINVAL;
	}

	ret = rw_allowed(stack);
	if (ret != 0) {
		LOG_DBG("read NDEF range: no active target");
		return ret;
	}

#ifdef CONFIG_NFC_STACK_TAG_T2T
	if (stack->target.protocol == NFCS_PROTO_T2T) {
		return nfcs_fault_on_eio(stack, nfcs_t2t_read_ndef_range(tag_xfer, stack, offset,
									 buf, cap, len, msg_len));
	}
#endif

#ifdef CONFIG_NFC_STACK_TAG_T4T
	if (stack->target.protocol == NFCS_PROTO_ISO_DEP) {
		if (!t4t_fits(stack, "range read")) {
			return -ENOTSUP;
		}
		return nfcs_fault_on_eio(stack, nfcs_t4t_read_ndef_range(tag_xfer, stack, offset,
									 buf, cap, len, msg_len));
	}
#endif

	LOG_DBG("read NDEF range: no tag layer for protocol %d", stack->target.protocol);

	return -ENOTSUP;
}

int nfcs_rw_write_ndef(struct nfcs_stack *stack, const uint8_t *msg, size_t len)
{
	int ret;

	if ((stack == NULL) || (msg == NULL) || (len == 0U)) {
		LOG_DBG("write NDEF: bad argument");
		return -EINVAL;
	}

	ret = rw_allowed(stack);
	if (ret != 0) {
		LOG_DBG("write NDEF: no active target");
		return ret;
	}

#ifdef CONFIG_NFC_STACK_TAG_T2T_WRITE
	if (stack->target.protocol == NFCS_PROTO_T2T) {
		return nfcs_fault_on_eio(stack, nfcs_t2t_write_ndef(tag_xfer, stack, msg, len));
	}
#endif

#ifdef CONFIG_NFC_STACK_TAG_T4T_WRITE
	if (stack->target.protocol == NFCS_PROTO_ISO_DEP) {
		if (!t4t_fits(stack, "write")) {
			return -ENOTSUP;
		}
		return nfcs_fault_on_eio(stack, nfcs_t4t_write_ndef(tag_xfer, stack, msg, len));
	}
#endif

#ifdef CONFIG_NFC_STACK_TAG_T5T_WRITE
	if (stack->target.protocol == NFCS_PROTO_T5T) {
		if (!t5t_fits(stack, "write")) {
			return -ENOTSUP;
		}
		return nfcs_fault_on_eio(
			stack, nfcs_t5t_write_ndef(tag_xfer, stack, stack->target.id, msg, len));
	}
#endif

	LOG_DBG("write NDEF: no tag layer for protocol %d", stack->target.protocol);

	return -ENOTSUP;
}

int nfcs_rw_vendor(struct nfcs_stack *stack, uint32_t op, const void *in, size_t in_len, void *out,
		   size_t out_cap, size_t *out_len, k_timeout_t timeout)
{
	const struct nfcs_backend *be;
	int ret;

	if ((stack == NULL) || (out_len == NULL) || ((in == NULL) && (in_len != 0U)) ||
	    ((out == NULL) && (out_cap != 0U)) || K_TIMEOUT_EQ(timeout, K_NO_WAIT) ||
	    K_TIMEOUT_EQ(timeout, K_FOREVER)) {
		LOG_DBG("vendor primitive %u: a missing argument or a timeout of no bound", op);
		return -EINVAL;
	}

	ret = rw_allowed(stack);
	if (ret != 0) {
		return ret;
	}

	be = stack->backend;
	if ((stack->target.protocol != NFCS_PROTO_VENDOR) || (be->api->vendor == NULL)) {
		LOG_DBG("vendor primitive %u: target protocol %d not on a vendor interface", op,
			stack->target.protocol);
		return -ENOTSUP;
	}

	ret = nfcs_backend_enter(stack);
	if (ret != 0) {
		return ret;
	}

	ret = be->api->vendor(be, op, in, in_len, out, out_cap, out_len, timeout);

	nfcs_backend_leave(stack, ret);

	return nfcs_fault_on_eio(stack, ret);
}

int nfcs_rw_presence(struct nfcs_stack *stack)
{
	const struct nfcs_backend *be;
	int ret;

	if (stack == NULL) {
		LOG_DBG("presence: no stack");
		return -EINVAL;
	}

	ret = rw_allowed(stack);
	if (ret != 0) {
		return ret;
	}

	ret = nfcs_backend_enter(stack);
	if (ret != 0) {
		return ret;
	}

	be = stack->backend;
	ret = be->api->presence(be);

	nfcs_backend_leave(stack, ret);

	return nfcs_fault_on_eio(stack, ret);
}

int nfcs_rw_release(struct nfcs_stack *stack, enum nfcs_release mode)
{
	const struct nfcs_backend *be;
	int ret;

	if ((stack == NULL) || ((mode != NFCS_RELEASE_SLEEP) && (mode != NFCS_RELEASE_DROP) &&
				(mode != NFCS_RELEASE_FIELD_RESET))) {
		LOG_DBG("release: no stack or release mode %d unknown", (int)mode);
		return -EINVAL;
	}

	ret = rw_allowed(stack);
	if (ret != 0) {
		return ret;
	}

	ret = nfcs_backend_enter(stack);
	if (ret != 0) {
		return ret;
	}

	be = stack->backend;
	ret = be->api->deactivate(be, mode);

	if (ret == 0) {
		/* Inside the backend: no stop can finish before DISCOVERING is set. */
		ret = nfcs_pump_set(stack, NFCS_STATE_DISCOVERING);
	}

	nfcs_backend_leave(stack, ret);

	if (ret != 0) {
		return nfcs_fault_on_eio(stack, ret);
	}

	LOG_DBG("target released, mode %d", mode);

	return 0;
}

int nfcs_rw_reactivate(struct nfcs_stack *stack)
{
	const struct nfcs_backend *be;
	struct nfcs_backend_event evt = {0};
	int ret;

	if (stack == NULL) {
		LOG_DBG("reactivate: no stack");
		return -EINVAL;
	}

	ret = rw_allowed(stack);
	if (ret != 0) {
		return ret;
	}

	be = stack->backend;
	if ((be->api->reactivate == NULL) || (stack->target.tech != NFCS_TECH_A)) {
		LOG_DBG("reactivate: not for technology %d on this backend", stack->target.tech);
		return -ENOTSUP;
	}

	ret = nfcs_backend_enter(stack);
	if (ret != 0) {
		return ret;
	}

	ret = be->api->reactivate(be, &evt);

	if (ret == -ENOTCONN) {
		/* Released by the backend: discovery resumes (backend.h). */
		if (nfcs_pump_set(stack, NFCS_STATE_DISCOVERING) != 0) {
			ret = -ECANCELED;
		}
		nfcs_backend_leave(stack, ret);
		LOG_DBG("reactivate: the target did not come back, released");
		return ret;
	}

	nfcs_backend_leave(stack, ret);

	if (ret != 0) {
		return nfcs_fault_on_eio(stack, ret);
	}

	/* The same handle; the data of the new activation. */
	stack->target = evt.target;
	stack->nfca = evt.nfca;
	stack->iso_dep = evt.iso_dep;
	stack->vendor = evt.vendor;
	LOG_DBG("reactivate: target active again");

	return 0;
}

/* TSN values of Digital 2.3 Table 44. */
static bool tsn_valid(uint8_t tsn)
{
	return (tsn == 0x00U) || (tsn == 0x01U) || (tsn == 0x03U) || (tsn == 0x07U) ||
	       (tsn == 0x0FU);
}

int nfcs_rw_t3t_poll(struct nfcs_stack *stack, uint16_t system_code, uint8_t request_code,
		     uint8_t time_slots, uint8_t *res, size_t res_cap, size_t *res_count)
{
	const struct nfcs_backend *be;
	int ret;

	/* RC 00h to 02h, Digital 2.3 Table 43. */
	if ((stack == NULL) || (res == NULL) || (res_count == NULL) || (res_cap == 0U) ||
	    (request_code > 0x02U) || !tsn_valid(time_slots)) {
		LOG_DBG("T3T poll: a missing argument, request code %u or time slots %u",
			request_code, time_slots);
		return -EINVAL;
	}
	*res_count = 0U;

	ret = rw_allowed(stack);
	if (ret != 0) {
		return ret;
	}

	be = stack->backend;
	if ((be->api->t3t_poll == NULL) || (stack->target.tech != NFCS_TECH_F) ||
	    (stack->target.protocol != NFCS_PROTO_T3T)) {
		LOG_DBG("T3T poll: target tech %d protocol %d, backend op %s", stack->target.tech,
			stack->target.protocol, (be->api->t3t_poll != NULL) ? "set" : "absent");
		return -ENOTSUP;
	}

	ret = nfcs_backend_enter(stack);
	if (ret != 0) {
		return ret;
	}

	ret = be->api->t3t_poll(be, system_code, request_code, time_slots, res, res_cap, res_count);

	nfcs_backend_leave(stack, ret);

	return nfcs_fault_on_eio(stack, ret);
}

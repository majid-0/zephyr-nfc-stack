/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none
 */

/* Reader/writer calls on the active target. Pump thread only. */

#include <errno.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include <nfc_stack/rw.h>

#include "stack_priv.h"
#include "t2t.h"
#include "t4t.h"
#include "xfer_check.h"

LOG_MODULE_DECLARE(nfc_stack, CONFIG_NFC_STACK_LOG_LEVEL);

/* True when a polled target is active on a running stack. */
static bool has_target(struct nfcs_stack *stack)
{
	return atomic_test_bit(&stack->flags, NFCS_FLAG_STARTED) &&
	       (stack->state == NFCS_STATE_POLL_ACTIVE);
}

int nfcs_rw_exchange(struct nfcs_stack *stack, struct nfcs_xfer *xfer)
{
	const struct nfcs_backend *be;
	int ret;

	if ((stack == NULL) || (xfer == NULL)) {
		return -EINVAL;
	}

	if (!has_target(stack)) {
		return -ENOTCONN;
	}

	ret = nfcs_xfer_check(xfer, stack->target.max_xfer);
	if (ret != 0) {
		return ret;
	}

	ret = nfcs_backend_enter(stack);
	if (ret != 0) {
		return ret;
	}

	be = stack->backend;
	ret = be->api->exchange(be, xfer);

	nfcs_backend_leave(stack);

	return ret;
}

#if defined(CONFIG_NFC_STACK_TAG_T2T) || defined(CONFIG_NFC_STACK_TAG_T4T)
/*
 * The exchange function of every tag layer: one checked exchange that enters
 * and leaves the backend on its own, as nfcs_rw_exchange() does, but with the
 * stop decided before the exchange instead of after it.
 *
 * The NDEF call found a target on entry, and only the pump thread, which is
 * inside this call, writes `state` and `target`. So the only way the target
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

	nfcs_backend_leave(stack);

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

int nfcs_rw_read_ndef(struct nfcs_stack *stack, uint8_t *msg, size_t cap, size_t *len)
{
	if ((stack == NULL) || (msg == NULL) || (cap == 0U) || (len == NULL)) {
		LOG_DBG("read NDEF: bad argument");
		return -EINVAL;
	}

	if (!has_target(stack)) {
		LOG_DBG("read NDEF: no active target");
		return -ENOTCONN;
	}

#ifdef CONFIG_NFC_STACK_TAG_T2T
	if (stack->target.protocol == NFCS_PROTO_T2T) {
		return nfcs_t2t_read_ndef(tag_xfer, stack, msg, cap, len);
	}
#endif

#ifdef CONFIG_NFC_STACK_TAG_T4T
	if (stack->target.protocol == NFCS_PROTO_ISO_DEP) {
		if (!t4t_fits(stack, "read")) {
			return -ENOTSUP;
		}
		return nfcs_t4t_read_ndef(tag_xfer, stack, msg, cap, len);
	}
#endif

	LOG_DBG("read NDEF: no tag layer for protocol %d", stack->target.protocol);

	return -ENOTSUP;
}

int nfcs_rw_ndef_len(struct nfcs_stack *stack, size_t *len)
{
	if ((stack == NULL) || (len == NULL)) {
		LOG_DBG("NDEF length: bad argument");
		return -EINVAL;
	}

	if (!has_target(stack)) {
		LOG_DBG("NDEF length: no active target");
		return -ENOTCONN;
	}

#ifdef CONFIG_NFC_STACK_TAG_T2T
	if (stack->target.protocol == NFCS_PROTO_T2T) {
		return nfcs_t2t_ndef_len(tag_xfer, stack, len);
	}
#endif

#ifdef CONFIG_NFC_STACK_TAG_T4T
	if (stack->target.protocol == NFCS_PROTO_ISO_DEP) {
		if (!t4t_fits(stack, "length")) {
			return -ENOTSUP;
		}
		return nfcs_t4t_ndef_len(tag_xfer, stack, len);
	}
#endif

	LOG_DBG("NDEF length: no tag layer for protocol %d", stack->target.protocol);

	return -ENOTSUP;
}

int nfcs_rw_read_ndef_range(struct nfcs_stack *stack, size_t offset, uint8_t *buf, size_t cap,
			    size_t *len, size_t *msg_len)
{
	if ((stack == NULL) || (buf == NULL) || (cap == 0U) || (len == NULL)) {
		LOG_DBG("read NDEF range: bad argument");
		return -EINVAL;
	}

	if (!has_target(stack)) {
		LOG_DBG("read NDEF range: no active target");
		return -ENOTCONN;
	}

#ifdef CONFIG_NFC_STACK_TAG_T2T
	if (stack->target.protocol == NFCS_PROTO_T2T) {
		return nfcs_t2t_read_ndef_range(tag_xfer, stack, offset, buf, cap, len, msg_len);
	}
#endif

#ifdef CONFIG_NFC_STACK_TAG_T4T
	if (stack->target.protocol == NFCS_PROTO_ISO_DEP) {
		if (!t4t_fits(stack, "range read")) {
			return -ENOTSUP;
		}
		return nfcs_t4t_read_ndef_range(tag_xfer, stack, offset, buf, cap, len, msg_len);
	}
#endif

	LOG_DBG("read NDEF range: no tag layer for protocol %d", stack->target.protocol);

	return -ENOTSUP;
}

int nfcs_rw_write_ndef(struct nfcs_stack *stack, const uint8_t *msg, size_t len)
{
	if ((stack == NULL) || (msg == NULL) || (len == 0U)) {
		LOG_DBG("write NDEF: bad argument");
		return -EINVAL;
	}

	if (!has_target(stack)) {
		LOG_DBG("write NDEF: no active target");
		return -ENOTCONN;
	}

#ifdef CONFIG_NFC_STACK_TAG_T2T
	if (stack->target.protocol == NFCS_PROTO_T2T) {
		return nfcs_t2t_write_ndef(tag_xfer, stack, msg, len);
	}
#endif

#ifdef CONFIG_NFC_STACK_TAG_T4T
	if (stack->target.protocol == NFCS_PROTO_ISO_DEP) {
		if (!t4t_fits(stack, "write")) {
			return -ENOTSUP;
		}
		return nfcs_t4t_write_ndef(tag_xfer, stack, msg, len);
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
		return -EINVAL;
	}

	if (!has_target(stack)) {
		return -ENOTCONN;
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

	nfcs_backend_leave(stack);

	return ret;
}

int nfcs_rw_presence(struct nfcs_stack *stack)
{
	const struct nfcs_backend *be;
	int ret;

	if (stack == NULL) {
		return -EINVAL;
	}

	if (!has_target(stack)) {
		return -ENOTCONN;
	}

	ret = nfcs_backend_enter(stack);
	if (ret != 0) {
		return ret;
	}

	be = stack->backend;
	ret = be->api->presence(be);

	nfcs_backend_leave(stack);

	return ret;
}

int nfcs_rw_release(struct nfcs_stack *stack, enum nfcs_release mode)
{
	const struct nfcs_backend *be;
	int ret;

	if ((stack == NULL) || ((mode != NFCS_RELEASE_SLEEP) && (mode != NFCS_RELEASE_DROP))) {
		return -EINVAL;
	}

	if (!has_target(stack)) {
		return -ENOTCONN;
	}

	ret = nfcs_backend_enter(stack);
	if (ret != 0) {
		return ret;
	}

	be = stack->backend;
	ret = be->api->deactivate(be, mode);

	nfcs_backend_leave(stack);

	if (ret != 0) {
		return ret;
	}

	stack->state = NFCS_STATE_DISCOVERY;
	LOG_DBG("target released, mode %d", mode);

	return 0;
}

/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none
 */

/*
 * The error table of errors.h on the public calls of stack.h and rw.h: the
 * code of every call in every state, the context errors (-EPERM), and the
 * fault record behind -EIO (nfcs_last_fault()).
 */

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include <nfc_stack/errors.h>

#include "stack_priv.h"
#include "test_common.h"

#define HELPER_STACK_SIZE 3072

/* The calls of stack.h and rw.h, in the order of the columns of the table. */
enum call {
	CALL_START,
	CALL_STOP,
	CALL_PROCESS,
	CALL_SET_EVENT_CB,
	CALL_SET_FRAME_TAP,
	CALL_EXCHANGE,
	CALL_READ_NDEF,
	CALL_NDEF_LEN,
	CALL_READ_NDEF_RANGE,
	CALL_WRITE_NDEF,
	CALL_VENDOR,
	CALL_PRESENCE,
	CALL_RELEASE,
	CALL_REACTIVATE,
	CALL_T3T_POLL,
	CALL_LAST_FAULT,
	CALL_COUNT,
};

/* The states the table walks. */
enum row {
	ROW_STOPPED,
	ROW_DISCOVERING,
	ROW_ACTIVE,
	ROW_FAULT,
	ROW_STOPPING,
	ROW_COUNT,
};

/* An expectation for a call that reaches the backend: any code but a refusal. */
#define ANY 1

/* Ten reader/writer calls refused with the same code. */
#define RW10(x) x, x, x, x, x, x, x, x, x, x

/*
 * Columns: start, stop, process, set_event_cb, set_frame_tap, then the ten
 * nfcs_rw_*() calls (exchange, read_ndef, ndef_len, read_ndef_range,
 * write_ndef, vendor, presence, release, reactivate, t3t_poll), then
 * last_fault.
 */
static const int expected[ROW_COUNT][CALL_COUNT] = {
	[ROW_STOPPED] = {0, -EALREADY, -EBUSY, 0, 0, RW10(-EBUSY), 0},
	[ROW_DISCOVERING] = {-EALREADY, 0, -EAGAIN, -EBUSY, -EBUSY, RW10(-ENOTCONN), 0},
	[ROW_ACTIVE] = {-EALREADY, 0, -EBUSY, -EBUSY, -EBUSY, -ETIMEDOUT, ANY, ANY, ANY, ANY,
			-ENOTSUP, 0, 0, -ENOTSUP, -ENOTSUP, 0},
	[ROW_FAULT] = {-EALREADY, 0, -EBUSY, -EBUSY, -EBUSY, RW10(-EBUSY), 0},
	[ROW_STOPPING] = {-EALREADY, -EALREADY, -ECANCELED, -EBUSY, -EBUSY, RW10(-ECANCELED), 0},
};

static const uint8_t cmd[] = {0x30, 0x04};
static uint8_t buf[16];

/* The backend's exchange in the ACTIVE row: the target does not answer. */
static int timeout_exchange(void *ctx, struct nfcs_xfer *xfer)
{
	ARG_UNUSED(ctx);
	ARG_UNUSED(xfer);

	return -ETIMEDOUT;
}

/* Make one call with valid arguments, so that only the state decides its code. */
static int do_call(enum call call)
{
	struct nfcs_event event;
	struct nfcs_fault fault;
	struct nfcs_xfer xfer = {
		.tx = cmd,
		.tx_len = sizeof(cmd),
		.rx = buf,
		.rx_cap = sizeof(buf),
		.timeout = K_MSEC(10),
	};
	size_t len = 0U;
	size_t msg_len = 0U;

	switch (call) {
	case CALL_START:
		return nfcs_start(&test_stack, &test_poll_a);
	case CALL_STOP:
		return nfcs_stop(&test_stack);
	case CALL_PROCESS:
		return nfcs_process(&test_stack, &event, K_NO_WAIT);
	case CALL_SET_EVENT_CB:
		return nfcs_set_event_cb(&test_stack, NULL, NULL);
	case CALL_SET_FRAME_TAP:
		return nfcs_set_frame_tap(&test_stack, NULL, NULL);
	case CALL_EXCHANGE:
		return nfcs_rw_exchange(&test_stack, &xfer);
	case CALL_READ_NDEF:
		return nfcs_rw_read_ndef(&test_stack, buf, sizeof(buf), &len);
	case CALL_NDEF_LEN:
		return nfcs_rw_ndef_len(&test_stack, &len);
	case CALL_READ_NDEF_RANGE:
		return nfcs_rw_read_ndef_range(&test_stack, 0U, buf, sizeof(buf), &len, &msg_len);
	case CALL_WRITE_NDEF:
		return nfcs_rw_write_ndef(&test_stack, buf, 3U);
	case CALL_VENDOR:
		return nfcs_rw_vendor(&test_stack, 0U, NULL, 0U, NULL, 0U, &len, K_MSEC(10));
	case CALL_PRESENCE:
		return nfcs_rw_presence(&test_stack);
	case CALL_RELEASE:
		return nfcs_rw_release(&test_stack, NFCS_RELEASE_DROP);
	case CALL_REACTIVATE:
		return nfcs_rw_reactivate(&test_stack);
	case CALL_T3T_POLL:
		return nfcs_rw_t3t_poll(&test_stack, 0xFFFFU, 0U, 0U, buf, sizeof(buf), &len);
	case CALL_LAST_FAULT:
		return nfcs_last_fault(&test_stack, &fault);
	default:
		zassert_unreachable("call %d", (int)call);
		return -EINVAL;
	}
}

/* True for a code that says the stack refused the call before it reached a backend. */
static bool is_refusal(int ret)
{
	return (ret == -EBUSY) || (ret == -ENOTCONN) || (ret == -EPERM) || (ret == -ECANCELED) ||
	       (ret == -EALREADY);
}

/*
 * Bring a fresh stack into the state of @p row; STOPPING is entered by its own
 * test. LISTENING and CE_ACTIVE are not reachable here: card emulation is not
 * built in this suite (it needs a radio or an NCI backend), so they are not
 * rows of the walk.
 */
static void enter(enum row row)
{
	test_before(NULL);

	switch (row) {
	case ROW_STOPPED:
		break;
	case ROW_DISCOVERING:
		zassert_ok(nfcs_start(&test_stack, &test_poll_a));
		break;
	case ROW_ACTIVE:
		test_start_with_target();
		test_fake->exchange_fn = timeout_exchange;
		break;
	case ROW_FAULT:
		test_start_with_target();
		test_fake->deactivate_ret = -EIO;
		zassert_equal(nfcs_rw_release(&test_stack, NFCS_RELEASE_DROP), -EIO);
		test_fake->deactivate_ret = 0;
		zassert_equal(nfcs_state_get(&test_stack), NFCS_STATE_FAULT);
		break;
	default:
		zassert_unreachable("row %d is not entered here", (int)row);
		break;
	}
}

static void expect_row(enum row row)
{
	for (int call = 0; call < (int)CALL_COUNT; call++) {
		int ret;

		enter(row);
		ret = do_call((enum call)call);

		if (expected[row][call] == ANY) {
			zassert_false(is_refusal(ret), "row %d call %d: %d is a refusal", (int)row,
				      call, ret);
		} else {
			zassert_equal(ret, expected[row][call], "row %d call %d: got %d", (int)row,
				      call, ret);
		}
	}
}

/* Every call in every state the pump can be at rest in; STOPPING is the case below. */
ZTEST(errors, test_every_call_in_every_state)
{
	for (int row = 0; row < (int)ROW_STOPPING; row++) {
		expect_row((enum row)row);
	}
}

/* The stop of another thread is under way: the backend's stop is held. */
static K_THREAD_STACK_DEFINE(stopper_stack, HELPER_STACK_SIZE);
static struct k_thread stopper;
static int stopper_ret;

static void stop_entry(void *p1, void *p2, void *p3)
{
	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	stopper_ret = nfcs_stop(&test_stack);
}

ZTEST(errors, test_every_call_while_a_stop_is_under_way)
{
	struct k_sem gate;
	int tries = 0;

	enter(ROW_ACTIVE);
	k_sem_init(&gate, 0, 1);
	test_fake->stop_gate = &gate;
	stopper_ret = 1;
	k_thread_create(&stopper, stopper_stack, K_THREAD_STACK_SIZEOF(stopper_stack), stop_entry,
			NULL, NULL, NULL, k_thread_priority_get(k_current_get()), 0, K_NO_WAIT);

	while ((nfcs_state_get(&test_stack) != NFCS_STATE_STOPPING) && (tries < 200)) {
		k_sleep(K_MSEC(1));
		tries++;
	}
	zassert_equal(nfcs_state_get(&test_stack), NFCS_STATE_STOPPING);

	for (int call = 0; call < (int)CALL_COUNT; call++) {
		int ret = do_call((enum call)call);

		zassert_equal(ret, expected[ROW_STOPPING][call], "call %d: got %d", call, ret);
	}

	k_sem_give(&gate);
	zassert_ok(k_thread_join(&stopper, K_SECONDS(1)));
	zassert_equal(stopper_ret, 0);
	zassert_equal(nfcs_state_get(&test_stack), NFCS_STATE_STOPPED);
}

/* Another thread than the pump, and an interrupt. */
static K_THREAD_STACK_DEFINE(helper_stack, HELPER_STACK_SIZE);
static struct k_thread helper;
static int helper_ret[CALL_COUNT];

static void all_calls_entry(void *p1, void *p2, void *p3)
{
	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	for (int call = 0; call < (int)CALL_COUNT; call++) {
		/* Stopping is another thread's right; its test is below. */
		helper_ret[call] = (call == (int)CALL_STOP) ? 0 : do_call((enum call)call);
	}
}

static void run_helper(k_thread_entry_t entry)
{
	k_thread_create(&helper, helper_stack, K_THREAD_STACK_SIZEOF(helper_stack), entry, NULL,
			NULL, NULL, k_thread_priority_get(k_current_get()), 0, K_NO_WAIT);
	zassert_ok(k_thread_join(&helper, K_SECONDS(2)));
}

static void expect_other_thread(enum row row)
{
	enter(row);
	run_helper(all_calls_entry);

	for (int call = 0; call < (int)CALL_COUNT; call++) {
		int want;

		if (call == (int)CALL_STOP) {
			continue;
		}
		/*
		 * The calls of a started stack that belong to the pump refuse another
		 * thread; the others say what the state says.
		 */
		want = ((call == (int)CALL_PROCESS) ||
			(call >= (int)CALL_EXCHANGE && call <= (int)CALL_T3T_POLL))
			       ? -EPERM
			       : expected[row][call];
		zassert_equal(helper_ret[call], want, "row %d call %d: got %d", (int)row, call,
			      helper_ret[call]);
	}
	/* Nothing reached the backend: the target and the state are as they were. */
	zassert_equal(test_fake->exchanges, 0U);
	zassert_equal(test_fake->deactivates, (row == ROW_FAULT) ? 1U : 0U);
	zassert_equal(atomic_get(&test_stack.in_backend), 0);
}

/* In every started state the pump is at rest in, another thread is refused. */
ZTEST(errors, test_another_thread_than_the_pump_gets_eperm)
{
	static const struct {
		enum row row;
		enum nfcs_state state;
	} rows[] = {
		{ROW_DISCOVERING, NFCS_STATE_DISCOVERING},
		{ROW_ACTIVE, NFCS_STATE_ACTIVE},
		{ROW_FAULT, NFCS_STATE_FAULT},
	};

	ARRAY_FOR_EACH(rows, i) {
		expect_other_thread(rows[i].row);
		zassert_equal(nfcs_state_get(&test_stack), rows[i].state, "row %d",
			      (int)rows[i].row);
	}
}

static void start_entry(void *p1, void *p2, void *p3)
{
	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	helper_ret[CALL_START] = nfcs_start(&test_stack, &test_poll_a);
}

ZTEST(errors, test_the_thread_that_starts_the_stack_is_the_pump)
{
	struct nfcs_event event;

	test_before(NULL);
	run_helper(start_entry);
	zassert_equal(helper_ret[CALL_START], 0);

	/* The helper is the pump, and has exited; this thread is not. */
	zassert_equal(nfcs_process(&test_stack, &event, K_NO_WAIT), -EPERM);
	zassert_equal(nfcs_rw_presence(&test_stack), -EPERM);

	/* Any thread may stop it. */
	zassert_equal(nfcs_stop(&test_stack), 0);

	/* The stop ended the run: this thread starts it again and is the pump. */
	zassert_ok(nfcs_start(&test_stack, &test_poll_a));
	zassert_equal(nfcs_process(&test_stack, &event, K_NO_WAIT), -EAGAIN);
}

static K_SEM_DEFINE(isr_done, 0, 1);
static struct k_timer isr_timer;
static int isr_ret[CALL_COUNT];
static bool isr_in_isr;

static void isr_expiry(struct k_timer *timer)
{
	ARG_UNUSED(timer);

	isr_in_isr = k_is_in_isr();
	for (int call = 0; call < (int)CALL_COUNT; call++) {
		isr_ret[call] = do_call((enum call)call);
	}
	k_sem_give(&isr_done);
}

ZTEST(errors, test_an_interrupt_gets_eperm_from_every_call)
{
	enter(ROW_ACTIVE);
	k_timer_init(&isr_timer, isr_expiry, NULL);
	k_timer_start(&isr_timer, K_MSEC(5), K_NO_WAIT);
	zassert_ok(k_sem_take(&isr_done, K_SECONDS(2)));

	zassert_true(isr_in_isr, "the timer's expiry does not run in an interrupt");
	for (int call = 0; call < (int)CALL_COUNT; call++) {
		zassert_equal(isr_ret[call], -EPERM, "call %d: got %d", call, isr_ret[call]);
	}
	/* Not even the stop of an interrupt took effect. */
	zassert_equal(nfcs_state_get(&test_stack), NFCS_STATE_ACTIVE);
	zassert_equal(test_fake->aborts, 0U);
}

static void bad_args_entry(void *p1, void *p2, void *p3)
{
	struct nfcs_event event;

	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	helper_ret[0] = nfcs_process(&test_stack, NULL, K_NO_WAIT);
	helper_ret[1] = nfcs_process(NULL, &event, K_NO_WAIT);
	helper_ret[2] = nfcs_rw_presence(NULL);
	helper_ret[3] = nfcs_rw_exchange(&test_stack, NULL);
}

ZTEST(errors, test_an_argument_error_comes_before_a_context_or_state_error)
{
	/* Stopped: the state would say -EBUSY. */
	zassert_equal(nfcs_rw_exchange(&test_stack, NULL), -EINVAL);
	zassert_equal(nfcs_process(&test_stack, NULL, K_NO_WAIT), -EINVAL);
	zassert_equal(nfcs_set_event_cb(NULL, NULL, NULL), -EINVAL);
	zassert_equal(nfcs_stop(NULL), -EINVAL);

	/* Started, from another thread: the context would say -EPERM. */
	enter(ROW_ACTIVE);
	run_helper(bad_args_entry);
	for (int i = 0; i < 4; i++) {
		zassert_equal(helper_ret[i], -EINVAL, "call %d: got %d", i, helper_ret[i]);
	}
}

/* A stop from inside the backend, on the pump: -EPERM, not a wait for itself. */
static int stop_in_backend_ret;

static int stop_in_exchange(void *ctx, struct nfcs_xfer *xfer)
{
	ARG_UNUSED(ctx);
	ARG_UNUSED(xfer);

	stop_in_backend_ret = nfcs_stop(&test_stack);

	return -ETIMEDOUT;
}

static int pump_exchange_ret;
static int pump_stop_ret;

static void pump_entry(void *p1, void *p2, void *p3)
{
	struct nfcs_event event;
	struct nfcs_xfer xfer = {
		.tx = cmd,
		.tx_len = sizeof(cmd),
		.rx = buf,
		.rx_cap = sizeof(buf),
		.timeout = K_MSEC(10),
	};

	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	(void)nfcs_start(&test_stack, &test_poll_a);
	(void)nfcs_process(&test_stack, &event, K_MSEC(10));
	test_fake->exchange_fn = stop_in_exchange;
	pump_exchange_ret = nfcs_rw_exchange(&test_stack, &xfer);
	pump_stop_ret = nfcs_stop(&test_stack);
}

ZTEST(errors, test_a_stop_from_inside_the_backend_on_the_pump_is_eperm)
{
	int joined;

	test_fake->events = test_evt_activated;
	test_fake->event_count = ARRAY_SIZE(test_evt_activated);
	stop_in_backend_ret = 1;
	k_thread_create(&helper, helper_stack, K_THREAD_STACK_SIZEOF(helper_stack), pump_entry,
			NULL, NULL, NULL, k_thread_priority_get(k_current_get()), 0, K_NO_WAIT);
	joined = k_thread_join(&helper, K_SECONDS(2));

	if (joined != 0) {
		/* The stop waits for the pump, which is the thread that called it. */
		k_thread_abort(&helper);
		atomic_set(&test_stack.in_backend, 0);
		atomic_set(&test_stack.flags, 0);
		test_stack.state = NFCS_STATE_STOPPED;
		test_stack.pump = NULL;
		k_sem_reset(test_stack.idle);
		zassert_unreachable("nfcs_stop() from inside the backend does not return");
	}

	zassert_equal(stop_in_backend_ret, -EPERM);
	zassert_equal(pump_exchange_ret, -ETIMEDOUT);
	zassert_equal(pump_stop_ret, 0);
	zassert_equal(test_fake->aborts, 1U, "only the stop outside the backend aborts");
	zassert_equal(nfcs_state_get(&test_stack), NFCS_STATE_STOPPED);
}

/* The fault record. */

static struct nfcs_fault read_fault(void)
{
	struct nfcs_fault fault = {.layer = NFCS_FAULT_CORE, .cause = 1, .detail = 1U};

	zassert_ok(nfcs_last_fault(&test_stack, &fault));

	return fault;
}

static int eio_exchange(void *ctx, struct nfcs_xfer *xfer)
{
	ARG_UNUSED(ctx);
	ARG_UNUSED(xfer);

	return -EIO;
}

ZTEST(errors, test_a_stack_with_no_fault_has_an_empty_record)
{
	struct nfcs_fault fault;

	fault = read_fault();
	zassert_equal(fault.layer, NFCS_FAULT_NONE);
	zassert_equal(fault.cause, 0);
	zassert_equal(fault.detail, 0U);

	zassert_equal(nfcs_last_fault(NULL, &fault), -EINVAL);
	zassert_equal(nfcs_last_fault(&test_stack, NULL), -EINVAL);
}

/* An exchange of a backend with no fault op fails: layer BACKEND. */
static int eio_from_an_exchange(void)
{
	enter(ROW_ACTIVE);
	test_fake->exchange_fn = eio_exchange;

	return do_call(CALL_EXCHANGE);
}

/* The start fails in the backend: layer BACKEND, and the stack stays stopped. */
static int eio_from_a_start(void)
{
	test_before(NULL);
	test_fake->discovery_start_ret = -EIO;

	return nfcs_start(&test_stack, &test_poll_a);
}

/* The backend reports an event a poll stack never gets: the core raises -EIO, layer CORE. */
static int eio_the_core_raises(void)
{
	static const struct nfcs_backend_event bad[] = {
		{.type = NFCS_BE_EVT_LISTEN_ACTIVATED},
	};
	struct nfcs_event event;

	test_before(NULL);
	test_fake->events = bad;
	test_fake->event_count = ARRAY_SIZE(bad);
	zassert_ok(nfcs_start(&test_stack, &test_poll_a));

	return nfcs_process(&test_stack, &event, K_MSEC(10));
}

/*
 * Every -EIO leaves a record of the layer that raised it, cause -EIO. It
 * outlives a refused start and the stop that ends the fault; the next start
 * clears it.
 */
ZTEST(errors, test_an_eio_leaves_a_record_until_the_next_start)
{
	static const struct {
		int (*raise)(void);
		enum nfcs_fault_layer layer;
	} cases[] = {
		{eio_from_an_exchange, NFCS_FAULT_BACKEND},
		{eio_from_a_start, NFCS_FAULT_BACKEND},
		{eio_the_core_raises, NFCS_FAULT_CORE},
	};

	ARRAY_FOR_EACH(cases, i) {
		struct nfcs_fault fault;

		zassert_equal(cases[i].raise(), -EIO, "case %zu", i);
		fault = read_fault();
		zassert_equal(fault.layer, cases[i].layer, "case %zu: layer %d", i,
			      (int)fault.layer);
		zassert_equal(fault.cause, -EIO, "case %zu", i);
		if (cases[i].layer == NFCS_FAULT_BACKEND) {
			/* No fault op, no detail; the core's own record names the event. */
			zassert_equal(fault.detail, 0U, "case %zu", i);
		}

		zassert_equal(nfcs_start(&test_stack, NULL), -EINVAL);
		(void)nfcs_stop(&test_stack);
		zassert_equal(read_fault().layer, cases[i].layer, "case %zu", i);

		fake_backend_reset(test_fake);
		zassert_ok(nfcs_start(&test_stack, &test_poll_a));
		zassert_equal(read_fault().layer, NFCS_FAULT_NONE, "case %zu", i);
	}
}

/*
 * A start refused once it has passed the check for a started stack (the
 * backend cannot poll the technology: -ENOTSUP; a malformed request it
 * refuses: -EINVAL) keeps the record of the run before (errors.h,
 * nfcs_last_fault()). Findings item 19: the record was cleared first.
 */
ZTEST(errors, test_a_start_refused_by_the_backend_keeps_the_record)
{
	static const int refusals[] = {-ENOTSUP, -EINVAL};

	ARRAY_FOR_EACH(refusals, i) {
		zassert_equal(eio_from_an_exchange(), -EIO, "case %zu", i);
		(void)nfcs_stop(&test_stack);
		zassert_equal(read_fault().layer, NFCS_FAULT_BACKEND, "case %zu", i);

		test_fake->discovery_start_ret = refusals[i];
		zassert_equal(nfcs_start(&test_stack, &test_poll_a), refusals[i], "case %zu", i);
		zassert_equal(read_fault().layer, NFCS_FAULT_BACKEND, "case %zu", i);
		zassert_equal(read_fault().cause, -EIO, "case %zu", i);

		fake_backend_reset(test_fake);
		zassert_ok(nfcs_start(&test_stack, &test_poll_a));
		zassert_equal(read_fault().layer, NFCS_FAULT_NONE, "case %zu", i);
		(void)nfcs_stop(&test_stack);
	}
}

/* A backend that has a fault op: the core copies its record. */
#define FAULT_DETAIL 0x1234U

static int fault_op(const struct nfcs_backend *be, struct nfcs_fault *out)
{
	ARG_UNUSED(be);

	out->layer = NFCS_FAULT_BACKEND;
	out->cause = -EPROTO;
	out->detail = FAULT_DETAIL;

	return 0;
}

static struct nfcs_backend_api fault_api;
static struct nfcs_backend fault_be;
NFCS_STACK_DEFINE(errors_fault_stack, &fault_be);

static void use_fault_backend(void)
{
	fault_api = fake_backend_api;
	fault_api.fault = fault_op;
	fault_be.api = &fault_api;
	fault_be.data = test_fake;
}

ZTEST(errors, test_the_core_copies_the_record_of_the_backend_that_raised_eio)
{
	struct nfcs_fault fault = {0};
	struct nfcs_event event;
	struct nfcs_xfer xfer = {
		.tx = cmd,
		.tx_len = sizeof(cmd),
		.rx = buf,
		.rx_cap = sizeof(buf),
		.timeout = K_MSEC(10),
	};

	use_fault_backend();
	test_fake->events = test_evt_activated;
	test_fake->event_count = ARRAY_SIZE(test_evt_activated);
	test_fake->exchange_fn = eio_exchange;
	zassert_ok(nfcs_start(&errors_fault_stack, &test_poll_a));
	zassert_ok(nfcs_process(&errors_fault_stack, &event, K_MSEC(10)));
	zassert_equal(nfcs_rw_exchange(&errors_fault_stack, &xfer), -EIO);

	zassert_ok(nfcs_last_fault(&errors_fault_stack, &fault));
	zassert_equal(fault.layer, NFCS_FAULT_BACKEND);
	zassert_equal(fault.cause, -EPROTO);
	zassert_equal(fault.detail, FAULT_DETAIL);

	/* The stop of a stack in FAULT keeps the first record. */
	zassert_ok(nfcs_stop(&errors_fault_stack));
	zassert_ok(nfcs_last_fault(&errors_fault_stack, &fault));
	zassert_equal(fault.detail, FAULT_DETAIL);
}

ZTEST(errors, test_a_stop_whose_backend_stop_fails_returns_eio_with_the_cause)
{
	struct nfcs_fault fault;

	/* Whatever the backend's stop returns, the call returns -EIO. */
	test_fake->stop_ret = -ETIMEDOUT;
	zassert_ok(nfcs_start(&test_stack, &test_poll_a));
	zassert_equal(nfcs_stop(&test_stack), -EIO);
	zassert_equal(nfcs_state_get(&test_stack), NFCS_STATE_STOPPED);
	zassert_equal(nfcs_stop(&test_stack), -EALREADY);

	fault = read_fault();
	zassert_equal(fault.layer, NFCS_FAULT_BACKEND);
	zassert_equal(fault.cause, -ETIMEDOUT);
}

ZTEST(errors, test_a_failed_stop_uses_the_fault_op_of_the_backend)
{
	struct nfcs_fault fault = {0};

	use_fault_backend();
	test_fake->stop_ret = -EIO;
	zassert_ok(nfcs_start(&errors_fault_stack, &test_poll_a));
	zassert_equal(nfcs_stop(&errors_fault_stack), -EIO);

	zassert_ok(nfcs_last_fault(&errors_fault_stack, &fault));
	zassert_equal(fault.layer, NFCS_FAULT_BACKEND);
	zassert_equal(fault.cause, -EPROTO);
	zassert_equal(fault.detail, FAULT_DETAIL);
}

ZTEST(errors, test_a_stop_in_fault_that_also_fails_keeps_the_first_fault)
{
	struct nfcs_fault fault;

	enter(ROW_ACTIVE);
	test_fake->exchange_fn = eio_exchange;
	zassert_equal(do_call(CALL_EXCHANGE), -EIO);
	test_fake->stop_ret = -ETIMEDOUT;

	zassert_equal(nfcs_stop(&test_stack), -EIO);
	fault = read_fault();
	zassert_equal(fault.layer, NFCS_FAULT_BACKEND);
	zassert_equal(fault.cause, -EIO);
}

static void errors_after(void *fixture)
{
	ARG_UNUSED(fixture);

	/* Not test_before(): the stack of the fault-op tests is another one. */
	(void)nfcs_stop(&errors_fault_stack);
	test_before(NULL);
}

ZTEST_SUITE(errors, NULL, NULL, test_before, errors_after, NULL);

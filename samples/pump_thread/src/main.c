/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none
 */

/*
 * pump_thread: the pump in a thread of its own, and the events handed to the application through
 * a message queue. The stack has no thread (stack.h, Run context): it runs in the thread that
 * calls nfcs_start(), the pump. This app starts it in a thread of its own, so that the main thread
 * is free to do what the app does and receives each event as a copy from a queue.
 */

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/devicetree.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/printk.h>
#include <zephyr/sys/util.h>

#include <nfc_stack/rw.h>
#include <nfc_stack/stack.h>

/* CHOSEN: stack and priority of the pump thread; the main thread has priority 0. */
#define PUMP_STACK_SIZE 4096
#define PUMP_PRIORITY   5

/* CHOSEN: events the queue holds; a further one is dropped and counted. */
#define EVENT_QUEUE_LEN 4

/* CHOSEN: how long the main thread waits for an event before it says so. */
#define APP_WAIT_S 1

/* CHOSEN: wait before the stack is started again after an error. */
#define RESTART_WAIT_MS 1000

/* nfcs_process() waits one poll period. */
#define PROCESS_WAIT_MS CONFIG_NFC_STACK_DIGITAL_POLL_PERIOD_MS

#define OUT(fmt, ...) printk("pump_thread: " fmt "\n", ##__VA_ARGS__)

/* What the application gets: a copy, since the stack's target is valid in the pump only. */
struct app_event {
	enum nfcs_event_type type;
	enum nfcs_tech tech;
	uint8_t id[NFCS_TARGET_ID_MAX];
	uint8_t id_len;
};

K_MSGQ_DEFINE(events, sizeof(struct app_event), EVENT_QUEUE_LEN, 4);
static atomic_t dropped;

NFCS_STACK_DT_DEFINE(stack, DT_NODELABEL(nfc));

static const struct nfcs_discovery_cfg cfg = {
	.poll_techs = NFCS_TECH_BIT(NFCS_TECH_A),
};

/*
 * The listener of the stack's events, called in the pump thread with every event nfcs_process()
 * returns. It copies the event to the queue and does not block (stack.h, nfcs_event_cb).
 */
static void on_event(const struct nfcs_event *event, void *user)
{
	struct app_event copy = {.type = event->type};

	ARG_UNUSED(user);
	if (event->type == NFCS_EVT_TARGET_FOUND) {
		copy.tech = event->target->tech;
		copy.id_len = MIN(event->target->id_len, (uint8_t)NFCS_TARGET_ID_MAX);
		for (size_t i = 0U; i < copy.id_len; i++) {
			copy.id[i] = event->target->id[i];
		}
	}
	if (k_msgq_put(&events, &copy, K_NO_WAIT) != 0) {
		(void)atomic_inc(&dropped);
	}
}

/* The pump: starts the stack, runs it, and recovers from a fault. */
static void pump_main(void *p1, void *p2, void *p3)
{
	struct nfcs_event event;
	int ret = nfcs_set_event_cb(&stack, on_event, NULL);

	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	if (ret == 0) {
		/* The thread that starts the stack is its pump. */
		ret = nfcs_start(&stack, &cfg);
	}
	OUT("pump: start: %d", ret);

	while (true) {
		if (ret == 0) {
			ret = nfcs_process(&stack, &event, K_MSEC(PROCESS_WAIT_MS));
		}
		if ((ret == 0) && (event.type == NFCS_EVT_TARGET_FOUND)) {
			/* The pump owns the target: no other thread may call the stack. */
			ret = nfcs_rw_release(&stack, NFCS_RELEASE_SLEEP);
		}
		if (ret == -EAGAIN) {
			ret = 0;
		}
		if (ret != 0) {
			/* Recovery after -EIO (stack.h, "After -EIO"): three lines. */
			OUT("pump: error %d: restarting", ret);
			(void)nfcs_stop(&stack);
			k_msleep(RESTART_WAIT_MS);
			ret = nfcs_start(&stack, &cfg);
		}
	}
}

K_THREAD_DEFINE(pump_tid, PUMP_STACK_SIZE, pump_main, NULL, NULL, NULL, PUMP_PRIORITY, 0, 0);

int main(void)
{
	struct app_event ev;

	while (true) {
		if (k_msgq_get(&events, &ev, K_SECONDS(APP_WAIT_S)) != 0) {
			OUT("app: no event in %d s, %u dropped", APP_WAIT_S,
			    (unsigned int)atomic_get(&dropped));
			continue;
		}

		OUT("app: event %d, tech %d, id %u bytes", (int)ev.type, (int)ev.tech,
		    (unsigned int)ev.id_len);
	}

	return 0;
}

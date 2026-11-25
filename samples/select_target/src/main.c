/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none
 */

/*
 * select_target: poll with manual selection. A poll that finds one or more NFC-A targets reports
 * NFCS_EVT_TARGETS_FOUND; the app lists them with nfcs_targets(), chooses one with nfcs_select(),
 * reads its NDEF message and releases it, so that the next poll lists the others (stack.h).
 * Everything runs in the main thread, which is the pump.
 */

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/devicetree.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>
#include <zephyr/sys/util.h>

#include <nfc_stack/rw.h>
#include <nfc_stack/stack.h>

/* CHOSEN: bytes of the NDEF message the app reads; a longer one is reported by its length. */
#define MSG_CAP 64U

/* CHOSEN: how long the activation of the chosen target may take. */
#define SELECT_TIMEOUT_MS 1000

/* CHOSEN: wait before the stack is started again after an error. */
#define RESTART_WAIT_MS 1000

/* nfcs_process() waits one poll period, so that each -EAGAIN stands for one empty poll. */
#define PROCESS_WAIT_MS CONFIG_NFC_STACK_DIGITAL_POLL_PERIOD_MS

#define OUT(fmt, ...) printk("select_target: " fmt "\n", ##__VA_ARGS__)

NFCS_STACK_DT_DEFINE(stack, DT_NODELABEL(nfc));

static const struct nfcs_discovery_cfg cfg = {
	.poll_techs = NFCS_TECH_BIT(NFCS_TECH_A),
	.flags = NFCS_DISCOVERY_SELECT_MANUAL,
};

static void print_hex(const uint8_t *buf, size_t len)
{
	for (size_t i = 0U; i < len; i++) {
		printk("%02x", buf[i]);
	}
	printk("\n");
}

/* The lowest protocol a candidate offers; NFCS_PROTO_NONE for a target that offers none. */
static enum nfcs_protocol lowest_protocol(uint8_t protocols)
{
	for (unsigned int p = 0U; p < 8U; p++) {
		if ((protocols & BIT(p)) != 0U) {
			return (enum nfcs_protocol)p;
		}
	}

	return NFCS_PROTO_NONE;
}

/* CHOSEN: the first candidate that offers ISO-DEP, else the first one. */
static size_t choose(const struct nfcs_candidate *cands, size_t count)
{
	for (size_t i = 0U; i < count; i++) {
		if ((cands[i].protocols & BIT(NFCS_PROTO_ISO_DEP)) != 0U) {
			return i;
		}
	}

	return 0U;
}

/* Lists the candidates, chooses one, reads its message and releases it. Returns 0 or an error. */
static int on_targets(void)
{
	struct nfcs_candidate cands[CONFIG_NFC_STACK_TARGETS_MAX];
	const struct nfcs_target *target = NULL;
	uint8_t msg[MSG_CAP];
	size_t count = 0U;
	size_t len = 0U;
	size_t pick;
	int ret;

	ret = nfcs_targets(&stack, cands, ARRAY_SIZE(cands), &count);
	if (ret != 0) {
		return ret;
	}

	for (size_t i = 0U; i < count; i++) {
		OUT("candidate %u: tech %u, protocols 0x%02x, id %u bytes", (unsigned int)i,
		    (unsigned int)cands[i].tech, cands[i].protocols, cands[i].id_len);
	}

	pick = choose(cands, count);
	ret = nfcs_select(&stack, (uint8_t)pick, lowest_protocol(cands[pick].protocols),
			  K_MSEC(SELECT_TIMEOUT_MS), &target);
	OUT("select %u: %d", (unsigned int)pick, ret);
	if (ret != 0) {
		return ret;
	}

	ret = nfcs_rw_read_ndef(&stack, msg, sizeof(msg), &len);
	if (ret == 0) {
		OUT("NDEF message, %u bytes:", (unsigned int)len);
		print_hex(msg, len);
	} else {
		OUT("read: %d", ret);
	}
	if (ret == -EIO) {
		return ret;
	}

	return nfcs_rw_release(&stack, NFCS_RELEASE_SLEEP);
}

int main(void)
{
	struct nfcs_event event;
	uint32_t empty = 0U;
	int ret = nfcs_start(&stack, &cfg);

	OUT("start manual discovery: %d", ret);
	while (true) {
		if (ret == 0) {
			ret = nfcs_process(&stack, &event, K_MSEC(PROCESS_WAIT_MS));
		}
		if (ret == -EAGAIN) {
			if ((empty++ % 10U) == 0U) {
				OUT("no target in the field (%u empty polls)", empty);
			}
			ret = 0;
		} else if ((ret == 0) && (event.type == NFCS_EVT_TARGETS_FOUND)) {
			ret = on_targets();
		}

		if (ret != 0) {
			/* Any other code: stop, which resets the chip, and start again. */
			OUT("error %d: restarting", ret);
			(void)nfcs_stop(&stack);
			k_msleep(RESTART_WAIT_MS);
			ret = nfcs_start(&stack, &cfg);
			OUT("restart: %d", ret);
		}
	}

	return 0;
}

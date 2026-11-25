/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none
 */

/*
 * low_power: sleep between polls and wake on a card. With CONFIG_NFC_STACK_POLL_LPCD, on a radio
 * that has low-power card detection (rf.h), the stack holds the radio between two polls and spends
 * the wait in that detection (the ST25R3916's Wake-up mode), which ends at the next poll or when
 * something changes near the antenna; the radio is suspended (Power-down) once the stack stops
 * (rf.h, Power). The app sees it as one call: each nfcs_process() is a sleep, and its return is
 * the wake. The wait is many poll periods long: a wait shorter than the chip's Wake-up timer
 * interval would only cycle the chip. The app prints both.
 */

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/devicetree.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>

#include <nfc_stack/rw.h>
#include <nfc_stack/stack.h>

/*
 * CHOSEN: how long one sleep lasts at most, in milliseconds: ten polls of the default period
 * (CONFIG_NFC_STACK_DIGITAL_POLL_PERIOD_MS, 200 ms).
 */
#define SLEEP_MS 2000

/* CHOSEN: bytes of the NDEF message the app reads from the card that woke it. */
#define MSG_CAP 64U

/* CHOSEN: wait before the stack is started again after an error. */
#define RESTART_WAIT_MS 1000

#define OUT(fmt, ...) printk("low_power: [%8u ms] " fmt "\n", k_uptime_get_32(), ##__VA_ARGS__)

NFCS_STACK_DT_DEFINE(stack, DT_NODELABEL(nfc));

static const struct nfcs_discovery_cfg cfg = {
	.poll_techs = NFCS_TECH_BIT(NFCS_TECH_A),
};

/* The card that woke the app: read its NDEF message and release it. Returns 0 or an error. */
static int on_card(const struct nfcs_target *target)
{
	uint8_t msg[MSG_CAP];
	size_t len = 0U;
	int ret;

	OUT("wake: card, tech %u, id %u bytes", (unsigned int)target->tech,
	    (unsigned int)target->id_len);
	ret = nfcs_rw_read_ndef(&stack, msg, sizeof(msg), &len);
	OUT("read: %d, %u bytes", ret, (unsigned int)len);
	if (ret == -EIO) {
		return ret;
	}

	return nfcs_rw_release(&stack, NFCS_RELEASE_SLEEP);
}

int main(void)
{
	struct nfcs_event event;
	int ret = nfcs_start(&stack, &cfg);

	OUT("start: %d", ret);
	while (true) {
		if (ret == 0) {
			OUT("sleep: up to %d ms, between polls the radio waits for a card",
			    SLEEP_MS);
			ret = nfcs_process(&stack, &event, K_MSEC(SLEEP_MS));
		}
		if (ret == -EAGAIN) {
			OUT("wake: nothing found");
			ret = 0;
		} else if ((ret == 0) && (event.type == NFCS_EVT_TARGET_FOUND)) {
			ret = on_card(event.target);
		}

		if (ret != 0) {
			OUT("error %d: restarting", ret);
			(void)nfcs_stop(&stack);
			k_msleep(RESTART_WAIT_MS);
			ret = nfcs_start(&stack, &cfg);
		}
	}

	return 0;
}

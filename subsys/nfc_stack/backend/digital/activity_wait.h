/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none
 */

/*
 * The wait the poll activities over rf.h use between frames: a sleep that an
 * abort of the radio (nfcs_rf_abort()) cuts short, so that a blocked call
 * returns -ECANCELED within the bound of the run model (30 ms).
 */

#ifndef NFC_STACK_BACKEND_DIGITAL_ACTIVITY_WAIT_H_
#define NFC_STACK_BACKEND_DIGITAL_ACTIVITY_WAIT_H_

#include <errno.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/util.h>

#include <nfc_stack/rf.h>

#include "rf_provider.h"

/*
 * CHOSEN, not from a document: the longest slice slept before the abort
 * flag is looked at again; well inside the 30 ms abort bound, and shorter
 * than FDTB,PP (5.1 ms), the shortest wait it cuts.
 */
#define NFCS_ACT_WAIT_SLICE_MS 1U

/**
 * @brief Sleep until @p until, or until an abort is pending on @p rf.
 *
 * @retval 0          @p until has come.
 * @retval -ECANCELED An abort is pending on @p rf (before or during the wait).
 */
static inline int nfcs_act_wait_until(const struct nfcs_rf *rf, k_timepoint_t until)
{
	for (;;) {
		k_timeout_t left;

		if (nfcs_rf_abort_pending(rf)) {
			return -ECANCELED;
		}
		if (sys_timepoint_expired(until)) {
			return 0;
		}
		left = sys_timepoint_timeout(until);
		if (k_ticks_to_ms_ceil64(left.ticks) > NFCS_ACT_WAIT_SLICE_MS) {
			left = K_MSEC(NFCS_ACT_WAIT_SLICE_MS);
		}
		(void)k_sleep(left);
	}
}

#endif /* NFC_STACK_BACKEND_DIGITAL_ACTIVITY_WAIT_H_ */

/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none
 */

/**
 * @file
 * @brief A scripted chip backend for core tests.
 *
 * The test fills in what the backend should report (capabilities, a list of
 * events, return codes, a script of exchanges) and afterwards reads what the
 * core asked of it. With no event left, wait_event() blocks like a real chip
 * until its timeout ends or abort() is called.
 */

#ifndef NFC_STACK_TEST_FAKE_BACKEND_H_
#define NFC_STACK_TEST_FAKE_BACKEND_H_

#include <stddef.h>
#include <stdint.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/atomic.h>

#include "backend.h"
#include "xfer_script.h"

/** State of one fake backend. */
struct fake_backend {
	/* What the backend reports. */
	struct nfcs_backend_caps caps;
	const struct nfcs_backend_event *events;
	size_t event_count;
	struct nfcs_script *script;
	/* The candidates candidates() lists, and how many; none: -EBUSY. A reset lists one. */
	const struct nfcs_candidate *cands;
	uint8_t cand_count;
	/* When set, exchange() calls this instead of playing the script. */
	nfcs_exchange_fn exchange_fn;
	void *exchange_ctx;
	/* When set, stop() takes this semaphore first, so a stop can be held in progress. */
	struct k_sem *stop_gate;
	int discovery_start_ret;
	int select_ret;
	int deactivate_ret;
	int presence_ret;
	int stop_ret;

	/* What the core asked for. */
	size_t next_event;
	unsigned int discovery_starts;
	unsigned int selects;
	unsigned int deactivates;
	unsigned int exchanges;
	unsigned int aborts;
	unsigned int stops;
	uint8_t last_select;
	enum nfcs_protocol last_select_protocol;
	enum nfcs_release last_release;
	uint32_t last_poll_techs;
	uint32_t discovery_flags;
	/* Times stop() ran while another call was still inside the backend. */
	unsigned int stops_while_busy;

	/* Blocking and cancellation. */
	struct k_sem wake;
	atomic_t aborted;
	atomic_t inside;
};

/** The fake backend's operations. */
extern const struct nfcs_backend_api fake_backend_api;

/** Define a fake backend and the `struct nfcs_backend` that refers to it. */
#define FAKE_BACKEND_DEFINE(_name)                                                                 \
	static struct fake_backend _name##_data;                                                   \
	static const struct nfcs_backend _name = {                                                 \
		.api = &fake_backend_api,                                                          \
		.data = &_name##_data,                                                             \
	}

/** Return a fake backend to its initial state: polls A/B/F/V, no events. */
void fake_backend_reset(struct fake_backend *fake);

#endif /* NFC_STACK_TEST_FAKE_BACKEND_H_ */

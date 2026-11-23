/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none
 */

#include <ctype.h>
#include <stdbool.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log_backend.h>
#include <zephyr/logging/log_core.h>
#include <zephyr/logging/log_ctrl.h>
#include <zephyr/logging/log_msg.h>
#include <zephyr/logging/log_output.h>
#include <zephyr/spinlock.h>
#include <zephyr/sys/printk.h>

#include "log_capture.h"

#define TEXT_MAX   160U
#define SOURCE_MAX 32U

struct entry {
	uint8_t level;
	char source[SOURCE_MAX];
	char text[TEXT_MAX];
	size_t len;
};

static struct entry entries[LOG_CAPTURE_DEPTH];
static size_t total;
static struct entry *current;
static struct k_spinlock lock;

static int out_func(uint8_t *data, size_t length, void *ctx)
{
	ARG_UNUSED(ctx);

	if (current != NULL) {
		size_t room = TEXT_MAX - 1U - current->len;
		size_t n = MIN(room, length);

		memcpy(&current->text[current->len], data, n);
		current->len += n;
		current->text[current->len] = '\0';
	}

	return (int)length;
}

static uint8_t out_buf[64];
LOG_OUTPUT_DEFINE(capture_output, out_func, out_buf, sizeof(out_buf));

static void capture_process(const struct log_backend *const backend, union log_msg_generic *msg)
{
	struct log_msg *m = &msg->log;
	const void *src = log_msg_get_source(m);
	k_spinlock_key_t key = k_spin_lock(&lock);
	struct entry *e = &entries[total % LOG_CAPTURE_DEPTH];

	ARG_UNUSED(backend);

	memset(e, 0, sizeof(*e));
	e->level = log_msg_get_level(m);
	if (src != NULL) {
		const char *name = log_source_name_get(log_msg_get_domain(m), log_source_id(src));

		if (name != NULL) {
			strncpy(e->source, name, SOURCE_MAX - 1U);
		}
	}
	current = e;
	log_output_msg_process(&capture_output, m, 0);
	current = NULL;
	total++;
	k_spin_unlock(&lock, key);
}

static void capture_panic(const struct log_backend *const backend)
{
	ARG_UNUSED(backend);
}

static const struct log_backend_api capture_api = {
	.process = capture_process,
	.panic = capture_panic,
};

LOG_BACKEND_DEFINE(log_capture_backend, capture_api, true);

void log_capture_clear(void)
{
	k_spinlock_key_t key = k_spin_lock(&lock);

	total = 0U;
	memset(entries, 0, sizeof(entries));
	k_spin_unlock(&lock, key);
}

size_t log_capture_count(void)
{
	return total;
}

static bool contains(const char *hay, const char *needle)
{
	size_t n = strlen(needle);

	for (const char *p = hay; *p != '\0'; p++) {
		size_t i = 0U;

		while (i < n && p[i] != '\0' &&
		       tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i])) {
			i++;
		}
		if (i == n) {
			return true;
		}
	}

	return n == 0U;
}

size_t log_capture_find(uint8_t level, const char *source, const char *const *words)
{
	k_spinlock_key_t key = k_spin_lock(&lock);
	size_t kept = MIN(total, (size_t)LOG_CAPTURE_DEPTH);
	size_t found = 0U;

	for (size_t i = 0U; i < kept; i++) {
		const struct entry *e = &entries[(total - 1U - i) % LOG_CAPTURE_DEPTH];
		bool match = e->level != 0U && e->level <= level;

		if (match && source != NULL) {
			match = contains(e->source, source);
		}
		for (size_t w = 0U; match && words != NULL && words[w] != NULL; w++) {
			match = contains(e->text, words[w]);
		}
		found += match ? 1U : 0U;
	}
	k_spin_unlock(&lock, key);

	return found;
}

void log_capture_dump(void)
{
	size_t kept = MIN(total, (size_t)LOG_CAPTURE_DEPTH);

	for (size_t i = kept; i > 0U; i--) {
		const struct entry *e = &entries[(total - i) % LOG_CAPTURE_DEPTH];

		printk("  [%u %s] %s\n", e->level, e->source, e->text);
	}
}

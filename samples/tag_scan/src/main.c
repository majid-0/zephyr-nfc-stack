/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Type 2 Tag Operation Specification 1.1 (2011-05-31) sections 2 and 5.1;
 *          NFC Forum Digital Protocol 1.0 (2010-11-17) section 9.9 and A.5 (Type 2 waits)
 */

/*
 * tag_scan: find NFC-A tags, read blocks 0 to 15 of each Type 2 tag, report
 * each ISO-DEP target without sending it anything, and release every target
 * with NFCS_RELEASE_SLEEP so that the next one in the field is found next.
 *
 * Everything runs in the main thread, which is the stack's pump: it calls
 * nfcs_process(), the reader/writer calls on the tag it reports, and every
 * ten seconds prints a summary of what it counted. Every line the app
 * prints starts with "tag_scan:" and the uptime in milliseconds. printk() is
 * routed through the deferred log (CONFIG_LOG_PRINTK), so these lines and
 * the stack's own log lines come out in the order they were made.
 *
 * "T2TOP" below is the NFC Forum Type 2 Tag Operation Specification 1.1,
 * "Digital" NFC Forum Digital Protocol 1.0, cited for the Type 2 waits only:
 * later versions of Digital Protocol moved the Type 2 Tag platform to the
 * Type 2 Tag specification, whose version after 1.1 is not on hand.
 */

#include <errno.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>
#include <zephyr/sys/util.h>

#include <nfc_stack/rw.h>
#include <nfc_stack/stack.h>
#include <nfc_stack/xfer.h>

#if DT_HAS_COMPAT_STATUS_OKAY(st_st25r3916b)
#define CHIP_NODE   DT_INST(0, st_st25r3916b)
#define CHIP_COMPAT "st,st25r3916b"
#elif DT_HAS_COMPAT_STATUS_OKAY(st_st25r3916)
#define CHIP_NODE   DT_INST(0, st_st25r3916)
#define CHIP_COMPAT "st,st25r3916"
#else
#error "tag_scan needs a devicetree node with status \"okay\" and compatible \"st,st25r3916\" or \"st,st25r3916b\" on an SPI bus; see README.md"
#endif

/* READ command code; BNo follows. T2TOP Table 3. */
#define T2T_READ 0x30U

/* Payload of a READ Response: 16 bytes. T2TOP Table 3. */
#define T2T_READ_RESP_LEN 16U

/* Bytes in one block. T2TOP section 2. */
#define T2T_BLOCK_LEN 4U

/* Blocks one READ returns: BNo and the three after it. T2TOP section 5.1. */
#define T2T_READ_BLOCKS (T2T_READ_RESP_LEN / T2T_BLOCK_LEN)

/* Blocks read from each tag, 0 to 15: the static memory structure. T2TOP section 2. */
#define T2T_SCAN_BLOCKS 16U

/*
 * CHOSEN, not from a document: how long each READ waits for the answer,
 * 50 ms. It is longer than the time a tag has to answer a READ,
 * FDT_T2T,READ,MAX + Delta T_POLL (5 ms + 20 ms; Digital Req 9.9.1.3 and
 * Table 118), so that it does not cut a slow but correct answer short
 * (struct nfcs_xfer, timeout).
 */
#define READ_TIMEOUT_MS 50

/*
 * How long one nfcs_process() call waits: the backend's poll period, so
 * that each -EAGAIN stands for about one poll that found nothing.
 */
#define PROCESS_WAIT_MS CONFIG_NFC_STACK_DIGITAL_POLL_PERIOD_MS

/* Time between two summary lines. */
#define SUMMARY_MS 10000

/* CHOSEN: wait before the next nfcs_start() after one failed. */
#define START_RETRY_MS 1000

/* One line of the app's output: "tag_scan: [uptime ms] ...". */
#define OUT(fmt, ...)                                                                              \
	printk("tag_scan: [%8" PRIu32 " ms] " fmt "\n", k_uptime_get_32(), ##__VA_ARGS__)

NFCS_STACK_DT_DEFINE(stack, CHIP_NODE);

static const struct nfcs_discovery_cfg discovery = {
	.poll_techs = NFCS_TECH_BIT(NFCS_TECH_A),
};

/* What the summary line reports, counted since reset. */
static struct {
	uint32_t no_tag;
	uint32_t found;
	uint32_t found_t2t;
	uint32_t found_isodep;
	uint32_t found_other;
	uint32_t read_ok;
	uint32_t read_timedout;
	uint32_t read_badmsg;
	uint32_t read_proto;
	uint32_t read_io;
	uint32_t read_other;
	uint32_t release_ok;
	uint32_t release_err;
	uint32_t stack_err;
	uint32_t restarts;
} counts;

/* A READ answer, and its bytes as text: "xx xx xx xx | " per block. */
static uint8_t rx[T2T_READ_RESP_LEN];
static char hex[T2T_READ_RESP_LEN * 3U + T2T_READ_BLOCKS * 2U + 1U];

/* The name of a code of the table in stack.h. */
static const char *err_name(int err)
{
	switch (err) {
	case 0:
		return "OK";
	case -EINVAL:
		return "EINVAL";
	case -ENOTSUP:
		return "ENOTSUP";
	case -EALREADY:
		return "EALREADY";
	case -EBUSY:
		return "EBUSY";
	case -ENOTCONN:
		return "ENOTCONN";
	case -EAGAIN:
		return "EAGAIN";
	case -ETIMEDOUT:
		return "ETIMEDOUT";
	case -EBADMSG:
		return "EBADMSG";
	case -EPROTO:
		return "EPROTO";
	case -EMSGSIZE:
		return "EMSGSIZE";
	case -ECANCELED:
		return "ECANCELED";
	case -EIO:
		return "EIO";
	case -ENODEV:
		return "ENODEV";
	default:
		return "not in stack.h";
	}
}

static const char *tech_name(enum nfcs_tech tech)
{
	switch (tech) {
	case NFCS_TECH_A:
		return "NFC-A";
	case NFCS_TECH_B:
		return "NFC-B";
	case NFCS_TECH_F:
		return "NFC-F";
	case NFCS_TECH_V:
		return "NFC-V";
	default:
		return "?";
	}
}

static const char *proto_name(enum nfcs_protocol proto)
{
	switch (proto) {
	case NFCS_PROTO_T2T:
		return "T2T";
	case NFCS_PROTO_T3T:
		return "T3T";
	case NFCS_PROTO_ISO_DEP:
		return "ISO-DEP";
	case NFCS_PROTO_T5T:
		return "T5T";
	default:
		return "?";
	}
}

/*
 * Writes @p len bytes to hex[] as "xx xx", with " | " every @p group bytes,
 * and returns hex[]. @p len is at most T2T_READ_RESP_LEN.
 */
static const char *to_hex(const uint8_t *buf, size_t len, size_t group)
{
	static const char digits[] = "0123456789abcdef";
	char *p = hex;

	for (size_t i = 0; i < len; i++) {
		if (i != 0U) {
			if ((i % group) == 0U) {
				*p++ = ' ';
				*p++ = '|';
			}
			*p++ = ' ';
		}
		*p++ = digits[buf[i] >> 4];
		*p++ = digits[buf[i] & 0x0FU];
	}
	*p = '\0';

	return hex;
}

static void count_read(int ret)
{
	switch (ret) {
	case 0:
		counts.read_ok++;
		break;
	case -ETIMEDOUT:
		counts.read_timedout++;
		break;
	case -EBADMSG:
		counts.read_badmsg++;
		break;
	case -EPROTO:
		counts.read_proto++;
		break;
	case -EIO:
		counts.read_io++;
		break;
	default:
		counts.read_other++;
		break;
	}
}

/*
 * Reads blocks 0 to 15 of tag @p seq, one READ per four blocks, and prints
 * each result. A READ that fails does not stop the next one. Returns -EIO or
 * -ECANCELED, after which the stack has to be stopped, and 0 otherwise.
 */
static int read_tag(uint32_t seq)
{
	for (uint8_t bno = 0; bno < T2T_SCAN_BLOCKS; bno += T2T_READ_BLOCKS) {
		const uint8_t cmd[] = {T2T_READ, bno};
		struct nfcs_xfer xfer = {
			.tx = cmd,
			.tx_len = sizeof(cmd),
			.rx = rx,
			.rx_cap = sizeof(rx),
			.timeout = K_MSEC(READ_TIMEOUT_MS),
		};
		uint32_t start = k_cycle_get_32();
		int ret = nfcs_rw_exchange(&stack, &xfer);
		uint32_t us = k_cyc_to_us_ceil32(k_cycle_get_32() - start);

		if ((ret == 0) &&
		    ((xfer.rx_len != T2T_READ_RESP_LEN) || (xfer.rx_last_bits != 0U))) {
			/* T2TOP Table 3: a READ Response is 16 whole bytes. */
			counts.read_other++;
			OUT("tag %" PRIu32
			    " READ %u: 0 OK but %u bytes, last bits %u, not 16 bytes, "
			    "%" PRIu32 " us: %s",
			    seq, bno, (unsigned int)xfer.rx_len, xfer.rx_last_bits, us,
			    to_hex(rx, MIN(xfer.rx_len, sizeof(rx)), T2T_BLOCK_LEN));
			continue;
		}

		count_read(ret);
		if (ret == 0) {
			OUT("tag %" PRIu32 " READ %u: 0 OK, %" PRIu32 " us, blocks %u-%u: %s", seq,
			    bno, us, bno, bno + T2T_READ_BLOCKS - 1U,
			    to_hex(rx, sizeof(rx), T2T_BLOCK_LEN));
		} else {
			OUT("tag %" PRIu32 " READ %u: %d %s, %" PRIu32 " us", seq, bno, ret,
			    err_name(ret), us);
		}

		if ((ret == -EIO) || (ret == -ECANCELED)) {
			return ret;
		}
	}

	return 0;
}

/*
 * Reports the target nfcs_process() activated with every field of struct
 * nfcs_target, reads it if it is a Type 2 tag, and releases it with SLEEP.
 * An ISO-DEP target is sent nothing: the app shows its discovery and
 * activation only. Returns 0, or the code after which the stack has to be
 * stopped and started again.
 */
static int on_target(const struct nfcs_target *target)
{
	uint32_t seq = ++counts.found;
	int ret = 0;

	OUT("tag %" PRIu32 " found: id %u bytes %s, tech %s, protocol %s, max_xfer %u", seq,
	    target->id_len, to_hex(target->id, MIN(target->id_len, NFCS_TARGET_ID_MAX), SIZE_MAX),
	    tech_name(target->tech), proto_name(target->protocol), target->max_xfer);

	switch (target->protocol) {
	case NFCS_PROTO_T2T:
		counts.found_t2t++;
		ret = read_tag(seq);
		break;
	case NFCS_PROTO_ISO_DEP:
		counts.found_isodep++;
		OUT("tag %" PRIu32 " is an ISO-DEP target: activated, no command sent", seq);
		break;
	default:
		counts.found_other++;
		OUT("tag %" PRIu32 " is neither a Type 2 tag nor an ISO-DEP target: not read", seq);
		break;
	}

	if (ret != 0) {
		return ret;
	}

	ret = nfcs_rw_release(&stack, NFCS_RELEASE_SLEEP);
	OUT("tag %" PRIu32 " release SLEEP: %d %s", seq, ret, err_name(ret));
	if (ret == 0) {
		counts.release_ok++;
	} else {
		counts.release_err++;
	}

	return ret;
}

/*
 * Stops the stack after -EIO from nfcs_process(), nfcs_rw_exchange() or
 * nfcs_rw_release(), as stack.h says, or after a code that is not expected.
 * The start follows in main(), also when nfcs_stop() returns -EIO: the stack
 * is stopped all the same.
 */
static void stop_for_restart(int cause)
{
	int ret;

	counts.restarts++;
	OUT("%d %s: stopping the stack to start it again", cause, err_name(cause));
	ret = nfcs_stop(&stack);
	OUT("stop: %d %s", ret, err_name(ret));
}

static void print_summary(void)
{
	OUT("summary: no-tag waits %" PRIu32 ", tags %" PRIu32 ", reads OK %" PRIu32
	    ", ETIMEDOUT %" PRIu32 ", EBADMSG %" PRIu32 ", EPROTO %" PRIu32 ", EIO %" PRIu32
	    ", other %" PRIu32 ", targets T2T %" PRIu32 " ISO-DEP %" PRIu32 " neither %" PRIu32
	    ", releases OK %" PRIu32 " failed %" PRIu32 ", stack errors %" PRIu32
	    ", restarts %" PRIu32,
	    counts.no_tag, counts.found, counts.read_ok, counts.read_timedout, counts.read_badmsg,
	    counts.read_proto, counts.read_io, counts.read_other, counts.found_t2t,
	    counts.found_isodep, counts.found_other, counts.release_ok, counts.release_err,
	    counts.stack_err, counts.restarts);

#if !defined(CONFIG_ARCH_POSIX)
	size_t unused = 0;
	int ret = k_thread_stack_space_get(k_current_get(), &unused);

	OUT("main stack: %d %s, %u of %u bytes never used", ret, err_name(ret),
	    (unsigned int)unused, (unsigned int)CONFIG_MAIN_STACK_SIZE);
#endif
}

int main(void)
{
	const struct device *chip = DEVICE_DT_GET(CHIP_NODE);
	struct nfcs_event event;
	int64_t next_summary = k_uptime_get() + SUMMARY_MS;
	bool started = false;
	int ret;

	OUT("board %s, chip %s (" CHIP_COMPAT "), device ready %s", CONFIG_BOARD_TARGET, chip->name,
	    device_is_ready(chip) ? "yes" : "no");
	OUT("poll period %d ms, nfcs_process() wait %d ms, READ bound %d ms, summary every %d ms",
	    CONFIG_NFC_STACK_DIGITAL_POLL_PERIOD_MS, PROCESS_WAIT_MS, READ_TIMEOUT_MS, SUMMARY_MS);
	OUT("tick %d Hz, cycle counter %u Hz, device PM %s, runtime PM %s, thread stack %d bytes",
	    CONFIG_SYS_CLOCK_TICKS_PER_SEC, (unsigned int)sys_clock_hw_cycles_per_sec(),
	    IS_ENABLED(CONFIG_PM_DEVICE) ? "y" : "n",
	    IS_ENABLED(CONFIG_PM_DEVICE_RUNTIME) ? "y" : "n", CONFIG_MAIN_STACK_SIZE);
	OUT("ISO-DEP targets %s (CONFIG_NFC_STACK_DIGITAL_ISODEP)",
	    IS_ENABLED(CONFIG_NFC_STACK_DIGITAL_ISODEP) ? "y" : "n");

	while (true) {
		if (!started) {
			ret = nfcs_start(&stack, &discovery);
			OUT("start NFC-A discovery: %d %s", ret, err_name(ret));
			if (ret == 0) {
				started = true;
			} else {
				/* Not started, so nothing to stop, -EIO included (stack.h). */
				counts.stack_err++;
				k_msleep(START_RETRY_MS);
			}
		} else {
			ret = nfcs_process(&stack, &event, K_MSEC(PROCESS_WAIT_MS));
			if (ret == -EAGAIN) {
				counts.no_tag++;
				ret = 0;
			} else if (ret == 0) {
				/* NFCS_EVT_TARGET_FOUND is the only event (stack.h). */
				ret = on_target(event.target);
			} else {
				counts.stack_err++;
				OUT("process: %d %s", ret, err_name(ret));
			}

			/* -EIO as stack.h prescribes; any other code here is not expected. */
			if (ret != 0) {
				stop_for_restart(ret);
				started = false;
			}
		}

		if (k_uptime_get() >= next_summary) {
			print_summary();
			next_summary += SUMMARY_MS;
		}
	}

	return 0;
}

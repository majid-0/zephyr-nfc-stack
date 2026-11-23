/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none (an invented chip; its data sheet is skelfe_reg.h)
 */

/*
 * SKELETON: the emulated skelfe on Zephyr's emulated SPI bus, its IRQ line
 * on the emulated GPIO controller (doc/porting.md, "Front-end path", step 6).
 *
 * It is the chip of skelfe_reg.h, written from that file and not from the
 * driver: registers, the FIFO, the commands, the interrupt line and the
 * timing of an answer. Its far end is a queue of answers a test fills; each
 * transceive command takes the next one. It keeps every frame the host sent,
 * and counts as a violation every access the data sheet does not allow, so
 * that a driver which breaks a rule fails even where the call it made
 * returned success. A port writes its chip's emulator the same way from its
 * own data sheet.
 *
 * Context. Every function may be called from a thread; the emulator takes its
 * own spin lock. Answers come from a timer, in interrupt context.
 */

#ifndef NFC_STACK_DRIVERS_SKELFE_EMUL_H_
#define NFC_STACK_DRIVERS_SKELFE_EMUL_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/drivers/emul.h>

#include "skelfe_reg.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Answers the far end holds. Test sizing. */
#define SKELFE_EMUL_QUEUE_LEN 4U

/** Frames the emulator keeps, the oldest dropped first. Test sizing. */
#define SKELFE_EMUL_SENT_LEN 8U

/** What the far end does with the next frame. */
enum skelfe_emul_kind {
	/** Answers with the bits given, after @c delay_us. */
	SKELFE_EMUL_OK,
	/** Does not answer: the frame waiting time runs out. */
	SKELFE_EMUL_SILENT,
	/** Answers after the frame waiting time: the chip reports a timeout. */
	SKELFE_EMUL_LATE,
	/** Answers with a wrong CRC_A; the chip sees it only with SKELFE_FRAME_RX_CRC. */
	SKELFE_EMUL_CRC_BAD,
	/** Answers with a wrong parity bit. */
	SKELFE_EMUL_PARITY_BAD,
	/** Answers with a broken frame. */
	SKELFE_EMUL_FRAMING_BAD,
	/** Two cards answer and differ from @c coll_pos on. */
	SKELFE_EMUL_COLLISION,
	/** An answer starts and never ends until SKELFE_CMD_STOP. */
	SKELFE_EMUL_HOLD,
};

/** One answer of the far end. */
struct skelfe_emul_answer {
	enum skelfe_emul_kind kind;
	uint8_t data[2U * SKELFE_FIFO_SIZE];
	/** Bits, without the CRC_A, which the far card adds when SKELFE_FRAME_RX_CRC asks. */
	size_t bits;
	uint16_t coll_pos;
	/** From the end of the frame to the end of the answer; 0 for at once. */
	uint32_t delay_us;
};

/** One frame the host sent. */
struct skelfe_emul_sent {
	/** SKELFE_FRAME_* bits it was sent with. */
	uint8_t opts;
	uint8_t tx[SKELFE_FIFO_SIZE];
	size_t tx_bits;
	/** Its frame waiting time in carrier periods. */
	uint32_t fwt_fc;
};

/** Back to a quiet far end: no answer queued, no frame kept, no other field, no fault. */
void skelfe_emul_far_reset(const struct emul *target);

/** Queue the answer to the next transceive command. -ENOMEM when the queue is full. */
int skelfe_emul_answer(const struct emul *target, const struct skelfe_emul_answer *answer);

/** Frames sent since the last far-end reset. */
size_t skelfe_emul_sent_count(const struct emul *target);

/** Frame @p i since the last far-end reset; false if it is no longer kept. */
bool skelfe_emul_sent(const struct emul *target, size_t i, struct skelfe_emul_sent *out);

/**
 * The next SPI transfer blocks until skelfe_emul_unhold(), as a chip that
 * takes its time; nothing else ends it.
 */
void skelfe_emul_hold(const struct emul *target);

/** End the hold; a transfer blocked by it goes on. */
void skelfe_emul_unhold(const struct emul *target);

/** Another device's field is present or not. */
void skelfe_emul_external_field(const struct emul *target, bool present);

/** The next SPI transfer fails with @p err and changes nothing. */
void skelfe_emul_fail_next(const struct emul *target, int err);

/** SPI transfers so far. */
uint32_t skelfe_emul_transfers(const struct emul *target);

/** Accesses the data sheet does not allow, so far. */
uint32_t skelfe_emul_violations(const struct emul *target);

/** The first of them, in words; "" if none. */
const char *skelfe_emul_violation(const struct emul *target);

/** The chip's field is on. */
bool skelfe_emul_field_on(const struct emul *target);

/** The chip's oscillator is on. */
bool skelfe_emul_osc_on(const struct emul *target);

#ifdef __cplusplus
}
#endif

#endif /* NFC_STACK_DRIVERS_SKELFE_EMUL_H_ */

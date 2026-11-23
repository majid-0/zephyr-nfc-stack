/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Type 4 Tag Operation 3.0 (T4TOP, 2014-01-23) sections 4.2.1, 4.2.2, 5.1,
 *          5.1.2.1, 5.5.1 to 5.5.7, Tables 4, 8, 10 to 17, 20 to 25, 28 to 30, Appendices C, E;
 *          subsys/nfc_stack/tag/t4t.h (the contract under test)
 */

/** @file Helpers shared by the Type 4 tag layer suites. */

#ifndef NFC_STACK_TEST_T4T_COMMON_H_
#define NFC_STACK_TEST_T4T_COMMON_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "t4t.h"
#include "t4t_tag.h"

/* Values the header chose (t4t.h, CHOSEN: NFCS_T4T_XFER_TIMEOUT_MS, NFCS_T4T_SELECT_RX_CAP). */
#define TEST_XFER_TIMEOUT_MS 5000U
#define TEST_SELECT_RX_CAP   258U

/* Highest ReadBinary and UpdateBinary offset. T4TOP Tables 17, 25. */
#define DOC_OFFSET_MAX 0x7FFFU

/*
 * Most data bytes of one ReadBinary (Le) or UpdateBinary (Lc) the layer sends: the most a short
 * Lc carries (T4TOP section 4.2.1), CHOSEN by t4t.h (NFCS_T4T_PIECE_MAX); Tables 17 and 25 allow
 * more with extended length fields.
 */
#define DOC_PIECE_MAX 255U

/* The message starts at NDEF file offset 2, after NLEN. T4TOP Table 8. */
#define DOC_MSG_OFFSET 2U

/*
 * Exchanges of detection: app select, CC select, CC read, NDEF select, NLEN read. T4TOP
 * section 5.5.1.
 */
#define DOC_DETECT_XFERS 5U

/* Largest buffer a test reads into: the longest addressable message and some room. */
#define TEST_BUF_MAX (T4T_TAG_FILE_MAX + 16U)

/** The model the layer talks to, and copies of it. */
extern struct t4t_tag tag;
extern struct t4t_tag pristine;
extern struct t4t_tag replay;

/** A buffer for messages read and one for messages written. */
extern uint8_t rbuf[TEST_BUF_MAX];
extern uint8_t wbuf[TEST_BUF_MAX];

/** Byte @p i of the messages the tests write. */
uint8_t msg_pattern(size_t i);

/** A CC spec: Appendix C's (Table 29) with MLe, MLc and the maximum NDEF file size replaced. */
struct t4t_cc_spec spec_with(uint16_t mle, uint16_t mlc, uint16_t max_size);

/**
 * Load @ref tag from @p spec with an NDEF file of spec->max_size bytes (at
 * most T4T_TAG_FILE_MAX) holding a message of @p n bytes of t4t_pattern()
 * (n 0: NLEN 0000h), and copy it to @ref pristine.
 */
void load_tag(const struct t4t_cc_spec *spec, size_t n);

/** Restore @ref tag from @ref pristine with an empty log. */
void restore(void);

/**
 * Piece size: MIN(ml, 255). t4t.h "Terms": MLe bounds a ReadBinary (T4TOP Table 17), MLc an
 * UpdateBinary (Table 4); 255 is CHOSEN there.
 */
size_t piece_of(uint16_t ml);

/**
 * Check every logged exchange against t4t.h "Exchanges": flags 0, timeout
 * 5000 ms, an answer buffer, rx_cap 258 for a select, Le + 2 for a
 * ReadBinary, 2 for an UpdateBinary; every command one the document defines
 * (no bad command, no 1.0 select, no Le 00h, no Le above MLe, no Lc above
 * MLc); and, t4t.h "Memory", no answer buffer that overlaps its command.
 */
void check_xfers(const struct t4t_tag *tg);

/**
 * Check that log entries @p first to @p first + 4 are the detection of
 * T4TOP section 5.5.1 and Appendix E.1 with NDEF file identifier @p fid.
 */
void check_detect_cmds(const struct t4t_tag *tg, unsigned int first, uint16_t fid);

/** An exchange function that checks every exchange as check_xfers() does and counts misfits. */
int spy_exchange(void *ctx, struct nfcs_xfer *xfer);

/** Exchanges spy_exchange() saw, and how many broke t4t.h "Exchanges". */
extern unsigned int spy_calls;
extern unsigned int spy_misfits;
extern void *spy_ctx;
void spy_reset(void);

/** The UpdateBinary commands nfcs_t4t_write_ndef() sends for @p n bytes with piece size @p p. */
struct exp_update {
	uint16_t offset;
	size_t len;
	const uint8_t *data;
};

/** Number of UpdateBinary commands: 2 + pieces. t4t.h steps a to c. */
size_t exp_update_count(size_t n, size_t p);

/**
 * The @p idx-th UpdateBinary of a write of @p msg[@p n] with piece size
 * @p p: index 0 is NLEN 0000h at offset 0 (T4TOP section 5.5.7, update
 * procedure item 2), the pieces follow at offset 2 + k x p (item 3), the last
 * is NLEN = n at offset 0 (item 4). @p nlen is a 2-byte buffer the NLEN data lives in.
 */
struct exp_update exp_update_at(const uint8_t *msg, size_t n, size_t p, size_t idx,
				uint8_t nlen[2]);

/**
 * Check that the UpdateBinary commands in the log are exactly the list for
 * @p msg[@p n] with piece size @p p, in order, after the detection.
 */
void check_write_cmds(const struct t4t_tag *tg, const uint8_t *msg, size_t n, size_t p);

/**
 * Apply the first @p k UpdateBinary commands of the list to @p tg directly.
 */
void apply_updates(struct t4t_tag *tg, const uint8_t *msg, size_t n, size_t p, size_t k);

/**
 * Replay every prefix of the list on a copy of @p before: after each but the
 * last, detection shows NLEN 0 and a read gives -ENOENT; after the last, the
 * message reads back.
 */
void check_prefixes(const struct t4t_tag *before, const uint8_t *msg, size_t n, size_t p);

/** True when the NDEF files of two models hold the same bytes and NLEN. */
bool same_file(const struct t4t_tag *a, const struct t4t_tag *b);

/** One tag variation for what T4TOP leaves to the tag (t4t_tag.h assumptions 2 to 6). */
struct variant {
	const char *name;
	void (*apply)(struct t4t_tag *tg);
};
extern const struct variant variants[];
extern const size_t variant_count;

/** Exchange errors every step is tried with, and what the layer returns for a non-UPDATE. */
struct xfer_err {
	int ret;
	int want;
};
extern const struct xfer_err xfer_errs[];
extern const size_t xfer_err_count;

/** Status words other than 9000h every refusal is tried with. */
extern const uint16_t bad_sws[];
extern const size_t bad_sw_count;

/** A two-byte CC field at Table 4 offset @c off set to @c v; @c valid when T4TOP allows it. */
struct cc_case {
	size_t off;
	uint16_t v;
	bool valid;
	const char *what;
};

/** CCLEN, file identifier and maximum NDEF file size at the edges of Table 4 and of 5.1.2.1. */
extern const struct cc_case cc_edges[];
extern const size_t cc_edge_count;

/**
 * Load @ref tag with the T4TOP Appendix C tag and the field of @p c replaced (the
 * NDEF file answering to a replaced identifier), and copy it to
 * @ref pristine.
 */
void load_cc_edge(const struct cc_case *c);

/**
 * Load @ref tag with a CC of mapping version @p version as T4TOP 3.0 describes
 * one of mapping 3.x (CCLEN 0011h, MLe and MLc of Appendix C, an Extended NDEF
 * File Control TLV of tag field @p t at 0007h; 17 bytes) and the NDEF file of
 * the Appendix C tag, and copy it to @ref pristine. @p t: Table 6 gives 06h,
 * section 5.1.2.3 and Table 31 give 04h.
 */
void load_mapping_3(uint8_t version, uint8_t t);

#endif /* NFC_STACK_TEST_T4T_COMMON_H_ */

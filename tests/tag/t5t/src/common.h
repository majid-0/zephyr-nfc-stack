/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Type 5 Tag Technical Specification 1.0 (T5T, 2018-04-27) sections 4.1,
 *          4.3, 4.4, 7.5.1 to 7.5.3, Tables 3 to 6, 10, 11; subsys/nfc_stack/tag/t5t.h (the
 *          contract under test)
 */

/** @file Helpers shared by the Type 5 tag layer suites. */

#ifndef NFC_STACK_TEST_T5T_COMMON_H_
#define NFC_STACK_TEST_T5T_COMMON_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "t5t.h"
#include "t5t_tag.h"

/* Values the header chose (t5t.h, NFCS_T5T_XFER_TIMEOUT_MS and NFCS_T5T_WIN_MAX). */
#define TEST_TIMEOUT_MS 100U
#define TEST_WIN_MAX    64U

/* rx_cap of the READ of block 0: RES_FLAG and the largest BLEN (t5t.h, "The answers"). */
#define TEST_RX_CAP_CC 33U

/* rx_cap of a WRITE: an error answer fits (t5t.h, "The answers"). */
#define TEST_RX_CAP_WRITE 2U

/* Largest expected READ or WRITE list of one call. */
#define TEST_CMDS_MAX 1100U

/** The model the layer talks to, and copies of it. */
extern struct t5t_tag tag;
extern struct t5t_tag pristine;
extern struct t5t_tag replay;

/** A TLV sequence the tests build. */
extern struct t5t_tlvs tlvs;

/** The UID of every model, in the order sent on air: byte 1 first, E0h last. */
extern const uint8_t test_uid[T5T_TAG_UID_LEN];

/** A tag's shape: memory and CC. */
struct fx {
	uint32_t blocks;
	uint8_t blen;
	/** 8-byte CC (T5T Table 4) rather than 4-byte (Table 3). */
	bool cc8;
	uint8_t magic;
	uint8_t access;
	uint8_t features;
	/** MLEN: one byte for a 4-byte CC, two for an 8-byte one. */
	uint16_t mlen;
};

/* The fixtures, by name (T5T Tables 3, 4, 8, 9; section 4.1). */
/** 64 blocks of 4 bytes, CC E1h 40h 1Fh 00h: area 248 bytes, E 252. */
extern const struct fx fx_t64;
/** The same with MBREAD (CC byte 3 01h). */
extern const struct fx fx_t64_mb;
/** 512 blocks of 4 bytes, CC E2h 40h 00h 00h 00h 00h 00h FFh: area 2040 bytes, E 2048. */
extern const struct fx fx_t512;
/** The same with MBREAD. */
extern const struct fx fx_t512_mb;
/** 256 blocks of 8 bytes, CC E1h 40h 00h 01h 00h 00h 00h FFh (T5T Table 8 form): E 2048. */
extern const struct fx fx_t256x8;
/** 300 blocks of 4 bytes, CC E1h 40h FFh 00h: area 2040 bytes, capped at E 1024. */
extern const struct fx fx_over;
/** 64 blocks of 32 bytes, CC E1h 40h FFh 01h: area 2040 bytes, E 2044 (not block aligned). */
extern const struct fx fx_t32;

/**
 * Load @ref tag with @p f and the TLV bytes of @p s from byte L_CC on, and
 * copy it to @ref pristine. With @c fx_over and any E1h fixture the model
 * carries no 2-byte command (T5T Req 9.8).
 */
void fx_load(const struct fx *f, const struct t5t_tlvs *s);

/** Restore @ref tag from @ref pristine with an empty log. */
void restore(void);

/** L_CC of a fixture. */
static inline uint32_t fx_cc_len(const struct fx *f)
{
	return f->cc8 ? 8U : 4U;
}

/** Byte @p i of the message the tests write and read. */
uint8_t msg_pattern(size_t i);

/** Fill @p buf with @p n bytes of msg_pattern(), from offset @p seed. */
void msg_fill(uint8_t *buf, size_t n, size_t seed);

/** One expected READ. */
struct exp_read {
	uint32_t block;
	uint32_t count;
};

/** One expected WRITE. */
struct exp_write {
	uint32_t block;
	uint8_t data[T5T_TAG_BLEN_MAX];
};

/**
 * What the contract makes of a tag: the result of each procedure and the
 * READs it sends, computed from t5t.h (nfcs_t5t_detect(), "READs") by a
 * walk written for the tests.
 */
struct oracle {
	/** nfcs_t5t_detect()'s return. */
	int ret;
	uint8_t blen;
	uint8_t cc_len;
	uint8_t magic;
	uint8_t access;
	uint8_t features;
	uint32_t area_size;
	uint32_t e;
	uint32_t t;
	uint8_t lf;
	uint16_t n;
	bool mbread;
	/** The READs, in order. */
	struct exp_read reads[TEST_CMDS_MAX];
	size_t nreads;
	/** The window: first block (-1: none) and count. */
	int32_t win_block;
	uint32_t win_count;
};

/** Detection on the memory of @p m. */
void oracle_detect(const struct t5t_tag *m, struct oracle *o);

/**
 * Detection and read on @p m with a buffer of @p cap bytes. Returns the
 * return code of nfcs_t5t_read_ndef(); @p o holds the READs.
 */
int oracle_read(const struct t5t_tag *m, size_t cap, struct oracle *o);

/** A byte the procedure needs: a READ when it is not in the window. */
void oracle_need(struct oracle *o, uint32_t addr);

/** The command code of a READ of @p count blocks from @p block (t5t.h, "What struct ..."). */
uint8_t read_code(uint32_t block, uint32_t count);

/** What nfcs_t5t_write_ndef() must do to a tag. */
struct exp_wr {
	int ret;
	/** The WRITEs in order: pass a then the final one. */
	struct exp_write w[TEST_CMDS_MAX];
	size_t count;
	/** The image afterwards. */
	uint8_t final[T5T_TAG_MEM_MAX];
	/** R, e and whether the Terminator is written. */
	uint32_t r;
	uint32_t e;
	bool term;
	/** Detection, with the READ of the byte after the old TLV when it lies before E. */
	struct oracle o;
};

/** Compute, from t5t.h, what writing @p len bytes of @p msg to @p before must do. */
void oracle_write(const struct t5t_tag *before, const uint8_t *msg, size_t len, struct exp_wr *x);

/**
 * Check every logged exchange of @p m against t5t.h "What struct nfcs_xfer
 * carries": REQ_FLAG 22h, the UID, flags 0, timeout 100 ms, rx given,
 * rx_cap; only READ and WRITE commands the model took; nothing the model
 * had to ignore or refuse as malformed; the log did not overflow.
 */
void check_xfers(const struct t5t_tag *m);

/** The READs in the log are exactly those of @p o, in order and with their codes. */
void check_reads_exact(const struct t5t_tag *m, const struct oracle *o);

/** The first READs in the log are those of @p o, in order and with their codes. */
void check_reads_prefix(const struct t5t_tag *m, const struct oracle *o);

/** No READ asks for a block past the block of byte E - 1 (t5t.h, "READs"). */
void check_reads_in_area(const struct t5t_tag *m, uint32_t e, uint8_t blen);

/**
 * Check a write that returned 0 against @p x: the WRITEs exactly, the final
 * image, the bounds of t5t.h, no READ only to learn a block the write sets
 * in full, and that after every WRITE but the last the TLV reads as empty
 * (replayed on @p before).
 */
void check_exp_wr(const struct t5t_tag *m, const struct t5t_tag *before, const struct exp_wr *x);

/** Number of READs, and of WRITEs, in the log. */
unsigned int log_reads(const struct t5t_tag *m);
unsigned int log_writes(const struct t5t_tag *m);

/** b of t5t.h "Terms": DIV_ROUND_UP(E, BLEN). */
static inline uint32_t blocks_b(uint32_t e, uint8_t blen)
{
	return (e + blen - 1U) / blen;
}

/** Build the TLV sequence "NDEF Message TLV of @p n pattern bytes, Terminator" into @ref tlvs. */
void tlvs_ndef_term(uint16_t n, uint8_t lf);

#endif /* NFC_STACK_TEST_T5T_COMMON_H_ */

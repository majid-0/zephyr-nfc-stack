/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Type 2 Tag Operation 1.1 (T2TOP, 2011-05-31) sections 2, 5, 6.1, 6.4;
 *          subsys/nfc_stack/tag/t2t.h (the contract under test)
 */

/** @file Helpers shared by the Type 2 tag layer suites. */

#ifndef NFC_STACK_TEST_T2T_COMMON_H_
#define NFC_STACK_TEST_T2T_COMMON_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "t2t.h"
#include "t2t_tag.h"

/* Values the header chose (t2t.h, NFCS_T2T_XFER_TIMEOUT_MS and NFCS_T2T_AREAS_MAX). */
#define TEST_XFER_TIMEOUT_MS 100U
#define TEST_AREAS_MAX       4U

/* Values the header chose: packet 2's window and the tries of one selection (t2t.h, CHOSEN). */
#define TEST_SEL2_TIMEOUT_MS 21U
#define TEST_SELECT_TRIES    3U

/* Sectors a data byte can lie in, 0 to 3, below ByteAddr 3080 (t2t.h, CHOSEN). */
#define TEST_SECTORS      4U
#define TEST_DATA_END_MAX 3080U

/* "S unknown" in the checks below; no sector has this number. */
#define TEST_S_UNKNOWN 0xFFU

/* Last block of sector 0, BNo FFh. T2TOP Table 3. */
#define TEST_LAST_BLOCK 255U

/* Sector 0 ends at ByteAddr 1023. T2TOP section 2: 256 blocks of 4 bytes. */
#define TEST_SECTOR_BYTES 1024U

/* Most WRITEs a test expects; the header's worst case is 769. */
#define TEST_WRITES_MAX 800U

/** The model the layer talks to, and copies of it. */
extern struct t2t_tag tag;
extern struct t2t_tag pristine;
extern struct t2t_tag replay;

/** What a test knows of the image it built. */
struct img {
	/** D, CC2 x 8. T2TOP section 6.1 item 3. */
	uint16_t d;
	uint8_t cc2;
	/** Areas in the order of their TLVs, as the layer must record them. */
	struct t2t_layout areas;
	/** Data index of the T byte of the control TLV of each area. */
	uint32_t ctl_index[T2T_TAG_AREAS_MAX];
	/** The TLV sequence from data index 0. */
	struct t2t_tlvs s;
	/** The first NDEF Message TLV: t, its L field size and length. */
	uint16_t t;
	uint8_t lf;
	uint16_t n;
	bool has_ndef;
	/** Blocks of the model; 0 picks just enough for the data and the areas. */
	size_t blocks;
};

/** Start an image: CC E1h 10h @p cc2 00h, no TLV yet. */
void img_start(struct img *im, uint8_t cc2);

/** Append a control TLV and the area it must give (computed by the test). */
void img_ctrl(struct img *im, uint8_t type, uint8_t v0, uint8_t v1, uint8_t v2, uint32_t start,
	      uint16_t len);

/** Append an NDEF Message TLV holding @p n bytes of msg_pattern() (or @p msg if not NULL). */
void img_ndef(struct img *im, uint8_t lf, uint16_t n, const uint8_t *msg);

/** Load the image into @ref tag (with its CC) and copy it to @ref pristine. */
void img_commit(struct img *im);

/** Restore @ref tag from @ref pristine with a past-end mode and an empty log. */
void restore(enum t2t_past_end mode, uint8_t fill);

/** ByteAddr of data index @p index with the first @p known areas. */
uint32_t img_phys(const struct img *im, size_t known, uint32_t index);

/** B with the first @p known areas: phys(D - 1) / 4. t2t.h "Terms". */
uint32_t img_b(const struct img *im, size_t known);

/** Byte @p i of the message the tests write and read. */
uint8_t msg_pattern(size_t i);

/** Check every logged exchange's parameters (t2t.h "Exchanges"). */
void check_xfers(const struct t2t_tag *tg);

/**
 * Where a READ for needed block @p blk starts, B being @p b (t2t.h "READs"):
 * MAX(256 sec, MIN(blk, B - 3, 256 sec + 252)), sec = blk / 256.
 */
uint32_t read_start(uint32_t blk, uint32_t b);

/**
 * Check the selections of a call that returned @p ret (t2t.h "Sectors",
 * "Selecting sector s", "Return to sector 0", "Run context"): none on a
 * tag with B <= 255; a selection only before a READ or WRITE of a block in
 * another sector or the return to sector 0, and never of the sector S;
 * every READ and WRITE sent with S known; at most the bound's selections of
 * at most three tries, the bound of a write when @p write and of detect and
 * read otherwise; S = 0 at the end unless the last selection failed or the
 * call ended with -EIO, -ECANCELED or -ENOTCONN.
 */
void check_sectors(const struct t2t_tag *tg, const struct img *im, int ret, bool write);

/** Number of SECTOR SELECT packets 1, and packets 2, in the log. */
unsigned int log_sel1s(const struct t2t_tag *tg);
unsigned int log_sel2s(const struct t2t_tag *tg);

/**
 * Check the READ rules of t2t.h "READs": first exchange READ 03h; every later
 * READ with BNo + 3 <= B as known when it was sent; the READ count within the
 * bound macro for a read or for a write.
 */
void check_read_rules(const struct t2t_tag *tg, const struct img *im, bool write);

/** Mark in @p need the blocks of data indexes @p first to @p last (stopping at D). */
void need_blocks(const struct img *im, uint32_t first, uint32_t last, uint8_t *need);

/**
 * Check the t2t.h "READs" rule for the last blocks of B and of a sector: a
 * needed block within 3 blocks of B or of its sector's end, not yet known,
 * is fetched by the READ that read_start() gives, unless the READ starts at
 * a needed block of its own that is not yet known.
 */
void check_tail_reads(const struct t2t_tag *tg, const struct img *im, const uint8_t *need);

/** Number of READs, and of WRITEs, in the log. */
unsigned int log_reads(const struct t2t_tag *tg);
unsigned int log_writes(const struct t2t_tag *tg);

/** The past-end behaviours every READ test runs under. */
struct past_mode {
	enum t2t_past_end mode;
	uint8_t fill;
	const char *name;
};
extern const struct past_mode past_modes[4];

/** The WRITEs nfcs_t2t_write_ndef() must send, and the image after them. */
struct exp_writes {
	/** Blocks, counted from block 0 of sector 0. */
	uint16_t bno[TEST_WRITES_MAX];
	uint8_t data[TEST_WRITES_MAX][4];
	size_t count;
	uint8_t final[T2T_TAG_MEM_MAX];
	/** Blocks of pass a; the rest are pass b. */
	size_t pass_a;
	/** Blocks that a WRITE sets only in part. */
	uint8_t partial[T2T_TAG_BLOCKS_MAX / 8U];
};

/**
 * Compute, from the procedure t2t.h gives for nfcs_t2t_write_ndef(), the
 * WRITE list and final image for writing @p n bytes of @p msg to the image
 * @p im held in @p before.
 */
void oracle_write(const struct t2t_tag *before, const struct img *im, const uint8_t *msg, size_t n,
		  struct exp_writes *x);

/** Check that the WRITEs in the log are exactly @p x, in order, and the memory is x->final. */
void check_write_log(const struct t2t_tag *tg, const struct exp_writes *x);

/**
 * Replay every prefix of @p x on @p before: after each but the last,
 * detection finds an NDEF Message TLV at t with length 0; after the last, it
 * finds @p msg.
 */
void check_prefixes(const struct t2t_tag *before, const struct img *im, const struct exp_writes *x,
		    const uint8_t *msg, size_t n);

/** No READ after the first only learns blocks the write sets in full (t2t.h "READs"). */
void check_no_useless_read(const struct t2t_tag *tg, const struct img *im,
			   const struct exp_writes *x);

/** The data index of the last L byte the walk reads: t + Lf. */
static inline uint32_t img_l_end(const struct img *im)
{
	return (uint32_t)im->t + im->lf;
}

#endif /* NFC_STACK_TEST_T2T_COMMON_H_ */

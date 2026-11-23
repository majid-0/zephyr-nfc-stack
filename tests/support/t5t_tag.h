/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Type 5 Tag Technical Specification 1.0 (T5T, 2018-04-27) sections 4.1,
 *          4.3, 4.4, 5.1.1, 5.1.2, 5.2, 5.3, 5.5 to 5.7, 5.9, Tables 2 to 6, 10, 14 to 22, 25
 *          to 30, 33, 34, Reqs 17 and 18; NFC Forum Digital Protocol 2.3 (2021-08-03) sections
 *          9.3.1, 9.4, 9.5.2; ISO/IEC 15693-3:2019 clauses 4.1, 6, 7.1, 7.2, 7.3.2, 7.4.2, 7.4.3,
 *          9.6, 10.4.1, 10.4.2, 10.4.4, 10.4.15, 10.4.16, 10.4.18
 */

/**
 * @file
 * @brief A model of a Type 5 tag's memory behind an nfcs_exchange_fn, for tests.
 *
 * Written from the tag's (listener's) side of the documents: a memory of
 * blocks of BLEN bytes addressed by block number (T5T section 4.1, Table 2),
 * the request flags of T5T Table 15 and ISO/IEC 15693-3 clause 7.3.2, the
 * addressed, non-addressed and select modes of T5T Reqs 17.5 to 17.12 and
 * ISO/IEC 15693-3 clause 7.2, the commands READ_SINGLE_BLOCK (20h),
 * WRITE_SINGLE_BLOCK (21h), READ_MULTIPLE_BLOCK (23h) and their EXTENDED_
 * forms (30h, 31h, 33h) as T5T sections 5.2 to 5.9 and ISO/IEC 15693-3
 * clauses 10.4.1, 10.4.2, 10.4.4, 10.4.15, 10.4.16 and 10.4.18 give them, and
 * the response and error codes of T5T section 5.1.2 (Tables 16 to 18) and
 * ISO/IEC 15693-3 clauses 7.4.2 and 7.4.3.
 *
 * An exchange is presented as struct nfcs_xfer carries it for NFC-V: tx is
 * the request from the flags byte on and rx the response from the flags
 * byte on, both without CRC_V, which is the EoD below this structure
 * (Digital 2.3 section 9.4). An answer is whole bytes (rx_last_bits 0,
 * Digital 2.3 Req 9.3.1.5; ISO/IEC 15693-3 clause 7.1 e) unless a fault says
 * otherwise. No answer is the exchange returning -ETIMEDOUT (T5T Req 18.3).
 * The model stands for a tag seen through an exchange function that does the
 * error recovery of Digital 2.3 section 18.6 itself: an exchange that the
 * model fails (a fault) leaves the tag as it was, apart from a WRITE marked
 * as carried out.
 *
 * Assumptions: behaviour the model picks where the documents are silent.
 * Each one is either a switch below or stated here.
 * 1. The tag is in the Ready state and stays there: it has received no
 *    SELECT and no SLPV_REQ. So a request in Select mode (SMS set) is not
 *    for it and gets no answer (T5T Req 17.8; ISO/IEC 15693-3 clause 7.2.4),
 *    and a request in Non-addressed mode is carried out (T5T Req 17.10;
 *    ISO/IEC 15693-3 clause 7.2.3). Both are counted in @c not_addressed.
 * 2. A request in Addressed mode whose UID is not the tag's gets no answer
 *    (T5T Req 17.6; ISO/IEC 15693-3 clause 7.2.2) and is counted in
 *    @c uid_mismatch. A request with AMS and SMS both set gets no answer
 *    (T5T Req 17.12 MAY ignore). A request with the Inventory flag, the
 *    Protocol Extension flag or the RFU bit b7 set is taken as incorrectly
 *    formatted and gets no answer (T5T Req 18.4: ignore it or answer with an
 *    error code; the model picks silence). Both are counted in @c bad_cmds.
 *    The Data_rate and Sub-carrier flags are recorded in the log and
 *    otherwise not acted on (no air interface here).
 * 3. A command whose code the model does not carry (any code other than
 *    those above; 23h and 33h when @c multi is false; 30h, 31h and 33h when
 *    @c ext is false) is answered with error 01h, and one of the wrong length
 *    for its code with error 02h (T5T Table 18), or, with @c silent_bad,
 *    gets no answer (T5T Req 18.4 allows either). Both are counted in
 *    @c bad_cmds. A tag with the 2-byte commands has the 1-byte ones for its
 *    first 256 blocks too (ISO/IEC 15693-3 clauses 10.4.15, 10.4.16,
 *    10.4.18), so the 1-byte commands are always carried.
 * 4. A READ of which any block lies past the last block is answered with
 *    error 10h ("block doesn't exist", T5T Table 18) as a whole. ISO/IEC
 *    15693-3 clause 10.4.4 does not say what a READ_MULTIPLE_BLOCK that runs
 *    past the memory returns.
 * 5. With the Option flag set, a READ answer carries a block security status
 *    byte before each block's data (T5T Reqs 19.8, 22.9; ISO/IEC 15693-3
 *    clauses 10.4.1, 10.4.4): 01h for a locked block, 00h otherwise (Lock_flag
 *    in b1, ISO/IEC 15693-3 clause 6, Table 4; the other bits 0).
 * 6. WRITE and the Option flag. By default a WRITE is carried out with the
 *    Option flag clear or set; there is no air interface, so the Isolated EoF
 *    a set flag asks for (ISO/IEC 15693-3 clause 9.6) is not modelled. With
 *    @c write_needs_option the tag does not support the Option flag clear on
 *    WRITE (ISO/IEC 15693-3 clause 9.6: a tag "may or may not support" each
 *    setting) and answers such a WRITE with the error code @c option_err,
 *    03h by default ("command option not supported", T5T Table 18: INFERRED,
 *    no document names the code for this case); nothing is written.
 * 7. A WRITE to a locked block is answered with error 12h (T5T Table 18) and
 *    changes nothing; to a block past the last, error 10h. A WRITE that is
 *    carried out changes exactly the BLEN bytes of its block (T5T Req 20.4),
 *    and a READ after it returns them.
 * 8. An answer that does not fit rx_cap is -EMSGSIZE (include/nfc_stack/
 *    xfer.h), and a READ is then not carried out; a WRITE whose error answer
 *    would not fit rx_cap is not carried out either.
 * 9. Bytes nobody placed hold t5t_pattern(addr), chosen by the tests, not
 *    values of a tag product; the pattern is never FEh (Terminator TLV) nor
 *    03h (NDEF Message TLV), so a walk can only stop where a test put one.
 * 10. The tag's BLEN may be set to a value T5T Req 6.2 does not allow (1 to
 *    32 bytes), to test a reader against such a tag.
 *
 * Not thread-safe; one caller at a time.
 */

#ifndef NFC_STACK_TESTS_SUPPORT_T5T_TAG_H_
#define NFC_STACK_TESTS_SUPPORT_T5T_TAG_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/util.h>

#include <nfc_stack/xfer.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Bytes of a UID. T5T Table 14; Digital 2.3 section 9.5.2, Figure 34. */
#define T5T_TAG_UID_LEN 8U

/** Largest block length. T5T section 4.1, Req 6.2. */
#define T5T_TAG_BLEN_MAX 32U

/** Bytes the model holds at most: 8 KB, enough for the T5T_Area of T5T Table 9. */
#define T5T_TAG_MEM_MAX 8192U

/** Blocks the model holds at most (blocks of 4 bytes). */
#define T5T_TAG_BLOCKS_MAX (T5T_TAG_MEM_MAX / 4U)

/** Blocks a 1-byte block number reaches. T5T section 4.1. */
#define T5T_TAG_BLOCKS_1B 256U

/** Request flag bits, b0 to b7 (T5T Table 15; ISO/IEC 15693-3 Tables 5 and 6, b1 to b8). */
#define T5T_TAG_RQ_SUBCARRIER BIT(0)
#define T5T_TAG_RQ_HIGH_RATE  BIT(1)
#define T5T_TAG_RQ_INVENTORY  BIT(2)
#define T5T_TAG_RQ_PROT_EXT   BIT(3)
#define T5T_TAG_RQ_SELECT     BIT(4)
#define T5T_TAG_RQ_ADDRESS    BIT(5)
#define T5T_TAG_RQ_OPTION     BIT(6)
#define T5T_TAG_RQ_RFU        BIT(7)

/** Response flags: b0 ERROR, b1 to b7 RFU 0. T5T Table 17. */
#define T5T_TAG_RS_OK    0x00U
#define T5T_TAG_RS_ERROR 0x01U

/** Command codes. T5T sections 5.2, 5.3, 5.5 to 5.7, 5.9. */
#define T5T_TAG_READ_SINGLE     0x20U
#define T5T_TAG_WRITE_SINGLE    0x21U
#define T5T_TAG_READ_MULTI      0x23U
#define T5T_TAG_EXT_READ_SINGLE 0x30U
#define T5T_TAG_EXT_WRITE       0x31U
#define T5T_TAG_EXT_READ_MULTI  0x33U

/** Error codes. T5T Table 18; ISO/IEC 15693-3 Table 9. */
#define T5T_TAG_ERR_NOT_SUPPORTED  0x01U
#define T5T_TAG_ERR_NOT_RECOGNIZED 0x02U
#define T5T_TAG_ERR_OPTION         0x03U
#define T5T_TAG_ERR_NO_BLOCK       0x10U
#define T5T_TAG_ERR_LOCKED         0x12U

/** Longest request logged: flags, code, UID, 2-byte BNo, 32 data bytes. T5T Table 29. */
#define T5T_TAG_TX_MAX 44U

/** Exchanges the log holds; one more sets @c log_overflow. */
#define T5T_TAG_LOG_MAX 1200U

/** Which exchanges a fault counts. */
enum t5t_fault_on {
	T5T_ON_ANY,
	/** 20h, 23h, 30h, 33h. */
	T5T_ON_READ,
	/** 21h, 31h. */
	T5T_ON_WRITE,
};

/** What a faulty exchange gives back. */
enum t5t_fault_kind {
	T5T_FAULT_NONE,
	/** The exchange returns @c ret. */
	T5T_FAULT_ERRNO,
	/** Returns 0 with the error answer 01h @c code (2 bytes). */
	T5T_FAULT_ERROR,
	/** The normal answer with its flags byte replaced by @c rx0. */
	T5T_FAULT_FLAGS,
	/** The normal answer one byte short (a WRITE answer: no byte at all). */
	T5T_FAULT_SHORT,
	/** The normal answer and one more byte @c rx0; -EMSGSIZE when it does not fit rx_cap. */
	T5T_FAULT_LONG,
	/** The normal answer with rx_last_bits = @c last_bits. */
	T5T_FAULT_LAST_BITS,
	/** Returns 0 with the @c raw_len bytes of @c raw (at most 4). */
	T5T_FAULT_RAW,
};

/** One fault, played on @c count consecutive matching exchanges (1 when 0). */
struct t5t_fault {
	/** 1-based number of the first exchange it hits, counted over @c on; 0 for none. */
	unsigned int at;
	enum t5t_fault_on on;
	enum t5t_fault_kind kind;
	/** For T5T_FAULT_ERRNO. */
	int ret;
	/** For T5T_FAULT_ERROR. */
	uint8_t code;
	/** For T5T_FAULT_FLAGS and T5T_FAULT_LONG. */
	uint8_t rx0;
	/** For T5T_FAULT_LAST_BITS. */
	uint8_t last_bits;
	/** For T5T_FAULT_RAW. */
	uint8_t raw[4];
	size_t raw_len;
	/** WRITE: the tag carries the command out before the fault (a lost answer). */
	bool performed;
	/** Matching exchanges hit from @c at on; 0 or 1 for one. */
	unsigned int count;
};

/** How the model took a logged exchange. */
enum t5t_log_kind {
	T5T_LOG_READ,
	T5T_LOG_WRITE,
	/** Not carried out as a READ or WRITE: no answer for the tag, or refused as malformed. */
	T5T_LOG_OTHER,
};

/** One logged exchange, as it arrived and as it was answered. */
struct t5t_log_entry {
	uint8_t tx[T5T_TAG_TX_MAX];
	size_t tx_len;
	uint32_t flags;
	k_timeout_t timeout;
	size_t rx_cap;
	bool rx_null;
	enum t5t_log_kind kind;
	/** READ or WRITE: the command code, first block and number of blocks. */
	uint8_t code;
	uint32_t block;
	uint32_t count;
	/** What the exchange returned and, with 0, the answer's length, last bits and flags. */
	int ret;
	size_t rx_len;
	uint8_t rx_last_bits;
	uint8_t rx0;
	/** A fault was played on it. */
	bool faulted;
};

/** The model. */
struct t5t_tag {
	/** The memory, byte 0 of block 0 first (T5T Table 2). */
	uint8_t mem[T5T_TAG_MEM_MAX];
	/** Number of blocks, n + 1. */
	uint32_t blocks;
	/** Bytes per block (assumption 10). */
	uint8_t blen;
	/** The UID in the order sent on air, byte 1 (LSB) first, E0h last. */
	uint8_t uid[T5T_TAG_UID_LEN];
	/** The tag carries 23h (and 33h when @c ext) (assumption 3). */
	bool multi;
	/** The tag carries the 2-byte commands 30h, 31h (and 33h when @c multi). */
	bool ext;
	/** Malformed and unsupported commands get no answer (assumption 3). */
	bool silent_bad;
	/** WRITE with the Option flag clear is refused (assumption 6). */
	bool write_needs_option;
	/** The error code of that refusal. */
	uint8_t option_err;
	/** Locked blocks, one bit per block (assumption 7). */
	uint8_t lock_map[T5T_TAG_BLOCKS_MAX / 8U];
	/** The fault to play. */
	struct t5t_fault fault;

	/* What happened. */
	unsigned int exchanges;
	unsigned int reads;
	unsigned int writes;
	/** WRITEs that changed the memory. */
	unsigned int writes_done;
	unsigned int bad_cmds;
	unsigned int uid_mismatch;
	unsigned int not_addressed;
	/** More exchanges than T5T_TAG_LOG_MAX. */
	bool log_overflow;
	struct t5t_log_entry log[T5T_TAG_LOG_MAX];
};

/** A TLV sequence under construction. */
struct t5t_tlvs {
	uint8_t b[T5T_TAG_MEM_MAX];
	size_t len;
};

/**
 * @brief The test pattern for byte @p addr of a fresh image (assumption 9).
 *
 * @param addr A byte address.
 * @return A byte from 40h to BFh that changes from one address to the next.
 */
uint8_t t5t_pattern(uint32_t addr);

/**
 * @brief Start a model.
 *
 * Every byte holds t5t_pattern(addr); no block is locked; 23h and the
 * 2-byte commands are carried; malformed commands are answered with an
 * error; WRITE takes either Option flag setting; option_err 03h; no fault;
 * an empty log.
 *
 * @param tag    The model.
 * @param blocks Number of blocks; blocks x @p blen at most T5T_TAG_MEM_MAX.
 * @param blen   Bytes per block, 1 to T5T_TAG_BLEN_MAX.
 * @param uid    The UID as sent on air.
 */
void t5t_tag_init(struct t5t_tag *tag, uint32_t blocks, uint8_t blen,
		  const uint8_t uid[T5T_TAG_UID_LEN]);

/** Clear the counters, the log and the fault; keep the memory and the switches. */
void t5t_tag_clear_log(struct t5t_tag *tag);

/** Store @p n bytes at byte address @p addr directly (not by WRITE). */
void t5t_tag_put(struct t5t_tag *tag, uint32_t addr, const uint8_t *data, size_t n);

/** Lock block @p block: every WRITE to it is refused (assumption 7). */
void t5t_tag_lock(struct t5t_tag *tag, uint32_t block);

/** True when block @p block is locked. */
bool t5t_tag_locked(const struct t5t_tag *tag, uint32_t block);

/** Set a 4-byte CC: magic, version and access, MLEN, features. T5T Table 3. */
void t5t_tag_cc4(struct t5t_tag *tag, uint8_t magic, uint8_t access, uint8_t mlen,
		 uint8_t features);

/**
 * @brief Set an 8-byte CC. T5T Table 4.
 *
 * Bytes: magic, @p access, 00h, @p features, 00h, 00h (RFU), MLEN most
 * significant byte first (T5T Req 11.16).
 */
void t5t_tag_cc8(struct t5t_tag *tag, uint8_t magic, uint8_t access, uint8_t features,
		 uint16_t mlen);

/**
 * @brief Carry out a WRITE of block @p block without an exchange.
 *
 * The same rules as a WRITE by exchange with the Option flag set (locked
 * blocks, blocks past the end); nothing is logged or counted.
 *
 * @retval 0  Written.
 * @retval >0 The error code the tag would answer with.
 */
int t5t_tag_apply_write(struct t5t_tag *tag, uint32_t block, const uint8_t *data);

/**
 * @brief The exchange; has the type nfcs_exchange_fn.
 *
 * @param ctx  A struct t5t_tag.
 * @param xfer The exchange.
 *
 * @retval 0          An answer is in rx: data, a WRITE's 00h, or an error answer.
 * @retval -EINVAL    @p ctx or @p xfer is NULL, or tx is NULL or empty.
 * @retval -ETIMEDOUT No answer (assumptions 1 to 3).
 * @retval -EMSGSIZE  The answer does not fit rx_cap (assumption 8).
 * @retval <0         A fault's code.
 */
int t5t_tag_exchange(void *ctx, struct nfcs_xfer *xfer);

/** Empty a TLV sequence. */
void t5t_tlvs_reset(struct t5t_tlvs *s);

/** Append one byte. */
void t5t_tlvs_byte(struct t5t_tlvs *s, uint8_t b);

/** Append raw bytes. */
void t5t_tlvs_raw(struct t5t_tlvs *s, const uint8_t *b, size_t n);

/**
 * @brief Append a TLV with an L field: T, L, V.
 *
 * @param s     The sequence.
 * @param type  Its T byte.
 * @param len   The length its L field codes.
 * @param lf    1: L is one byte (the low byte of @p len); 3: FFh and @p len
 *              most significant byte first (T5T section 4.4.1, Figure 2).
 * @param value The V bytes; NULL for none (the L field only).
 * @param vlen  Number of V bytes to append from @p value.
 */
void t5t_tlvs_tlv(struct t5t_tlvs *s, uint8_t type, uint16_t len, uint8_t lf, const uint8_t *value,
		  size_t vlen);

/** True when a logged entry is a READ the model carried out or refused by its content. */
static inline bool t5t_log_is_read(const struct t5t_log_entry *e)
{
	return e->kind == T5T_LOG_READ;
}

/** True when a logged entry is a WRITE the model carried out or refused by its content. */
static inline bool t5t_log_is_write(const struct t5t_log_entry *e)
{
	return e->kind == T5T_LOG_WRITE;
}

#ifdef __cplusplus
}
#endif

#endif /* NFC_STACK_TESTS_SUPPORT_T5T_TAG_H_ */

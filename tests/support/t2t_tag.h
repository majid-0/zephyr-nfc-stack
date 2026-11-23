/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Type 2 Tag Operation 1.1 (T2TOP, 2011-05-31) sections 2, 5.1 to 5.3, 6.1
 *          and Appendices B and D, Tables 3 to 5; NFC Forum Digital Protocol 1.0 (2010-11-17)
 *          section 9 (Tables 53 and 55, Reqs 9.6.2.2, 9.7.2.2, 9.8.3.3: ACK, NACK, passive ACK);
 *          NFC Forum Digital Protocol 2.3 (2021-08-03) Req 12.6.1.2 and its NOTE
 */

/**
 * @file
 * @brief A model of a Type 2 tag's memory behind an nfcs_exchange_fn, for tests.
 *
 * Written from the tag's side of the documents: the block memory of T2TOP
 * section 2 in sectors of 256 blocks, READ, WRITE and SECTOR SELECT as T2TOP
 * sections 5.1 to 5.3 give them, the SECTOR_SELECT sub-state of T2TOP
 * Appendix D (Requirements 1 to 3), with the ACK, NACK and passive ACK of
 * Digital Protocol 1.0 section 9 (later versions of Digital Protocol moved
 * the Type 2 Tag platform to the Type 2 Tag specification, whose version
 * after 1.1 is not on hand), and the write rules of T2TOP section 6.1 (the
 * CC is OR-ed) and sections 2.1.2 and 2.2.2 (a lock bit never returns to 0b).
 *
 * An exchange is presented the way subsys/nfc_stack/tag/t2t.h says the
 * stack presents one: a READ answer is 16 whole bytes; an ACK is rx_len 1
 * with rx_last_bits 4 and the value Ah; a NACK is the exchange returning
 * -EPROTO; the passive ACK of SECTOR SELECT packet 2 (no answer, T2TOP
 * RQ_T2T_CSE_017) is the exchange returning -ETIMEDOUT.
 *
 * Two levels. By default the model stands for a tag seen through the
 * digital backend (exchange level): what the backend's recovery does after
 * a Protocol or Timeout Error (Digital 2.3 Req 12.6.1.2,
 * subsys/nfc_stack/backend/digital/digital_backend.h, exchange()) is folded
 * into the model, so the next exchange finds the tag answering again. Under
 * a card model (@c air, set by t2t_card_attach()) none of that is folded in:
 * the card falls back and is activated on air, and tells the model with
 * t2t_tag_fall_back() and t2t_tag_power_up().
 *
 * Assumptions: behaviour the model picks where the documents are silent.
 * Each one is either a switch below or stated here.
 * 1. READ of a window that passes the last block of the memory: what the
 *    blocks past the end hold is the switch @ref t2t_past_end (roll-over to
 *    block 0, a fill byte, or NACK of the whole READ). T2TOP section 5.1
 *    only defines the 16 bytes from BNo.
 * 2. READ with BNo past the last block follows the same switch for all
 *    four blocks (roll-over counts modulo the number of blocks).
 * 3. WRITE to a block past the last block is answered with NACK and changes
 *    nothing. T2TOP section 5.2 says only "in case of error".
 * 4. Which blocks refuse a WRITE is a switch (t2t_tag_refuse()); a refused
 *    WRITE is answered with NACK and changes nothing. Single lock bits
 *    never make the model refuse: T2TOP gives no mapping from a static lock
 *    bit to the blocks it locks (section 2.1.2), nor from a dynamic lock
 *    bit to its bytes (section 2.2.2).
 *    By default the model accepts WRITEs to blocks 3 to 15 even with every
 *    static lock bit set (Lock0 = Lock1 = FFh), whereas T2TOP section 2.1.2
 *    says that then the CC and the data area can only be read. The switch
 *    @c static_lock_enforced makes it follow section 2.1.2 for that one
 *    case: with Lock0 = Lock1 = FFh, a WRITE to blocks 3 to 15 is answered
 *    with NACK and changes nothing.
 * 5. Bytes written by OR (new = old | data): the CC (block 3, T2TOP section
 *    6.1), the static lock bytes (block 2 bytes 2 and 3, sections 2.1.2) and
 *    the bytes marked with t2t_tag_mark_or() (dynamic lock bytes, section
 *    2.2.2). T2TOP states OR for the CC only; for lock bytes it says only
 *    that a 1b never returns to 0b, and OR is the simplest rule that keeps
 *    it. Every other byte, internal bytes included, is replaced.
 * 6. A READ right after a WRITE returns the bytes written.
 * 7. A command that is neither READ (2 bytes, 30h), WRITE (6 bytes, A2h),
 *    SECTOR SELECT packet 1 (2 bytes, C2h FFh) nor, right after an ACK to
 *    packet 1, packet 2 (4 bytes) gets no answer (T2TOP Appendix D, Table 8:
 *    "OTHER" gets no response), which the exchange reports as -ETIMEDOUT.
 *    It is counted in @c bad_cmds. After it, the model keeps answering
 *    later commands, whereas T2TOP Appendix D (Requirements 2) has an
 *    emulated tag in CARD_EMULATION_2 return to IDLE (or SLEEP_A) on OTHER
 *    and answer no READ or WRITE until it is activated again. A layer that
 *    sends such a command would therefore lose a real tag; the tests check
 *    that none is sent (@c bad_cmds stays 0) instead of modelling the loss.
 * 8. An answer that does not fit rx_cap is -EMSGSIZE (include/nfc_stack/
 *    xfer.h) and the command is not carried out.
 * 9. The internal bytes and the data bytes of a fresh image hold a pattern
 *    chosen by the tests (t2t_pattern()), not values of a tag product.
 * 10. The memory holds up to four sectors, T2T_TAG_BLOCKS_MAX blocks
 *    (T2TOP section 2: 256 blocks of 4 bytes per sector), enough for every
 *    data byte t2t.h places (below ByteAddr 3080). READ and WRITE act in the
 *    selected sector (T2TOP RQ_T2T_CSE_002, RQ_T2T_CSE_008); the sector is 0
 *    after t2t_tag_init() and t2t_tag_power_up() (RQ_T2T_CSE_017).
 * 11. SECTOR SELECT packet 1 on a memory of exactly 1024 bytes: NACK, or ACK
 *    with the switch @c ack_at_1k (RQ_T2T_CSE_015 gives NACK below 1 KB and
 *    ACK above it, and nothing for exactly 1 KB). Packet 2 for SecNo FFh
 *    (RFU, RQ_T2T_CSE_018) is answered with NACK, as one for a sector
 *    beyond the memory (RQ_T2T_CSE_017); for FFh this is INFERRED. Also
 *    INFERRED: a packet 2 whose three RFU bytes are not all 00h
 *    (RQ_T2T_CSE_017 has the sender set them to 00h, and says nothing of a
 *    tag that gets other values) is no Valid packet 2 and so OTHER to the tag in SECTOR_SELECT
 *    (Appendix D, Requirements 3): no answer (-ETIMEDOUT, which a poller
 *    would take for the passive ACK), counted in @c bad_cmds, the sector
 *    unchanged by it, and the fall back of assumption 13.
 * 12. A READ whose four blocks pass the end of the selected sector, inside
 *    the memory: the switch @ref t2t_sector_end. T2TOP section 5.1 does not
 *    say.
 * 13. Where the tag is after a refusal or another error of a SECTOR SELECT
 *    packet is the switch @c after (enum t2t_after; the two documents
 *    disagree, t2t.h "Selecting sector s"): it falls back, and after the
 *    activation that follows is in sector 0; or it stays in its sector,
 *    through a fall to IDLE too. At exchange level the activation is the
 *    backend's recovery: the model applies it after every -EPROTO and
 *    -ETIMEDOUT of a SECTOR SELECT packet but a passive ACK, and after a
 *    command that came while packet 2 was due.
 * 14. At exchange level a READ or WRITE that fails (a fault) leaves the
 *    sector as it was: the backend has selected it again before its resend
 *    (digital_backend.h, exchange()) or resent nothing.
 *
 * Not thread-safe; one caller at a time.
 */

#ifndef NFC_STACK_TESTS_SUPPORT_T2T_TAG_H_
#define NFC_STACK_TESTS_SUPPORT_T2T_TAG_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/kernel.h>

#include <nfc_stack/xfer.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Bytes per block. T2TOP section 2. */
#define T2T_TAG_BLOCK 4U

/** Blocks per sector, BNo 00h to FFh. T2TOP section 2, Table 3. */
#define T2T_TAG_SECTOR_BLOCKS 256U

/** Bytes per sector: 1 KB. T2TOP section 2, section 5.3. */
#define T2T_TAG_SECTOR_BYTES (T2T_TAG_SECTOR_BLOCKS * T2T_TAG_BLOCK)

/** Sectors the model holds at most (assumption 10). */
#define T2T_TAG_SECTORS_MAX 4U

/** Blocks the model holds at most. */
#define T2T_TAG_BLOCKS_MAX (T2T_TAG_SECTORS_MAX * T2T_TAG_SECTOR_BLOCKS)

/** Bytes the model holds at most. */
#define T2T_TAG_MEM_MAX (T2T_TAG_BLOCKS_MAX * T2T_TAG_BLOCK)

/** READ command code, and its length with BNo. T2TOP Table 3. */
#define T2T_TAG_CMD_READ     0x30U
#define T2T_TAG_CMD_READ_LEN 2U

/** READ answer: 16 bytes, blocks BNo to BNo + 3. T2TOP section 5.1, Table 3. */
#define T2T_TAG_READ_ANSWER 16U

/** WRITE command code, and its length with BNo and 4 data bytes. T2TOP Table 4. */
#define T2T_TAG_CMD_WRITE     0xA2U
#define T2T_TAG_CMD_WRITE_LEN 6U

/** SECTOR SELECT packet 1: C2h FFh, 2 bytes. T2TOP Table 5, RQ_T2T_CSE_015. */
#define T2T_TAG_CMD_SS      0xC2U
#define T2T_TAG_CMD_SS_2    0xFFU
#define T2T_TAG_CMD_SS1_LEN 2U

/** SECTOR SELECT packet 2: SecNo and 3 RFU bytes 00h. T2TOP Table 5, RQ_T2T_CSE_017. */
#define T2T_TAG_CMD_SS2_LEN 4U
#define T2T_TAG_SS2_RFU     0x00U

/** SecNo FFh is RFU. T2TOP Table 5, RQ_T2T_CSE_018. */
#define T2T_TAG_SECNO_RFU 0xFFU

/** ACK: Ah (Digital 1.0 Table 55, file comment), 4 bits (Digital 2.3 Reqs 12.3.1.1, 12.4.1.1). */
#define T2T_TAG_ACK      0x0AU
#define T2T_TAG_ACK_BITS 4U

/** ByteAddr of data index 0, byte 0 of block 4. T2TOP RQ_T2T_MEM_003, RQ_T2T_MEM_012. */
#define T2T_TAG_DATA_START 16U

/** Exchanges the log holds; more are counted but not logged. */
#define T2T_TAG_LOG_MAX 1200U

/** Areas a layout holds at most. */
#define T2T_TAG_AREAS_MAX 8U

/** What a READ returns for blocks past the last block (assumption 1). */
enum t2t_past_end {
	/** Block k + 1 is block 0 again. */
	T2T_PAST_ROLL,
	/** Every byte past the end is @c fill. */
	T2T_PAST_FILL,
	/** The whole READ is answered with NACK. */
	T2T_PAST_NACK,
};

/** What a READ returns for blocks past the end of the selected sector (assumption 12). */
enum t2t_sector_end {
	/** The blocks of the next sector, as one memory. */
	T2T_SECEND_NEXT,
	/** Block 0 of the same sector again. */
	T2T_SECEND_WRAP,
	/** Every byte past the sector end is @c fill. */
	T2T_SECEND_FILL,
	/** The whole READ is answered with NACK. */
	T2T_SECEND_NACK,
};

/** Where the tag is after an error of a SECTOR SELECT packet (assumption 13). */
enum t2t_after {
	/**
	 * Digital 2.3, NOTE under Req 12.6.1.2: it falls back to IDLE or
	 * SLEEP_A, and is in sector 0 after the activation that follows.
	 */
	T2T_AFTER_FALLS_BACK,
	/**
	 * T2TOP Appendix D, Requirements 1 to 3: a tag that answers a valid
	 * packet (a NACK included) stays active in its sector; only OTHER drops
	 * it to IDLE, and a fall to IDLE, SLP_REQ and a new activation keep the
	 * sector.
	 */
	T2T_AFTER_STAYS,
};

/** Which exchanges a fault counts. */
enum t2t_fault_on {
	T2T_ON_ANY,
	T2T_ON_READ,
	T2T_ON_WRITE,
	/** SECTOR SELECT packet 1. */
	T2T_ON_SEL1,
	/** SECTOR SELECT packet 2 (a 4-byte command right after an ACK to packet 1). */
	T2T_ON_SEL2,
};

/** What a faulty exchange gives back. */
enum t2t_fault_kind {
	T2T_FAULT_NONE,
	/** The exchange returns @c ret (-EPROTO is a NACK). */
	T2T_FAULT_ERRNO,
	/** Returns 0 with one whole byte 0Ah (rx_last_bits 0). */
	T2T_FAULT_FULL_BYTE,
	/** READ: returns 0 with 15 bytes. Any other command: returns 0 with rx_len 0. */
	T2T_FAULT_SHORT,
	/** READ: 16 bytes with rx_last_bits 4. Any other command: 4 bits of value 1h. */
	T2T_FAULT_PARTIAL,
	/** 4 bits whose low nibble is Ah and high nibble Fh (an ACK). */
	T2T_FAULT_ACK_HIGH,
	/** READ: returns 0 with a 4-bit answer (rx_len 1, rx_last_bits 4). */
	T2T_FAULT_FOUR_BITS,
	/** Returns 0 with @c rx_len, @c rx_last_bits and rx[0] = @c rx0 of the fault. */
	T2T_FAULT_ANSWER,
	/**
	 * READ only: returns 0 with the 16 bytes, those from offset @c rx_len on
	 * set to @c rx0 instead of what the memory holds. An answer whose last
	 * blocks a later READ returns otherwise: a probe of the rule that a
	 * layer uses only the blocks of an answer it knows to be data.
	 */
	T2T_FAULT_TAIL,
};

/** One fault, played on @c count consecutive matching exchanges (1 when 0). */
struct t2t_fault {
	/** 1-based number of the first exchange it hits, counted over @c on; 0 for none. */
	unsigned int at;
	enum t2t_fault_on on;
	enum t2t_fault_kind kind;
	/** The code for T2T_FAULT_ERRNO. */
	int ret;
	/**
	 * True: the tag carries the command out before the fault. WRITE: the
	 * block is written (a lost ACK). Packet 1, with T2T_FAULT_ERRNO: the tag
	 * sent its ACK and waits for packet 2. Packet 2: the tag selected the
	 * sector it named, if that one exists.
	 */
	bool performed;
	/** For T2T_FAULT_ANSWER: the answer returned with 0. */
	size_t rx_len;
	uint8_t rx_last_bits;
	uint8_t rx0;
	/** Matching exchanges hit from @c at on; 0 or 1 for one. */
	unsigned int count;
};

/** How the model took a logged exchange. */
enum t2t_log_kind {
	T2T_LOG_READ,
	T2T_LOG_WRITE,
	T2T_LOG_SEL1,
	T2T_LOG_SEL2,
	/** Anything else: OTHER (assumption 7), or a command while packet 2 was due. */
	T2T_LOG_OTHER,
};

/** One logged exchange, as it arrived and as it was answered. */
struct t2t_log_entry {
	uint8_t tx[8];
	size_t tx_len;
	uint32_t flags;
	k_timeout_t timeout;
	size_t rx_cap;
	bool rx_null;
	int ret;
	enum t2t_log_kind kind;
	/** The sector selected when the command arrived: where a READ or WRITE ran. */
	uint8_t sector;
	/** Packet 2 was due when it arrived (an ACK to packet 1 just before). */
	bool pending;
	/** What came back with @c ret 0. */
	size_t rx_len;
	uint8_t rx_last_bits;
	uint8_t rx0;
};

/** The model. */
struct t2t_tag {
	/** The memory, byte 0 of block 0 of sector 0 first. */
	uint8_t mem[T2T_TAG_MEM_MAX];
	/** Number of blocks of all sectors, k + 1, 1 to T2T_TAG_BLOCKS_MAX. */
	size_t blocks;
	/** Bytes written by OR, one bit per ByteAddr (assumption 5). */
	uint8_t or_map[T2T_TAG_MEM_MAX / 8U];
	/** Blocks that refuse a WRITE, one bit per block (assumption 4). */
	uint8_t refuse_map[T2T_TAG_BLOCKS_MAX / 8U];
	/** READ past the last block (assumption 1). */
	enum t2t_past_end past_end;
	/** READ past the end of the selected sector (assumption 12). */
	enum t2t_sector_end sector_end;
	/** Fill byte for T2T_PAST_FILL and T2T_SECEND_FILL. */
	uint8_t fill;
	/** Assumption 4: with Lock0 = Lock1 = FFh, refuse WRITEs to blocks 3 to 15. */
	bool static_lock_enforced;
	/** Assumption 11: ACK packet 1 on a memory of exactly 1024 bytes. */
	bool ack_at_1k;
	/** Assumption 13. */
	enum t2t_after after;
	/** Under a card model: no recovery folded in (file comment). */
	bool air;
	/** The fault to play. */
	struct t2t_fault fault;

	/* State. */
	/** The selected sector. */
	uint8_t sector;
	/** Packet 1 was answered with ACK by the last exchange: packet 2 is due. */
	bool pending;

	/* What happened. */
	unsigned int exchanges;
	unsigned int reads;
	unsigned int writes;
	unsigned int sel1s;
	unsigned int sel2s;
	unsigned int bad_cmds;
	/** WRITEs that changed the memory. */
	unsigned int writes_done;
	struct t2t_log_entry log[T2T_TAG_LOG_MAX];
};

/** One area of a layout: the bytes [start, start + len). */
struct t2t_area {
	uint32_t start;
	uint16_t len;
};

/** The areas of an image, for placing data bytes by data index. */
struct t2t_layout {
	struct t2t_area area[T2T_TAG_AREAS_MAX];
	size_t count;
};

/** A TLV sequence under construction. */
struct t2t_tlvs {
	uint8_t b[2048];
	size_t len;
};

/**
 * @brief The test pattern for byte @p addr of a fresh image (assumption 9).
 *
 * @param addr A ByteAddr.
 * @return A byte that changes from one address to the next.
 */
uint8_t t2t_pattern(uint32_t addr);

/**
 * @brief Start a model of @p blocks blocks.
 *
 * Every byte holds t2t_pattern(addr), except the static lock bytes (00h,
 * T2TOP Appendix B.1 "all lock bits are set to 0b") and the CC (00h). No
 * fault, no refused block, past-end mode T2T_PAST_FILL with fill 00h,
 * sector-end mode T2T_SECEND_NEXT, T2T_AFTER_FALLS_BACK, exchange level,
 * sector 0, an empty log.
 *
 * @param tag    The model.
 * @param blocks Its number of blocks, 1 to T2T_TAG_BLOCKS_MAX.
 */
void t2t_tag_init(struct t2t_tag *tag, size_t blocks);

/** Clear the counters, the log and the fault; keep the memory, the state and the switches. */
void t2t_tag_clear_log(struct t2t_tag *tag);

/** Set the four CC bytes directly (not by WRITE). */
void t2t_tag_set_cc(struct t2t_tag *tag, uint8_t cc0, uint8_t cc1, uint8_t cc2, uint8_t cc3);

/** Mark @p len bytes from ByteAddr @p start as written by OR (assumption 5). */
void t2t_tag_mark_or(struct t2t_tag *tag, uint32_t start, uint32_t len);

/** Make block @p block (counted from block 0 of sector 0) refuse every WRITE (assumption 4). */
void t2t_tag_refuse(struct t2t_tag *tag, uint32_t block);

/**
 * @brief The exchange; has the type nfcs_exchange_fn.
 *
 * @param ctx  A struct t2t_tag.
 * @param xfer The exchange.
 *
 * @retval 0          READ: 16 bytes in rx. WRITE, packet 1: ACK.
 * @retval -EINVAL    @p ctx or @p xfer is NULL.
 * @retval -EPROTO    NACK.
 * @retval -ETIMEDOUT No answer: packet 2's passive ACK, OTHER (assumption 7)
 *                    or a command while packet 2 was due (T2TOP Appendix D,
 *                    Requirements 3).
 * @retval -EMSGSIZE  The answer does not fit rx_cap (assumption 8).
 * @retval <0         A fault's code.
 */
int t2t_tag_exchange(void *ctx, struct nfcs_xfer *xfer);

/**
 * @brief The tag fell back from ACTIVE_A (or a sub-state of it) to IDLE or
 *        SLEEP_A, as its card model saw it.
 *
 * Packet 2 is no longer due; the sector is 0 with T2T_AFTER_FALLS_BACK and
 * kept with T2T_AFTER_STAYS (assumption 13).
 */
void t2t_tag_fall_back(struct t2t_tag *tag);

/** The field went off or on: sector 0, nothing due (T2TOP RQ_T2T_CSE_017, power-up). */
void t2t_tag_power_up(struct t2t_tag *tag);

/**
 * @brief Carry out a WRITE on the memory without an exchange.
 *
 * The same rules as a WRITE by exchange (OR bytes, refused blocks, blocks
 * past the end); nothing is logged or counted, the selected sector is not
 * used.
 *
 * @param tag   The model.
 * @param block The block, counted from block 0 of sector 0.
 * @param data  Its 4 bytes.
 *
 * @retval 0       Written.
 * @retval -EPROTO The tag would answer NACK.
 */
int t2t_tag_apply_write(struct t2t_tag *tag, uint32_t block, const uint8_t data[4]);

/** A logged READ's or WRITE's BNo', as sent. */
static inline uint8_t t2t_log_bno(const struct t2t_log_entry *e)
{
	return e->tx[1];
}

/** A logged READ's or WRITE's block, counted from block 0 of sector 0: where it ran. */
static inline uint32_t t2t_log_block(const struct t2t_log_entry *e)
{
	return (uint32_t)e->sector * T2T_TAG_SECTOR_BLOCKS + e->tx[1];
}

/** True when a logged entry is a READ (2 bytes, 30h). */
static inline bool t2t_log_is_read(const struct t2t_log_entry *e)
{
	return (e->tx_len == T2T_TAG_CMD_READ_LEN) && (e->tx[0] == T2T_TAG_CMD_READ);
}

/** True when a logged entry is a WRITE (6 bytes, A2h). */
static inline bool t2t_log_is_write(const struct t2t_log_entry *e)
{
	return (e->tx_len == T2T_TAG_CMD_WRITE_LEN) && (e->tx[0] == T2T_TAG_CMD_WRITE);
}

/** True when a logged entry is SECTOR SELECT packet 1 (2 bytes, C2h FFh). */
static inline bool t2t_log_is_sel1(const struct t2t_log_entry *e)
{
	return (e->tx_len == T2T_TAG_CMD_SS1_LEN) && (e->tx[0] == T2T_TAG_CMD_SS) &&
	       (e->tx[1] == T2T_TAG_CMD_SS_2);
}

/** True when a logged packet 1 was answered with an ACK as t2t.h accepts one (rx[0] & 0Fh). */
static inline bool t2t_log_acked(const struct t2t_log_entry *e)
{
	return (e->ret == 0) && (e->rx_len == 1U) && (e->rx_last_bits == T2T_TAG_ACK_BITS) &&
	       ((e->rx0 & 0x0FU) == T2T_TAG_ACK);
}

/**
 * @brief ByteAddr of data index @p index under @p layout.
 *
 * The index-th ByteAddr at or above T2T_TAG_DATA_START that lies in no area
 * of the layout (T2TOP RQ_T2T_MEM_012, RQ_T2T_MEM_004). Written for the model,
 * by counting address after address.
 *
 * @param layout The areas; NULL for none.
 * @param index  The data index.
 */
uint32_t t2t_layout_phys(const struct t2t_layout *layout, uint32_t index);

/** Add the area [start, start + len) to a layout. */
void t2t_layout_add(struct t2t_layout *layout, uint32_t start, uint16_t len);

/** Store @p n bytes at data indexes @p index on, directly (not by WRITE). */
void t2t_tag_put(struct t2t_tag *tag, const struct t2t_layout *layout, uint32_t index,
		 const uint8_t *data, size_t n);

/** Fetch @p n bytes from data indexes @p index on. */
void t2t_tag_get(const struct t2t_tag *tag, const struct t2t_layout *layout, uint32_t index,
		 uint8_t *out, size_t n);

/** Store a TLV sequence from data index @p index on. */
void t2t_tag_put_tlvs(struct t2t_tag *tag, const struct t2t_layout *layout, uint32_t index,
		      const struct t2t_tlvs *tlvs);

/**
 * @brief Load T2TOP Appendix B.1, Figure 5: 16 blocks, INITIALIZED.
 *
 * Lock0 = Lock1 = 00h, CC E1h 10h 06h 00h, block 4 bytes 0 to 2 = 03h 00h
 * FEh. Internal bytes and the data bytes the figure leaves open hold the
 * pattern.
 */
void t2t_tag_load_b1(struct t2t_tag *tag);

/**
 * @brief Load T2TOP Appendix B.2, Figure 6: 32 blocks, INITIALIZED.
 *
 * CC E1h 10h 0Ch 00h; data index 0 on: Lock Control TLV 01h 03h E0h 06h 33h,
 * Memory Control TLV 02h 03h E1h 0Fh 03h, NDEF Message TLV 03h 00h,
 * Terminator FEh; Lock2 (ByteAddr 112) = 00h and marked as OR; Reserved0 to
 * Reserved14 (ByteAddr 113 to 127) hold the pattern.
 *
 * @param tag    The model.
 * @param layout If not NULL, set to the image's two areas.
 */
void t2t_tag_load_b2(struct t2t_tag *tag, struct t2t_layout *layout);

/** Empty a TLV sequence. */
void t2t_tlvs_reset(struct t2t_tlvs *s);

/** Append raw bytes. */
void t2t_tlvs_raw(struct t2t_tlvs *s, const uint8_t *b, size_t n);

/** Append one byte. */
void t2t_tlvs_byte(struct t2t_tlvs *s, uint8_t b);

/** Append a Lock Control (01h) or Memory Control (02h) TLV: T, 03h, V. T2TOP s2.3.2, s2.3.3. */
void t2t_tlvs_ctrl(struct t2t_tlvs *s, uint8_t type, uint8_t v0, uint8_t v1, uint8_t v2);

/**
 * @brief Append a TLV with an L field: T, L, V.
 *
 * @param s     The sequence.
 * @param type  Its T byte.
 * @param len   The length its L field codes.
 * @param lf    1: L is one byte (len up to 254, or FFh itself if the caller
 *              wants a broken TLV); 3: FFh and len most significant byte
 *              first (T2TOP section 2.3, Figure 3; byte order section 2).
 * @param value The V bytes; NULL for none (the L field only).
 * @param vlen  Number of V bytes to append from @p value.
 */
void t2t_tlvs_tlv(struct t2t_tlvs *s, uint8_t type, uint16_t len, uint8_t lf, const uint8_t *value,
		  size_t vlen);

#ifdef __cplusplus
}
#endif

#endif /* NFC_STACK_TESTS_SUPPORT_T2T_TAG_H_ */

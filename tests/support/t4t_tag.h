/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Type 4 Tag Operation 3.0 (T4TOP, 2014-01-23) sections 2, 4.2, 4.2.1,
 *          4.2.2, 5.1, 5.1.2.1, 5.2, 5.5.2 to 5.5.7, Tables 2 to 4, 8, 10 to 17, 20 to 25, 28 to
 *          30 and Appendices C, E and F
 */

/**
 * @file
 * @brief A model of a Type 4 tag at command level behind an nfcs_exchange_fn, for tests.
 *
 * Written from the tag's side of T4TOP: an NDEF Tag Application holding a
 * Capability Container (CC) file and an NDEF file (section 2), the Select,
 * ReadBinary and UpdateBinary commands of Tables 10 to 17, 20 to 25 and 28,
 * and the status
 * words those tables name: 9000h for "command completed" and 6A82h for an
 * application or file that is not found (Tables 12, 15, 23).
 *
 * An exchange carries one whole command APDU in tx and returns one whole
 * response APDU in rx, the status word (SW1, SW2) last (T4TOP Table 3,
 * section 4.2.2), as include/nfc_stack/xfer.h says a transport protocol
 * presents one.
 *
 * Assumptions: behaviour the model picks where T4TOP is silent. Each one is a
 * switch below or is stated here.
 * 1. Status words other than 9000h and 6A82h are not given by T4TOP (it
 *    refers to ISO/IEC 7816-4, which these tests do not use). Every refusal
 *    the document does not name carries a status chosen by the tests
 *    (T4T_TAG_SW_* below, all of the form 6Fxxh); each is a field of
 *    struct t4t_tag and can be set to any value. INFERRED, not stated by
 *    T4TOP: a reader treats every value but 9000h as a failure. T4TOP
 *    Tables 12, 15, 20, 23, 28 name 9000h for "command completed" and
 *    Tables 12, 15, 23 name 6A82h for "not found"; every other value is
 *    left to ISO/IEC 7816-4.
 * 2. Selection state. After a successful application select, the file
 *    selection is cleared (default) or kept (@c app_select_keeps_file). After
 *    a failed select of any kind, the earlier selection is kept (default) or
 *    cleared (@c failed_select_clears). A file select while no application
 *    is selected is refused with 6A82h (default) or served
 *    (@c file_select_without_app); Tables 15 and 23 give 6A82h only for a
 *    file that is not found, so the 6A82h for "no application selected" is
 *    the model's choice. ReadBinary and UpdateBinary with no file selected
 *    are refused with @c sw_no_file. A select of an application the model
 *    does not hold (any name but D2760000850101h, and the 1.0 name
 *    D2760000850100h of Appendix F when @c app_v1 is false) is answered
 *    6A82h. A select of the 1.0 name when @c app_v1 is true is answered
 *    9000h with no data and clears all selection: the 2.0 application is
 *    no longer selected and neither is a file (the 1.0 application is not
 *    modelled beyond its select). A select by name (P1 04h, P2 00h, Table
 *    10) is taken with or without the Le byte, and with any value of Le;
 *    Table 10 prints Le 00h.
 * 3. P2 of a file select: 0Ch, 00h, or either is accepted, for the CC file
 *    and for the NDEF file separately (@c p2_cc, @c p2_ndef); a refused P2
 *    is answered @c sw_p2 and is a failed select. T4TOP prints 0Ch in Tables
 *    13, 14, 21 and Appendix E.1 and 00h in Table 22. The default accepts
 *    both.
 * 4. The application select may return file control information
 *    (Table 12, RQ_T4T_NDA_017): @c fci_len bytes of t4t_pattern() before
 *    the SW. File selects return @c file_fci_len such bytes (Tables 15 and
 *    23 say no data is returned; RQ_T4T_NDA_037 and section 5.5.5 let a
 *    reader ignore any that are). Neither T4TOP nor the model gives them a
 *    format.
 * 5. ReadBinary of bytes past the end of the selected file, past MLe, and
 *    with a short Le of 00h follows the switches @c read_past_end,
 *    @c read_over_mle and @c read_le0. T4TOP section 4.2.1 has a short Le
 *    of 00h ask for 256 bytes; the layer under test never sends it (t4t.h:
 *    Le 01h to FFh). CHOSEN by the model: by default such a ReadBinary is
 *    refused and counted, so that a reader that sends one is seen;
 *    T4T_READ_LE0_256 serves it as section 4.2.1 reads it. MLe is the tag's
 *    own CC value (CC offset 0003h); it limits ReadBinary of either file.
 * 6. UpdateBinary past the end of the NDEF file, past MLc (CC offset 0005h),
 *    and when the NDEF file's write access byte (CC offset 000Eh) is not 00h
 *    follow @c write_past_end, @c write_over_mlc and
 *    @c write_access_enforced. ReadBinary of the NDEF file when its read
 *    access byte (CC offset 000Dh) is not 00h follows
 *    @c read_access_enforced. The model takes these limits from the bytes of
 *    its own CC file, whatever their values. UpdateBinary of the CC file is
 *    refused with @c sw_cc_write (it is a read-only file, RQ_T4T_NDA_001);
 *    ReadBinary of it with @c cc_readable false is refused with
 *    @c sw_cc_read (a failed CC read, section 5.5.4 item 3).
 * 7. A refused command changes nothing. UpdateBinary writes its bytes as
 *    given and answers 9000h; a ReadBinary right after it returns them.
 * 8. An answer longer than rx_cap gives -EMSGSIZE (xfer.h). The command has
 *    then been carried out: the tag cannot know the reader's buffer.
 * 9. A command the model cannot parse as Table 10, 13/21, 16 or 24 gives it
 *    (wrong CLA, unknown INS, a ReadBinary with Lc or data, an UpdateBinary
 *    with Lc 00h or whose length is not 5 + Lc, an offset with bit 15 set,
 *    which Tables 17 and 25 leave outside 0000h to 7FFFh, a select whose Lc
 *    does not match its data) is counted in @c bad_cmds and answered
 *    @c sw_bad_cmd, changing nothing. CHOSEN by the model: it parses short
 *    length fields only, the ones the layer under test sends. Under T4TOP
 *    section 4.2.1 an Lc byte of 00h begins a three-byte extended Lc, and a
 *    ReadBinary of more than 5 bytes may carry an extended Le; the model
 *    leaves both unparsed, which does not make them wrong.
 * 10. File contents not given by a test hold t4t_pattern(); the files are
 *    @c cc_size and @c ndef_size bytes long whatever the CC says, at most
 *    T4T_TAG_CC_MAX and T4T_TAG_FILE_MAX. The CC's maximum NDEF file size
 *    does not change @c ndef_size unless a helper sets both. A tag built to
 *    T4TOP has an NDEF file of exactly the maximum NDEF file size its CC
 *    states (section 5.1.2.1, up to FFFEh); the model's NDEF file is capped
 *    at T4T_TAG_FILE_MAX (8100h) bytes, so a CC that states more describes
 *    a file larger than the one the model serves.
 * 11. Faults (struct t4t_fault) replace the answer of the n-th exchange
 *    counted over a command kind; with @c performed true the command is
 *    carried out first (an answer lost after the work was done), otherwise
 *    not at all.
 * 12. Not a tag behaviour but a check on the reader: an exchange whose
 *    command bytes (tx, tx_len) share a byte with its answer buffer (rx,
 *    rx_cap) is counted in @c buf_overlaps and returns -EFAULT before
 *    anything else, logged with kind T4T_CMD_BAD, carrying nothing out and
 *    playing no fault. xfer.h has the caller lend both buffers for the
 *    call; t4t.h "Memory" puts every command and its answer in two
 *    different buffers, so an answer written over its command means the
 *    layer broke that promise. With the buffers apart the model writes
 *    only rx, so the command bytes stay as sent.
 *
 * Not thread-safe; one caller at a time.
 */

#ifndef NFC_STACK_TESTS_SUPPORT_T4T_TAG_H_
#define NFC_STACK_TESTS_SUPPORT_T4T_TAG_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/kernel.h>

#include <nfc_stack/xfer.h>

#ifdef __cplusplus
extern "C" {
#endif

/** CLA of every command. T4TOP RQ_T4T_CSE_004. */
#define T4T_TAG_CLA 0x00U

/** INS of Select, ReadBinary, UpdateBinary. T4TOP Tables 10, 13, 16, 21, 24. */
#define T4T_TAG_INS_SELECT 0xA4U
#define T4T_TAG_INS_READ   0xB0U
#define T4T_TAG_INS_UPDATE 0xD6U

/** P1 of a select by name and by file identifier. T4TOP Tables 11, 14, 22. */
#define T4T_TAG_P1_NAME 0x04U
#define T4T_TAG_P1_FID  0x00U

/** P2 of the application select; the two values printed for file selects. T4TOP Tables 11, 14, 22.
 */
#define T4T_TAG_P2_APP 0x00U
#define T4T_TAG_P2_0C  0x0CU
#define T4T_TAG_P2_00  0x00U

/** Status words the document names. T4TOP Tables 12, 15, 20, 23, 28. */
#define T4T_TAG_SW_OK        0x9000U
#define T4T_TAG_SW_NOT_FOUND 0x6A82U

/** Status words chosen by the tests for refusals T4TOP gives no status for (assumption 1). */
#define T4T_TAG_SW_NO_FILE      0x6F01U
#define T4T_TAG_SW_READ_PAST    0x6F02U
#define T4T_TAG_SW_READ_MLE     0x6F03U
#define T4T_TAG_SW_READ_LE0     0x6F04U
#define T4T_TAG_SW_WRITE_DENIED 0x6F05U
#define T4T_TAG_SW_WRITE_PAST   0x6F06U
#define T4T_TAG_SW_WRITE_MLC    0x6F07U
#define T4T_TAG_SW_P2           0x6F08U
#define T4T_TAG_SW_BAD_CMD      0x6F09U
#define T4T_TAG_SW_CC_WRITE     0x6F0AU
#define T4T_TAG_SW_CC_READ      0x6F0BU
#define T4T_TAG_SW_READ_DENIED  0x6F0CU

/** File identifier of the CC file. T4TOP RQ_T4T_NDA_001. */
#define T4T_TAG_CC_FID 0xE103U

/** NDEF Tag Application name of mapping 2.0 and of 1.0. T4TOP Table 10, Appendix F. */
#define T4T_TAG_NAME_LEN 7U
extern const uint8_t t4t_tag_name_v2[T4T_TAG_NAME_LEN];
extern const uint8_t t4t_tag_name_v1[T4T_TAG_NAME_LEN];

/** CC file bytes the model holds; the layer under test reads only the first 15. */
#define T4T_TAG_CC_MAX 64U

/**
 * NDEF file bytes the model holds: enough for the longest message a reader
 * can address with 255-byte pieces (32895 bytes, offset 2 to 32896) and a
 * few bytes more. The CC may claim up to FFFEh (section 5.1.2.1).
 */
#define T4T_TAG_FILE_MAX 0x8100U

/** Command bytes a log entry keeps: the longest UpdateBinary, 5 + 255 (Tables 24, 25), and one. */
#define T4T_TAG_TX_LOG 261U

/** Exchanges the log holds; more are counted but not logged. */
#define T4T_TAG_LOG_MAX 320U

/** Longest answer the model builds: 255 data bytes, one extra for a fault, the SW. */
#define T4T_TAG_RX_MAX 512U

/** Which P2 values a file select accepts (assumption 3). */
enum t4t_p2 {
	T4T_P2_BOTH,
	T4T_P2_ONLY_0C,
	T4T_P2_ONLY_00,
};

/** ReadBinary past the end of the file (assumption 5). */
enum t4t_read_past {
	/** The bytes up to the end, then 9000h (none at all from or past the end). */
	T4T_READ_PAST_SHORT,
	/** Refused with @c sw_read_past. */
	T4T_READ_PAST_REFUSE,
	/** Le bytes, those past the end being @c fill, then 9000h. */
	T4T_READ_PAST_FILL,
};

/** ReadBinary with Le above MLe (assumption 5). */
enum t4t_read_mle {
	/** Le bytes as asked for. */
	T4T_READ_MLE_SERVE,
	/** MLe bytes, then 9000h. */
	T4T_READ_MLE_CLIP,
	/** Refused with @c sw_read_mle. */
	T4T_READ_MLE_REFUSE,
};

/** ReadBinary with Le = 00h (assumption 5). */
enum t4t_read_le0 {
	/** Refused with @c sw_read_le0. */
	T4T_READ_LE0_REFUSE,
	/** Up to 256 bytes, as far as the file goes, then 9000h. */
	T4T_READ_LE0_256,
};

/** UpdateBinary past the end of the file (assumption 6). */
enum t4t_write_past {
	/** Refused with @c sw_write_past; nothing written. */
	T4T_WRITE_PAST_REFUSE,
	/** The bytes that fit are written, then 9000h. */
	T4T_WRITE_PAST_CLIP,
};

/** Which exchanges a fault counts. */
enum t4t_fault_on {
	T4T_ON_ANY,
	/** Selects of any kind. */
	T4T_ON_SELECT,
	T4T_ON_READ,
	T4T_ON_UPDATE,
};

/** What a faulty exchange gives back. */
enum t4t_fault_kind {
	T4T_FAULT_NONE,
	/** The exchange returns @c ret. */
	T4T_FAULT_ERRNO,
	/** Returns 0 with only the status word @c sw. */
	T4T_FAULT_SW,
	/** Returns 0 with rx_len 0: no status word. */
	T4T_FAULT_NO_SW,
	/** Returns 0 with the first byte of the answer only. */
	T4T_FAULT_ONE_BYTE,
	/** The whole answer with rx_last_bits = @c bits (1 to 7). */
	T4T_FAULT_PARTIAL,
	/** One data byte more than the answer has, before the SW; -EMSGSIZE if past rx_cap. */
	T4T_FAULT_TOO_LONG,
	/** One data byte less than the answer has (with none, just the SW's last byte). */
	T4T_FAULT_TOO_SHORT,
	/** Returns 0 with @c rx_len bytes of @c rx and rx_last_bits @c bits; -EMSGSIZE past rx_cap.
	 */
	T4T_FAULT_ANSWER,
};

/** One fault, played once. */
struct t4t_fault {
	/** 1-based number of the exchange it hits, counted over @c on; 0 for none. */
	unsigned int at;
	enum t4t_fault_on on;
	enum t4t_fault_kind kind;
	/** For T4T_FAULT_ERRNO. */
	int ret;
	/** For T4T_FAULT_SW. */
	uint16_t sw;
	/** True: the command is carried out before the fault (assumption 11). */
	bool performed;
	/** For T4T_FAULT_PARTIAL and T4T_FAULT_ANSWER. */
	uint8_t bits;
	/** For T4T_FAULT_ANSWER. */
	size_t rx_len;
	uint8_t rx[8];
};

/** The kind of a logged command, as the model parsed it. */
enum t4t_cmd_kind {
	T4T_CMD_SELECT_APP,
	T4T_CMD_SELECT_V1,
	T4T_CMD_SELECT_OTHER_NAME,
	T4T_CMD_SELECT_FILE,
	T4T_CMD_READ,
	T4T_CMD_UPDATE,
	T4T_CMD_BAD,
};

/** What is selected. */
enum t4t_sel {
	T4T_SEL_NONE,
	T4T_SEL_CC,
	T4T_SEL_NDEF,
};

/** One logged exchange, as it arrived and as it ended. */
struct t4t_log_entry {
	uint8_t tx[T4T_TAG_TX_LOG];
	size_t tx_len;
	uint32_t flags;
	k_timeout_t timeout;
	size_t rx_cap;
	bool rx_null;
	enum t4t_cmd_kind kind;
	/** What the exchange returned, and on 0 the answer's length and SW (0 without one). */
	int ret;
	size_t rx_len;
	uint16_t sw;
};

/** The model. */
struct t4t_tag {
	/* What the tag holds. */
	/** The NDEF Tag Application of mapping 2.0 is present. */
	bool app_present;
	/** The 1.0 application (Appendix F) is present. */
	bool app_v1;
	bool cc_present;
	bool ndef_present;
	/** CC file content and length. */
	uint8_t cc[T4T_TAG_CC_MAX];
	size_t cc_size;
	/** File identifier the NDEF file answers to. */
	uint16_t ndef_fid;
	/** NDEF file content and length. */
	uint8_t ndef[T4T_TAG_FILE_MAX];
	size_t ndef_size;

	/* Switches (assumptions 2 to 6). */
	bool app_select_keeps_file;
	bool failed_select_clears;
	bool file_select_without_app;
	enum t4t_p2 p2_cc;
	enum t4t_p2 p2_ndef;
	size_t fci_len;
	size_t file_fci_len;
	bool cc_readable;
	bool read_access_enforced;
	bool write_access_enforced;
	enum t4t_read_past read_past_end;
	uint8_t fill;
	enum t4t_read_mle read_over_mle;
	enum t4t_read_le0 read_le0;
	enum t4t_write_past write_past_end;
	/** True: UpdateBinary with Lc above MLc is refused with @c sw_write_mlc. */
	bool write_over_mlc_refused;

	/* Status words of the refusals (assumption 1). */
	uint16_t sw_not_found;
	uint16_t sw_no_file;
	uint16_t sw_read_past;
	uint16_t sw_read_mle;
	uint16_t sw_read_le0;
	uint16_t sw_write_denied;
	uint16_t sw_write_past;
	uint16_t sw_write_mlc;
	uint16_t sw_p2;
	uint16_t sw_bad_cmd;
	uint16_t sw_cc_write;
	uint16_t sw_cc_read;
	uint16_t sw_read_denied;

	/** The fault to play. */
	struct t4t_fault fault;

	/* State. */
	bool app_selected;
	enum t4t_sel sel;

	/* What happened. */
	unsigned int exchanges;
	unsigned int selects;
	unsigned int selects_v1;
	unsigned int reads;
	unsigned int updates;
	unsigned int bad_cmds;
	/** Exchanges whose command and answer buffer overlap (assumption 12). */
	unsigned int buf_overlaps;
	/** UpdateBinary commands that changed the file. */
	unsigned int updates_done;
	/**
	 * ReadBinary commands with Le 00h, with Le above MLe (of the NDEF file
	 * only: the CC read of 15 bytes comes before MLe is known, T4TOP Table 17
	 * NOTE, whatever MLe says), reaching past the end of the file.
	 */
	unsigned int reads_le0;
	unsigned int reads_over_mle;
	unsigned int reads_past_end;
	/** UpdateBinary commands with Lc above MLc, reaching past the end of the file. */
	unsigned int updates_over_mlc;
	unsigned int updates_past_end;
	/** Highest end offset (offset + Le) of a ReadBinary of the NDEF file. */
	uint32_t ndef_read_end;
	struct t4t_log_entry log[T4T_TAG_LOG_MAX];
};

/** The bytes of a CC file's first 15 bytes, field by field (T4TOP Table 4, section 5.1.2.1). */
struct t4t_cc_spec {
	uint16_t cclen;
	uint8_t version;
	uint16_t mle;
	uint16_t mlc;
	uint8_t t;
	uint8_t l;
	uint16_t fid;
	uint16_t max_size;
	uint8_t read_access;
	uint8_t write_access;
};

/**
 * The CC of T4TOP Appendix C, Table 29 (and Appendix E.1). The names ending
 * in _b keep the letter of Type 4 Tag Operation 2.0, whose Appendix B this was.
 */
extern const struct t4t_cc_spec t4t_spec_b;

/** A byte that changes from one index to the next (assumption 10). */
uint8_t t4t_pattern(uint32_t i);

/**
 * @brief Start a model: every switch at its default, no fault, an empty log.
 *
 * The application, the CC file (15 bytes of 00h) and an NDEF file of 0
 * bytes with identifier E104h are present; nothing is selected.
 */
void t4t_tag_init(struct t4t_tag *tag);

/** Clear the counters, the log, the fault and the selection; keep the files and the switches. */
void t4t_tag_clear_log(struct t4t_tag *tag);

/** Write the 15 CC bytes of @p spec at CC offset 0000h (T4TOP Table 4), most significant first. */
void t4t_cc_bytes(const struct t4t_cc_spec *spec, uint8_t out[15]);

/**
 * @brief Load a tag from a CC spec.
 *
 * t4t_tag_init(), then the CC file holds the 15 bytes of @p spec (cc_size
 * 15), the NDEF file answers to spec->fid and is @p file_size bytes long (0:
 * spec->max_size), at most T4T_TAG_FILE_MAX. The NDEF file holds NLEN 0000h
 * and t4t_pattern() after it.
 */
void t4t_tag_load(struct t4t_tag *tag, const struct t4t_cc_spec *spec, size_t file_size);

/** Load the tag of T4TOP Appendix C: CC of Table 29, NDEF file of Table 30 (NLEN 0003h, D0 00 00),
 * 50 bytes.
 */
void t4t_tag_load_b(struct t4t_tag *tag);

/** Append @p n bytes to the CC file from offset cc_size on (TLV blocks from 000Fh, Table 4). */
void t4t_tag_cc_append(struct t4t_tag *tag, const uint8_t *b, size_t n);

/** Set NLEN to @p n and the message to @p msg (NULL: byte i is t4t_pattern(1000 + i)). */
void t4t_tag_set_msg(struct t4t_tag *tag, const uint8_t *msg, size_t n);

/** Set NLEN alone. */
void t4t_tag_set_nlen(struct t4t_tag *tag, uint16_t nlen);

/** NLEN as the NDEF file holds it (T4TOP Table 8). */
uint16_t t4t_tag_nlen(const struct t4t_tag *tag);

/** MLe, MLc, maximum NDEF file size, read access, write access from the tag's CC bytes. */
uint16_t t4t_tag_mle(const struct t4t_tag *tag);
uint16_t t4t_tag_mlc(const struct t4t_tag *tag);
uint16_t t4t_tag_max_size(const struct t4t_tag *tag);

/**
 * @brief The exchange; has the type nfcs_exchange_fn.
 *
 * @param ctx  A struct t4t_tag.
 * @param xfer The exchange.
 *
 * @retval 0         An answer with its SW is in rx (or what a fault leaves).
 * @retval -EINVAL   @p ctx or @p xfer is NULL, tx is NULL or empty, rx is NULL or rx_cap 0.
 * @retval -EMSGSIZE The answer does not fit rx_cap (assumption 8).
 * @retval -EFAULT   The command bytes and the answer buffer overlap (assumption 12).
 * @retval <0        A fault's code.
 */
int t4t_tag_exchange(void *ctx, struct nfcs_xfer *xfer);

/**
 * @brief Carry out an UpdateBinary of the NDEF file without an exchange.
 *
 * The same rules as one by exchange with the NDEF file selected; nothing is
 * logged or counted.
 *
 * @return The SW the tag would answer.
 */
uint16_t t4t_tag_apply_update(struct t4t_tag *tag, uint16_t offset, const uint8_t *data, size_t n);

/** True when a logged entry is the select of the 2.0 application, exactly as Table 10. */
bool t4t_log_is_select_app(const struct t4t_log_entry *e);

/** True when a logged entry is a file select of @p fid with P1 00h, P2 0Ch, no Le (Tables 13, 21).
 */
bool t4t_log_is_select_file(const struct t4t_log_entry *e, uint16_t fid);

/** True when a logged entry is ReadBinary @p offset @p le, exactly as Table 16. */
bool t4t_log_is_read(const struct t4t_log_entry *e, uint16_t offset, uint8_t le);

/** True when a logged entry is UpdateBinary @p offset of @p data[@p n], exactly as Table 24. */
bool t4t_log_is_update(const struct t4t_log_entry *e, uint16_t offset, const uint8_t *data,
		       size_t n);

#ifdef __cplusplus
}
#endif

#endif /* NFC_STACK_TESTS_SUPPORT_T4T_TAG_H_ */

<!--
Copyright (c) 2026 zephyr-nfc-stack contributors
SPDX-License-Identifier: Apache-2.0
Sources: none
-->

# Reading and writing

The reader/writer API (`include/nfc_stack/rw.h`), the tag layers and the NDEF codec.

## The calls

All of them are pump-only and blocking. Each checks, in this order
(`subsys/nfc_stack/core/rw.c:32-57`): arguments (`-EINVAL`), context (`-EPERM`), not started
(`-EBUSY`), stopping (`-ECANCELED`), wrong state (`-EBUSY`), no active target (`-ENOTCONN`).

| Call | What it does |
|---|---|
| `nfcs_rw_exchange(stack, xfer)` | One command, one answer, as the target's protocol carries it. |
| `nfcs_rw_read_ndef` | Read the whole NDEF message. |
| `nfcs_rw_ndef_len` | The message length only (Type 2 and Type 4). |
| `nfcs_rw_read_ndef_range` | A part of the message (Type 2 and Type 4). |
| `nfcs_rw_write_ndef` | Replace the NDEF message. |
| `nfcs_rw_presence` | Is the target still there? `-EAGAIN` when the backend cannot tell. |
| `nfcs_rw_reactivate` | Wake an NFC-A target again in place, after an error. |
| `nfcs_rw_vendor` | A vendor primitive on a vendor RF interface. |
| `nfcs_rw_t3t_poll` | A Type 3 polling command to the active NFC-F target. |
| `nfcs_rw_release(stack, mode)` | Let the target go; the stack returns to DISCOVERING. |

A target that has left the field **stays the active target** until it is released
(`include/nfc_stack/rw.h:37`). The stack does not poll for presence by itself.

### `struct nfcs_xfer`

Defined in `include/nfc_stack/xfer.h:66-119`: `tx`, `tx_len`, `rx`, `rx_cap`, then out `rx_len`
and `rx_last_bits` (non-zero for a 4-bit answer), `flags` (only `NFCS_XFER_NO_RX`), `timeout`.

The buffers are the caller's, borrowed for the call. `nfcs_xfer_check()` refuses a NULL or empty
command, `K_NO_WAIT`, `K_FOREVER`, and a command longer than the backend's limit
(`subsys/nfc_stack/core/xfer_check.c:13-37`).

What `timeout` means depends on the protocol (`include/nfc_stack/xfer.h:100-116`): for
frame-level protocols it is the wait for the answer; for ISO-DEP it is a budget checked between
blocks ([polling.md](polling.md)).

## Dispatch to a tag layer

`rw.c` picks the tag layer from the active target's protocol
(`subsys/nfc_stack/core/rw.c:200-244`): Type 2, ISO-DEP (Type 4) or Type 5. Each branch exists
only if its Kconfig symbol is on; otherwise the call returns `-ENOTSUP`.

A tag layer does not call a backend. It gets one function pointer, `tag_xfer`, and a context
(`subsys/nfc_stack/core/rw.c:120-147`). Each exchange enters and leaves the bracket by itself.
That has two effects:

- a stop from another thread takes effect between two exchanges of a long read;
- the tag layers can be unit-tested against a scripted exchange function, with no stack.

**Nothing is cached.** Every NDEF call runs detection again (`include/nfc_stack/rw.h:305`). Why:
the tag layers keep no state, so nothing can be stale after a tag swap, and RAM use is only the
pump's stack. The cost is a few extra exchanges per call.

Pre-checks before a tag layer runs: Type 4 needs a backend that carries 260-byte commands, so a
write cannot clear the length and then fail to send the data
(`subsys/nfc_stack/core/rw.c:151-170`). Type 5 needs an 8-byte identifier and 44-byte commands.

## Type 2 tags

`subsys/nfc_stack/tag/t2t.c`.

**Detection** (`subsys/nfc_stack/tag/t2t.c:711-801`). Read block 3, the capability container:

| CC byte | Check | If not |
|---|---|---|
| 0 | E1h | `-ENOENT`: no NDEF |
| 1 | major version 1 | `-ENOTSUP` |
| 2 | data size = value x 8 | above 48 needs `CONFIG_NFC_STACK_TAG_T2T_DYNAMIC` |
| 3 | read access 0 | `-ENOENT` |

Then walk the TLVs from byte 16: NULL is skipped; lock-control and memory-control TLVs define
reserved areas the data must skip (at most 4; without `CONFIG_NFC_STACK_TAG_T2T_DYNAMIC` such a
TLV is `-ENOTSUP`); the first NDEF TLV ends the walk. A Terminator
before any NDEF TLV, or reaching the end without one, is `-EPROTO`.

**Memory.** Data bytes are addressed by index; `nfcs_t2t_phys_addr()` maps an index to a tag
address and skips reserved areas (`subsys/nfc_stack/tag/t2t.c:173-204`). Tags above 1 kB use
SECTOR SELECT; its second packet is acknowledged by *silence*, so the layer waits 21 ms to be sure
a late NACK is not taken for it (`subsys/nfc_stack/tag/t2t.h:418-435`).

**Write** (`subsys/nfc_stack/tag/t2t.c:1072-1130`):

```
 detect
 CC write access != 0            -> -EACCES
 message does not fit            -> -ENOSPC
 pass A, ascending blocks:  length = 0, message bytes, Terminator
 pass B:                    the real length, written last
```

Blocks 0 to 3 are never written. Each WRITE sends a whole block; bytes that are not being changed
are sent back as read.

## Type 4 tags

`subsys/nfc_stack/tag/t4t.c`. Mapping version 2.x only.

**Detection** (`subsys/nfc_stack/tag/t4t.c:397-463`): select the NDEF application, select and
read the capability container, check it, select the NDEF file, read its 2-byte length.

- Mapping version 3.x is refused with `-ENOTSUP`. Extended length fields are not used.
- Read access other than 00h is `-ENOENT`.
- A length larger than the file allows is `-EPROTO`.

**Read**: pieces of at most 255 bytes, by READ BINARY from offset 2. **Write**
(`subsys/nfc_stack/tag/t4t.c:648-721`): length = 0, the data in pieces, then the real length.

Status words map to errno in one place (`subsys/nfc_stack/tag/t4t.c:239-290`): not 9000 is
`-EPROTO`, except `-ENOENT` for the application select and `-EACCES` for an update.

## Type 5 tags

`subsys/nfc_stack/tag/t5t.c`.

**Detection.** Read block 0. The block size is taken from the length of that answer; there is no
Get System Info (`subsys/nfc_stack/tag/t5t.c:400-440`). The capability container is 4 or 8 bytes;
magic E1h or E2h (2-byte block addresses, needs `CONFIG_NFC_STACK_TAG_T5T_EXTENDED`).

Every command is addressed with the tag's UID. Multiple-block reads are used only if the
container says the tag supports them.

**Write** (`subsys/nfc_stack/tag/t5t.c:720-806`): the same idea as Type 2 (zero length first,
real length last). Unlike Type 2, the room for the message ends at the next TLV that follows the
NDEF TLV, so other TLVs are preserved.

## The write rules, in one place

| Situation | Result | State of the tag |
|---|---|---|
| Message does not fit | `-ENOSPC` | Untouched |
| Tag says read-only (capability container) | `-EACCES` | Untouched |
| Tag refuses a write (NACK, status word, error flag) | `-EACCES` (a Type 2 answer that is neither ACK nor NACK is `-EPROTO`) | Zero length or partial: see below |
| No NDEF formatting | `-ENOENT` | Untouched |
| Malformed structure | `-EPROTO` | Untouched |
| Structure the build or stack does not support | `-ENOTSUP` | Untouched |
| Failure in the middle of a write | The exchange's error | **Empty message**: length 0 |

Three design points:

1. **Length zero first, real length last.** A write that is torn half-way leaves a tag that
   reads as empty, never one that reads as a mix of old and new
   (`include/nfc_stack/rw.h:689-691`). There is no restore of the old message.
2. **No read-back.** No tag layer reads back what it wrote. Success means every write was
   acknowledged (`subsys/nfc_stack/tag/t2t.c:1111-1125`, `subsys/nfc_stack/tag/t4t.c:692-712`,
   `subsys/nfc_stack/tag/t5t.c:794-805`). An application that needs proof reads the message
   again.
3. **Lock bits are not read.** A Type 2 tag with a locked block is found out only when the tag
   NACKs the write (`include/nfc_stack/rw.h:762-771`).

The layers do not create an NDEF TLV on a tag that has none, do not format blank tags and do not
make tags read-only.

## Retries

The tag layers send each command once. Retries belong to the backend: Type 2 re-activation and
one resend, ISO-DEP block recovery, NFC-V up to three tries ([polling.md](polling.md)).

## NDEF codec

`subsys/nfc_stack/ndef/ndef.c`, API in `include/nfc_stack/ndef.h`. It works on byte buffers and
keeps no pointer after a call.

- `nfcs_ndef_iter_init()` validates the **whole** message before the first record is handed out
  (`subsys/nfc_stack/ndef/ndef.c:190-260`). A fault is reported with its kind, byte offset and
  record index (`include/nfc_stack/ndef.h:124-166`).
- `nfcs_ndef_next()` returns one record per payload. Chunked records are merged: the length is
  the sum, and `nfcs_ndef_payload_copy()` gathers the bytes.
- `nfcs_ndef_append()` adds a record, fixes the message-begin and message-end flags, and enforces
  unique ids. It never writes chunked records (`subsys/nfc_stack/ndef/ndef.c:549-647`).

`subsys/nfc_stack/ndef/wkt.c` builds and parses Text and URI payloads. URI parsing validates
UTF-8 and rejects control characters; the abbreviation table has codes 00h to 23h
(`subsys/nfc_stack/ndef/wkt.c:60-97`). Text is returned as stored, with no transcoding.

## Kconfig

`CONFIG_NFC_STACK_TAG_T2T`, `_T4T`, `_T5T` each with `_WRITE`; `_T2T_DYNAMIC`, `_T5T_EXTENDED`;
`CONFIG_NFC_STACK_NDEF`, `_NDEF_BUILD`, `_NDEF_WKT`. There are no buffer-size options in this
area: buffers are the caller's.

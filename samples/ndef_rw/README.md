<!--
Copyright (c) 2026 zephyr-nfc-stack contributors
SPDX-License-Identifier: Apache-2.0
Sources: NFC Forum NDEF 1.0 (NFCForum-TS-NDEF_1.0), sections 2.3.1, 2.3.3 and 3.2, Table 1; NFC Forum RTD 1.0 (NFCForum-TS-RTD_1.0), sections 2.2 and 3; NFC Forum Text RTD 1.0 (NFCForum-TS-RTD_Text_1.0), sections 3.2.1 and 3.4, and NFC Forum URI RTD 1.0 (NFCForum-TS-RTD_URI_1.0), sections 3.2.1, 3.2.2 and 3.2.3, only as include/nfc_stack/ndef_wkt.h states them; NFC Forum Type 4 Tag Operation 3.0 (2014-01-23), only as include/nfc_stack/rw.h states it
-->

# ndef_rw

Reads the NDEF message of each Type 2 tag and each Type 4 tag (an ISO-DEP
target, Type 4A) it finds, prints its records and, if the build asks for it,
writes one. Both kinds go through the same two calls; the stack picks the tag
layer from the target's protocol. It is also the first application of the
NDEF record codec (`include/nfc_stack/ndef.h`) and of its Text and URI
record helpers (`include/nfc_stack/ndef_wkt.h`). It uses only the stack's
public API: `NFCS_STACK_DT_DEFINE()`, `nfcs_rw_read_ndef()`,
`nfcs_rw_write_ndef()`, the calls of `stack.h`; `nfcs_ndef_iter_init()`,
`nfcs_ndef_next()`, `nfcs_ndef_payload_copy()`, `nfcs_ndef_is_wkt()`,
`nfcs_ndef_is_ext()` and `nfcs_ndef_append()`; and
`nfcs_ndef_text_parse()`, `nfcs_ndef_text_build()`, `nfcs_ndef_uri_parse()`
and `nfcs_ndef_uri_build()`.

**What has run on hardware.** Seen on the bench, 2026-11-17, at commit
60949db, on `nrf54lm20dk/nrf54lm20b/cpuapp` with an ST25R3916B (revision 1)
on ST's antenna board MB1749-B, with ISO-DEP switched off in the build: the
default build read a 131-byte NDEF message (a Text record, a URI record, a
Text record) from an NTAG213 card; the write build wrote its 61-byte
message (below) to an ST25TN01K sticker, read it back equal, and a phone
then read the three records. The main stack had 2976 of 4096 bytes never
used in the read build and 2936 in the write build. In a second run, the
same day and board, at commit 3dae432, the default build (ISO-DEP on) read
the NTAG213 as before; in that run ISO-DEP and the Type 4 tag layer ran
against an NFC-A listener emulated by the DK's own nRF54 NFCT peripheral,
not a physical tag: found as ISO-DEP, a 46-byte message read, 61 bytes
written and read back equal, and a phone read the result, with no
waiting-time extension, R-block or retransmission in those exchanges. Not
run on hardware: a physical Type 4 tag; ISO-DEP's error recovery; a tag
above 1 KB, a locked or read-only tag, Zephyr's device PM (`CONFIG_PM_DEVICE`, runtime PM). On `mps2/an385` in QEMU the emulated chip has no card in
its field, so only start-up and empty polls run there.

## What it does

Everything runs in the main thread, in one loop, as in `samples/tag_scan`:

1. Starts the stack and NFC-A discovery, and waits for a tag one poll period
   at a time. A wait that ends with `-EAGAIN` is counted as a wait with no
   tag.
2. For each tag found, prints its identifier, protocol (`T2T` or
   `ISO-DEP`) and `max_xfer`, then reads its NDEF message with
   `nfcs_rw_read_ndef()` into a static buffer of `CONFIG_NDEF_RW_MSG_SIZE`
   bytes (see "The read buffer" below). It prints the code, the time the
   call took, the length and the message as hex, 16 bytes per line with
   their offset. For `-EMSGSIZE` it prints the length the tag holds; for any
   other code, the meaning `rw.h` gives for it on that kind of tag. Any
   other protocol is read too; `rw.h` answers it `-ENOTSUP`.
   After a read that returned `0` it checks the message with the NDEF codec
   and prints each record (see "The records" below). Without the codec
   (`CONFIG_NFC_STACK_NDEF=n`) the message is printed as bytes only.
3. With `CONFIG_NDEF_RW_WRITE=y` (off by default; it needs the codec) it
   then writes the sample's message (below), prints the code and the time, reads the tag
   back and compares byte for byte: `match`, or the first offset that
   differs. A read back that fails after a write that succeeded is counted
   with the compares that differ, since the write was not confirmed. It
   reads back after a failed write too, to show what the tag holds then. **With this option every tag that reads without an error, or
   reads as empty, is overwritten**; the old message is printed first and is
   then gone. Keep tags you care about away from a build with the option on.
4. Releases the tag with `NFCS_RELEASE_SLEEP`, so that a second tag in the
   field is found next. A tag that stays is not read again; once it has left
   the field and come back it is read again (and written again, with the
   write option).
5. Every 10 seconds, prints a summary: counts, the results of every read and
   write by code, and on a board how much of the main stack was never used.

### The records

After the bytes, each record of the message gets two lines: its index and
offset, its TNF as a number and a name (NFC Forum NDEF 1.0, Table 1), its
TYPE and ID as text (a byte that is not printable ASCII shown as `.`, and
so are `'` and `\`, so that a tag cannot make the line read as another), its
payload length and the number of chunks it came in; then the first 16 bytes
of its payload in hex. The payload is read with `nfcs_ndef_payload_copy()`
in every case, so a chunked payload (NDEF 2.3.3), which the codec gives as
one record, is printed the same way. A record of the external type the
sample writes (`example.com:f`) gets a third line saying so.

A Text record (well-known type `T`) or a URI record (well-known type `U`)
gets a third line with its fields, read with `nfcs_ndef_text_parse()` or
`nfcs_ndef_uri_parse()` from the whole payload, which
`nfcs_ndef_payload_copy()` gathers first:

- **Text**: the language code, the encoding, the length of the text, and
  its first 48 bytes. UTF-8 text is printed as text; UTF-16 text as hex,
  its first 16 bytes, byte order mark included if there is one. Every
  record is printed: the sample does not pick one language among several.
- **URI**: the identifier code in hex, the length of the URI field, and the
  URI, that is the prefix the code stands for (Table 3 of the URI RTD)
  followed by the first 48 bytes of the field. A code marked RFU (24h to
  FFh) is printed as it is, with no prefix.
- In both, a byte that is not printable ASCII is printed as `.`, and so are
  `'` and `\`. This covers the control characters 00h to 1Fh: the Text RTD
  would have a display keep line breaks and tabs, but a log line cannot
  hold them. It also covers every byte of a UTF-8 sequence above 7Fh, so
  that the log stays ASCII: `hääyö` is printed as `h....y..`; the hex line
  above holds the bytes.
- A payload that breaks the Text or the URI RTD is reported with the fault
  of `enum nfcs_ndef_wkt_fault` in `ndef_wkt.h` (`EMPTY`,
  `TEXT_LANG_TRUNCATED`, `URI_CONTROL`, `URI_UTF8`) and its offset in the
  payload. A URI record that has a byte 00h to 1Fh in its URI field, or a
  field that is not valid UTF-8, is one the URI RTD has a reader discard.

At most 16 records are printed this way; one line then says how many more
the message holds. A message of hundreds of small records would otherwise
fill the 24 KiB log buffer (`prj.conf`) and lose the hex dump before it.

A message that breaks NDEF 1.0 is not walked. One line names the fault of
`enum nfcs_ndef_fault` in `ndef.h` (`TRUNCATED`, `NO_MB`, `TRAILING`, ...),
the index of the record at fault, counting each chunk as one, and its
offset. Bytes after the record that ends the message are such a fault
(`TRAILING`); the sample reports it and does not try the shorter length.

### On a Type 4 tag

Everything above holds, with three differences that come from `rw.h`:

- **After `-ETIMEDOUT`, `-EBADMSG` or `-EPROTO` the ISO-DEP session may be
  over.** If it is, every later exchange with that card returns `-EPROTO`
  and sends nothing until it has been released and found again. An
  `-EPROTO` that the Type 4 tag layer raises itself (a refused command, an
  answer of the wrong length) leaves the session usable, but `rw.h` gives
  no way to tell the two apart, so the target is released either way. The
  sample prints `the ISO-DEP session may be over; release the target` after
  such a code. After a write that ended this way it does not read back
  (that read could only return `-EPROTO` if the session is over) and prints
  `read back: skipped`; take the
  card away and present it again, and its first read shows what the write
  left on it (with the write option it is then written again).
- **The meanings differ.** For example `-ENOENT` means no NDEF Tag
  Application of mapping 2.x, NDEF file read access not 00h, or NLEN 0;
  `-ENOTSUP` includes a `max_xfer` below 260 bytes, a mapping major version
  other than 2 (a tag of mapping 3.x included: the stack reads and writes
  mapping 2.x only), or a message beyond ReadBinary offset 7FFFh. The
  sample prints the Type 4 wording for an ISO-DEP target.
- **A call takes longer.** Each exchange is given 5 s for its whole answer,
  and a read of n bytes makes at most 5 + n / MIN(MLe, 255) exchanges,
  rounded up (`rw.h`, "How long an NDEF call takes").

An ISO-DEP card that is not an NDEF tag (a transit, access or payment card)
reads as `-ENOENT`.

### The read buffer

`CONFIG_NDEF_RW_MSG_SIZE` is 1024 bytes by default, and at most 1024.

- **Type 2:** the Type 2 tag layer handles only a tag's first 1024 bytes
  (`rw.h`, `-ENOTSUP`), so 1024 bytes hold any message it can read.
- **Type 4:** the Type 4 layer reads a message up to ReadBinary offset
  7FFFh, about 32 KiB (`rw.h`, `-ENOTSUP`). The buffer is not made that
  large because every byte read is dumped to the log, and the deferred log
  buffer in `prj.conf` (24 KiB) is sized for two reads of a 1024-byte
  message of 16 records with their lines, about 11.2 KB each: the read, and
  with the write option the read back after a write that failed, which
  prints the same message again. The figures are an estimate from Zephyr's
  log message layout, not a measurement. A larger dump would lose lines
  from the log.
- **A longer message**, on either kind of tag, ends the read with
  `-EMSGSIZE`: the line gives the length the tag holds and the buffer's
  size, nothing of the message is printed, and the buffer is left as it
  was (`rw.h`). With the write option the tag is **not** written: the write
  is done only after `0` or `-ENOENT` (below). A Type 4 tag whose message is
  longer than 1024 bytes can therefore not be read or written with this
  sample.

On `-EIO` it does what `stack.h` says for the call that returned it: from
`nfcs_process()` or a call on the tag, it stops the stack and starts it
again; from `nfcs_start()`, it starts again a second later; from that
`nfcs_stop()`, it starts again all the same. It also stops and starts the
stack after `-ECANCELED`, or any code that is not expected from
`nfcs_process()` or `nfcs_rw_release()`.

### When it writes

**The write replaces the tag's message.** It is done only when the read
returned one of these two codes:

- `0`: the tag holds an NDEF message, which the log has printed in full
  before the write, so it can be put back by hand.
- `-ENOENT`: the tag holds no NDEF message (`rw.h`, Type 2: no magic
  number, read access not granted, or length 0; Type 4: no NDEF Tag
  Application of mapping 2.x, NDEF file read access not 00h, or NLEN 0). A
  formatted blank tag reads like this. On a tag with no magic number or
  without read access, or with no NDEF Tag Application, the write returns
  `-ENOENT` too and leaves the tag unchanged (`rw.h`).

After any other code (`-EMSGSIZE`, `-ENOTSUP`, `-EPROTO`, `-ETIMEDOUT`,
`-EBADMSG`, `-ENOTCONN`, `-EBUSY`, ...) the tag's content is not known, so
the sample prints `write: skipped` and does not touch it. After `-EIO` or
`-ECANCELED` it restarts the stack instead.

**A refused or interrupted write can leave the tag empty.** As `rw.h` says,
the length is set to 0 first and to its final value by the last WRITE (Type
2) or UpdateBinary (Type 4); until then the tag shows an empty NDEF Message
TLV (Type 2) or NLEN 0000h (Type 4), and the old message is gone from the
first acknowledged WRITE or UpdateBinary on. For every code the line says whether
the tag may have been changed, in the words of `rw.h`. The read back that
follows shows what is on the tag.

### The message it writes

Three NDEF records, built at start-up in `src/main.c`, 61 bytes. The
payloads of the first two are built with `nfcs_ndef_text_build()` and
`nfcs_ndef_uri_build()`, and the records with `nfcs_ndef_append()`. A Text
record in English (`en`) holding the UTF-8 text `zephyr-nfc-stack`; a URI
record of `https://www.example.com/`; then an NFC Forum external type record
`example.com:f` (`example.com` being a domain kept for examples) with ID `b`
and three bytes. Field by field (NFC Forum NDEF 1.0 sections; RTD 1.0 for
the names; the Text RTD and the URI RTD for the payloads of the first two):

| Bytes | Value | Field |
|---|---|---|
| 0 | `91` | Record header (3.2, Figure 3): MB 1 (3.2.1), ME 0 (3.2.2), CF 0 (3.2.3), SR 1 (3.2.4), IL 0 (3.2.5), TNF `01h`, NFC Forum well-known type (3.2.6, Table 1) |
| 1 | `01` | TYPE_LENGTH (3.2.7): 1 |
| 2 | `13` | PAYLOAD_LENGTH (3.2.9), one byte because SR is 1 (Figure 4): 19 |
| 3 | `T` | TYPE (3.2.10): the well-known name of the Text record (Text RTD 3.2.1) |
| 4 | `02` | Status byte (Text RTD Table 3): UTF-8, RFU bit 0, language code of 2 bytes |
| 5 to 6 | `en` | Language code (Text RTD Table 2) |
| 7 to 22 | `zephyr-nfc-stack` | The text (Text RTD Table 2), UTF-8 |
| 23 | `11` | Record header: MB 0, ME 0, CF 0, SR 1, IL 0, TNF `01h` |
| 24 | `01` | TYPE_LENGTH: 1 |
| 25 | `0d` | PAYLOAD_LENGTH: 13 |
| 26 | `U` | TYPE: the well-known name of the URI record (URI RTD 3.2.1) |
| 27 | `02` | Identifier code (URI RTD Table 2): `https://www.` (Table 3), the longest prefix in the table that the URI starts with |
| 28 to 39 | `example.com/` | URI field (URI RTD Table 2): the rest of the URI |
| 40 | `5c` | Record header: MB 0, ME 1 (the last record, 2.3.1), CF 0, SR 1, IL 1, TNF `04h`, external type (Table 1) |
| 41 | `0d` | TYPE_LENGTH: 13 |
| 42 | `03` | PAYLOAD_LENGTH: 3 |
| 43 | `01` | ID_LENGTH (3.2.8): 1 |
| 44 to 56 | `example.com:f` | TYPE: an external name, domain, colon, type (RTD 2.2, 3) |
| 57 | `b` | ID (3.2.11) |
| 58 to 60 | `01 02 03` | PAYLOAD |

The codec sets the flags: MB on the first record, ME on the last, SR for a
payload of at most 255 bytes, IL only with an ID. A phone may show the text
and offer to open the URI, or show the records only in a generic NFC tool
(one that lists records and their types). On the bench (2026-11-17, above)
a phone read the three records from an ST25TN01K.

## Build and run

From the west workspace, with `ZEPHYR_BASE` set.

### mps2/an385 in QEMU

```bash
west build -p always -b mps2/an385 -d build-ndef-rw-qemu \
  /path/to/zephyr-nfc-stack/samples/ndef_rw
west build -d build-ndef-rw-qemu -t run
```

QEMU runs until it is stopped: Ctrl-a, then x. The emulated chip sits on
Zephyr's emulated SPI and GPIO controllers (`boards/mps2_an385.overlay`,
`boards/mps2_an385.conf`, `tests/support/emul_buses.dtsi`).

Twister runs the same (`sample.yaml`) and checks that discovery starts and
that the first summary reports waits with no tag. It also runs the app with
the write option and without ISO-DEP in the backend
(`CONFIG_NFC_STACK_DIGITAL_ISODEP=n`), and checks that the banner says so;
and it builds, without running them, the write option, the write option
without the Type 4 tag layer (`CONFIG_NFC_STACK_TAG_T4T=n`), the app
without the NDEF codec (`CONFIG_NFC_STACK_NDEF=n`), and runtime device PM:

```bash
west twister -T /path/to/zephyr-nfc-stack/samples -p mps2/an385
```

### A board

The app needs a devicetree node with compatible `st,st25r3916b` or
`st,st25r3916` and status `okay` on an SPI bus. The overlay in
`tests/hw/st25r3916_check/README.md`, section "The board's devicetree", works
here unchanged, with its notes on the nRF54LM20's pins. Fill in its pins for
your wiring and keep the file outside this directory.

Read only:

```bash
west build -p always -b nrf54lm20dk/nrf54lm20b/cpuapp -d build-ndef-rw \
  /path/to/zephyr-nfc-stack/samples/ndef_rw \
  -- -DEXTRA_DTC_OVERLAY_FILE=/path/to/my_board.overlay
west flash -d build-ndef-rw
```

With the write: add `-DCONFIG_NDEF_RW_WRITE=y`. With runtime device PM: add
`pm_runtime.overlay` to `EXTRA_DTC_OVERLAY_FILE` (separated by `;`) and
`-DCONFIG_PM_DEVICE=y -DCONFIG_PM_DEVICE_RUNTIME=y`, as in `samples/tag_scan`.
A smaller read buffer, to see `-EMSGSIZE`: `-DCONFIG_NDEF_RW_MSG_SIZE=16`.

Open the board's console (115200 baud on the DK's virtual COM port) before
you press reset, so that the log is complete from its first line. For the
stack's own debug lines, which give the cause of each error, add
`-DCONFIG_NFC_STACK_TAG_T2T_LOG_LEVEL_DBG=y` (the Type 2 tag layer) or
`-DCONFIG_NFC_STACK_TAG_T4T_LOG_LEVEL_DBG=y` (the Type 4 tag layer), and
`-DCONFIG_NFC_STACK_DIGITAL_LOG_LEVEL_DBG=y` for the backend, which also
logs ISO-DEP, and `-DCONFIG_NFC_STACK_NDEF_LOG_LEVEL_DBG=y` for the codec,
which gives the cause of a malformed message or payload and dumps each
record and each Text and URI payload; see
`samples/tag_scan/README.md` for the others. They are many.

## On the bench

One run per step, each from reset, and each with its own log. Keep a tag
still on the antenna until a summary line has come after it.

a. **A tag a phone has written, read only** (default build). Write a short
   message to a Type 2 tag with a phone first (for example a URL or a
   text), and note what it was.
b. **With the write option, a blank formatted Type 2 tag.** Then hold the
   tag to a phone with a generic NFC tool and note what it shows. Repeat
   with the tag from (a) if you are willing to lose its message (the log
   holds its bytes).
c. **A tag with more than 1 KiB of memory**, if one is at hand, read only,
   then with the write option.
d. **A read-only tag** (locked, or one sold read-only), with the write
   option: the write must be refused with `-EACCES` and leave the tag as it
   was.

Send back for each run:

- the whole console log, from the boot banner on;
- the tag (product name or chip, memory size if known) and what the phone
  wrote or showed;
- the build options used, the board, and the overlay.

## Run on a Type 4 tag

**With the write option, every tag that reads cleanly is overwritten**:
every Type 2 or Type 4 tag whose read returns `0` (its message is printed
first, then replaced) or `-ENOENT`. Do steps 1 to 3 with the default build,
and keep every card you care about away from the antenna in steps 4 and 5.

Cards to use:

- C: a card sold as an NFC Forum Type 4 tag, ISO/IEC 14443 type A (Type
  4A), that a phone can write. A Type 4B card is not found: the stack polls
  NFC-A only.
- E: a blank Type 4A tag, or a second one whose message you are willing to
  lose.
- D: an ISO-DEP card of type A that is not an NDEF tag, for example an access
  or transit card. Read only: use it in steps 1 to 3, never with the write
  option.
- R: a read-only Type 4A tag, if one is at hand.

One run per step, each from reset and each with its own log, with
`-DCONFIG_NFC_STACK_TAG_T4T_LOG_LEVEL_DBG=y` and
`-DCONFIG_NFC_STACK_DIGITAL_LOG_LEVEL_DBG=y`. Keep a card still on the
antenna until a summary line has come after it.

1. **Default build, card C.** Write a short message to C with a phone first
   (a URL or a text), and note what it was. Expected: `found: ... protocol
   ISO-DEP, max_xfer ...`, then `read: 0 OK` and the message in hex.
2. **Default build, card D.** Expected: `read: -2 ENOENT` with the Type 4
   wording, then `release SLEEP: 0 OK`.
3. **Default build, smaller buffer**: add `-DCONFIG_NDEF_RW_MSG_SIZE=16`,
   card C, whose message from step 1 must then be longer than 16 bytes (the
   length step 1 printed). Expected: `-122 EMSGSIZE` with that length.
4. **Write option, card E.** Expected: `write 61 bytes: 0 OK`, `read back:
   0 OK`, `compare: match`. Take E away, present it again: its first read
   shows the sample's message. Then hold E to a phone with a generic NFC
   tool and note what it shows.
5. **Write option, card R**, if you have one: the write must be refused with
   `-13 EACCES` and leave the tag as it was.

Send back for each run:

- **the whole log**, from the boot banner on, not an excerpt;
- the card (product name or chip, and memory size if known) and what the
  phone wrote or showed;
- the build options used, the board, and the overlay.

## What each line means

Every line the app prints starts with `ndef_rw:` and the uptime in
milliseconds. The stack's own lines come in between, in order. Times are in
microseconds, measured with the system tick, so their resolution is one
tick (the banner gives the rate).

| Line | Meaning |
|---|---|
| `board ..., chip ... (st,st25r3916b), device ready yes` | Board, chip node and compatible, and whether the chip's driver initialised. |
| `buffer 1024 bytes, write off, poll period 200 ms, ...` | Size of the read buffer, whether the write option is on, timing. |
| `tick ... Hz, device PM y/n, runtime PM y/n, thread stack 4096 bytes` | Tick rate, device PM configuration, the main thread's stack size. |
| `ISO-DEP targets y (CONFIG_NFC_STACK_DIGITAL_ISODEP), tag layers T2T y T4T y, NDEF codec y` | Whether this build activates ISO-DEP targets, which tag layers it has, and whether it has the NDEF codec. Without ISO-DEP such cards are found and left alone, and never appear here. Without a tag layer its kind of tag reads as `-ENOTSUP`. Without the codec no record lines are printed. |
| `message to write 0000: 91 01 13 ...` | With the write option: the message it writes. |
| `build the message to write: CODE NAME` | With the write option: `nfcs_ndef_text_build()`, `nfcs_ndef_uri_build()` or `nfcs_ndef_append()` refused the sample's payloads or records; the app stops. Not expected. |
| `start NFC-A discovery: 0 OK` | `nfcs_start()` and its result. |
| `tag N found: id L bytes xx ..., protocol T2T, max_xfer M` | The Nth tag activated since reset: identifier, protocol (`T2T` or `ISO-DEP`), and the largest command, in bytes, the stack takes for one exchange with it. |
| `tag N read: 0 OK, U us, L bytes` | The tag holds an L-byte message, read in U µs. Followed by `tag N read 0000: xx ...` lines, 16 bytes each, the offset in hex. |
| `tag N read record I at O: TNF 2 media type, type 'text/plain', id '', payload P bytes in C chunk(s)` | With the codec: record I of the message, at offset O. Followed by `tag N read record I payload, first K bytes: xx ...`, and for the sample's own external type by `tag N read record I: the external type this app writes`. |
| `tag N read record I: Text, language 'en', UTF-8, L bytes, the first K: '...'` | With the codec: the fields of a Text record; for UTF-16, `the first K as hex: xx ...` (see "The records"). |
| `tag N read record I: URI, code 02, field L bytes, the first K after the prefix: 'https://www.example.com/'` | With the codec: the fields of a URI record: its identifier code, the length of its URI field, and the prefix followed by the first K bytes of the field. |
| `tag N read record I: malformed Text payload, -71 EPROTO: fault F at offset O` | With the codec: a Text or URI record (`malformed URI payload`) whose payload breaks its RTD; F is the fault of `ndef_wkt.h`, O its offset in the payload. |
| `tag N read: M more record(s) not printed` | With the codec: the message holds more than 16 records; only the first 16 were printed. |
| `tag N read: malformed NDEF message, -71 EPROTO: fault F, record I at offset O` | With the codec: the message breaks NDEF 1.0; F is the fault of `ndef.h`, I the record at fault counting each chunk, O its offset. No record lines follow. |
| `tag N read: -2 ENOENT, U us: no NDEF message: ...` | Any other result, with the meaning `rw.h` gives for that kind of tag. |
| `tag N read: the ISO-DEP session may be over; release the target` | After `-ETIMEDOUT`, `-EBADMSG` or `-EPROTO` on an ISO-DEP target (also after `read back`). |
| `tag N read: -122 EMSGSIZE, U us: the tag holds L bytes, the buffer has B` | The message is longer than the buffer. |
| `tag N write 61 bytes: 0 OK, U us` | The tag holds the sample's message. Otherwise the code, and what `rw.h` says the tag holds now. |
| `tag N write: skipped, ...` | The read gave a code after which the sample does not write. |
| `tag N read back: skipped, the ISO-DEP session may be over; ...` | The write may have ended the ISO-DEP session; present the card again to read it. |
| `tag N read back: ...` | The read after the write, as `read` above. |
| `tag N compare: match, 61 bytes` | What was read back is what was written; or `differ at offset X` with both lengths; or `not made, the read back after the write gave CODE NAME` when the write returned 0 and the read back failed, which the summary counts as differ. |
| `tag N release SLEEP: 0 OK` | `nfcs_rw_release(NFCS_RELEASE_SLEEP)` and its result. |
| `process: CODE NAME` | `nfcs_process()` returned an error. |
| `CODE NAME: stopping the stack to start it again` | Followed by `stop:` with the result of `nfcs_stop()`, then a new `start`. `stop: -5 EIO` means the stack is stopped but the chip may not be idle. |
| `summary: no-tag waits W, tags T, T2T a, ISO-DEP b, other c, compare match M differ D, releases ..., stack errors S, restarts X` | Counts since reset; T tags, of which a Type 2, b ISO-DEP and c of another protocol; D counts the compares that differ and the read backs that failed after a write that succeeded. |
| `summary reads: OK n, ENOENT n, ...` and `summary writes: ...` | Every read (both the first and the read back) and every write, by result code. |
| `main stack: 0 OK, F of 4096 bytes never used` | How much of the main stack has never been written. |

## Main stack size

`prj.conf` sets `CONFIG_MAIN_STACK_SIZE=4096`, as `samples/tag_scan` does.
The summary's `main stack:` line shows what was really used, so please
include it. In the bench run of 2026-11-17 (above, Type 2 tags, ISO-DEP
off) it read 2976 of 4096 bytes never used in the read build and 2936 in
the write build; the Type 4 path, the deepest
in the analysis below, has not run on a board.

The deepest path was found by a static analysis of the
`nrf54lm20dk/nrf54lm20b/cpuapp` build (Cortex-M33, `-Os`, GCC 14.3) with the
write option and logging off, compiled with `-fstack-usage
-fcallgraph-info=su`, from `main()` through the frame sizes GCC reports.
Every indirect call was resolved by hand: the backend's operations as the
core calls them, the tag layers' exchange function and the runtime PM
actions. All frames on the path are fixed.

- 1252 bytes, without device PM and with runtime device PM alike: a read of
  a Type 4 tag, from `main()` through the Type 4 tag layer, ISO-DEP and the
  chip layer to the kernel's timeout code under the chip layer's wait for
  its interrupt; 1152 bytes down to the SPI call. About 400 bytes of it are
  the tag layer's frame, most of that one 328-byte structure that holds a
  260-byte work buffer.
- Not counted: the SPI and GPIO drivers below their API calls; logging,
  which the sample has on (`prj.conf`), so its log calls add to the path;
  interrupts, that is the 32 bytes of the exception frame the Cortex-M33
  pushes on the thread stack when one arrives (no FPU in this build), the
  handlers running on the interrupt stack; and the prebuilt C library's leaf
  functions (`memcpy()` and the like) and the compiler's division helpers.

The record lines were added after the analysis and are not in it. They are
printed by `print_records()` after the read has returned, and that function
is kept out of line (`__noinline`) for this reason: inlined, its frame would
become part of `read_ndef()`'s, which is on the deepest path. Out of line,
`print_records()` lies on a path of its own, from `read_ndef()` through the
codec, that was not analysed.

`build_write_msg()`, which builds the message to write once before the
loop, is kept out of line for the same reason: inlined, its three record
descriptions become part of `main()`'s frame, which is on the deepest path.
Its figures come from the same `nrf54lm20dk/nrf54lm20b/cpuapp` build
(`-Os`, write option on, logging off, `-fstack-usage
-fcallgraph-info=su`), read from GCC's `.su` files and call graphs:

- `main()`'s frame is 104 bytes. With `build_write_msg()` inlined, before
  it was marked `__noinline`, the same build gave 160 bytes.
- `build_write_msg()`'s own frame is 80 bytes, and its deepest path, through
  `nfcs_ndef_append()`, is 244 bytes: 348 bytes from `main()`, well under
  the read path.
- The read path's 1252 bytes are unchanged by the Text and URI records:
  every frame on it, `main()` included, is the same in this build as in
  the same build made before they were added, and the codec's new
  functions are not on it.

1252 bytes is well under 4096. How much logging and the
SPI driver add has not been analysed for this build, so the summary's
`main stack:` line is the figure to trust.

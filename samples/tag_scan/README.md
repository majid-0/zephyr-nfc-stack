<!--
Copyright (c) 2026 zephyr-nfc-stack contributors
SPDX-License-Identifier: Apache-2.0
Sources: NFC Forum Type 2 Tag Operation Specification 1.1, sections 2 and 5.1; NFC Forum Digital Protocol 1.0, sections 9.9 and A.5 (Type 2 waits)
-->

# tag_scan

Finds NFC-A tags, reads each Type 2 tag once and reports each ISO-DEP
target (a Type 4A card) without sending it anything. It uses only the stack's
public API (`<nfc_stack/stack.h>`, `<nfc_stack/rw.h>`, `<nfc_stack/xfer.h>`):
`NFCS_STACK_DT_DEFINE()` defines its stack on the chip's devicetree node.

**What has run on hardware.** Seen on the bench, 2026-11-17, at commit
60949db, on `nrf54lm20dk/nrf54lm20b/cpuapp` with an ST25R3916B (revision 1)
on ST's antenna board MB1749-B: the app ran 12 minutes, found and read two
Type 2 tags, an NTAG213 card and an ST25TN01K sticker (140 READ commands),
with no error and no restart; its main stack had 3048 of 4096 bytes never
used. That build had ISO-DEP switched off. In a second run, the same day
and board, at commit 3dae432, in the default build: with the NTAG213 and
the ST25TN01K side by side and both lying still, the app reported the
ST25TN01K 155 times in about six minutes, every read complete and equal,
no error counted, and the NTAG213 once per placement. An explanation, not
seen: the stack of that commit forgot the weaker tag in polls in which the
chip reported no collision; another, that the tag missed whole polls, is
not excluded. The stack's poll was changed after that run (below, "Two
tags, and tags that stay"). Not run on hardware: that changed poll; this
app's handling of an ISO-DEP target; Zephyr's device PM
(`CONFIG_PM_DEVICE`, runtime PM). On `mps2/an385` in QEMU it runs against
the emulated chip, with no card in the field.

## What it does

Everything runs in the main thread, in one loop:

1. Starts the stack and NFC-A discovery (`nfcs_start()`).
2. Waits for a tag with `nfcs_process()`, one poll period at a time
   (`CONFIG_NFC_STACK_DIGITAL_POLL_PERIOD_MS`, 200 ms by default). A wait that
   ends with `-EAGAIN` is counted as a wait with no tag, so the count is about
   one per poll that found nothing.
3. For each target found, prints everything `struct nfcs_target` holds: its
   identifier (NFCID1, first byte first, and its length), technology,
   protocol, and `max_xfer`, the largest command the stack takes for one
   exchange with it.
4. For an ISO-DEP target, prints that it was activated and sends nothing:
   the sample shows discovery and activation only. The stack has sent RATS
   and received the card's ATS before it reports the target; neither is
   part of the public API, so neither is printed.
5. For a Type 2 tag, reads blocks 0 to 15 with four READ commands
   (`30h`, then the block number; Type 2 Tag Operation 1.1 Table 3). Each READ
   returns 16 bytes, four blocks of four bytes (Type 2 Tag Operation 1.1
   sections 2 and 5.1). These commands go through `nfcs_rw_exchange()`,
   so that the log shows each command's result and time. Each READ waits up
   to 50 ms for the answer, longer than the 25 ms a tag has to give it
   (Digital Protocol 1.0 Req 9.9.1.3 and Table 118; later versions of
   Digital Protocol moved the Type 2 Tag platform to the Type 2 Tag
   specification, whose version after 1.1 is not on hand), so a slow but
   correct tag is not cut short. A READ whose answer is damaged is sent once
   more; one that is refused or not answered makes the stack activate the
   tag again and send it once more, so such a call can last two waits and
   an activation (`digital_backend.h`). For each READ it prints the result code and how
   long the call took, and on success the four blocks in hex. A READ that
   fails does not stop the next one.
6. Releases the target, of either kind, with
   `nfcs_rw_release(NFCS_RELEASE_SLEEP)` and prints the result.
7. Every 10 seconds, prints one summary line with every count since reset.

On `-EIO` it does what `stack.h` says for the call that returned it:

- from `nfcs_process()`, `nfcs_rw_exchange()` or `nfcs_rw_release()`: it
  stops the stack with `nfcs_stop()` and starts it again;
- from `nfcs_start()`: the stack is not started, so there is nothing to
  stop; it calls `nfcs_start()` again a second later, as after any failed
  start;
- from that `nfcs_stop()`: the stack is stopped all the same, so it starts
  it again. The chip may not be idle then (its field may still be on);
  the stack tries again at the next stop and at the end of the next poll
  that finds nothing.

It also stops and starts the stack after any other error code from
`nfcs_process()` or `nfcs_rw_release()`, because none is expected there.

### Two tags, and tags that stay

When several tags answer one poll, the stack activates the first one found
by collision resolution. Which one that is depends on the tags' identifiers
and on how strongly each couples to the antenna, not on the order in which
they were placed. Each poll puts every tag it finds to sleep and asks
again, until nothing answers or four tags have been resolved, so a tag
whose answer is hidden under a stronger tag's is found in a later round of
the same poll when the stronger tag's answer came back clean. When the chip
reports the collision at a later one of the 32 identifier bits than the
first one in which the two tags' answers differ (seen on the bench,
2026-11-17, the board above: such positions at the chip's reset collision
level), the poll ends with nothing reported and nothing forgotten, and the
next poll tries again. When it first reports the collision in the check
byte, all 32 bits are known: the stack selects the tag they belong to and
the poll goes on to find the other. A tag that
answers again after it was put to sleep is not reported twice. Released with
SLEEP, a tag is not reported again while it stays in the field, also beside
other tags (`stack.h`, `NFCS_RELEASE_SLEEP`), so the next poll activates
the second tag. After both are released, the log shows only summary lines:
the tag count stays the same and the no-tag count keeps growing.

Once a tag has been out of the field for one complete poll and comes back,
it is reported again: it is found and read again, under a new tag number.
A complete poll is one that ended with nothing answering, and in which no
tag answered again after it was put to sleep; a poll that ends any other
way (at four tags, on an error on air) forgets nothing. A tag that stays
on the antenna but answers nothing for the whole of such a poll (one too
weakly coupled, for example) counts as out of the field, and it is
reported again once it answers. Nothing is printed when a tag leaves; the
stack does not report that. ISO-DEP targets behave the same way.

Two exceptions:

- A tag that shows a new identifier every time it is powered cannot be
  recognised (`stack.h`): it is reported again at once, so it is found and
  read again at every poll. For NFC-A that is a tag with a random identifier,
  4 bytes with first byte `08`. An ISO-DEP card may have one too (a phone
  that emulates a card often does); such a card is reported at every poll
  for as long as it stays.
- The digital backend resolves at most four tags in one poll and
  remembers at most four released tags. Four of them still on the antenna
  keep a fifth from being found, and since those polls end at four tags,
  none of the four is forgotten either.

## Build and run

From the west workspace, with `ZEPHYR_BASE` set.

### mps2/an385 in QEMU

```bash
west build -p always -b mps2/an385 -d build-tag-scan-qemu \
  /path/to/zephyr-nfc-stack/samples/tag_scan
west build -d build-tag-scan-qemu -t run
```

QEMU runs until it is stopped: Ctrl-a, then x. The app runs against the
emulated chip on Zephyr's emulated SPI and GPIO controllers
(`boards/mps2_an385.overlay`, `boards/mps2_an385.conf`,
`tests/support/emul_buses.dtsi`), with no card in its field, so every poll
finds nothing. Twister runs the same thing (`sample.yaml`) and checks that
discovery starts and that the first summary reports waits with no tag:

```bash
west twister -T /path/to/zephyr-nfc-stack/samples -p mps2/an385
```

Two more scenarios: one runs the app built without ISO-DEP in the backend
(`CONFIG_NFC_STACK_DIGITAL_ISODEP=n`) and checks that its banner says so;
one builds the app with runtime device PM, without running it.

Without ISO-DEP, an ISO-DEP card is found by the backend and left alone: the
app prints nothing for it.

### A board

The app needs a devicetree node with compatible `st,st25r3916b` or
`st,st25r3916` and status `okay` on an SPI bus. Without one, the build stops
with an error. The overlay in `tests/hw/st25r3916_check/README.md`, section
"The board's devicetree", works here unchanged, and that section also has the
notes on the nRF54LM20's pins. Fill in its pins for your wiring and keep the
file outside this directory.

```bash
west build -p always -b nrf54lm20dk/nrf54lm20b/cpuapp -d build-tag-scan \
  /path/to/zephyr-nfc-stack/samples/tag_scan \
  -- -DEXTRA_DTC_OVERLAY_FILE=/path/to/my_board.overlay
west flash -d build-tag-scan
```

To keep the chip in Power-down between polls, build with runtime device PM:

```bash
west build -p always -b nrf54lm20dk/nrf54lm20b/cpuapp -d build-tag-scan \
  /path/to/zephyr-nfc-stack/samples/tag_scan \
  -- "-DEXTRA_DTC_OVERLAY_FILE=/path/to/my_board.overlay;pm_runtime.overlay" \
  -DCONFIG_PM_DEVICE=y -DCONFIG_PM_DEVICE_RUNTIME=y
```

Open the board's console (115200 baud on the DK's virtual COM port) before
you press reset, so that the log is complete from its first line.

### The stack's own log lines

The stack's modules (`nfc_stack`, `nfc_stack_digital`, `st25r3916`) log at
their default level, which shows errors and warnings. Their debug lines give
the cause of every error and every state change, but the backend writes
about nine lines per poll. If a run shows errors, run it again with those
lines on and send that log as well:

```bash
  -- -DEXTRA_DTC_OVERLAY_FILE=/path/to/my_board.overlay \
  -DCONFIG_NFC_STACK_LOG_LEVEL_DBG=y -DCONFIG_NFC_STACK_DIGITAL_LOG_LEVEL_DBG=y
```

ISO-DEP activation (RATS and the card's ATS) and the release of an ISO-DEP
target log to the backend's module, `nfc_stack_digital`.

## What to send back

One run, from reset. Use two different Type 2 tags, called A and B here, and
keep each step until at least one summary line has come after it:

1. Nothing on the antenna.
2. Tag A alone, flat on the antenna, held still.
3. Tags A and B together.
4. Tag A taken away, B left in place.
5. Tag A put back next to B.

Send:

- the whole console log, from the boot banner on;
- when you did each step, either as uptimes or as "after the Nth summary
  line";
- which tags A and B are (product name or type printed on them);
- the board, how the chip is supplied (VDD, VDD_IO), and the overlay used.

## Run on a Type 4 tag

The same sample, the same build; nothing to switch on. ISO-DEP is in the
default build (`CONFIG_NFC_STACK_DIGITAL_ISODEP=y`); the banner line
`ISO-DEP targets y` confirms it. The sample sends an ISO-DEP target no
command and writes nothing to any tag, so any card can be used.

Cards to use:

- C: a card sold as an NFC Forum Type 4 tag, with ISO/IEC 14443 type A
  (Type 4A). A Type 4B card is not found: the stack polls NFC-A only.
- D: a second ISO-DEP card of type A, for example an access or transit card
  that works with ISO/IEC 14443-4. It need not hold NDEF data.
- A: one of the Type 2 tags from the run above.

One run, from reset, with the debug lines of `nfc_stack_digital` on (above),
since they show what the stack took from each card's ATS (FSC, FWI,
SFGI). Keep each step until at least one
summary line has come after it:

1. Nothing on the antenna.
2. Card C alone, flat on the antenna, held still. Expected: one
   `found: ... tech NFC-A, protocol ISO-DEP, max_xfer ...` line, the
   `is an ISO-DEP target: activated, no command sent` line and
   `release SLEEP: 0 OK`, then only summary lines while it stays.
3. Card C taken away, then put back: found again under a new tag number.
4. Card D alone, then taken away.
5. Card C and tag A together.
6. A phone holding a card (a payment card in a wallet app, for example)
   over the antenna, if one is at hand; a random identifier is likely
   (above).

Send:

- **the whole console log**, from the boot banner on, not an excerpt;
- when you did each step;
- what cards C and D are (product name, issuer, or what is printed on
  them), and the phone if step 6 was done;
- the board, the supply, and the overlay used.

## What each line means

Every line the app prints starts with `tag_scan:` and the uptime in
milliseconds. The stack's own lines (`<err>`, `<wrn>`, `<inf>`, `<dbg>`) come
in between them, in order. All the app's lines go through the deferred log,
so printing does not add to the times measured.

| Line | Meaning |
|---|---|
| `board ..., chip ... (st,st25r3916b), device ready yes` | Board, chip node and compatible, and whether the chip's driver initialised (it checks the chip's identity). |
| `poll period ... ms, nfcs_process() wait ... ms, READ bound 50 ms, summary every 10000 ms` | Timing of this build. |
| `tick ... Hz, cycle counter ... Hz, device PM y/n, runtime PM y/n, thread stack 4096 bytes` | Clock rates (the cycle counter times each READ), device PM configuration, and the main thread's stack size. |
| `ISO-DEP targets y (CONFIG_NFC_STACK_DIGITAL_ISODEP)` | Whether this build activates ISO-DEP targets. With `n` they are found and left alone, and never appear here. |
| `start NFC-A discovery: 0 OK` | `nfcs_start()` and its result. Any code other than 0 is retried a second later. |
| `tag N found: id L bytes xx..., tech NFC-A, protocol T2T, max_xfer M` | The Nth target activated since reset: its identifier (NFCID1, first byte first, L bytes: 4, 7 or 10), technology, protocol (`T2T` or `ISO-DEP`), and the largest command, in bytes, the stack takes for one exchange with it. These are all the fields of `struct nfcs_target`. |
| `tag N is an ISO-DEP target: activated, no command sent` | The target was activated as ISO-DEP. The sample sends it nothing and releases it. |
| `tag N READ B: 0 OK, U us, blocks B-B+3: xx xx xx xx \| ...` | READ of block B succeeded; U is the time the `nfcs_rw_exchange()` call took, in microseconds. The 16 bytes follow, one group per block. |
| `tag N READ B: -110 ETIMEDOUT, U us` | READ of block B failed, with the code and its name from `stack.h`. `ETIMEDOUT`: no answer; `EBADMSG`: the answer was damaged on air; `EPROTO`: the tag refused (NACK) or answered something undefined; `EIO`: the chip misbehaved. |
| `tag N READ B: 0 OK but L bytes, last bits X, not 16 bytes, ...` | The call succeeded, but the answer is not the 16 bytes a READ Response has (Type 2 Tag Operation 1.1 Table 3). Counted under "other". |
| `tag N is neither a Type 2 tag nor an ISO-DEP target: not read` | The target was activated with another protocol. The digital backend reports only Type 2 tags and ISO-DEP targets, so this line should not appear. |
| `tag N release SLEEP: 0 OK` | `nfcs_rw_release(NFCS_RELEASE_SLEEP)` and its result. |
| `process: CODE NAME` | `nfcs_process()` returned an error. |
| `CODE NAME: stopping the stack to start it again` | Stop and start after `-EIO`, or after a code that was not expected. Followed by `stop:` with the result of `nfcs_stop()`, then `start NFC-A discovery:`. `stop: -5 EIO` means the stack is stopped but the chip may not be idle. |
| `summary: no-tag waits W, tags T, reads OK R, ETIMEDOUT ..., EBADMSG ..., EPROTO ..., EIO ..., other ..., targets T2T a ISO-DEP b neither c, releases OK ... failed ..., stack errors S, restarts X` | Counts since reset. W: waits of one poll period with no tag. T: targets activated, of which a Type 2 tags, b ISO-DEP targets and c neither. R: READs with a 16-byte answer. The error counts are READ results by code; "other" is any other code, or an answer of the wrong length. S: errors from `nfcs_start()` and `nfcs_process()`. X: stops for a restart. |
| `main stack: 0 OK, F of 4096 bytes never used` | How much of the main stack has never been written since reset. |

## Main stack size

`prj.conf` sets `CONFIG_MAIN_STACK_SIZE=4096`. The main thread runs the whole
stack down to the SPI driver, and many boards default to 1 KiB.

How the figure was obtained: `native_sim` cannot measure it (its threads do
not run on their Zephyr stacks, so the thread analyzer is not supported
there), and no emulator for an MCU board was at hand. So it is a static
analysis of the `nrf54lm20dk/nrf54lm20b/cpuapp` build (Cortex-M33, `-Os`,
GCC 14.3) with logging off, compiled with `-fstack-usage
-fcallgraph-info=su`. The tool found the deepest call path from `main()`
through the frame sizes GCC reports, with every indirect call (backend
operations, runtime PM actions) resolved by hand to its targets. All frames
on the path are fixed.

- 836 bytes, without device PM and with runtime device PM alike: during a
  poll, the activation of a Type 2 tag down to the kernel's timeout code
  under the chip layer's wait for its interrupt; 736 bytes down to the SPI
  call. Through ISO-DEP activation (RATS) the path is 812 bytes.
- Not counted: the SPI and GPIO drivers below their API calls; logging,
  which the sample has on (`prj.conf`), so its log calls add to the path;
  interrupts, that is the 32 bytes of the exception frame the Cortex-M33
  pushes on the thread stack when one arrives (no FPU in this build), the
  handlers running on the interrupt stack; and the prebuilt C library's
  `memcpy()`, `memset()`, `memcmp()`, `memmove()`, `strlen()` and the
  compiler's division helpers, which are leaf functions.

How much logging and the SPI driver add has not been analysed for this
build, and the analysis has not been checked on a board, so the sample sets
4096 bytes for now. On a board, the summary's
`main stack:` line reports what was really used; please include it. In the
bench run of 2026-11-17 (above, ISO-DEP off) it read 3048 of 4096 bytes
never used.

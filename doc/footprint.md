<!--
Copyright (c) 2026 zephyr-nfc-stack contributors
SPDX-License-Identifier: Apache-2.0
Sources: none
-->

# Footprint of the profiles

What each configuration of the stack costs in flash and RAM, measured by
`scripts/footprint.py` from the RAM and ROM reports of the build
(`west build -t ram_report` and `-t rom_report`, which write `ram.json` and
`rom.json` into the build directory). Every build is `tests/footprint` for
`mps2/an385`, with logging off and the compiler's stack-usage output on.

```
python3 scripts/footprint.py --build-root <directory>              every profile
python3 scripts/footprint.py --build-root <directory> --profile reader_t2t
python3 scripts/footprint.py --build-root <directory> --check      against budgets.txt
```

## Columns

All values are bytes.

| Column | Meaning |
|---|---|
| `flash_img`, `ram_img` | The whole image: the root of the report. The emulated chips are in it. |
| `flash_stk`, `ram_stk` | The files of `subsys/nfc_stack` and `drivers/nfc`, emulators and models included. |
| `flash_stk_x`, `ram_stk_x` | The same without the files whose name holds `_emul` or `_model`: what a product has. RAM is the static RAM of the stack's instances and buffers. |
| `frame` | The largest stack frame of any function of the `_x` files, from the compiler's stack-usage files: a lower bound of the stack the pump needs, not the deepest call chain. |

The stack instance of an application (`NFCS_STACK_DT_DEFINE()`) is in the
application's own row, which is not counted here.

The application links what a small reader or card does: `nfcs_start()`,
`nfcs_process()`, `nfcs_stop()`, `nfcs_rw_read_ndef()`, `nfcs_rw_write_ndef()`,
`nfcs_rw_release()`, the NDEF codec and the Text and URI helpers, and for card
emulation a Type 2 or Type 4 profile. It does not call `nfcs_rw_exchange()`,
`nfcs_rw_presence()`, `nfcs_targets()` or `nfcs_select()`, so the linker drops
them: the flash of a reader that uses them is a little larger than the rows
below, and `single_target` shows only the RAM of its smaller buffers, not the
code of the list calls.

## Profiles

A profile is a Kconfig fragment, `tests/footprint/profiles/<name>.conf`, and a
devicetree overlay that turns off the radios it does not use,
`<name>.overlay`. Each has a build scenario in `tests/build/profiles`.

| Profile | What it is |
|---|---|
| `reader_t2t` | ST25R3916B reader: NFC-A poll, Type 2 tags read and written. No ISO-DEP, no Type 4 or 5 tag layer, no card emulation. |
| `reader_ndef` | ST25R3916B reader: NFC-A and NFC-V, Type 2, 4 and 5 tags with the NDEF codec and the Text and URI helpers. |
| `ce_t4t` | Card emulation of a Type 4 tag on the NFCT, no reader. |
| `nci_reader` | PN7160 reader: Type 2 and Type 4 tags. |
| `all` | Everything, on the three radios. |
| `ce_only` | Card emulation of one kind, a Type 2 tag, on the NFCT, no reader. |
| `reader_ro` | A reader that reads one tag type (Type 2, static memory structure) and writes nothing. |
| `single_target` | `reader_t2t` with `CONFIG_NFC_STACK_TARGETS_MAX=1`. |

## Measured

Zephyr v4.5.0-rc2, GCC of Zephyr SDK 1.0.1, `-Os`, 2026-11-29.

| Profile | flash_img | flash_stk | flash_stk_x | ram_img | ram_stk | ram_stk_x | frame |
|---|---:|---:|---:|---:|---:|---:|---:|
| `all` | 126,232 | 96,639 | 69,163 | 145,857 | 136,852 | 5,300 | 680 |
| `ce_only` | 36,120 | 15,806 | 13,242 | 14,333 | 7,444 | 436 | 192 |
| `ce_t4t` | 38,356 | 18,009 | 15,445 | 14,649 | 7,444 | 436 | 192 |
| `nci_reader` | 63,112 | 39,497 | 26,446 | 45,659 | 37,794 | 3,126 | 680 |
| `reader_ndef` | 67,532 | 43,614 | 31,753 | 98,260 | 91,603 | 1,727 | 408 |
| `reader_ro` | 56,392 | 33,512 | 21,651 | 97,764 | 91,107 | 1,231 | 200 |
| `reader_t2t` | 60,116 | 36,704 | 24,843 | 97,764 | 91,107 | 1,231 | 200 |
| `single_target` | 59,784 | 36,422 | 24,561 | 97,540 | 90,883 | 1,007 | 200 |

`all` has three radios, so its 5,300 bytes of static RAM are the sum of three
chip layers and three backends, mostly the PN7160's 1,884 and its backend's
1,088, the digital backend's 952 and the ST25R3916's 684. The profiles of a
product, one radio each, are well below 5,000.

## Stack of the pump, checked on a board

The `frame` column above is a lower bound from the compiler. The stack the pump used was
read on the nRF54LM20 DK (NCS v3.4.1, 2026-11-25, commit 85c3475, `tests/hw/three_radios`,
`CONFIG_INIT_STACKS=y`, `k_thread_stack_space_get()`), at the end of a run of the suite's
cases before the last one:

| Pump | Thread | Stack | Used (peak) |
|---|---|---|---|
| Reader, both the ST25R3916 (digital backend) and the PN7160 (NCI backend), every case of the run before that point (find, NDEF read and write, APDU and frame exchanges, manual selection, restart, VEN reset) | the test thread | 8192 | 1104 (7088 never used) |
| Card emulation on the NFCT, a Type 4 tag, that one case | the card's own thread | 4096 | 776 (3320 never used) |

The reader row also holds the test framework's own frames and the logging of the run, and it
is the peak over all those cases together, not per backend: it is an upper bound for either
reader. Both are values checked on a board, not bounds proved by analysis.

## Budgets

`tests/footprint/budgets.txt` holds, per profile, the measured value plus 2 %,
and `--check` fails (`FOOTPRINT=FAIL`) when a profile is above any of its
values. The RAM of the stack without emulators and models of `reader_ro` and
`ce_only` is 5,000 bytes whatever was measured: the budget of a small build.
A change that makes a profile larger changes its line in the same commit.

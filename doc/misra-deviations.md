<!--
Copyright (c) 2026 zephyr-nfc-stack contributors
SPDX-License-Identifier: Apache-2.0
Sources: none
-->

# MISRA C:2012 deviations and disapplied guidelines

The stack is written to MISRA C:2012 and every change is checked with
`scripts/misra_changed.py`, which runs cppcheck's MISRA addon on the `.c` and `.h` files the
change touches, with the include paths and defines of a Zephyr build (`--compile-commands`, a
`compile_commands.json` of a `west build`). The stack is also a Zephyr module, so it uses
Zephyr's own macros: they are not written for MISRA and no module can replace them.

Each macro that the tree really uses, and that the tool reports, has one record below and one
line in `misra-suppressions.txt`. The line names the rule ids the tool reports for the macro
and a regular expression for the source line: a finding is dropped only on a line that calls
the macro, never in the rest of the file. A record covers a construct, never a finding of the
code itself: a finding on a line without the macro is fixed or listed, not suppressed here.

Why so many rules for one macro: cppcheck's addon reads the macro's expansion at the line of
the call, so one call of `LOG_DBG` is reported once for each rule its expansion breaks, and
for rules that are artifacts of the addon (Rule 17.3, "no implicit function declaration", at
a macro that the addon cannot resolve: the build compiles with GCC 14, where an implicit
declaration is an error, so none exists). The records give the rules as the tool printed them
on the tree, with the build of `tests/build/three_radios`, `tests/build/profiles`,
`tests/build/pn7160` and the two skeleton suites.

## How the tree is checked

`python3 scripts/misra_changed.py --all --cert` checks every file with the compile database of
a build that compiles it. The databases are given in this order, each with one
`--compile-commands` per scenario: the scenarios of `tests/build/three_radios`,
`tests/build/profiles`, `tests/build/pn7160`, `tests/drivers/skelnci` and `tests/rf/skelfe`,
built with Twister (`--build-only -p mps2/an385`). They leave nine files that no scenario of
theirs compiles (the emulated cards, the traces, the card model, the PN7160 TAG-CMD interface
and `nfct_hw_soc.c`); the scenarios of `tests/integration/card_model`, `tests/nci_backend`,
`tests/drivers/pn7160` and `tests/backend/digital` on `mps2/an385` and of `tests/hw/nfct_check`
on `nrf54lm20dk/nrf54lm20b/cpuapp` follow, so that every file is in a database. With fewer
builds the script lists the files in none, and cppcheck reports each Zephyr name they use as
`misra-config`.

A file is checked once, with the first database that compiles it, so a finding that only one
configuration has (code under an option that the first build leaves out) is seen only when
that build comes first. Rules 2.3, 2.4, 2.5, 5.8, 5.9, 8.5 and 8.7 compare the files of one
cppcheck run: a type that a file of another run uses is reported as unused (see Checker
artefacts).

## The Zephyr macros

### The LOG macros

Rules: MISRA C:2012 1.2, 1.4, 10.1, 10.3, 10.4, 10.7, 11.3, 11.8, 12.1, 14.4, 15.4, 17.3, 17.7
and 19.2 (the first of them advisory, most required, 17.3 mandatory but an artifact, see above).

Construct: `LOG_DBG`, `LOG_INF`, `LOG_WRN`, `LOG_ERR`, `LOG_HEXDUMP_*`, `LOG_MODULE_REGISTER` and
`LOG_MODULE_DECLARE` (`zephyr/logging/log.h`). A call expands to `_Generic` argument
conversion, a compound-literal descriptor and a section-placed static object; the module name is
pasted into the names of the state it declares.

Why: the stack carries one log module per component (doc/architecture/run-context.md, timing rules) and every debug
line goes through these macros. Zephyr has no function-call form of them.

Scope: every line that begins with one of the calls, in `drivers/nfc/*` and `subsys/nfc_stack/*`.
Rule 8.5 (required) on the lines of `LOG_MODULE_REGISTER` and `LOG_MODULE_DECLARE`: each file
of a module declares the module's source object again, as Zephyr's logging requires.

Risk: a level that is compiled out turns the call into `(void)0`, so an argument with a side
effect disappears with the line; the stack's calls have none. The format string is checked by
the compiler (`-Wformat`), not by the addon.

### K_MSEC and its relatives

Rules: 10.4, 10.5, 10.8, 12.1 and 17.3.

Construct: `K_MSEC`, `K_USEC`, `K_SECONDS`, `K_MINUTES`, `K_HOURS`, `K_NO_WAIT` and `K_FOREVER`
(`zephyr/kernel.h`, `zephyr/sys/clock.h`). A duration becomes a `k_timeout_t` compound literal
with a tick count converted from an unsigned to the signed `k_ticks_t`.

Why: every blocking call takes a `k_timeout_t`, and the tree writes its timeouts as durations.
The type is opaque by design.

Scope: lines that name one of the macros, in `drivers/nfc/*` and `subsys/nfc_stack/*`, and the
lines that name one of the timeouts the tree defines as one of them (`NFCS_STOP_POLL`, the
three `ST25R3916_*_TIMEOUT` of the chip's power-up and `T2T_SEL2_TIMEOUT`): the addon reads
the expansion at the line that uses the constant.

Risk: a duration of zero or below, or above the signed maximum, passes the conversion without a
diagnostic; the caller keeps the duration in range.

### BUILD_ASSERT

Rules: 1.2, 10.4, 12.1 and 17.3.

Construct: `BUILD_ASSERT(cond, msg)` (`zephyr/toolchain/gcc.h`), which expands to
`_Static_assert((cond), "" msg)`: a C11 keyword in a language the stack otherwise keeps at C99.

Why: the stack checks at build time the frame, table and buffer sizes its parsers depend on.

Scope: statements that begin with `BUILD_ASSERT(`.

Risk: the check runs only in a configuration that is compiled, and a failed assertion stops the
build rather than returning an error.

### ARG_UNUSED

Rules: 2.2 and 17.3.

Construct: `ARG_UNUSED(x)` (`zephyr/sys/util.h`), which expands to `(void)(x)`.

Why: an interface callback, an emulator operation or a driver hook has one signature, and some
configurations do not use every parameter of it. The cast states which parameter is
deliberately unused, so that warnings stay errors.

Scope: statements that begin with `ARG_UNUSED(`.

Risk: the mark also hides a parameter that a later change stops using by accident.

### CONTAINER_OF

Rules: 1.2, 11.3, 11.4, 11.5, 11.8, 17.3 and 18.4.

Construct: `CONTAINER_OF(ptr, type, field)` (`zephyr/sys/util.h`), a GNU statement expression that
subtracts `offsetof(type, field)` from a `char *` and casts the result to the containing type.

Why: the tree hands out pointers to members (a completion callback, the stack's own `target`,
an emulator's timer) and recovers the containing object from the pointer it is given. The cast
is the only way back to the object the member belongs to. The macro goes through a `char *`, so
a pointer to a const member loses the qualifier inside it (11.8); the tree assigns the result
to a pointer to const again.

Scope: lines that call `CONTAINER_OF(`.

Risk: the pointer type is checked at build time; the field name and the offset are not. A
field that does not belong to the type yields a pointer outside the object without a
diagnostic.

### BIT and GENMASK

Rules: 10.1, 10.4, 10.8, 12.1, 12.2 and 17.3.

Construct: `BIT(n)`, `BIT64(n)`, `GENMASK(h, l)`, `FIELD_GET`, `FIELD_PREP` and `WRITE_BIT`
(`zephyr/sys/util.h`, `zephyr/sys/util_macro.h`): shifts and masks on `unsigned long`, with a
signed `1` added in `GENMASK`, and a field given by its two bit positions.

Why: the stack names protocol bits, register bits and feature flags with them, and a field
is read against the datasheet's field name.

Scope: lines that call one of them. A constant that is defined with them is reported where it
is used, not where it is defined, so the tree defines no constant with them that is used on
another line: a mask is an `unsigned int` constant, the field value shifted to its position
(`(0x1FU << 3)` for bits 7 to 3), and a bit of an enum position is
`BIT((unsigned int)(position))`.

Risk: a position at or above the width of `unsigned long` is undefined; only the field width or
the loop bound at the call site keeps it in range.

### The helper macros

Rules: 10.4, 10.8, 12.1 and 17.3.

Construct: `ARRAY_SIZE`, `MIN`, `MAX`, `CLAMP`, `DIV_ROUND_UP` and `IS_ENABLED`
(`zephyr/sys/util.h`, `zephyr/sys/util_macro.h`).

Why: CONTRIBUTING.md replaces a local copy of a helper that Zephyr has with Zephyr's own. They
are statement expressions or conditional expressions over mixed integer types, which the
addon reads as a mix of essential types. `DIV_ROUND_UP` subtracts a signed `1`. The addon
cannot size an array declared with `ARRAY_SIZE` of another array (`misra-config`).

Scope: lines that call one of them, and the lines that name one of the constants the tree
defines as one `DIV_ROUND_UP` of constants (`NFCT_MODEL_AIR_MAX`, `RF_ST_TRANSPORT_MS`,
`NFCS_DIG_NFCA_FDT_POLL_MIN_US`, `SLP_REQ_REST_US` and `NFCS_DIG_NFCA_FC_TO_US`).

Risk: `MIN` and `MAX` evaluate an argument twice, so a call must not pass an operand with a
side effect; that is not checked mechanically.

### The time conversion macros

Rules: 10.4, 10.8, 12.1 and `misra-config`.

Construct: `k_cyc_to_us_floor32`, `k_us_to_cyc_ceil32`, `k_us_to_ticks_ceil64`,
`k_ms_to_ticks_ceil64`, `k_ticks_to_ms_floor64` and the other `k_<unit>_to_<unit>` conversions
(`zephyr/sys/time_units.h`), `K_TICKS` and `K_TIMEOUT_EQ` (`zephyr/kernel.h`,
`zephyr/sys_clock.h`). The conversions expand to one expression over the clock rates that
mixes signed and unsigned operands; `K_TIMEOUT_EQ` compares the `ticks` member of two
compound literals, which the addon cannot resolve (`misra-config`).

Why: the stack measures time in cycles and ticks and converts it with Zephyr's own functions,
as the kernel does.

Scope: lines that call one of them.

Risk: a conversion to 32 bits wraps for a duration longer than the type holds; the tree
converts spans of microseconds to seconds.

### The kernel object definitions

Rules: 8.4 and 9.2.

Construct: `K_SEM_DEFINE`, `K_MUTEX_DEFINE` and `K_TIMER_DEFINE` (`zephyr/kernel.h`): a statically
initialised kernel object in an iterable section, `K_TIMER_DEFINE`'s with external linkage,
and initialisers whose inner aggregates the macros do not brace.

Why: a static kernel object is defined with these macros; the stack and its emulators keep
their semaphores, mutexes and timers static.

Scope: lines that begin with one of the macros, and for 9.2 the lines that expand
`DIGITAL_DT_DEFINE` or `SH_STACK_DEFINE` over the devicetree, whose definitions hold a
`K_SEM_DEFINE`.

Risk: none beyond the kernel's own use of the objects.

### The shell command macros

Rules: 19.2.

Construct: `SHELL_STATIC_SUBCMD_SET_CREATE` and `SHELL_CMD_REGISTER` (`zephyr/shell/shell.h`):
the command entries are a union of a static and a dynamic form.

Why: the bring-up shell registers its commands the way every Zephyr shell command is
registered.

Scope: lines that begin with one of the macros.

Risk: the shell reads the member that the macro filled.

### struct spi_buf

Rules: 11.8.

Construct: `struct spi_buf` (`zephyr/drivers/spi.h`) holds a `void *` for the transmit buffer
as for the receive buffer, so a const transmit buffer is cast to it.

Why: the SPI API takes one buffer type for both directions; a write only reads it.

Scope: the `{.buf = (void *)<name>, .len = <name>}` initialisers in `drivers/nfc/*`.

Risk: a driver that wrote through a transmit buffer would change the caller's data; Zephyr's
SPI drivers do not.

## Checker artefacts

These are findings of the addon where the code meets the rule. Each is suppressed on the
lines named, with the reason.

### Rule 7.3 at an identifier

The addon takes every token that matches its pattern of a constant with a lowercase `l`
suffix, `[0-9a-fA-FpP.]+[Uu]*l+[Uu]*`, as such a constant; an identifier made of those letters
(`call`, `dl`, `pll`, `dpll`, `full`, `all`) matches. The tree has no integer constant with a
lowercase `l` (checked with `grep -E "\b(0[xX][0-9a-fA-F]+|[0-9]+)[uU]*l+[uU]*\b"`). Scope: a
line with such an identifier, which begins with a letter, never with a digit.

### Rules 20.7 and 20.12 at the definition macros

`NFCS_STACK_DEFINE`, `NFCS_STACK_DT_DEFINE`, `NFCS_STACK_DT_WEAK_EXTERN`, the `NFCS_CE_*`
macros, `NFCS_DIGITAL_DEFINE`, `Z_NFCS_NCI_BACKEND_DEFINE`, `RF_ST_DEFINE_NAMED` and the
emulators' `CARD_REGISTER` define objects named after a parameter. Every parameter that is
used as an expression is in parentheses (`.rf = (_rf)`); the ones the addon reports are used
as a declarator, as an operand of `##`, as a type name or as the argument of another macro,
which Rule 20.7 does not cover. Rule 20.12 applies to a parameter that is itself subject to
further macro replacement: every caller in the tree passes a plain identifier at the level
that pastes it (a name such as `NFCS_BACKEND_DT_NAME(node)` is expanded one level above, as
the comments of the macros say). Scope: the `#define` lines of these macros.

### Rules 2.3 and 2.4 at types used in another file

`nfcs_exchange_fn`, `struct pn7160_tagcmd_auth`, `enum pn7160_rf_block`, `enum pn7160_det`,
`enum nfcs_release`, `struct pn7160_data`, `struct pn7160_config`, `struct nfcs_nci_chip_api`,
`struct nfcs_nci_config` and `struct nfcs_nci_data` are declared in a header and used in files
that another cppcheck run checks (see How the tree is checked). Scope: their declaration lines.

### Rules 9.2 and 9.3 at the PN7160 parameter tables

`param_tag`, `param_len` and `param_name` of `pn7160_vendor.c` are initialised element by
element with designators, one for each of the `CFG_PARAMS_MAX` parameters (a `BUILD_ASSERT`
ties the count to the enum); the addon does not evaluate the `PARAM_DET()` designators. Scope:
the three declarations.

## Deviations of the stack's own code

These are required rules that a part of the stack breaks by its design. The maintainers
accepted each of them as a deviation on 2026-11-30.

### Rule 17.1 in the NCI trace

`subsys/nfc_stack/nci/nci_trace.c` (`CONFIG_NFC_STACK_NCI_TRACE`, a debug option) formats its
lines with a `printf`-like `put()` and `nfcs_nci_tracef()`, over `<stdarg.h>`. Why: a trace line
is built from several values of a packet, and the only formatter of the C library is
variadic. Risk: a format that does not match its arguments; the functions carry
`__printf_like`, so the compiler checks every call. Scope: the `va_list`, `va_start` and
`va_end` lines of that file.

### Rule 11.6 in the NFCT model

`drivers/nfc/nfct/nfct_model.c` models the EasyDMA pointer registers of the nRF NFCT peripheral
(`PACKETPTR`), which hold the address of the frame buffer as a 32-bit value: the model turns
the register value back into a pointer to read or write the frame. Why: the register is an
address by the hardware's definition, and the driver under test writes it as the hardware
needs. Risk: an address that is not a buffer of the driver; the model only runs in QEMU and
the driver writes its own buffer. Scope: the two `memcpy` lines of the model that read
`PACKETPTR` and write `rx_ptr`.

### Rule 8.5 at the weak declarations of NFCS_STACK_DT_DEFINE

`NFCS_STACK_DT_DEFINE` declares the backend and the radio of its node a second time, weak,
so that a node without one of them links with a NULL address (stack.h); `rf.h` declares
each radio once already. Why: the weak declaration is what lets the macro choose the
provider at link time without knowing the chip. Risk: two declarations that disagree; both
come from the same name macro and the same type. Scope: the lines that expand
`SH_STACK_DEFINE` or `NFCS_RF_DT_EXTERN` over the devicetree.

## Disapplied advisory guidelines

MISRA Compliance:2020 lets a project re-categorise an advisory guideline as disapplied, with
the reason recorded; a disapplied guideline is not checked. The maintainers accepted this
list on 2026-11-30. Each line below is a whole-tree
entry of `misra-suppressions.txt`.

- **2.5 (no unused macro).** The headers carry the constants of the documents they implement
  (registers, fields, command codes, status values) in full, and a `.c` file keeps constants
  that only some configurations use. Guard: the build fails on a constant that is used and
  wrong; a dead constant has no effect.
- **5.9 (internal identifiers unique).** Files name their static helpers after what they do
  (`crc_f`, `answer`, `step`, `data_of`), so the same name recurs in several files. Guard: the
  names have internal linkage and each file uses its own.
- **8.7 (external linkage only when used in two files).** The public API, the emulators' test
  interfaces and the interfaces between a chip layer's files are used from one file of the
  tree and from the applications and tests. Every function the tool reports is declared in a
  header.
- **8.9 (an object used by one function defined in it).** Tables, locks and instance arrays
  stay at file scope, next to the document reference that gives their values. Guard: they are
  `static`, so no other file sees them.
- **11.5 (conversion from a pointer to void).** The tree follows the Zephyr device model: a
  device, a backend and a radio keep `void *data` and `const void *config` of their
  implementation, and a callback takes `void *ctx` or `void *user`. Guard: each object is
  defined with the type it is converted back to, in the same driver.
- **12.1 (explicit precedence).** The tree parenthesises the operands of `&&` and `||` that
  are themselves comparisons, but not every mix of arithmetic and comparison operators.
  Guard: GCC's `-Wparentheses` is on.
- **13.3 (one side effect for `++` and `--`).** Command buffers are filled as `cmd[n++] = x`.
  Guard: no such expression has a second side effect.
- **15.1 (no goto).** Four functions (`nfcs_start()`, `nfcs_nci_init()` and two of the NCI
  backend) leave through one cleanup label on failure. Rules 15.2 and 15.3 (required) hold:
  every `goto fail` jumps forward to a label in the function's outermost block.
- **15.4 (one break in a loop).** A loop that parses a received buffer leaves at the first
  check that fails, as a function returns at the first error (15.5).
- **15.5 (one exit of a function).** Every function returns at the first error, with the
  error code (CONTRIBUTING.md); a single exit would nest the normal path in the checks.
- **20.10 (no `#` or `##`).** The definition macros name the objects of an instance after the
  instance (`_name##_data`), as Zephyr's `K_*_DEFINE` do, and one table macro names the states
  it lists. There is no other way to define named static objects from one macro.

<!--
Copyright (c) 2026 zephyr-nfc-stack contributors
SPDX-License-Identifier: Apache-2.0
Sources: none
-->

# MISRA C:2012 deviations: the Zephyr macros the stack uses

The stack is written to MISRA C:2012 and every change is checked with
`scripts/misra_changed.py`, which runs cppcheck's MISRA addon on the `.c` and `.h` files the
change touches, with the include paths and defines of a Zephyr build (`--compile-commands`, a
`compile_commands.json` of an `nfcs build`). The stack is also a Zephyr module, so it uses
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

### The LOG macros

Rules: MISRA C:2012 1.2, 1.4, 10.1, 10.3, 10.4, 10.7, 11.3, 11.8, 12.1, 14.4, 15.4, 17.3, 17.7
and 19.2 (the first of them advisory, most required, 17.3 mandatory but an artifact, see above).

Construct: `LOG_DBG`, `LOG_INF`, `LOG_WRN`, `LOG_ERR`, `LOG_HEXDUMP_*`, `LOG_MODULE_REGISTER` and
`LOG_MODULE_DECLARE` (`zephyr/logging/log.h`). A call expands to `_Generic` argument
conversion, a compound-literal descriptor and a section-placed static object; the module name is
pasted into the names of the state it declares.

Why: the stack carries one log module per component (Architecture section 9) and every debug
line goes through these macros. Zephyr has no function-call form of them.

Scope: every line that begins with one of the calls, in `drivers/nfc/*` and `subsys/nfc_stack/*`.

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

Scope: lines that name one of the macros, in `drivers/nfc/*` and `subsys/nfc_stack/*`.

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

Rules: 1.2, 11.3, 11.4, 11.5, 17.3 and 18.4.

Construct: `CONTAINER_OF(ptr, type, field)` (`zephyr/sys/util.h`), a GNU statement expression that
subtracts `offsetof(type, field)` from a `char *` and casts the result to the containing type.

Why: the tree hands out pointers to members (a completion callback, the stack's own `target`,
an emulator's timer) and recovers the containing object from the pointer it is given. The cast
is the only way back to the object the member belongs to.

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

Scope: lines that call one of them. A register constant that is defined with them and used
elsewhere (`ST25R3916_SPI_ADDR_MASK`) is reported where it is used, not where it is defined:
those findings are in the Handoff, not suppressed.

Risk: a position at or above the width of `unsigned long` is undefined; only the field width or
the loop bound at the call site keeps it in range.

### The helper macros

Rules: 10.4, 10.8, 12.1 and 17.3.

Construct: `ARRAY_SIZE`, `MIN`, `MAX`, `CLAMP`, `DIV_ROUND_UP` and `IS_ENABLED`
(`zephyr/sys/util.h`, `zephyr/sys/util_macro.h`).

Why: CONTRIBUTING.md replaces a local copy of a helper that Zephyr has with Zephyr's own. They
are statement expressions or conditional expressions over mixed integer types, which the
addon reads as a mix of essential types.

Scope: lines that call one of them.

Risk: `MIN` and `MAX` evaluate an argument twice, so a call must not pass an operand with a
side effect; that is not checked mechanically.

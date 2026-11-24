<!--
Copyright (c) 2026 zephyr-nfc-stack contributors
SPDX-License-Identifier: Apache-2.0
Sources: none
-->

# MISRA C:2012 deviations: the Zephyr constructs the stack uses

The stack is written to MISRA C:2012 and every change is checked with
`scripts/misra_changed.py`, which runs cppcheck's MISRA addon on the `.c` and `.h` files the
change touches. The stack is also a Zephyr module, so it uses Zephyr's own APIs: macros that
are not written for MISRA and that no module can replace. Each such construct that the tree
really uses has one record below and its lines in `misra-suppressions.txt`, in cppcheck's form
`<rule id>:<path pattern>`, as narrow as the call sites allow.

A record covers a construct, never a finding. A finding in the tree is fixed where it is; it is
not suppressed here. Each record gives the rule, the construct and what it expands to, why the
tree uses it, the paths the suppression covers, and what the deviation risks.

### CONTAINER_OF

Rule: MISRA C:2012 Rule 11.3 (required): a cast shall not be performed between a pointer to
object type and a pointer to a different object type.

Construct: `CONTAINER_OF(ptr, type, field)` (`zephyr/sys/util.h`), a GNU statement expression
that computes `((type *)(((char *)(ptr)) - offsetof(type, field)))`: a pointer subtraction and
a cast from `char *` to the containing type.

Why: the tree hands out pointers to members — a chip driver's completion callback, the stack's
own `target` thread, an emulator's timer — and recovers the containing object from the pointer
it is given. The cast is the only way back to the object the member belongs to.

Scope: every chip layer that registers a callback or emulates one (`drivers/nfc/pn7160/`,
`drivers/nfc/skelfe/`, `drivers/nfc/skelnci/`, `drivers/nfc/st25r3916/`), the stack's thread
(`subsys/nfc_stack/core/stack.c`) and the NCI emulators
(`subsys/nfc_stack/nci/nci_emul.c`, `subsys/nfc_stack/nci/nci_emul_rf.c`).

Risk: the pointer type is checked at build time by `CONTAINER_OF_VALIDATE`; the field name and
the offset are not. A field that does not belong to the type yields a pointer outside the
object with no diagnostic, and the cast also hides the subtraction the helper performs.

### The LOG macros

Rule: MISRA C:2012 Rule 20.10 (advisory): the `#` and `##` preprocessor operators should not
be used.

Construct: `LOG_MODULE_REGISTER`, `LOG_MODULE_DECLARE`, `LOG_DBG`, `LOG_INF`, `LOG_WRN`,
`LOG_ERR` and `LOG_HEXDUMP_*` (`zephyr/logging/log.h`). Registration pastes the module name
into the names of the state it declares (`_LOG_MODULE_DATA_CREATE`, `_CONCAT`) and places that
state with section attributes.

Why: the stack carries one log module per component, as `CONTRIBUTING.md` requires, and every
debug line goes through these macros. Zephyr offers no function-call form of them; the module
state must be declared at file scope.

Scope: every file that registers or declares a log module: `drivers/nfc/*` and
`subsys/nfc_stack/*`.

Risk: a log level that is compiled out turns the call into `(void)0`, so an argument with a
side effect disappears with the line. The expanded state also declares names the stack does
not choose.

### K_MSEC and its relatives

Rule: MISRA C:2012 Rule 10.5 (advisory): the value of an expression should not be cast to an
inappropriate essential type.

Construct: `K_MSEC`, `K_USEC`, `K_SECONDS`, `K_MINUTES`, `K_HOURS`, `K_NO_WAIT` and
`K_FOREVER` (`zephyr/kernel.h`, `zephyr/sys/clock.h`). A duration becomes
`((k_timeout_t){.ticks = (k_ticks_t)k_ms_to_ticks_ceil32(MAX((t), 0))})`: the unsigned tick
count is cast to the signed `k_ticks_t`.

Why: every blocking call in the stack takes a `k_timeout_t`, and the tree writes its timeouts
as durations a reader understands rather than as raw ticks. The type is opaque by design.

Scope: every area that blocks: `drivers/nfc/*`, `subsys/nfc_stack/*` and the public headers
that document or default a timeout (`include/nfc_stack/*.h`,
`include/nfc_stack/drivers/*.h`).

Risk: a duration of zero or below, and one above the signed maximum, go through the comparison
with zero and the cast without a diagnostic; the caller must keep the duration in range.

### BUILD_ASSERT

Rule: MISRA C:2012 Rule 1.2 (advisory): language extensions should not be used.

Construct: `BUILD_ASSERT(cond, msg)` (`zephyr/toolchain/gcc.h`), which expands to
`_Static_assert((cond), "" msg)`: a C11 keyword in a language the stack otherwise keeps at
C99, and a definition written with the GNU named-variadic form.

Why: the stack checks at build time the frame, table and buffer sizes its parsers depend on, so
that a wrong size is a compile error and not a truncated frame on air.

Scope: the drivers and subsystems that own a fixed buffer or a table layout:
`drivers/nfc/*`, `subsys/nfc_stack/*` and the public headers that size an object
(`include/nfc_stack/*.h`).

Risk: the check runs only in a configuration that is compiled. A board file or a switched-off
feature is not covered, and a failed assertion stops the build rather than returning an error.

### ARG_UNUSED

Rule: MISRA C:2012 Rule 2.2 (required): there shall be no dead code.

Construct: `ARG_UNUSED(x)` (`zephyr/sys/util.h`), which expands to `(void)(x)`.

Why: an interface callback, an emulator operation or a driver hook has one signature, and some
configurations do not use every parameter of it. The cast states which parameter is
deliberately unused, so that the build keeps warnings as errors.

Scope: the chip layers and their emulators (`drivers/nfc/*`), and the backend, core and radio
provider code that implements such a callback (`subsys/nfc_stack/*`).

Risk: the mark also hides a parameter that a later change stops using by accident; the
compiler cannot tell a deliberate mark from a stale one.

### BIT

Rule: MISRA C:2012 Rule 12.2 (required): the right-hand operand of a shift operator shall lie
in the range zero to one less than the width in bits of the essential type of the left-hand
operand.

Construct: `BIT(n)` (`zephyr/sys/util_macro.h`), which expands to `(1UL << (n))`.

Why: the stack names protocol bit positions, register bits and feature flags with it, including
with a loop index such as `BIT(i)` while walking the eight bits of a byte.

Scope: the whole checked set: `drivers/nfc/*`, `subsys/nfc_stack/*` and the public headers
(`include/nfc_stack/*.h`, `include/nfc_stack/drivers/*.h`).

Risk: a position at or above the width of `unsigned long` is undefined, and the construct does
not bound it; only the loop bound or the field width at the call site keeps it in range.

### GENMASK

Rule: MISRA C:2012 Rule 10.4 (required): both operands of an operator in which the usual
arithmetic conversions are performed shall have the same essential type category.

Construct: `GENMASK(h, l)` (`zephyr/sys/util.h`), which expands to
`(((~0UL) - (1UL << (l)) + 1) & (~0UL >> (BITS_PER_LONG - 1 - (h))))`: the `+ 1` adds the
signed `int` constant one to an `unsigned long`.

Why: the register tables and the frame parsers name a field by its two bit positions, and the
mask is read against the datasheet's field name.

Scope: the register headers and the parsers that read a field: `drivers/nfc/nfct/nfct_hw.h`,
`drivers/nfc/st25r3916/*`, `subsys/nfc_stack/backend/digital/*`, `subsys/nfc_stack/ce/*`,
`subsys/nfc_stack/core/listen*.c`, `subsys/nfc_stack/ndef/*` and `subsys/nfc_stack/tag/*`.

Risk: the mask width follows `long`, so a target where `long` is not 32 bits changes the mask
silently, and neither bound is range-checked.

### The devicetree device macros

Rule: MISRA C:2012 Rule 21.2 (required): a reserved identifier or macro name shall not be
declared.

Construct: `DEVICE_DT_DEFINE` and `DEVICE_DT_INST_DEFINE`, with the `DT_INST_*` and
`DT_*_DT_SPEC_INST_GET` accessors (`zephyr/device.h`, `zephyr/devicetree.h`). A definition
declares objects and functions named `__devstate_<n>` and `__device_dts_ord_<n>`, which begin
with a double underscore.

Why: every instance of a chip driver comes from a devicetree node, and the instance number is
what selects the node's properties. The tree declares a device exactly this way and does not
name its own global objects.

Scope: the chip layers (`drivers/nfc/*`) and the two files that define one backend per chip
node (`subsys/nfc_stack/backend/digital_dt.c`, `subsys/nfc_stack/backend/nci_dt.c`).

Risk: the reserved names belong to the toolchain and to Zephyr, not to the stack; a rename in
Zephyr reaches these files without a change here, and the expansion is not under the stack's
control.

#!/usr/bin/env bash
# Copyright (c) 2026 zephyr-nfc-stack contributors
# SPDX-License-Identifier: Apache-2.0
# Sources: none
#
# Checks the gates of CONTRIBUTING.md that a script can check: which part of the
# tree may include which, that nothing allocates from a heap, that every
# feature that can be switched off has a scenario that builds without it, and
# that nothing cites a working document from outside the repository or
# names a change by its working label.

set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$root"
fail=0

# forbid <what the rule says> <pattern in the included path> <where to look>...
forbid() {
	local rule="$1" pattern="$2"
	shift 2
	local dirs=() d out
	for d in "$@"; do
		if [ -e "$d" ]; then
			dirs+=("$d")
		fi
	done
	if [ "${#dirs[@]}" -eq 0 ]; then
		return
	fi
	out="$(grep -rnE --include='*.c' --include='*.h' \
		"^[[:space:]]*#[[:space:]]*include[[:space:]]*[<\"][^>\"]*(${pattern})" \
		"${dirs[@]}" || true)"
	if [ -n "$out" ]; then
		echo "layering: $rule" >&2
		echo "$out" | sed 's/^/  /' >&2
		fail=1
	fi
}

# One chip never includes another chip's headers.
chips=()
for dir in drivers/nfc/*/; do
	chips+=("$(basename "$dir")")
done
for chip in "${chips[@]}"; do
	for other in "${chips[@]}"; do
		if [ "$chip" != "$other" ]; then
			forbid "$chip includes a header of $other" "$other" "drivers/nfc/$chip"
		fi
	done
done

# A chip layer knows nothing of the stack above it.
forbid "a chip layer includes the stack's API or the backend interface" \
	'nfc_stack/(stack|rw|xfer)\.h|backend\.h|stack_priv\.h' drivers/nfc

# The core, the tag layers and the codec reach a chip only through a backend.
chip_pattern="$(IFS='|'; echo "${chips[*]}")"
forbid "code above the backend interface includes a chip header" \
	"${chip_pattern}|drivers/" \
	subsys/nfc_stack/core subsys/nfc_stack/tag subsys/nfc_stack/ce subsys/nfc_stack/ndef

# The tag layers use the backend interface, not a backend's own files.
forbid "a tag layer includes a backend's internals" \
	'backend/[a-z0-9_]+/|digital_|activity' subsys/nfc_stack/tag subsys/nfc_stack/ce

# The NDEF codec works on bytes: it needs no tag, no backend and no stack.
forbid "the NDEF codec includes the stack, a tag layer or a backend" \
	'nfc_stack/(stack|rw|xfer)\.h|backend|stack_priv\.h|tag/|t[0-9]t\.h' subsys/nfc_stack/ndef

# Public headers stand on their own.
forbid "a public header includes a private one" \
	"backend\.h|_priv\.h|${chip_pattern}" \
	include/nfc_stack/stack.h include/nfc_stack/rw.h include/nfc_stack/xfer.h \
	include/nfc_stack/ce.h include/nfc_stack/ndef.h include/nfc_stack/ndef_wkt.h

# Static allocation only.
heap="$(grep -rnE --include='*.c' --include='*.h' \
	'\b(k_malloc|k_calloc|k_realloc|k_free|k_heap_alloc|k_heap_free|malloc|calloc|realloc|free)\(' \
	drivers subsys include samples tests 2>/dev/null || true)"
if [ -n "$heap" ]; then
	echo "memory: heap call" >&2
	echo "$heap" | sed 's/^/  /' >&2
	fail=1
fi

# Nothing cites a working document that is not in this repository (a review,
# a ruling, a list of open points, a memo, a plan). What a comment needs to
# say is the fact and the public document's section.
# A ruling's label is one character or letters and digits with at least one
# digit (R1, T12), so that a word after "ruling" in prose is not taken for one.
# A working file is also named by its ending: -fixes.md, -review.md,
# -rulings.md, -memo.md.
# Files not yet added to git are searched too, so a new file cannot slip by.
internal="$(git grep --untracked -nIiE \
	'open point [0-9]|\bruling(s)? ([A-Z0-9]|[A-Z]*[0-9][A-Z0-9]*)\b|\brulings of\b|\b(contract )?memo\b|\bfix list\b|decisions\.md|STATE\.md|nfc-reference|-(fixes|review|rulings|memo)\.md\b' \
	-- . ':!scripts/check_gates.sh' 2>/dev/null || true)"
if [ -n "$internal" ]; then
	echo "sources: a citation of a working document that is not in the repository" >&2
	echo "$internal" | sed 's/^/  /' >&2
	fail=1
fi

# Nor does a comment of the stack or of its tests speak of a ruling, a fix
# list or a contract memo at all, with or without a label after the word:
# those are working documents, and the comment states the fact and the
# public document's section instead. "Ruling out" (excluding) is not one.
# Only text after a comment leader is searched, as below.
working="$(git grep --untracked -nIiE \
	'(/\*|//|^[[:space:]]*\*|#).*(\brulings?([[:space:]]+([^o[:space:]]|o[^u]|ou[^t])|[^[:alpha:][:space:]]|$)|\bfix list\b|\bcontract memo\b)' \
	-- drivers dts include samples subsys tests 2>/dev/null || true)"
if [ -n "$working" ]; then
	echo "sources: a ruling, fix list or contract memo named in a comment" >&2
	echo "$working" | sed 's/^/  /' >&2
	fail=1
fi

# Nor does a comment name a change by its working label ("before c1", "as
# c1 changes it"): before, after, since, by, in or as, then one or two lower
# case letters and one or more digits. Say what the change did instead. Only text
# after a comment leader (/*, //, a leading *, #) is searched. Not matched:
# the bit names b1 to b8 (Digital Protocol numbers bits that way), section
# numbers such as s2.2, and labels in upper case, which here are hex bytes
# and register fields (C2, E1, SW1).
label="$(git grep --untracked -nIE \
	'(/\*|//|^[[:space:]]*\*|#).*\b([Bb]efore|[Aa]fter|[Ss]ince|[Bb]y|[Ii]n|[Aa]s)[[:space:]]+([a-z][a-z][0-9]+|[ac-z][0-9]+|b([09]|[0-9][0-9]+))([^[:alnum:]_.]|\.([^0-9]|$)|$)' \
	-- . ':!scripts/check_gates.sh' 2>/dev/null || true)"
if [ -n "$label" ]; then
	echo "sources: a change named by its working label in a comment" >&2
	echo "$label" | sed 's/^/  /' >&2
	fail=1
fi

# Nor does a comment name a review finding or a list item of a working
# document: a finding label of two or three capitals, a hyphen, a capital
# and digits (LR-R1, LR-N6), or the words "close list" or "review item"
# ("fix list" is caught anywhere by the rule above), or a label of one to
# three capitals and digits after "per", "item" or "see" (per R1, item I1). Only text after a
# comment leader is searched, as above. Not matched: a finding label without
# the hyphen (D6, R2), which here cannot be told from a register field or a
# hex byte, and a phrase split across lines.
finding="$(git grep --untracked -nIE \
	'(/\*|//|^[[:space:]]*\*|#).*(\b[A-Z]{2,3}-[A-Z][0-9]+\b|\b[Cc]lose list\b|\b[Rr]eview item|\b([Pp]er|[Ii]tems?|[Ss]ee)[[:space:]]+[A-Z]{1,3}[0-9]+\b)' \
	-- . ':!scripts/check_gates.sh' 2>/dev/null || true)"
if [ -n "$finding" ]; then
	echo "sources: a review finding or working list item named in a comment" >&2
	echo "$finding" | sed 's/^/  /' >&2
	fail=1
fi

# Every feature that can be switched off has a scenario that builds without
# it: each bool option with a prompt appears as CONFIG_<name>=n in a
# testcase.yaml or sample.yaml. Exempt, with the reason:
#   NFC_STACK                 the module's own switch; without it there is nothing to build
#   NFC_STACK_ST25R3916       follows the devicetree; suites without a chip node build without it
#   NFC_STACK_ST25R3916_EMUL  off only on a real board, which Twister on the qemu boards cannot build
kconfig_exempt=' NFC_STACK NFC_STACK_ST25R3916 NFC_STACK_ST25R3916_EMUL '
# Options: every "config" or "menuconfig" of type bool or tristate that has a
# prompt, on the type line or on a "prompt" line, in any Kconfig file outside
# tests/ and samples/.
# (A read loop, not mapfile: the bash macOS ships is 3.2, which has none.)
kconfig_files=()
while IFS= read -r f; do
	kconfig_files+=("$f")
done < <(find . \( -path ./tests -o -path ./samples -o -name .git \) -prune \
	-o -type f -name 'Kconfig*' -print)
kconfig_syms="$(awk '
	function flush() { if (sym != "" && sw && prompt) print sym; sym = ""; sw = 0; prompt = 0 }
	FNR == 1 { flush() }
	/^[[:space:]]*(menu)?config[[:space:]]/ { flush(); sym = $2; next }
	/^[[:space:]]+(bool|tristate)([[:space:]]|$)/ { sw = 1; if ($0 ~ /"/) prompt = 1; next }
	/^[[:space:]]+prompt[[:space:]]/ { prompt = 1 }
	END { flush() }' "${kconfig_files[@]}")"
# A parse that finds nothing, or not the module's own switch, is a failure
# of this check, not a pass.
if ! grep -qx 'NFC_STACK' <<<"$kconfig_syms"; then
	echo "kconfig: could not read the options from the Kconfig files" >&2
	fail=1
fi
while IFS= read -r sym; do
	case "$kconfig_exempt" in
	*" $sym "*) continue ;;
	esac
	# A scenario: a list entry of extra_configs, or a -D argument. A comment
	# that names the option is not one.
	if ! grep -rqsE --include=testcase.yaml --include=sample.yaml \
		"^[[:space:]]*-[[:space:]]*(-D)?CONFIG_${sym}=n[[:space:]]*\$|^[^#]*-DCONFIG_${sym}=n([[:space:]\"']|\$)" \
		tests samples; then
		echo "kconfig: no test or sample scenario builds with CONFIG_${sym}=n" >&2
		fail=1
	fi
done <<<"$kconfig_syms"

if [ "$fail" -ne 0 ]; then
	exit 1
fi
echo "gates: layering, memory, Kconfig and citation checks passed"

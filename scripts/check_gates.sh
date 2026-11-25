#!/usr/bin/env bash
# Copyright (c) 2026 zephyr-nfc-stack contributors
# SPDX-License-Identifier: Apache-2.0
# Sources: none
#
# Checks the gates of CONTRIBUTING.md that a script can check: which part of the
# tree may include which, that the stack names no card family, that nothing
# allocates from a heap, that every
# feature that can be switched off has a scenario that builds without it, and
# that nothing cites a working document from outside the repository or
# names a change by its working label; and that the public API (headers and
# Kconfig symbols) is the one doc/api-symbols.txt freezes (scripts/check_api.py).
#
#   scripts/check_gates.sh              the gates, on this tree
#   scripts/check_gates.sh --self-test  plants one violation per gate in a
#                                       scratch copy of this tree (under
#                                       $TMPDIR) and fails if a gate does not
#                                       report it
#
# The patterns are POSIX extended expressions with POSIX character classes
# only: the grep and git grep of some hosts (macOS) do not know \b, \s, \w or
# \d, and a pattern that uses them there matches nothing and passes. A word
# boundary is written out: (^|[^[:alnum:]_]) before a word, ([^[:alnum:]_]|$)
# after it, and (.*[^[:alnum:]_])? after a comment leader, which itself ends
# in a character that is not part of a word.

set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$root"
fail=0

# search <git grep arguments>...: git grep, where finding nothing (status 1) is
# a pass and any other failure is a failure of the check, not a pass.
search() {
	local rc=0
	git grep "$@" || rc=$?
	if [ "$rc" -gt 1 ]; then
		echo "gates: git grep failed with status $rc" >&2
		return 1
	fi
	return 0
}

# self_test: copies the files of this tree (those in git and the new ones git
# does not ignore) to a scratch directory, plants one violation per gate there,
# runs the gates on the copy and checks that each gate lists its planted line
# under its own heading. Violations already in the tree do not matter here.
self_test() {
	local scratch tree chip f n planted=0 caught=0 rc=0
	scratch="$(mktemp -d "${TMPDIR:-/tmp}/check_gates.XXXXXX")"
	# shellcheck disable=SC2064
	trap "rm -rf '$scratch'" EXIT
	tree="$scratch/tree"
	mkdir -p "$tree"
	while IFS= read -r -d '' f; do
		if [ -f "$f" ]; then
			mkdir -p "$tree/$(dirname "$f")"
			cp -p "$f" "$tree/$f"
		fi
	done < <(git ls-files -z -co --exclude-standard)
	git -C "$tree" init -q

	chip=""
	for f in drivers/nfc/*/; do
		if [ -d "$f" ]; then
			chip="$(basename "$f")"
			break
		fi
	done
	if [ -z "$chip" ]; then
		echo "gates: self-test: no chip layer under drivers/nfc to plant against" >&2
		return 1
	fi

	# plant <heading the gate prints> <file> <line>: appends <line> to <file>
	# in the copy and records where the gate must report it.
	local expect="$scratch/expected"
	: >"$expect"
	plant() {
		mkdir -p "$tree/$(dirname "$2")"
		printf '%s\n' "$3" >>"$tree/$2"
		n="$(wc -l <"$tree/$2")"
		printf '%s\t%s:%d:\n' "$1" "$2" "$n" >>"$expect"
	}
	plant "layering: selftest_chip includes a header of $chip" \
		drivers/nfc/selftest_chip/selftest_other.c "#include \"$chip/selftest.h\""
	plant "layering: a chip layer includes the stack's API or the backend interface" \
		drivers/nfc/selftest_chip/selftest_up.c '#include <nfc_stack/stack.h>'
	plant "layering: code above the backend interface includes a chip header" \
		subsys/nfc_stack/core/selftest_chip.c '#include <drivers/selftest.h>'
	plant "layering: a tag layer includes a backend's internals" \
		subsys/nfc_stack/tag/selftest_backend.c '#include "backend/selftest/selftest.h"'
	plant "layering: the NDEF codec includes the stack, a tag layer or a backend" \
		subsys/nfc_stack/ndef/selftest_tag.c '#include "tag/t2t.h"'
	plant "layering: a public header includes a private one" \
		include/nfc_stack/ndef.h '#include "selftest_priv.h"'
	plant "layering: rf.h or a chip header includes stack.h" \
		include/nfc_stack/rf.h '#include <nfc_stack/stack.h>'
	plant "layering: rf.h or a chip header includes stack.h" \
		include/nfc_stack/drivers/selftest.h '#include <nfc_stack/stack.h>'
	plant "layering: the core includes a tag header or a card-emulation header other than ce_engine.h" \
		subsys/nfc_stack/core/selftest_ce.c '#include "ce_t4t.h"'
	plant "layering: the core includes a tag header or a card-emulation header other than ce_engine.h" \
		subsys/nfc_stack/core/selftest_tag.c '#include "t2t.h"'
	plant "layering: the core includes a tag header or a card-emulation header other than ce_engine.h" \
		subsys/nfc_stack/core/rw.c '#include "ce_t2t.h"'
	plant "layering: a file outside the stack, the chip layers and the tests includes compat.h" \
		samples/selftest/src/main.c '#include <nfc_stack/compat.h>'
	plant "memory: heap call" \
		subsys/nfc_stack/core/selftest_heap.c 'static void *p(void) { return malloc(4); }'
	plant "sources: a citation of a working document that is not in the repository" \
		subsys/nfc_stack/core/selftest_cite.c '/* As the contract memo says. */'
	plant "sources: a ruling, fix list or contract memo named in a comment" \
		subsys/nfc_stack/core/selftest_ruling.c '//ruling: keep it.'
	plant "sources: a change named by its working label in a comment" \
		subsys/nfc_stack/core/selftest_label.c '/* The behaviour before c1. */'
	plant "sources: a review finding or working list item named in a comment" \
		subsys/nfc_stack/core/selftest_finding.c '/* Closes LR-R1. */'
	plant "layering: code under subsys/nfc_stack includes a chip-specific public header" \
		subsys/nfc_stack/backend/selftest/selftest_drv.c '#include <nfc_stack/drivers/selftest.h>'
	plant "layering: code under subsys/nfc_stack includes a chip-specific public header" \
		subsys/nfc_stack/backend/selftest/selftest_file.c "#include \"drivers/nfc/$chip/${chip}_priv.h\""
	plant "layering: code under subsys/nfc_stack includes a chip-specific public header" \
		subsys/nfc_stack/rf/rf_selftest.c "#include <nfc_stack/drivers/$chip.h>"
	plant "layering: code under subsys/nfc_stack includes a chip-specific public header" \
		"subsys/nfc_stack/rf/rf_${chip}_selftest.c" "#include <nfc_stack/drivers/$chip.h>"
	plant "layering: code under subsys/nfc_stack includes a chip-specific public header" \
		"subsys/nfc_stack/rf/rf_$chip.h" "#include <nfc_stack/drivers/$chip.h>"
	plant "layering: code under subsys/nfc_stack includes a chip-specific public header" \
		subsys/nfc_stack/backend/digital/selftest_digital.c '#include <nfc_stack/drivers/st25r3916.h>'
	plant "layering: code under subsys/nfc_stack includes a chip-specific public header" \
		subsys/nfc_stack/backend/digital/digital_nfca.c '#include <nfc_stack/drivers/st25r3916.h>'
	plant "families: a card-family word in the stack, its public headers or its tests" \
		subsys/nfc_stack/core/selftest_family.c '/* Reads a DESFire card. */'
	plant "layering: the ST25R3916 poll frames called outside its radio provider" \
		subsys/nfc_stack/backend/digital/selftest_poll.c 'int f(void) { return st25r3916_poll_setup(0, 0); }'
	plant "layering: the NCI core names a chip" \
		subsys/nfc_stack/nci/selftest_chip.c '/* Written for an NXP controller. */'
	printf 'config NFC_STACK_SELFTEST\n\tbool "Self-test option"\n' >"$tree/Kconfig.selftest"
	printf '%s\t\n' "kconfig: no test or sample scenario builds with CONFIG_NFC_STACK_SELFTEST=n" >>"$expect"
	printf '%s\n' 'int nfcs_selftest_api(void);' >>"$tree/include/nfc_stack/types.h"
	printf '%s\t%s\n' "api: the public headers or Kconfig symbols differ from doc/api-symbols.txt" \
		"+ func nfcs_selftest_api include/nfc_stack/types.h" >>"$expect"

	bash "$tree/scripts/check_gates.sh" >"$scratch/stdout" 2>"$scratch/stderr" || rc=$?
	if [ "$rc" -ne 1 ]; then
		echo "gates: self-test: the gates exited with $rc on the planted copy, not 1" >&2
		sed 's/^/  /' "$scratch/stderr" >&2
		return 1
	fi
	# One line per reported hit: the heading it was listed under, a tab, the hit.
	# A heading without hits below it (the Kconfig gate) stands for itself.
	awk '/^  / { print head "\t" substr($0, 3); next }
		{ head = $0; print head "\t" }' "$scratch/stderr" >"$scratch/reported"
	while IFS="$(printf '\t')" read -r head where; do
		planted=$((planted + 1))
		if awk -F '\t' -v h="$head" -v w="$where" \
			'$1 == h && substr($2, 1, length(w)) == w { found = 1 } END { exit !found }' \
			"$scratch/reported"; then
			caught=$((caught + 1))
		else
			echo "gates: self-test: not caught: ${where:-(no hit)} under \"$head\"" >&2
		fi
	done <"$expect"
	if [ "$caught" -ne "$planted" ]; then
		echo "gates: self-test: $caught of $planted planted violations caught" >&2
		return 1
	fi
	echo "gates: self-test: $caught of $planted planted violations caught"
}

case "${1:-}" in
"") ;;
--self-test)
	self_test
	exit
	;;
*)
	echo "usage: $0 [--self-test]" >&2
	exit 2
	;;
esac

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
	'nfc_stack/(stack|rw|xfer|rf|ce)\.h|rf_provider\.h|backend\.h|stack_priv\.h' drivers/nfc

# The core, the tag layers and the codec reach a chip only through a backend.
chip_pattern="$(IFS='|'; echo "${chips[*]}")"
forbid "code above the backend interface includes a chip header" \
	"${chip_pattern}|drivers/" \
	subsys/nfc_stack/core subsys/nfc_stack/tag subsys/nfc_stack/ce subsys/nfc_stack/ndef

# Nothing under subsys/nfc_stack/ includes a chip header: a chip's public
# header <nfc_stack/drivers/...>, a file under drivers/, or a chip's own file
# by its name (<chip>.h, <chip>_*.h). The one exemption is exact, file by
# file, never a directory:
#   subsys/nfc_stack/rf/rf_<chip>.c  a radio provider, whose one job is to put
#       its chip behind rf.h; it may include <nfc_stack/drivers/<chip>.h>, the
#       header of the chip its file name gives, and no other chip header.
# The host provider (backend/digital/) runs over rf.h and includes none.
# subsys/nfc_stack/backend/nci_dt.c and digital_dt.c, which define the
# backends of the chip nodes, name their chips by compatible only and need
# none.
chip_hdr=""
while IFS= read -r hit; do
	hit_file="${hit%%:*}"
	hit_text="${hit#*:}"
	hit_text="${hit_text#*:}"
	inc="$(sed -E 's/^[[:space:]]*#[[:space:]]*include[[:space:]]*[<"]([^>"]*).*/\1/' <<<"$hit_text")"
	if ! [[ "$inc" =~ ^(nfc_stack/)?drivers/|/drivers/nfc/ ]] &&
		! [[ "${inc##*/}" =~ ^(${chip_pattern})[_.] ]]; then
		continue
	fi
	if [[ "$hit_file" =~ ^subsys/nfc_stack/rf/rf_([a-z0-9]+)\.c$ ]] &&
		[ "$inc" = "nfc_stack/drivers/${BASH_REMATCH[1]}.h" ]; then
		continue
	fi
	chip_hdr+="$hit"$'\n'
done < <(grep -rnE --include='*.c' --include='*.h' \
	'^[[:space:]]*#[[:space:]]*include[[:space:]]*[<"]' subsys/nfc_stack 2>/dev/null || true)
if [ -n "$chip_hdr" ]; then
	echo "layering: code under subsys/nfc_stack includes a chip-specific public header" >&2
	printf '%s' "$chip_hdr" | sed 's/^/  /' >&2
	fail=1
fi

# The ST25R3916 chip layer's NFC-B, NFC-F and NFC-V reader frames are a
# chip-layer API: only the chip's radio provider calls them, besides the
# chip layer itself and its own tests.
poll_api="$(grep -rnE --include='*.c' --include='*.h' \
	'st25r3916_poll_(setup|transceive)[[:space:]]*\(' subsys samples tests drivers 2>/dev/null |
	grep -vE '^(drivers/nfc/st25r3916/|subsys/nfc_stack/rf/rf_st25r3916\.c:|tests/drivers/st25r3916/)' ||
	true)"
if [ -n "$poll_api" ]; then
	echo "layering: the ST25R3916 poll frames called outside its radio provider" >&2
	echo "$poll_api" | sed 's/^/  /' >&2
	fail=1
fi

# The NCI core names no chip, in code, comments, Kconfig or Sources lines.
nci_chip="$(grep -rniE "${chip_pattern}|nxp|pn71[0-9]{2}|um11495" subsys/nfc_stack/nci 2>/dev/null || true)"
if [ -n "$nci_chip" ]; then
	echo "layering: the NCI core names a chip" >&2
	echo "$nci_chip" | sed 's/^/  /' >&2
	fail=1
fi

# The radio interface and the chip headers stand below the stack: they include
# no stack.h. What they share with it (the technologies, the name of a radio)
# is in <nfc_stack/types.h>.
forbid "rf.h or a chip header includes stack.h" \
	'nfc_stack/stack\.h|(^|/)stack\.h' \
	include/nfc_stack/rf.h include/nfc_stack/drivers

# The core reaches card emulation through ce/ce_engine.h only, and holds no
# tag header and no other header of ce/. One exemption, exact, file by file:
#   subsys/nfc_stack/core/rw.c  the reader/writer path, whose job is to call the
#       tag layers; it may include t2t.h, t4t.h and t5t.h, and nothing else of
#       tag/ or ce/ (no interface header stands between it and the tag layers).
core_up=""
while IFS= read -r hit; do
	hit_file="${hit%%:*}"
	hit_text="${hit#*:}"
	hit_text="${hit_text#*:}"
	inc="$(sed -E 's/^[[:space:]]*#[[:space:]]*include[[:space:]]*[<"]([^>"]*).*/\1/' <<<"$hit_text")"
	base="${inc##*/}"
	if [ "$base" = "ce_engine.h" ]; then
		continue
	fi
	if ! [[ "$base" =~ ^ce_.*\.h$ ]] && ! [[ "$base" =~ ^t[0-9]+t\.h$ ]] &&
		! [[ "$inc" =~ (^|/)(tag|ce)/ ]]; then
		continue
	fi
	if [ "$hit_file" = "subsys/nfc_stack/core/rw.c" ] && [[ "$base" =~ ^t(2|4|5)t\.h$ ]]; then
		continue
	fi
	core_up+="$hit"$'\n'
done < <(grep -rnE --include='*.c' --include='*.h' \
	'^[[:space:]]*#[[:space:]]*include[[:space:]]*[<"]' subsys/nfc_stack/core 2>/dev/null || true)
if [ -n "$core_up" ]; then
	echo "layering: the core includes a tag header or a card-emulation header other than ce_engine.h" >&2
	printf '%s' "$core_up" | sed 's/^/  /' >&2
	fail=1
fi

# compat.h is internal: only the stack, the chip layers and the tests include it.
compat_users=""
if ! compat_users="$(search --untracked -nIE \
	'^[[:space:]]*#[[:space:]]*include[[:space:]]*[<"][^>"]*compat\.h' \
	-- . ':!include/nfc_stack' ':!subsys/nfc_stack' ':!drivers/nfc' ':!tests' ':!scripts/check_gates.sh')"; then
	fail=1
fi
if [ -n "$compat_users" ]; then
	echo "layering: a file outside the stack, the chip layers and the tests includes compat.h" >&2
	echo "$compat_users" | sed 's/^/  /' >&2
	fail=1
fi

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
	include/nfc_stack/ce.h include/nfc_stack/ndef.h include/nfc_stack/ndef_wkt.h \
	include/nfc_stack/types.h include/nfc_stack/rf.h

# Static allocation only.
heap="$(grep -rnE --include='*.c' --include='*.h' \
	'(^|[^[:alnum:]_])(k_malloc|k_calloc|k_realloc|k_free|k_heap_alloc|k_heap_free|malloc|calloc|realloc|free)\(' \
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
internal=""
if ! internal="$(search --untracked -nIiE \
	'open point [0-9]|(^|[^[:alnum:]_])ruling(s)? ([A-Z0-9]|[A-Z]*[0-9][A-Z0-9]*)([^[:alnum:]_]|$)|(^|[^[:alnum:]_])rulings of([^[:alnum:]_]|$)|(^|[^[:alnum:]_])(contract )?memo([^[:alnum:]_]|$)|(^|[^[:alnum:]_])fix list([^[:alnum:]_]|$)|decisions\.md|STATE\.md|nfc-reference|-(fixes|review|rulings|memo)\.md([^[:alnum:]_]|$)' \
	-- . ':!scripts/check_gates.sh')"; then
	fail=1
fi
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
working=""
if ! working="$(search --untracked -nIiE \
	'(/\*|//|^[[:space:]]*\*|#)(.*[^[:alnum:]_])?(rulings?([[:space:]]+([^o[:space:]]|o[^u]|ou[^t])|[^[:alpha:][:space:]]|$)|fix list([^[:alnum:]_]|$)|contract memo([^[:alnum:]_]|$))' \
	-- drivers dts include samples subsys tests)"; then
	fail=1
fi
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
label=""
if ! label="$(search --untracked -nIE \
	'(/\*|//|^[[:space:]]*\*|#)(.*[^[:alnum:]_])?([Bb]efore|[Aa]fter|[Ss]ince|[Bb]y|[Ii]n|[Aa]s)[[:space:]]+([a-z][a-z][0-9]+|[ac-z][0-9]+|b([09]|[0-9][0-9]+))([^[:alnum:]_.]|\.([^0-9]|$)|$)' \
	-- . ':!scripts/check_gates.sh')"; then
	fail=1
fi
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
finding=""
if ! finding="$(search --untracked -nIE \
	'(/\*|//|^[[:space:]]*\*|#)(.*[^[:alnum:]_])?([A-Z]{2,3}-[A-Z][0-9]+([^[:alnum:]_]|$)|[Cc]lose list([^[:alnum:]_]|$)|[Rr]eview item|([Pp]er|[Ii]tems?|[Ss]ee)[[:space:]]+[A-Z]{1,3}[0-9]+([^[:alnum:]_]|$))' \
	-- . ':!scripts/check_gates.sh')"; then
	fail=1
fi
if [ -n "$finding" ]; then
	echo "sources: a review finding or working list item named in a comment" >&2
	echo "$finding" | sed 's/^/  /' >&2
	fail=1
fi

# Card families are the application's: the stack offers chip capabilities
# only. No file of the stack's public headers (except the chip-specific
# include/nfc_stack/drivers/, where a chip's own interface may say which
# card type its vendor documents it for), of subsys/, or of tests/ (except
# tests/drivers/, the chips' own suites) names one as a whole word, in any
# case: mifare (which covers "mifare classic"; "classic" alone is a plain
# word), desfire, crypto1, ntag. Files not yet added to git are searched too.
family=""
if ! family="$(search --untracked -nIiE \
	'(^|[^[:alnum:]_])(mifare|desfire|crypto1|ntag)([^[:alnum:]_]|$)' \
	-- include/nfc_stack subsys tests ':!include/nfc_stack/drivers' ':!tests/drivers')"; then
	fail=1
fi
if [ -n "$family" ]; then
	echo "families: a card-family word in the stack, its public headers or its tests" >&2
	echo "$family" | sed 's/^/  /' >&2
	fail=1
fi

# Every feature that can be switched off has a scenario that builds without
# it: each bool option with a prompt appears as CONFIG_<name>=n in a
# testcase.yaml or sample.yaml. Exempt, with the reason:
#   NFC_STACK                 the module's own switch; without it there is nothing to build
#   NFC_STACK_ST25R3916       follows the devicetree; suites without a chip node build without it
#   NFC_STACK_ST25R3916_EMUL  off only on a real board, which Twister on the qemu boards cannot build
#   NFC_STACK_NFCT_MODEL      off only on a Nordic SoC, which Twister on the qemu boards cannot build
#   NFC_STACK_PN7160          follows the devicetree; suites without a chip node build without it
#   NFC_STACK_PN7160_EMUL     off only on a real board, as NFC_STACK_ST25R3916_EMUL
#   NFC_STACK_NCI             selected by an NCI chip part; builds without a chip node have none
#   NFC_STACK_SKELFE, NFC_STACK_SKELNCI
#                             the skeleton chips (doc/porting.md); follow the devicetree, as above
#   NFC_STACK_SKELFE_EMUL, NFC_STACK_SKELNCI_EMUL
#                             their emulators; off only on a real board, as above
kconfig_exempt=' NFC_STACK NFC_STACK_ST25R3916 NFC_STACK_ST25R3916_EMUL NFC_STACK_NFCT_MODEL NFC_STACK_PN7160 NFC_STACK_PN7160_EMUL NFC_STACK_NCI NFC_STACK_SKELFE NFC_STACK_SKELFE_EMUL NFC_STACK_SKELNCI NFC_STACK_SKELNCI_EMUL '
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

# The public API: the functions, types, enumerators and macros of the public
# headers and the NFC_STACK Kconfig symbols are those of doc/api-symbols.txt.
# scripts/check_api.py prints what differs; --update refreshes the snapshot.
api_rc=0
api_out="$(python3 scripts/check_api.py 2>&1)" || api_rc=$?
if [ "$api_rc" -ne 0 ]; then
	echo "api: the public headers or Kconfig symbols differ from doc/api-symbols.txt" >&2
	echo "$api_out" | sed 's/^/  /' >&2
	fail=1
fi

if [ "$fail" -ne 0 ]; then
	exit 1
fi
echo "gates: layering, memory, Kconfig and citation checks passed"

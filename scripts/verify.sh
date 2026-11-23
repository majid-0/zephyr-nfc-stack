#!/usr/bin/env bash
# Copyright (c) 2026 zephyr-nfc-stack contributors
# SPDX-License-Identifier: Apache-2.0
# Sources: none
#
# The one check a change has to pass. It prints one line per check and, for
# each configuration that failed, how many cases failed and the first three;
# every failing case goes to failed-cases.txt beside the log.
#
#   scripts/verify.sh [--rev <commit>] [--coverage]
#       The whole check on a clean checkout of <commit> (default HEAD), so a
#       file that was never added to git fails the build. It runs:
#         scripts/check_gates.sh --self-test (first: a gate that cannot catch
#                 the violation it plants would pass on anything)
#         west twister -T tests -T samples -p qemu_cortex_m3 -p mps2/an385 -c \
#                 -x CONFIG_COMPILER_WARNINGS_AS_ERRORS=y
#         scripts/check_headers.sh
#         scripts/check_gates.sh
#         clang-format --dry-run --style=file:$ZEPHYR_BASE/.clang-format
#         (cd $ZEPHYR_BASE && scripts/checkpatch.pl --no-tree -f <file>)
#       the last two on every .c and .h file in git (with --scope, also on
#       new files not yet added).
#
#   scripts/verify.sh --scope <dir> [--scope <dir>...] [--coverage]
#       The same checks in the tree you are working in, with Twister limited
#       to the suites under the given directories and building incrementally.
#       For work in progress; it does not replace the whole check.
#
#   --coverage  builds with coverage and lists, per source file of the stack
#               and the chip layers, the lines that no test ran. The gate run
#               is the one without it.
#
# ZEPHYR_BASE must point at the Zephyr tree. When west is not on the PATH,
# the Python virtual environment at $ZEPHYR_BASE/../.venv is used when it
# exists.
# Output goes under $VERIFY_OUT (default: ${TMPDIR:-/tmp}/nfcs-verify).

set -uo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
rev=HEAD
coverage=0
scopes=()

while [ $# -gt 0 ]; do
	case "$1" in
	--rev)
		rev="${2:?--rev needs a commit}"
		shift 2
		;;
	--scope)
		scopes+=("${2:?--scope needs a directory}")
		shift 2
		;;
	--coverage)
		coverage=1
		shift
		;;
	*)
		echo "usage: $0 [--rev <commit>] [--scope <dir>...] [--coverage]" >&2
		exit 2
		;;
	esac
done

if [ -z "${ZEPHYR_BASE:-}" ] || [ ! -d "$ZEPHYR_BASE" ]; then
	echo "verify: set ZEPHYR_BASE to the Zephyr tree" >&2
	exit 2
fi
if ! command -v west >/dev/null 2>&1 && [ -f "$ZEPHYR_BASE/../.venv/bin/activate" ]; then
	# shellcheck disable=SC1091
	source "$ZEPHYR_BASE/../.venv/bin/activate"
fi

# One output directory per tree, so two worktrees do not share a build.
out="${VERIFY_OUT:-${TMPDIR:-/tmp}/nfcs-verify}/$(basename "$root")-$(cksum <<<"$root" | cut -d' ' -f1)"
mkdir -p "$out"
log="$out/verify.log"
: >"$log"

if [ "${#scopes[@]}" -eq 0 ]; then
	# A clean checkout: only what is in git.
	src="$out/src"
	rm -rf "$src"
	if ! git clone -q "$root" "$src" >>"$log" 2>&1 ||
		! git -C "$src" checkout -q --detach "$(git -C "$root" rev-parse "$rev")" >>"$log" 2>&1; then
		echo "verify: cannot check out $rev (see $log)" >&2
		exit 2
	fi
	what="$(git -C "$src" rev-parse --short HEAD), clean checkout"
	twister_dirs=(-T "$src/tests" -T "$src/samples")
	twister_out="$out/twister-clean"
	twister_mode=(-c)
else
	src="$root"
	what="working tree, scope ${scopes[*]}"
	twister_dirs=()
	for d in "${scopes[@]}"; do
		twister_dirs+=(-T "$src/$d")
	done
	twister_out="$out/twister-scope"
	twister_mode=(-n)
fi
if [ "$coverage" -eq 1 ]; then
	# A coverage build is a different build; it gets its own directory.
	twister_out="$twister_out-cov"
	twister_mode+=(--coverage --coverage-tool gcovr --coverage-formats txt --coverage-basedir "$src")
fi

# The boards Twister runs on: QEMU emulations of Cortex-M3 boards, which this
# host can build and run (native_sim cannot be built on macOS). Each suite's
# testcase.yaml or sample.yaml names which of the two it runs on.
platforms=(-p qemu_cortex_m3 -p mps2/an385)

fail=0
result() { # result <name> <status> [<detail>]
	printf '%-13s %s%s\n' "$1" "$2" "${3:+  $3}"
	if [ "$2" = FAIL ]; then
		fail=1
	fi
}

echo "verify: $what"

# The gates' self-test, from the tree under test, before anything else. Its
# scratch copy goes under the output directory.
if TMPDIR="$out" "$src/scripts/check_gates.sh" --self-test >>"$log" 2>&1; then
	result gate-selftest PASS
else
	result gate-selftest FAIL "$(tail -n 1 "$log")"
fi

# Twister
(cd "$ZEPHYR_BASE/.." && west twister "${twister_dirs[@]}" "${platforms[@]}" "${twister_mode[@]}" \
	-x CONFIG_COMPILER_WARNINGS_AS_ERRORS=y -O "$twister_out") >>"$log" 2>&1
twister_rc=$?
summary="$(python3 - "$twister_out/twister.json" "$out/failed-cases.txt" <<'EOF'
import json
import sys

try:
    suites = json.load(open(sys.argv[1]))["testsuites"]
except (OSError, ValueError, KeyError):
    print("no report")
    sys.exit(0)
bad = []
failed = []
cases = passed = 0
for s in suites:
    if s.get("status") in ("failed", "error"):
        names = [c["identifier"] for c in s.get("testcases", [])
                 if c.get("status") in ("failed", "error", "blocked")]
        failed += [s["name"] + " " + n for n in names]
        bad.append(s["name"] + (f": {len(names)} cases, first " + ", ".join(names[:3])
                                if names else ": did not build or run"))
    for c in s.get("testcases", []):
        if c.get("status") in ("passed", "failed", "error", "blocked"):
            cases += 1
            passed += c["status"] == "passed"
with open(sys.argv[2], "w") as f:
    f.write("".join(n + "\n" for n in failed))
print(f"{passed} of {cases} cases passed in {len(suites)} configurations"
      + (f"; every failing case is listed in {sys.argv[2]}" if failed else ""))
for b in bad[:8]:
    print("  " + b)
if len(bad) > 8:
    print(f"  and {len(bad) - 8} more")
EOF
)"
if [ "$twister_rc" -eq 0 ]; then
	result twister PASS "$(head -n 1 <<<"$summary")"
else
	result twister FAIL "$(head -n 1 <<<"$summary")"
	tail -n +2 <<<"$summary"
fi

# The two gate scripts, from the tree under test.
for script in check_headers check_gates; do
	if "$src/scripts/$script.sh" >>"$log" 2>&1; then
		result "$script" PASS
	else
		result "$script" FAIL "$(grep -v '^headers: checked' "$log" | tail -n 1)"
	fi
done

# Format and style, on every C file in git and, in a working tree, on the
# new ones git does not know yet.
# (A read loop, not mapfile: the bash macOS ships is 3.2, which has none.)
cfiles=()
while IFS= read -r f; do
	cfiles+=("$f")
done < <(git -C "$src" ls-files -co --exclude-standard '*.c' '*.h' | sed "s#^#$src/#")

# clang-format is pinned: versions disagree on macro initialisers and line
# wrapping, so any other version is a failure, as is a missing one. Set
# CLANG_FORMAT to the binary if the pinned version is not first on the PATH
# (pip install clang-format==23.1.5).
CLANG_FORMAT="${CLANG_FORMAT:-clang-format}"
CLANG_FORMAT_VERSION="23.1.5"
if ! command -v "$CLANG_FORMAT" >/dev/null 2>&1; then
	result clang-format FAIL "$CLANG_FORMAT not found"
elif ! "$CLANG_FORMAT" --version 2>/dev/null | grep -q "version $CLANG_FORMAT_VERSION"; then
	result clang-format FAIL "need version $CLANG_FORMAT_VERSION, found: $("$CLANG_FORMAT" --version 2>&1 | head -1)"
else
	"$CLANG_FORMAT" --version >>"$log" 2>&1
	fmt="$("$CLANG_FORMAT" --dry-run --style="file:$ZEPHYR_BASE/.clang-format" "${cfiles[@]}" 2>&1 |
		grep 'warning:' | cut -d: -f1 | sort -u)"
	echo "$fmt" >>"$log"
	if [ -z "$fmt" ]; then
		result clang-format PASS
	else
		result clang-format FAIL "$(wc -l <<<"$fmt") files, first: ${fmt%%$'\n'*}"
	fi
fi

style="$(cd "$ZEPHYR_BASE" && printf '%s\0' "${cfiles[@]}" |
	xargs -0 -n 8 -P 4 scripts/checkpatch.pl --no-tree --terse -f 2>&1 |
	grep -E ': (ERROR|WARNING):')"
echo "$style" >>"$log"
if [ -z "$style" ]; then
	result checkpatch PASS
else
	result checkpatch FAIL "$(wc -l <<<"$style") lines, first: ${style%%$'\n'*}"
fi

# Lines no test ran, per file of the stack and the chip layers.
if [ "$coverage" -eq 1 ]; then
	python3 - "$twister_out/coverage.json" "$src" "$out/never-run.txt" <<'EOF'
import json
import os
import sys

report, src, listing = sys.argv[1:4]
try:
    files = json.load(open(report))["files"]
except (OSError, ValueError, KeyError):
    print("coverage      FAIL  no report at " + report)
    sys.exit(0)
src = os.path.realpath(src)
rows = []
with open(listing, "w") as out:
    for f in files:
        path = os.path.realpath(os.path.join(src, f["file"]))
        rel = os.path.relpath(path, src)
        if not rel.startswith(("subsys/", "drivers/")):
            continue
        missed = [l["line_number"] for l in f["lines"]
                  if l["count"] == 0 and not l.get("gcovr/noncode")]
        if missed:
            rows.append((len(missed), rel))
            out.write(rel + ": " + " ".join(map(str, missed)) + "\n")
rows.sort(reverse=True)
total = sum(n for n, _ in rows)
print(f"coverage      {total} lines never run in {len(rows)} files; line numbers in {listing}")
for n, rel in rows[:6]:
    print(f"  {n:4d}  {rel}")
EOF
fi

echo "log: $log"
exit "$fail"

#!/usr/bin/env bash
# Copyright (c) 2026 zephyr-nfc-stack contributors
# SPDX-License-Identifier: Apache-2.0
# Sources: none
#
# Every source, build and configuration file starts with a copyright line, a
# licence identifier and a "Sources:" line that names the documents the file
# was written from. Markdown documents are checked too.

set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
fail=0
count=0

while IFS= read -r -d '' file; do
	count=$((count + 1))
	head="$(head -n 12 "$file")"
	for needle in 'Copyright' 'SPDX-License-Identifier:' 'Sources:'; do
		if ! grep -q -- "$needle" <<<"$head"; then
			echo "missing '$needle': ${file#"$root/"}" >&2
			fail=1
		fi
	done
done < <(find "$root" \
	\( -name .git -o -name 'build*' -o -name 'twister-out*' \) -prune -o \
	-type f \( -name '*.c' -o -name '*.h' -o -name '*.yaml' -o -name '*.yml' \
	-o -name '*.sh' -o -name '*.cmake' -o -name '*.conf' -o -name '*.overlay' \
	-o -name '*.dts' -o -name '*.dtsi' -o -name 'CMakeLists.txt' \
	-o -name '*.md' -o -name 'Kconfig' -o -name 'Kconfig.*' \) -print0)

echo "headers: checked $count files"
exit "$fail"

#!/usr/bin/env python3
# Copyright (c) 2026 zephyr-nfc-stack contributors
# SPDX-License-Identifier: Apache-2.0
# Sources: none
#
# Lists the public API of the stack and compares it with a frozen snapshot.
#
#   python3 scripts/check_api.py [--update] [--snapshot PATH]
#
# The API is every function, type (struct, union, enum, typedef), enumerator
# and macro that include/nfc_stack/*.h and include/nfc_stack/drivers/*.h
# declare outside "@cond INTERNAL_HIDDEN" ... "@endcond" blocks, and every
# NFC_STACK Kconfig symbol (config or menuconfig) of the Kconfig files outside
# tests/, samples/, hidden directories and build*/twister-out* directories.
# One entry per line: "<kind> <name> <file>", kind func, type, enumerator,
# macro or kconfig; sorted. Function parameters and struct members are not
# entries; include guards and file-scope macro invocations are not either.
#
#   (no option)   compare with the snapshot (default doc/api-symbols.txt).
#                 Prints "+ <entry>" for what is new, "- <entry>" for what is
#                 gone, then API=CHANGED and exits 1; or API=SAME and exits 0.
#   --update      rewrite the snapshot. Refused (exit 1) when it exists and the
#                 [Unreleased] section of CHANGELOG.md does not name, as a
#                 whole word, every added or removed symbol. The first
#                 snapshot is written without that check.
#   --snapshot P  use the snapshot file P instead of doc/api-symbols.txt.
#
# Exit 2: the headers cannot be read (for example an unclosed @cond).
# The repository root is that of this file, not the working directory.

import os
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
DEFAULT_SNAPSHOT = "doc/api-symbols.txt"
HEADER_DIRS = ("include/nfc_stack", "include/nfc_stack/drivers")
SNAPSHOT_HEADER = (
    "# Copyright (c) 2026 zephyr-nfc-stack contributors\n"
    "# SPDX-License-Identifier: Apache-2.0\n"
    "# Sources: none\n"
    "# Written by scripts/check_api.py --update; do not edit.\n"
)

COND_RE = re.compile(r"/\*[*!]?\s*@(end)?cond\b")
IDENT_RE = re.compile(r"^[A-Za-z_]\w*$")
TOKEN_RE = re.compile(
    r"[A-Za-z_]\w*"
    r"|\d[\w.]*"
    r'|"(?:\\.|[^"\\\n])*"'
    r"|'(?:\\.|[^'\\\n])*'"
    r"|\.\.\.|->|\S"
)
KEYWORDS = frozenset(
    "auto break case char const continue default do double else enum extern "
    "float for goto if inline int long register restrict return short signed "
    "sizeof static struct switch typedef union unsigned void volatile while "
    "_Bool bool".split()
)
QUALIFIERS = frozenset(("const", "volatile", "restrict"))
TAGS = ("struct", "union", "enum")


class ApiError(Exception):
    pass


def strip_comments(text, rel):
    """Drops comments and the text of @cond blocks; keeps the line structure."""
    out = []
    i = 0
    n = len(text)
    line = 1
    depth = 0
    open_line = 0
    while i < n:
        c = text[i]
        two = text[i : i + 2]
        if two == "/*":
            end = text.find("*/", i + 2)
            if end < 0:
                raise ApiError("%s:%d: comment is not closed" % (rel, line))
            body = text[i : end + 2]
            m = COND_RE.match(body)
            if m and m.group(1):
                if depth == 0:
                    raise ApiError("%s:%d: @endcond without @cond" % (rel, line))
                depth -= 1
            elif m:
                if depth == 0:
                    open_line = line
                depth += 1
            nl = body.count("\n")
            out.append(" " + "\n" * nl)
            line += nl
            i = end + 2
        elif two == "//":
            j = text.find("\n", i)
            i = n if j < 0 else j
            out.append(" ")
        elif c == "\n":
            out.append("\n")
            line += 1
            i += 1
        elif c in "\"'":
            j = i + 1
            while j < n and text[j] != c and text[j] != "\n":
                j += 2 if text[j] == "\\" else 1
            j = min(j + 1, n)
            if depth == 0:
                out.append(text[i:j])
            else:
                out.append("\n" * text.count("\n", i, j))
            line += text.count("\n", i, j)
            i = j
        else:
            if depth == 0:
                out.append(c)
            i += 1
    if depth != 0:
        raise ApiError("%s:%d: @cond is never closed by @endcond" % (rel, open_line))
    return "".join(out)


def split_directives(clean):
    """Returns (code text without directives and __cplusplus blocks, macro names)."""
    lines = clean.split("\n")
    code = []
    macros = []
    skip = 0
    prev_ifndef = None
    i = 0
    while i < len(lines):
        ln = lines[i]
        if not re.match(r"\s*#", ln):
            if skip == 0:
                code.append(ln)
                if ln.strip():
                    prev_ifndef = None
            else:
                code.append("")
            i += 1
            continue
        full = ln
        consumed = 1
        while full.rstrip().endswith("\\") and i + consumed < len(lines):
            full = full.rstrip()[:-1] + " " + lines[i + consumed]
            consumed += 1
        i += consumed
        code.extend([""] * consumed)
        m = re.match(r"\s*#\s*(\w+)\s*(.*)", full)
        if not m:
            continue
        d, rest = m.group(1), m.group(2).strip()
        if skip > 0:
            if d in ("if", "ifdef", "ifndef"):
                skip += 1
            elif d == "endif":
                skip -= 1
            continue
        if (d == "ifdef" and rest == "__cplusplus") or (
            d == "if" and re.fullmatch(r"(defined\s*\(\s*__cplusplus\s*\)|defined\s+__cplusplus|__cplusplus)", rest)
        ):
            skip = 1
            continue
        if d == "ifndef":
            prev_ifndef = rest.split()[0] if rest.split() else None
            continue
        if d == "define":
            dm = re.match(r"([A-Za-z_]\w*)(.*)", rest)
            if dm:
                guard = prev_ifndef == dm.group(1) and dm.group(2).strip() == ""
                if not guard:
                    macros.append(dm.group(1))
        prev_ifndef = None
    return "\n".join(code), macros


def close_of(toks, i, rel):
    """Index of the bracket that closes the one at toks[i]."""
    pairs = {"(": ")", "[": "]", "{": "}"}
    stack = []
    for j in range(i, len(toks)):
        t = toks[j]
        if t in pairs:
            stack.append(pairs[t])
        elif t in (")", "]", "}"):
            if not stack or stack.pop() != t:
                raise ApiError("%s: unbalanced '%s' in the declarations" % (rel, t))
            if not stack:
                return j
    raise ApiError("%s: bracket '%s' is never closed" % (rel, toks[i]))


def drop_attributes(toks, rel):
    """Removes identifiers that begin with two underscores, with their (...)."""
    out = []
    i = 0
    while i < len(toks):
        t = toks[i]
        if t.startswith("__") and IDENT_RE.match(t):
            i += 1
            if i < len(toks) and toks[i] == "(":
                i = close_of(toks, i, rel) + 1
            continue
        out.append(t)
        i += 1
    return out


def scan_tags(toks, add, rel):
    """Registers struct/union/enum definitions (and enumerators), nested ones too."""
    i = 0
    while i < len(toks):
        t = toks[i]
        if t in TAGS:
            j = i + 1
            tag = None
            if j < len(toks) and IDENT_RE.match(toks[j]) and toks[j] not in KEYWORDS:
                tag = toks[j]
                j += 1
            if j < len(toks) and toks[j] == "{":
                k = close_of(toks, j, rel)
                body = toks[j + 1 : k]
                if tag:
                    add("type", tag)
                if t == "enum":
                    item_start = True
                    m = 0
                    while m < len(body):
                        b = body[m]
                        if item_start and IDENT_RE.match(b):
                            add("enumerator", b)
                        item_start = False
                        if b in "([{":
                            m = close_of(body, m, rel)
                        elif b == ",":
                            item_start = True
                        m += 1
                else:
                    scan_tags(body, add, rel)
                i = k + 1
                continue
        i += 1


def collapse(stmt, rel):
    """Replaces brace groups by '{}' and drops bracket groups."""
    out = []
    i = 0
    while i < len(stmt):
        t = stmt[i]
        if t == "{":
            i = close_of(stmt, i, rel)
            out.append("{}")
        elif t == "[":
            i = close_of(stmt, i, rel)
        else:
            out.append(t)
        i += 1
    return out


def is_name(t):
    return bool(IDENT_RE.match(t)) and t not in KEYWORDS


def declarator_name(flat):
    p = None
    depth = 0
    for idx, t in enumerate(flat):
        if t == "(" and depth == 0:
            p = idx
            break
    if p is None:
        for t in reversed(flat):
            if is_name(t):
                return t
        return None
    if p + 1 < len(flat) and flat[p + 1] == "*":
        for t in flat[p + 2 :]:
            if t == "*" or t in QUALIFIERS:
                continue
            return t if is_name(t) else None
        return None
    if p >= 1 and is_name(flat[p - 1]):
        return flat[p - 1]
    return None


def analyze(stmt, add, rel):
    scan_tags(stmt, add, rel)
    flat = collapse(stmt, rel)
    if "=" in flat:
        depth = 0
        for idx, t in enumerate(flat):
            if t in "([":
                depth += 1
            elif t in ")]":
                depth -= 1
            elif t == "=" and depth == 0:
                flat = flat[:idx]
                break
    if not flat:
        return
    if flat[0] == "typedef":
        name = declarator_name(flat[1:])
        if name:
            add("type", name)
        return
    if len(flat) == 2 and flat[0] in TAGS and is_name(flat[1]):
        add("fwd", flat[1])
        return
    depth = 0
    p = None
    for idx, t in enumerate(flat):
        if t == "(" and depth == 0:
            p = idx
            break
    if p is None or p < 2:
        return
    if p + 1 < len(flat) and flat[p + 1] == "*":
        return
    name = flat[p - 1]
    if is_name(name) and not re.fullmatch(r"[A-Z0-9_]+", name):
        add("func", name)


def parse_declarations(code, add, rel):
    toks = TOKEN_RE.findall(code)
    toks = drop_attributes(toks, rel)
    n = len(toks)
    i = 0
    while i < n:
        t = toks[i]
        if t == ";":
            i += 1
            continue
        if is_name(t) and i + 1 < n and toks[i + 1] == "(":
            i = close_of(toks, i + 1, rel) + 1
            if i < n and toks[i] == ";":
                i += 1
            continue
        j = i
        end = None
        body_end = None
        while j < n:
            t = toks[j]
            if t in "([":
                j = close_of(toks, j, rel) + 1
                continue
            if t == "{":
                k = close_of(toks, j, rel)
                if j > i and toks[j - 1] == ")":
                    body_end = k
                    break
                j = k + 1
                continue
            if t == ";":
                end = j
                break
            if t in ")]}":
                raise ApiError("%s: unbalanced '%s' in the declarations" % (rel, t))
            j += 1
        analyze(toks[i:j], add, rel)
        if body_end is not None:
            i = body_end + 1
        elif end is not None:
            i = end + 1
        else:
            i = j


def header_entries(root):
    entries = set()
    # A forward declaration ("struct x;") is an entry only when no header
    # defines the type, and then once, in the first header that declares it.
    forward = {}
    for d in HEADER_DIRS:
        dirpath = root / d
        if not dirpath.is_dir():
            continue
        for f in sorted(dirpath.glob("*.h")):
            rel = f.relative_to(root).as_posix()
            text = f.read_text(encoding="utf-8", errors="replace")
            clean = strip_comments(text, rel)
            code, macros = split_directives(clean)

            def add(kind, name, rel=rel):
                if kind == "fwd":
                    forward.setdefault(name, rel)
                else:
                    entries.add("%s %s %s" % (kind, name, rel))

            for m in macros:
                add("macro", m)
            parse_declarations(code, add, rel)
    defined = {e.split(" ")[1] for e in entries if e.startswith("type ")}
    for name, rel in forward.items():
        if name not in defined:
            entries.add("type %s %s" % (name, rel))
    return entries


def kconfig_entries(root):
    entries = set()
    pat = re.compile(r"^\s*(?:menu)?config\s+(NFC_STACK(?:_\w+)?)\b")
    for dirpath, dirnames, filenames in os.walk(root):
        here = Path(dirpath)
        keep = []
        for d in dirnames:
            if d.startswith(".") or d.startswith("build") or d.startswith("twister-out"):
                continue
            if here == root and d in ("tests", "samples"):
                continue
            keep.append(d)
        dirnames[:] = sorted(keep)
        for fn in filenames:
            if fn != "Kconfig" and not fn.startswith("Kconfig."):
                continue
            path = here / fn
            rel = path.relative_to(root).as_posix()
            for ln in path.read_text(encoding="utf-8", errors="replace").splitlines():
                m = pat.match(ln)
                if m:
                    entries.add("kconfig %s %s" % (m.group(1), rel))
    return entries


def read_snapshot(path):
    entries = set()
    for ln in path.read_text(encoding="utf-8").splitlines():
        s = ln.strip()
        if s and not s.startswith("#"):
            entries.add(s)
    return entries


def unreleased_text(root):
    path = root / "CHANGELOG.md"
    if not path.is_file():
        return ""
    lines = path.read_text(encoding="utf-8", errors="replace").splitlines()
    out = []
    inside = False
    for ln in lines:
        if inside and ln.startswith("## ["):
            break
        if inside:
            out.append(ln)
        elif re.match(r"##\s*\[Unreleased\]", ln, re.IGNORECASE):
            inside = True
    return "\n".join(out)


def name_of(entry):
    return entry.split(" ")[1]


def main(argv):
    update = False
    snap_arg = None
    args = list(argv)
    while args:
        a = args.pop(0)
        if a == "--update":
            update = True
        elif a == "--snapshot" and args:
            snap_arg = args.pop(0)
        else:
            print("usage: check_api.py [--update] [--snapshot PATH]", file=sys.stderr)
            return 2
    snap = Path(snap_arg) if snap_arg else ROOT / DEFAULT_SNAPSHOT
    try:
        current = header_entries(ROOT) | kconfig_entries(ROOT)
    except ApiError as e:
        print("check_api: %s" % e, file=sys.stderr)
        return 2

    exists = snap.is_file()
    old = read_snapshot(snap) if exists else set()
    added = sorted(current - old)
    removed = sorted(old - current)

    if update:
        if exists:
            changelog = unreleased_text(ROOT)
            missing = sorted(
                {
                    name_of(e)
                    for e in added + removed
                    if not re.search(
                        r"(?<![A-Za-z0-9_])%s(?![A-Za-z0-9_])" % re.escape(name_of(e)),
                        changelog,
                    )
                }
            )
            if missing:
                print("check_api: not updated: the [Unreleased] section of CHANGELOG.md does not name:")
                for m in missing:
                    print("  " + m)
                return 1
        else:
            print("check_api: %s does not exist: first freeze, written without a CHANGELOG.md check" % snap)
        snap.parent.mkdir(parents=True, exist_ok=True)
        snap.write_text(SNAPSHOT_HEADER + "".join(e + "\n" for e in sorted(current)), encoding="utf-8")
        print("API=SAME")
        return 0

    if not exists:
        print("check_api: the snapshot %s does not exist (run --update)" % snap)
    if not added and not removed:
        print("API=SAME")
        return 0
    for e in added:
        print("+ " + e)
    for e in removed:
        print("- " + e)
    print("API=CHANGED")
    return 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))

#!/usr/bin/env python3
# Copyright (c) 2026 zephyr-nfc-stack contributors
# SPDX-License-Identifier: Apache-2.0
# Sources: none
"""Flash and RAM of every profile of tests/footprint, from the build's own reports.

For each profile (tests/footprint/profiles/<name>.conf, with <name>.overlay when
there is one) the script builds tests/footprint for mps2/an385 with
`west build` (run from the west workspace of $ZEPHYR_BASE; tests/footprint adds
this repository as a module itself), runs the build's `rom_report` and `ram_report` targets (they write
rom.json and ram.json into the build directory) and prints one row:

  profile  flash_image flash_stack flash_stack_x  ram_image ram_stack ram_stack_x  frame

  image          the whole image: the root of the report
  stack          the files of subsys/nfc_stack and drivers/nfc
  stack_x        the same without the files whose name holds _emul or _model, the
                 chip emulators and models that only a test image carries
  frame          the largest stack frame of any function of the stack_x files, in
                 bytes, from the compiler's stack-usage files (CONFIG_STACK_USAGE):
                 a lower bound of the stack the pump needs, not the deepest call
                 chain

With --check the row of each profile is compared with tests/footprint/budgets.txt
(same columns; a measured value above its budget fails) and the last line is
FOOTPRINT=OK or FOOTPRINT=FAIL.
"""

import argparse
import json
import os
import re
import subprocess
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
APP = os.path.join(REPO, "tests", "footprint")
PROFILES = os.path.join(APP, "profiles")
BUDGETS = os.path.join(APP, "budgets.txt")
BOARD = "mps2/an385"

COLUMNS = ("flash_image", "flash_stack", "flash_stack_x", "ram_image", "ram_stack",
           "ram_stack_x", "frame")
TITLES = ("flash_img", "flash_stk", "flash_stk_x", "ram_img", "ram_stk", "ram_stk_x", "frame")

# A path of the stack: the files of the subsystem and of the chip layers. What the
# report files under Zephyr's own tree is named ZEPHYR_BASE, and what has no path
# starts with a colon.
STACK_PATH = re.compile(r"/(subsys/nfc_stack|drivers/nfc)/")
TEST_ONLY = re.compile(r"_(emul|model)")


def profile_names():
    """The names of the profiles: one .conf file each."""
    return sorted(f[:-5] for f in os.listdir(PROFILES) if f.endswith(".conf"))


def workspace():
    """The west workspace: the directory above $ZEPHYR_BASE, where `west build` runs."""
    base = os.environ.get("ZEPHYR_BASE")
    if not base:
        sys.exit("footprint: ZEPHYR_BASE is not set")
    return os.path.dirname(os.path.abspath(base))


def run(cmd):
    """Run a command, without a shell. Its output is shown only when it fails."""
    done = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                          cwd=workspace())
    if done.returncode != 0:
        sys.stderr.write(done.stdout)
        sys.exit("footprint: %s failed with status %d" % (" ".join(cmd[:3]), done.returncode))


def build(profile, build_root):
    """Build the profile and run the two report targets; the build directory."""
    bdir = os.path.abspath(os.path.join(build_root, profile))
    conf = os.path.join(PROFILES, profile + ".conf")
    overlay = os.path.join(PROFILES, profile + ".overlay")
    cmd = ["west", "build", "-b", BOARD, "-d", bdir, "-p", "auto", "--extra-conf", conf]
    if os.path.exists(overlay):
        cmd += ["--extra-dtc-overlay", overlay]
    run(cmd + ["-o=-j2", APP])
    for target in ("rom_report", "ram_report"):
        run(["west", "build", "-d", bdir, "-t", target])
    return bdir


def leaves(node):
    """Every symbol of a report: the nodes that have no children."""
    stack = [node]
    while stack:
        n = stack.pop()
        children = n.get("children")
        if children:
            stack.extend(children)
        else:
            yield n


def measure(path):
    """Sizes of one report: the image, the stack, and the stack without emulators and models."""
    with open(path, encoding="utf-8") as f:
        root = json.load(f)["symbols"]
    stack = 0
    stack_x = 0
    for leaf in leaves(root):
        ident = leaf.get("identifier", "")
        if ident.startswith(":") or ident.startswith("ZEPHYR_BASE"):
            continue
        parts = ident.rsplit("/", 2)
        if len(parts) < 3 or not STACK_PATH.search(ident):
            continue
        stack += leaf["size"]
        if not TEST_ONLY.search(parts[1]):
            stack_x += leaf["size"]
    return root["size"], stack, stack_x


def largest_frame(bdir):
    """The largest frame of a function of the stack, from the .su files of the build."""
    best = 0
    where = ""
    for top, _dirs, files in os.walk(os.path.join(bdir, "modules", "nfc_stack")):
        for name in files:
            if not name.endswith(".su"):
                continue
            with open(os.path.join(top, name), encoding="utf-8") as f:
                for line in f:
                    fields = line.rstrip("\n").split("\t")
                    if len(fields) < 2:
                        continue
                    src, func = fields[0].rsplit(":", 3)[0], fields[0].rsplit(":", 1)[-1]
                    base = os.path.basename(src)
                    if TEST_ONLY.search(base) or not STACK_PATH.search(src):
                        continue
                    if int(fields[1]) > best:
                        best = int(fields[1])
                        where = func + " in " + base
    return best, where


def row_of(profile, build_root):
    """Build a profile and measure it: a dict by COLUMNS."""
    bdir = build(profile, build_root)
    flash_image, flash_stack, flash_stack_x = measure(os.path.join(bdir, "rom.json"))
    ram_image, ram_stack, ram_stack_x = measure(os.path.join(bdir, "ram.json"))
    frame, where = largest_frame(bdir)
    print("%s: largest frame %d bytes, %s" % (profile, frame, where), file=sys.stderr)
    return dict(zip(COLUMNS, (flash_image, flash_stack, flash_stack_x, ram_image, ram_stack,
                              ram_stack_x, frame)))


def print_row(profile, row):
    print("%-14s" % profile + " ".join("%11d" % row[c] for c in COLUMNS))


def read_budgets():
    """tests/footprint/budgets.txt: a dict of profile to a dict by COLUMNS."""
    budgets = {}
    with open(BUDGETS, encoding="utf-8") as f:
        for line in f:
            line = line.split("#", 1)[0].split()
            if not line:
                continue
            if len(line) != 1 + len(COLUMNS):
                sys.exit("budgets.txt: a line needs a profile and %d numbers: %s" %
                         (len(COLUMNS), " ".join(line)))
            budgets[line[0]] = dict(zip(COLUMNS, (int(v) for v in line[1:])))
    return budgets


def check(profile, row, budgets):
    """Compare one row with its budget: True when no column is above."""
    if profile not in budgets:
        print("%s: no budget in budgets.txt" % profile)
        return False
    over = ["%s %d > %d" % (c, row[c], budgets[profile][c]) for c in COLUMNS
            if row[c] > budgets[profile][c]]
    if over:
        print("%s: over budget: %s" % (profile, ", ".join(over)))
        return False
    print("%s: within budget" % profile)
    return True


def main():
    ap = argparse.ArgumentParser(
        description="Flash and RAM of the profiles of tests/footprint, from the build's "
        "rom_report and ram_report, one row each: flash and RAM of the image, of the stack "
        "and of the stack without emulators and models, and the largest frame of a stack "
        "function.")
    ap.add_argument("--build-root", required=True,
                    help="directory that gets one build directory per profile")
    ap.add_argument("--profile", choices=profile_names(),
                    help="one profile; default every profile")
    ap.add_argument("--check", action="store_true",
                    help="compare each row with tests/footprint/budgets.txt; the last line "
                    "is FOOTPRINT=OK or FOOTPRINT=FAIL")
    args = ap.parse_args()

    names = [args.profile] if args.profile else profile_names()
    budgets = read_budgets() if args.check else {}
    ok = True

    print("# %-12s" % "profile" + " ".join("%11s" % t for t in TITLES))
    for name in names:
        row = row_of(name, args.build_root)
        print_row(name, row)
        if args.check:
            ok = check(name, row, budgets) and ok

    if args.check:
        print("FOOTPRINT=OK" if ok else "FOOTPRINT=FAIL")
        return 0 if ok else 1
    return 0


if __name__ == "__main__":
    sys.exit(main())

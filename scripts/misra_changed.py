#!/usr/bin/env python3
# Copyright (c) 2026 zephyr-nfc-stack contributors
# SPDX-License-Identifier: Apache-2.0
# Sources: none
#
# MISRA C:2012 and CERT C on the files a change touches.
#
#   python3 scripts/misra_changed.py [--base <rev>] [--all] [--cert]
#
# The files are the .c and .h files under subsys, drivers and include that
# differ from <rev> (default HEAD~1) and still exist, or with --all every such
# file. They are handed to one cppcheck run with the MISRA addon, the
# suppressions of misra-suppressions.txt and a one-line template. The output is
# the findings whose id starts with "misra", then a count per rule. With --cert
# a second run asks cppcheck for the CERT C classification
# (--report-type=cert-c-2016) and lists the findings that carry a CERT C
# guideline; those are listed and never change the verdict. The last line is
# one of:
#
#   MISRA=PASS   no MISRA finding is left after the suppressions, exit 0
#   MISRA=FAIL   at least one is, exit 1
#   MISRA=ERROR  cppcheck is missing or could not run the check, exit 2

import argparse
import os
import re
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DIRS = ("subsys", "drivers", "include")
SUPPRESSIONS = "misra-suppressions.txt"
TEMPLATE = "{file}:{line}: {id}: {message}"
FINDING = re.compile(r"^(.+?):(\d+): ([^:]+): (.*)$")
CERT_LINE = re.compile(r"(?i)(cert[-_ ]?c[-_ ]?2016|CERT C|[A-Z]{3}[0-9]{2}-C)")


def git_lines(args):
    out = subprocess.run(["git"] + args, cwd=ROOT, capture_output=True, text=True)
    if out.returncode != 0:
        sys.stderr.write(out.stderr)
        raise SystemExit(2)
    return out.stdout.splitlines()


def wanted(path):
    return (
        path.endswith((".c", ".h"))
        and path.split("/", 1)[0] in DIRS
        and os.path.isfile(os.path.join(ROOT, path))
    )


def selected_files(base, every):
    names = git_lines(["ls-files", "-co", "--exclude-standard"]) if every else \
        git_lines(["diff", "--name-only", base])
    return sorted(path for path in names if wanted(path))


def error(reason):
    sys.stderr.write("misra: %s\n" % reason)
    print("MISRA=ERROR")
    return 2


def main():
    parser = argparse.ArgumentParser(
        description="Run the MISRA C:2012 check on the changed files.")
    parser.add_argument("--base", default="HEAD~1",
                        help="the revision the files are compared with (default HEAD~1)")
    parser.add_argument("--all", action="store_true",
                        help="every .c and .h file under subsys, drivers and include")
    parser.add_argument("--cert", action="store_true",
                        help="also list the findings that carry a CERT C guideline")
    args = parser.parse_args()

    files = selected_files(args.base, args.all)
    print("files checked: %d" % len(files))
    if not files:
        print("MISRA=PASS")
        return 0

    command = [
        "cppcheck",
        "--addon=misra",
        "--suppressions-list=" + SUPPRESSIONS,
        "--quiet",
        "-I", "include",
        "--template=" + TEMPLATE,
    ]
    command += files

    try:
        run = subprocess.run(command, cwd=ROOT, capture_output=True, text=True)
    except FileNotFoundError:
        return error("cppcheck is not installed")

    misra = []
    for line in (run.stdout + run.stderr).splitlines():
        if not line.strip():
            continue
        found = FINDING.match(line)
        if found is None:
            return error("cppcheck printed a line that is no finding: " + line)
        rule = found.group(3)
        if rule.startswith("misra"):
            misra.append(line)

    if run.returncode != 0:
        return error("cppcheck exited with %d" % run.returncode)

    cert = []
    if args.cert:
        cert_command = [
            "cppcheck",
            "--addon=misra",
            "--report-type=cert-c-2016",
            "--quiet",
            "-I", "include",
        ] + files
        try:
            cert_run = subprocess.run(cert_command, cwd=ROOT, capture_output=True, text=True)
        except FileNotFoundError:
            return error("cppcheck is not installed")
        if cert_run.returncode != 0:
            return error("cppcheck exited with %d while listing CERT C" % cert_run.returncode)
        cert = [line for line in (cert_run.stdout + cert_run.stderr).splitlines()
                if CERT_LINE.search(line)]

    for line in misra:
        print(line)

    counts = {}
    for line in misra:
        rule = FINDING.match(line).group(3)
        counts[rule] = counts.get(rule, 0) + 1
    for rule in sorted(counts):
        print("%s: %d" % (rule, counts[rule]))

    if args.cert:
        print("CERT C (listed, not failing):")
        for line in cert:
            print(line)

    if misra:
        print("MISRA=FAIL")
        return 1
    print("MISRA=PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())

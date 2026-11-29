#!/usr/bin/env python3
# Copyright (c) 2026 zephyr-nfc-stack contributors
# SPDX-License-Identifier: Apache-2.0
# Sources: none
#
# MISRA C:2012 and CERT C on the files a change touches.
#
#   python3 scripts/misra_changed.py [--base <rev>] [--all] [--cert] [--source]
#                                    [--suppressions <file>] [--jobs <n>] [--parallel <n>]
#                                    [--compile-commands <path>]... [<file>...]
#
# The files are the .c and .h files under subsys, drivers and include that
# differ from <rev> (default HEAD~1) and still exist, or with --all every such
# file, or the files named on the command line. They are handed to cppcheck
# with the MISRA addon. The script drops the findings that the suppressions of
# misra-suppressions.txt (or --suppressions) name, and prints the others in a
# one-line template, under each the source line with --source, then a count per
# rule. With --cert a second run asks cppcheck for the CERT C classification
# (--report-type=cert-c-2016) and lists the findings that carry a CERT C
# guideline; those are listed and never change the verdict.
#
# --compile-commands names a compile_commands.json of a Zephyr build (the file,
# or the build directory that holds it) and may be given several times. A file
# that one of them compiles is checked with that build's include paths and
# defines (the Zephyr headers, autoconf.h, the devicetree), so that cppcheck
# knows the names the file uses. The first database that holds a file is the one
# used; a header is checked through the sources that include it. A source that
# none holds is checked with `-I include` alone, and cppcheck then reports each
# Zephyr name it does not know as misra-config. A finding outside subsys, drivers
# and include (a Zephyr header, a test) is dropped. The last line is one of:
#
#   MISRA=PASS   no MISRA finding is left after the suppressions, exit 0
#   MISRA=FAIL   at least one is, exit 1
#   MISRA=ERROR  cppcheck is missing or could not run the check, exit 2
#
# The load: cppcheck runs with -j <jobs> (default the number of CPUs) and starts a
# process per file, so a run over many files fills the machine. --parallel <n>
# hands the files to cppcheck n at a time, one run after the other, so that at most
# n files are checked at once; the findings are the same.

import argparse
import fnmatch
import json
import os
import re
import shlex
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
REAL_ROOT = os.path.realpath(ROOT)
DIRS = ("subsys", "drivers", "include")
SUPPRESSIONS = "misra-suppressions.txt"
TEMPLATE = "{file}:{line}: {id}: {message}"
FINDING = re.compile(r"^(.+?):(\d+): ([^:]+): (.*)$")
PRELUDE = os.path.join(os.path.dirname(os.path.abspath(__file__)), "misra_prelude.h")
IMACROS_OPTION = re.compile(r"-imacros\s+(\S+)")
IMACROS = {}
SYSTEM_DIRS = {}
LOCATION = re.compile(r"^(.+?):\d+")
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


def selected_files(base, every, named):
    if named:
        names = named
    elif every:
        names = git_lines(["ls-files", "-co", "--exclude-standard"])
    else:
        names = git_lines(["diff", "--name-only", base])
    return sorted(path for path in names if wanted(path))


def error(reason):
    sys.stderr.write("misra: %s\n" % reason)
    print("MISRA=ERROR")
    return 2


def repo_path(path):
    """The path of a file relative to the repository, or None outside it."""
    full = os.path.realpath(os.path.join(ROOT, path))
    if not full.startswith(REAL_ROOT + os.sep):
        return None
    return os.path.relpath(full, REAL_ROOT)


def load_database(path):
    """(file, the repository files it compiles) of one compile_commands.json."""
    if os.path.isdir(path):
        path = os.path.join(path, "compile_commands.json")
    try:
        with open(path, encoding="utf-8") as handle:
            entries = json.load(handle)
    except (OSError, ValueError) as problem:
        raise SystemExit(error("cannot read %s: %s" % (path, problem)))
    compiled = set()
    for entry in entries:
        name = repo_path(os.path.join(entry["directory"], entry["file"]))
        if name is not None:
            compiled.add(name)
        # Cppcheck's project import ignores -imacros (autoconf.h, the stdint macros).
        for macros in IMACROS_OPTION.findall(entry.get("command", "")):
            if macros not in IMACROS.setdefault(os.path.abspath(path), []):
                IMACROS[os.path.abspath(path)].append(macros)
    return os.path.abspath(path), compiled


def plan_runs(files, databases):
    """The (database or None, files) runs: a file goes to the first database that compiles it."""
    runs = []
    # With a database a header is checked through the sources that include it.
    left = [name for name in files if name.endswith(".c")] if databases else list(files)
    for path, compiled in databases:
        mine = [name for name in left if name in compiled]
        if mine:
            runs.append((path, mine))
            left = [name for name in left if name not in compiled]
    if left:
        runs.append((None, left))
    return runs


def compiler_dirs(arguments):
    """The directories a build's compiler searches for <...> headers, without its own.

    The C library's headers (errno.h, string.h) come from the compiler's default search
    list and from -specs, which cppcheck does not read. GCC's own headers (stddef.h,
    stdint.h) are left out: they are written on compiler builtins that cppcheck lacks,
    and cppcheck's standard library configuration knows the names they declare.
    """
    flags = [arg for arg in arguments[1:]
             if arg.startswith(("-specs=", "-mcpu=", "-mthumb", "-mfloat-abi=", "-mfpu=",
                                "--sysroot="))]
    key = (arguments[0],) + tuple(flags)
    if key not in SYSTEM_DIRS:
        try:
            run = subprocess.run([arguments[0]] + flags + ["-E", "-v", "-x", "c", os.devnull],
                                 capture_output=True, text=True)
            lines = run.stderr.splitlines()
        except OSError:
            lines = []
        dirs, inside = [], False
        for line in lines:
            if line.startswith("#include <...> search starts here:"):
                inside = True
            elif line.startswith("End of search list."):
                inside = False
            elif inside:
                name = os.path.normpath(line.strip())
                if "/lib/gcc/" not in name:
                    dirs.append(name)
        SYSTEM_DIRS[key] = dirs
    return SYSTEM_DIRS[key]


def project_file(database):
    """A copy of a compile database in which the system include directories are -I options.

    Cppcheck's project import reads -I and -D but neither -isystem nor the compiler's
    default search list, so a C library name (EAGAIN) would be unknown to it.
    """
    path = os.path.join(os.path.dirname(database), "misra_compile_commands.json")
    with open(database, encoding="utf-8") as handle:
        entries = json.load(handle)
    for entry in entries:
        arguments = entry.get("arguments") or shlex.split(entry.get("command", ""))
        if not arguments:
            continue
        extra = [arguments[k + 1] for k in range(len(arguments) - 1)
                 if arguments[k] == "-isystem"]
        extra += compiler_dirs(arguments)
        arguments = arguments + ["-I" + name for name in extra]
        entry.pop("arguments", None)
        entry["command"] = shlex.join(arguments)
    try:
        with open(path, "w", encoding="utf-8") as handle:
            json.dump(entries, handle)
    except OSError as problem:
        raise SystemExit(error("cannot write %s: %s" % (path, problem)))
    return path


def forced_include(database):
    """The one file cppcheck includes before each source of a build, kept in the build directory.

    Cppcheck takes a single --include and ignores -imacros, so the file includes the
    prelude of this script and then the macro files the build forces on every source.
    """
    path = os.path.join(os.path.dirname(database), "misra_include.h")
    # The byte order is defined here, not in the prelude: checkpatch refuses the macro in C.
    text = '#include "%s"\n#define __BYTE_ORDER__ __ORDER_LITTLE_ENDIAN__\n' % PRELUDE
    text += "".join('#include "%s"\n' % name for name in IMACROS.get(database, []))
    try:
        with open(path, "w", encoding="utf-8") as handle:
            handle.write(text)
    except OSError as problem:
        raise SystemExit(error("cannot write %s: %s" % (path, problem)))
    return path


def cppcheck_command(extra, database, files, jobs):
    # The addon reports a rule as severity "style", which cppcheck drops unless that is
    # enabled, and enabling it turns on all of cppcheck's own style checks (slow). The addon
    # takes the severity to report with instead.
    addon = json.dumps({"script": "misra", "args": ["--severity=error"]})
    command = ["cppcheck", "--addon=" + addon, "--quiet", "-j", str(jobs),
               "--relative-paths=" + REAL_ROOT, "-I", "include"] + extra
    if database is None:
        return command + files
    # The build's compiler is GCC for a 32-bit little-endian Arm target, which cppcheck is
    # not: misra_prelude.h gives the macros Zephyr's headers need, and the build's own
    # -imacros files (autoconf.h) follow it.
    return command + ["--platform=unix32", "--include=" + forced_include(database),
                      "--project=" + project_file(database)] + \
        ["--file-filter=" + os.path.join(REAL_ROOT, name) for name in files]


def batches(runs, parallel):
    """The runs, each cut into runs of at most `parallel` files (0: no cut).

    Cppcheck starts at most one process per file, so a run of N files is N processes at once.
    """
    if parallel <= 0:
        return runs
    return [(database, files[start:start + parallel])
            for database, files in runs for start in range(0, len(files), parallel)]


def run_all(runs, extra, jobs, parallel):
    """The output lines of every run, or (None, reason) when a run did not work."""
    lines = []
    for database, files in batches(runs, parallel):
        try:
            run = subprocess.run(cppcheck_command(extra, database, files, jobs), cwd=ROOT,
                                 capture_output=True, text=True)
        except FileNotFoundError:
            return None, "cppcheck is not installed"
        for line in (run.stdout + run.stderr).splitlines():
            # A header that several sources include is reported once.
            if line.strip() and line not in lines:
                lines.append(line)
        if run.returncode != 0:
            return None, "cppcheck exited with %d: %s" % (run.returncode,
                                                          (run.stdout + run.stderr).strip()[-600:])
    return lines, None


def in_repo_dirs(line):
    found = LOCATION.match(line)
    name = repo_path(found.group(1)) if found else None
    return name is not None and name.split(os.sep, 1)[0] in DIRS


def load_suppressions(path):
    """The (rule id, path pattern, source-line pattern or None) of misra-suppressions.txt.

    A line is <rule ids>:<path pattern> or <rule ids>:<path pattern>:<regular expression>;
    <rule ids> is one rule id or several, separated by commas.
    The path pattern is a shell pattern on the path from the repository root. With
    the third field the finding is suppressed only where the source line it is on
    matches: a record for a Zephyr macro then covers the calls of that macro and
    nothing else in the file. The script applies the list itself because cppcheck
    matches a pattern against the absolute path of a file it takes from a build.
    """
    rules = []
    try:
        with open(os.path.join(ROOT, path), encoding="utf-8") as handle:
            lines = handle.read().splitlines()
    except OSError as problem:
        raise SystemExit(error("cannot read %s: %s" % (path, problem)))
    for text in (line.strip() for line in lines):
        if not text or text.startswith("#"):
            continue
        parts = text.split(":", 2)
        if len(parts) < 2:
            raise SystemExit(error("%s: not <rule>:<path>[:<regex>]: %s" % (path, text)))
        rules.append((parts[0], parts[1], re.compile(parts[2]) if len(parts) == 3 else None))
    return rules


SOURCE_LINES = {}


def source_line(name, number):
    if name not in SOURCE_LINES:
        with open(os.path.join(REAL_ROOT, name), encoding="utf-8", errors="replace") as handle:
            SOURCE_LINES[name] = handle.read().splitlines()
    lines = SOURCE_LINES[name]
    return lines[number - 1] if 0 < number <= len(lines) else ""


def suppressed(found, rules):
    name = repo_path(found.group(1))
    if name is None:
        return False
    for rule, pattern, regex in rules:
        if found.group(3) not in rule.split(",") or not fnmatch.fnmatch(name, pattern):
            continue
        if regex is None or regex.search(source_line(name, int(found.group(2)))):
            return True
    return False


def main():
    parser = argparse.ArgumentParser(
        description="Run the MISRA C:2012 check on the changed files.")
    parser.add_argument("--base", default="HEAD~1",
                        help="the revision the files are compared with (default HEAD~1)")
    parser.add_argument("--all", action="store_true",
                        help="every .c and .h file under subsys, drivers and include")
    parser.add_argument("--cert", action="store_true",
                        help="also list the findings that carry a CERT C guideline")
    parser.add_argument("--compile-commands", action="append", default=[], metavar="PATH",
                        help="a compile_commands.json, or the build directory that holds it; "
                             "may be given several times")
    parser.add_argument("--suppressions", default=SUPPRESSIONS, metavar="PATH",
                        help="the suppression list (default %s)" % SUPPRESSIONS)
    parser.add_argument("--jobs", type=int, default=os.cpu_count() or 2, metavar="N",
                        help="cppcheck's -j: processes at once in one run (default: the "
                             "number of CPUs)")
    parser.add_argument("--parallel", type=int, default=0, metavar="N",
                        help="check at most N files at once: the files go to cppcheck N at "
                             "a time, one run after the other (default 0: all at once)")
    parser.add_argument("--findings", metavar="PATH",
                        help="read the findings from the output of an earlier run, "
                             "do not run cppcheck")
    parser.add_argument("--source", action="store_true",
                        help="print the source line under each finding")
    parser.add_argument("files", nargs="*", help="check these files instead of a diff")
    args = parser.parse_args()

    files = selected_files(args.base, args.all, args.files)
    print("files checked: %d" % len(files))
    if not files:
        print("MISRA=PASS")
        return 0

    databases = [load_database(path) for path in args.compile_commands]
    runs = plan_runs(files, databases)
    unconfigured = [name for database, names in runs if database is None for name in names]
    if databases and unconfigured:
        print("files in no compile database: %d" % len(unconfigured))
        for name in unconfigured:
            print("  " + name)

    if args.findings:
        # The finding lines of an earlier run's output, instead of a new cppcheck run.
        with open(args.findings, encoding="utf-8") as handle:
            lines = [line for line in handle.read().splitlines()
                     if FINDING.match(line) and not line.startswith("    |")]
    else:
        lines, reason = run_all(runs, ["--template=" + TEMPLATE], args.jobs, args.parallel)
        if lines is None:
            return error(reason)

    suppressions = load_suppressions(args.suppressions)
    misra = []
    for line in lines:
        found = FINDING.match(line)
        if found is None:
            return error("cppcheck printed a line that is no finding: " + line)
        if found.group(3).startswith("misra") and in_repo_dirs(line) \
                and not suppressed(found, suppressions):
            misra.append(line)

    cert = []
    if args.cert and not args.findings:
        cert_lines, reason = run_all(runs, ["--report-type=cert-c-2016"], args.jobs,
                                     args.parallel)
        if cert_lines is None:
            return error(reason)
        cert = [line for line in cert_lines if CERT_LINE.search(line) and in_repo_dirs(line)]

    for line in misra:
        print(line)
        if args.source:
            found = FINDING.match(line)
            print("    | " + source_line(repo_path(found.group(1)), int(found.group(2))).strip())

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

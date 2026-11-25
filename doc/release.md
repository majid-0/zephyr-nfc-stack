<!--
Copyright (c) 2026 zephyr-nfc-stack contributors
SPDX-License-Identifier: Apache-2.0
Sources: none
-->

# Release checklist

The steps of a release, each with the command that does it. Work through the
list on the commit that is to be tagged; a step that fails stops the release.
`ZEPHYR_BASE` points at the Zephyr tree that `doc/status.md` names first.

## Before the tag

- [ ] **Verify on a clean checkout.** `scripts/verify.sh` passes: Twister on
  `qemu_cortex_m3` and `mps2/an385` with warnings as errors, the header and gate
  scripts, `clang-format` and `checkpatch`. It checks out the commit itself, so
  a file that was never added to git fails the build.
- [ ] **Check the API.** `python3 scripts/check_api.py` reports no difference
  between the public headers, the `NFC_STACK_*` symbols and
  `doc/api-symbols.txt`. A difference needs an entry under Unreleased in
  `CHANGELOG.md`, then `python3 scripts/check_api.py --update`.
- [ ] **Check the footprint.** Build the profiles of `doc/footprint.md`, then
  `python3 scripts/footprint.py --build-root <directory> --check` stays within
  `tests/footprint/budgets.txt`. Put the new table in `doc/footprint.md` with
  the Zephyr version and the date.
- [ ] **Run MISRA on the tree.** `python3 scripts/misra_changed.py --all --cert`
  ends with `MISRA=PASS`. The suppressions are in `misra-suppressions.txt`
  and the deviations are recorded in `doc/misra-deviations.md`.
- [ ] **Build the documentation without a warning.** `doxygen doc/Doxyfile`
  prints no warning.
- [ ] **Run the hardware suite.** Build and run `tests/hw/st25r3916_check`,
  `tests/hw/nfct_check` and the two samples on the boards, as their READMEs
  say. Put each result in `doc/status.md`: path, date, board, Zephyr tree,
  commit, result. A row that was not run says `not run`.
- [ ] **Check the licence.** `scripts/check_headers.sh` passes (every file has
  its copyright, SPDX and `Sources:` lines), `LICENSE` is the Apache License
  2.0, and `NOTICE` names the current year and holder.
- [ ] **Check `doc/status.md`.** The table under "Supported Zephyr versions" has a
  row for each tree that is claimed, with its date and commit, and the README
  claims nothing that the table does not show.
- [ ] **Set the version.** `NFCS_VERSION_MAJOR`, `NFCS_VERSION_MINOR` and
  `NFCS_VERSION_PATCH` in `include/nfc_stack/types.h` are the new version, and
  follow the rules of "Versions and the public API" in `CONTRIBUTING.md`.
- [ ] **Close the changelog.** The Unreleased entries of `CHANGELOG.md` move
  under a heading with the version and the date; Unreleased says "Nothing
  yet."
- [ ] **Check the published tree.** The next section holds: `git ls-files` lists
  none of those paths.
- [ ] **Check the commit messages.** The rule below holds for every commit that
  is published.
- [ ] **Tag.** `git tag -a v<version> -m "zephyr-nfc-stack <version>"` on the
  commit that passed every step above, and `doc/west-snippet.yml` pins that tag.
  The tag is pushed by the owner (see "For the owner").

## What must never be in the published tree

Nothing but code, tests and user documentation (`CONTRIBUTING.md`, rule 7):

- plans and tickets: the directories `plans/`, `drafts/` and `backlog/`;
- the tooling of the agents that wrote the code: `aw/`, `workflow.toml`,
  `opencode.json` and `.claude/` (a skill the public tree keeps is
  `doc/skills/<name>/SKILL.md`);
- datasheets, standards and vendor material.

## Commit messages

A published commit message:

- cites no working document (no plan, ticket, draft or review);
- names no change by a working label (a ticket or step number);
- gives no credit to a tool or to an AI;
- ends with no trailer.

`scripts/check_gates.sh` rejects the citations it can recognise; the rest is
review.

## For the owner

The steps only the owner takes. Nothing above does them, and no ticket acts on
them without the owner.

- [ ] **Decide the history.** 56 commits already pushed to the public `main`
  cite the private plan in their messages. The option proposed is a fresh
  history; if it is the one taken, the steps are:
  - [ ] Make the release a new repository, or a new root, with one commit per
    logical part of the tree as it stands after the last check above, authored
    `majid-0`, each message following the rule above.
  - [ ] Archive the old repository or make it private, so that no published
    commit id is rewritten under a user.
  - [ ] Check the new history: `git log --format=%B` shows no working document,
    no working label, no tool or AI credit and no trailer.
  - [ ] If instead the history is rewritten (`git filter-repo` on the messages,
    force-pushed) or left as it is, say so here, and add the steps of that
    option in place of the three above. A rewrite breaks every existing clone;
    leaving it keeps the citations.
- [ ] **Decide the wording of `PROVENANCE.md`.** It describes how the code was
  written; the owner approves its text before the release.
- [ ] **Strip what is not the published tree's.** Remove `aw/`, `backlog/`,
  `plans/`, `drafts/`, `workflow.toml`, `opencode.json` and `.claude/`, and
  remove every reference to them. Then check what remains:
  `git grep -n -e "plans/" -e "notes" -e "T-[0-9]" -- . ':!doc/release.md'`
  prints nothing that cites a plan or a ticket.
- [ ] **Check the repository address.** `doc/west-snippet.yml` names the host and
  project of the published repository; confirm it, and the version it pins.
- [ ] **Turn the CI triggers on.** `.github/workflows/verify.yml` starts by hand
  only (`workflow_dispatch`). Add the triggers for a push to `main` and for a
  pull request when the repository is public, and run the workflow once; it has
  not run yet.
- [ ] **Push the tag** and publish the release.

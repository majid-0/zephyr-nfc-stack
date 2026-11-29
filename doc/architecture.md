<!--
Copyright (c) 2026 zephyr-nfc-stack contributors
SPDX-License-Identifier: Apache-2.0
Sources: none
-->

# Architecture of zephyr-nfc-stack

The architecture documentation is in the directory `doc/architecture/`. Start with
`doc/architecture/README.md`: it has the layer map, a reading guide and a
glossary.

This file used to hold the whole description, written for the state the stack was meant to
reach. The new set describes the code as it is, with a reference to the code for every claim.
The earlier text is in the history of this file.

## Old section numbers

Comments in the code and other documents cite sections of the earlier text by number. They map
to the new files as follows.

| Old section | Topic | Now in |
|---|---|---|
| 1, 2 | What the stack is; layers | `doc/architecture/README.md`, `doc/architecture/modules.md` |
| 3 | States | `doc/architecture/errors-and-states.md` |
| 4 | Errors | `doc/architecture/errors-and-states.md` |
| 5 | Threads, events and timing | `doc/architecture/run-context.md` |
| 6 | Several targets in the field | `doc/architecture/polling.md` |
| 7 | Memory | `doc/architecture/modules.md`, `doc/architecture/power-and-config.md` |
| 8 | Configuration | `doc/architecture/power-and-config.md` |
| 9 | Logging and diagnostics | `doc/architecture/run-context.md`, timing rules; `doc/architecture/adr.md`, decision 26 |
| 10 | Power | `doc/architecture/power-and-config.md` |
| 11 | Fault recovery | `doc/architecture/errors-and-states.md` |
| 12 | Testing | `doc/architecture/testing.md` |
| 13 | Versioning | `doc/architecture/modules.md`, the API snapshot gate |
| 14 | Where the code differs | `doc/architecture/findings.md` |

The rule that code comments cite as "Architecture section 9": nothing is logged between
receiving a frame and sending its answer on a time-critical path; a frame is dumped after its
answer is out.

The file names above are plain text, not links, because this page is also the main page of the
generated API documentation, which fails on a link to a file outside its input.

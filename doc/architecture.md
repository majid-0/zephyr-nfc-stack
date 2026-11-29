<!--
Copyright (c) 2026 zephyr-nfc-stack contributors
SPDX-License-Identifier: Apache-2.0
Sources: none
-->

# Architecture of zephyr-nfc-stack

The architecture documentation is in [doc/architecture/](architecture/README.md). Start with
[architecture/README.md](architecture/README.md): it has the layer map, a reading guide and a
glossary.

This file used to hold the whole description, written for the state the stack was meant to
reach. The new set describes the code as it is, with a reference to the code for every claim.
The earlier text is in the history of this file.

## Old section numbers

Comments in the code and other documents cite sections of the earlier text by number. They map
to the new files as follows.

| Old section | Topic | Now in |
|---|---|---|
| 1, 2 | What the stack is; layers | [README](architecture/README.md), [modules](architecture/modules.md) |
| 3 | States | [errors-and-states](architecture/errors-and-states.md) |
| 4 | Errors | [errors-and-states](architecture/errors-and-states.md) |
| 5 | Threads, events and timing | [run-context](architecture/run-context.md) |
| 6 | Several targets in the field | [polling](architecture/polling.md) |
| 7 | Memory | [modules](architecture/modules.md), [power-and-config](architecture/power-and-config.md) |
| 8 | Configuration | [power-and-config](architecture/power-and-config.md) |
| 9 | Logging and diagnostics | [run-context](architecture/run-context.md), timing rules; [adr](architecture/adr.md), decision 26 |
| 10 | Power | [power-and-config](architecture/power-and-config.md) |
| 11 | Fault recovery | [errors-and-states](architecture/errors-and-states.md) |
| 12 | Testing | [testing](architecture/testing.md) |
| 13 | Versioning | [modules](architecture/modules.md), the API snapshot gate |
| 14 | Where the code differs | [findings](architecture/findings.md) |

The rule that code comments cite as "Architecture section 9": nothing is logged between
receiving a frame and sending its answer on a time-critical path; a frame is dumped after its
answer is out.

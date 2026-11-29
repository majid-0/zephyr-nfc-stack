<!--
Copyright (c) 2026 zephyr-nfc-stack contributors
SPDX-License-Identifier: Apache-2.0
Sources: none
-->

# Security policy

## Reporting a vulnerability

Please report a suspected vulnerability privately, not in a public issue or
pull request. Use GitHub's private vulnerability reporting: open the
repository's "Security" tab and choose "Report a vulnerability". Say which
version or commit you tested, what you did, what happened, and, if you can, a
frame, a message or a test that reproduces it.

You will get an answer when the report has been read. A fix is developed in
private, released, and then described in `CHANGELOG.md`; the reporter is
credited if they wish.

## Scope

In scope: a defect that lets bytes received from the air or from a chip cause
more than a failed call. That is:

- the parsing of received data: NFC frames, NDEF messages, tag memory, NCI
  messages and the other protocol layers under `subsys/nfc_stack/`;
- the chip layers and drivers under `drivers/nfc/`;
- the card emulation engine and tags (`subsys/nfc_stack/ce/`).

Memory corruption, an out-of-bounds read or write, a hang that a nearby device
can cause, and a wrong answer that a tag or reader accepts as valid are all in
scope.

Out of scope: the content of an NDEF record (a URI is data, and an application
decides what to do with it), the security of the NFC protocols themselves
(relay, eavesdropping and cloning are properties of the standards), and
problems in Zephyr, a vendor SDK or a chip's firmware.

## No bug bounty

This is a volunteer project. There is no bug bounty and no payment for reports.

## Supported versions

Only the latest release receives fixes.

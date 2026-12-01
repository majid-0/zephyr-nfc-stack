<!--
Copyright (c) 2026 zephyr-nfc-stack contributors
SPDX-License-Identifier: Apache-2.0
Sources: none
-->

# zephyr-nfc-stack

A layered NFC stack for Zephyr RTOS: reader/writer and card emulation over a
chip backend, for the ST25R3916 and ST25R3916B front ends, the PN7160 NCI
controller and the NFCT peripheral of the nRF54 series. It is a Zephyr module.

What was run on which Zephyr tree and on which board, and what has not run on
hardware, is in [doc/status.md](doc/status.md). This file says what the code
does, not what a bench run saw.

## What it does

- **Reader/writer.** The stack polls, resolves collisions, activates a target,
  reports it with its identifier and exchanges commands with it. NDEF read and
  write on Type 2, Type 4 (mapping 2.x) and Type 5 tags, an NDEF record codec,
  and the payloads of Text and URI records.
- **Card emulation.** A Type 2 tag answered from a memory image, a Type 4A tag
  answered from an NDEF message buffer, an ISO-DEP card whose command APDUs go
  to a handler, or a handler that gets every frame.
- **No thread of its own, no allocation at run time.** The stack runs in the
  thread that calls `nfcs_process()`; a stack is one static object; buffers
  belong to the caller. `nfcs_stop()` may come from any thread.
- **One macro for every radio.** `NFCS_STACK_DT_DEFINE()` takes the devicetree
  node of the radio and names no chip; the build picks the backend or the radio
  that the node has.
- **One meaning per error code.** The table is `include/nfc_stack/errors.h`.

### Per radio

| Radio | Bus | Role | Technologies and tags |
|---|---|---|---|
| ST25R3916, ST25R3916B (`st,st25r3916`, `st,st25r3916b`) | SPI | Reader through the digital backend; card emulation through the radio of `rf.h` | Poll NFC-A at 106 kbit/s: Type 2 tags and ISO-DEP (Type 4A) cards, up to four resolved in one poll. NFC-B, NFC-F and NFC-V poll with `CONFIG_NFC_STACK_POLL_B`, `_POLL_F` and `_POLL_V` (off by default): Type 4B as ISO-DEP, Type 3, Type 5. Listen as NFC-A: Type 2 and Type 4 tags, APDU and frame cards; as NFC-F, frame cards with `CONFIG_NFC_STACK_ST25R3916_LISTEN_F` (off by default). |
| PN7160, PN7161 (`nxp,pn7160`) | I2C or SPI | Reader through the NCI backend; card emulation through its ISO-DEP listen side | Poll NFC-A, NFC-B, NFC-F and NFC-V: Type 2 on the Frame RF Interface, ISO-DEP, Type 3 on NFC-F. Listen: the Type 4 tag and the APDU card on NFC-A, the APDU card on NFC-B. |
| nRF54 NFCT (`nordic,nrf-nfct`, `nordic,nrf-nfct-v2`) | on chip | Card emulation through the radio of `rf.h` | Listen NFC-A at 106 kbit/s: Type 2 tag, Type 4A tag, APDU card, or the frame or raw frame handler. No poll. |

Not built: Type 4B card emulation on a radio, the extended length fields and
mapping 3.0 of a Type 4 tag, NFC-A and NFC-B bit rates above 106 kbit/s, NFC-V
card emulation on a chip, NFC-F card emulation other than the ST25R3916's frame
cards, a thread of the stack's own for emulation, a Type 2 tag or a frame
handler on an NCI controller, field events from an NCI controller, making a
Type 2 tag read-only and formatting a blank tag, record types other than Text
and URI, and Initial RF Collision Avoidance (the field goes on without checking
for another reader). Each header states its own departures from the
specifications.

## A reader in ten lines

```c
/* The chip's devicetree node names the backend the stack runs on. */
NFCS_STACK_DT_DEFINE(stack, DT_NODELABEL(nfc));

static const struct nfcs_discovery_cfg cfg = {
	.poll_techs = NFCS_TECH_BIT(NFCS_TECH_A),
};

nfcs_start(&stack, &cfg);

while (nfcs_process(&stack, &event, K_FOREVER) == 0) {
	/* event.type == NFCS_EVT_TARGET_FOUND */
	nfcs_rw_exchange(&stack, &xfer);
	nfcs_rw_release(&stack, NFCS_RELEASE_SLEEP);
}
```

`nfcs_rw_read_ndef()` and `nfcs_rw_write_ndef()` read and write the NDEF
message of the active tag whatever its type; `nfcs_rw_ndef_len()` and
`nfcs_rw_read_ndef_range()` read its length and a part of it. The error
handling the samples show (`-EIO` means stop and start again) is in
`include/nfc_stack/stack.h`. To tell a card family from another,
`nfcs_target_nfca()` gives an NFC-A target's SENS_RES and SEL_RES and
`nfcs_target_iso_dep()` the RATS Response of an ISO-DEP target.

For a trace, `nfcs_set_frame_tap()` hands every frame of a polling session to a
callback and `nfcs_set_event_cb()` hands it each event. `nfcs_rw_reactivate()`
wakes a target that stopped answering after an error, `nfcs_rw_release()` with
`NFCS_RELEASE_FIELD_RESET` switches the field off so that every card starts
again, and `nfcs_rw_t3t_poll()` polls a Type 3 target for a System Code.

## Card emulation

```c
NFCS_STACK_DT_DEFINE(card, DT_NODELABEL(nfc_card));
NFCS_CE_T2T_DEFINE(tag, &id, mem, sizeof(mem), false);

const struct nfcs_discovery_cfg cfg = {.listen = &tag};

nfcs_start(&card, &cfg);
while (nfcs_process(&card, &event, K_FOREVER) == 0) {
	/* NFCS_EVT_FIELD, NFCS_EVT_CE_ACTIVATED, NFCS_EVT_CE_DEACTIVATED, or
	 * NFCS_EVT_CE_NDEF_WRITTEN when a reader wrote a Type 4 tag's message */
}
```

The profiles are in `include/nfc_stack/ce.h`. The listen engine runs inside
`nfcs_process()` of the thread that started the stack.

## Devicetree

An ST25R3916B on an SPI bus, with the chip's IRQ pin; `st,supply-mode` is
required (`"3v3"` for a supply of 2.4 V to 3.6 V, `"5v"` above that):

```dts
&spi1 {
	nfc: st25r3916b@0 {
		compatible = "st,st25r3916b";
		reg = <0>;
		spi-max-frequency = <5000000>;
		irq-gpios = <&gpio0 3 GPIO_ACTIVE_HIGH>;
		st,supply-mode = "3v3";
		st,strong-io-drive;
	};
};
```

A PN7160 on I2C, with the IRQ and VEN pins (DWL_REQ when the board wires it):

```dts
&i2c1 {
	pn7160: pn7160@28 {
		compatible = "nxp,pn7160";
		reg = <0x28>;
		irq-gpios = <&gpio0 4 GPIO_ACTIVE_HIGH>;
		ven-gpios = <&gpio0 5 GPIO_ACTIVE_HIGH>;
		dwl-req-gpios = <&gpio0 6 GPIO_ACTIVE_HIGH>;
	};
};
```

The compatible says which ST chip is expected: the driver reads the chip's
identity register and leaves the device not ready if another chip answers. The
bindings are in `dts/bindings/nfc/`.

To keep a chip in its lowest-power state whenever nothing uses it, enable
`CONFIG_PM_DEVICE` and `CONFIG_PM_DEVICE_RUNTIME` and add
`zephyr,pm-device-runtime-auto;` to the node. The stack powers a radio only
while its state needs it; with runtime PM the radio is suspended when
`nfcs_stop()` returns. System-managed device PM does not suspend the
ST25R3916.

## Use it in a project

### From a fresh clone

The module is built and tested against upstream Zephyr v4.5.0, the
version the workflow in `.github/workflows/verify.yml` uses. Make a Zephyr
workspace, clone the module beside it and name it as an extra module:

```bash
python3 -m venv .venv && . .venv/bin/activate && pip install west
west init -m https://github.com/zephyrproject-rtos/zephyr --mr v4.5.0 ws
cd ws
west update --narrow -o=--depth=1
pip install -r zephyr/scripts/requirements-base.txt
west zephyr-export
west sdk install --toolchains arm-zephyr-eabi
git clone https://github.com/majid-0/zephyr-nfc-stack.git nfc_stack

west build -p always -b mps2/an385 nfc_stack/samples/tag_scan \
  -- -DZEPHYR_EXTRA_MODULES=$PWD/nfc_stack
west build -t run
```

`ZEPHYR_EXTRA_MODULES` (a CMake argument, or an environment variable) is
all an application needs to find the module.

### In your own west workspace

Add the module to your `west.yml` with the snippet in
[doc/west-snippet.yml](doc/west-snippet.yml), run `west update`, and enable
`CONFIG_NFC_STACK=y` and the parts you need (`menuconfig` lists every
`NFC_STACK_*` symbol; each can be left out to save flash and RAM,
[doc/footprint.md](doc/footprint.md) gives the cost of each profile).

The module builds on upstream Zephyr and on the Zephyr of nRF Connect SDK; the
versions that were run are in the first table of
[doc/status.md](doc/status.md). `include/nfc_stack/compat.h` maps the few names
that differ. A workspace module that binds the same devicetree compatibles as
this one must be left out of the build.

## Build and run a sample

Six samples use the public API only; each has its own README with the build
commands, the options and what each line it prints means:

- [samples/tag_scan](samples/tag_scan/README.md): finds NFC-A tags, prints each
  target with its identifier, technology, protocol and `max_xfer`, reads blocks
  0 to 15 of a Type 2 tag and reports an ISO-DEP target.
- [samples/ndef_rw](samples/ndef_rw/README.md): reads the NDEF message of a
  Type 2 or Type 4 tag, prints it as bytes and record by record, and with
  `CONFIG_NDEF_RW_WRITE=y` writes a three-record message and reads it back.
- [samples/select_target](samples/select_target/README.md): several cards in
  the field; lists them, chooses one and reads it.
- [samples/pump_thread](samples/pump_thread/README.md): runs the stack's pump
  in a thread of its own and hands the events to the main thread.
- [samples/low_power](samples/low_power/README.md): sleeps between polls with
  runtime power management and low-power card detection, and wakes on a card.
- [samples/ce_t4t](samples/ce_t4t/README.md): the board is a Type 4 tag that a
  phone or a reader reads.

The samples build for `mps2/an385` and run in QEMU there against the emulated chip (no card is in its
field, so only start-up and empty polls run there):

```bash
west build -p always -b mps2/an385 -d build-tag-scan-qemu samples/tag_scan
west build -d build-tag-scan-qemu -t run
```

On a board they need a devicetree overlay with the chip's node, as in
`tests/hw/st25r3916_check/README.md`, section "The board's devicetree":

```bash
west build -p always -b nrf54lm20dk/nrf54lm20b/cpuapp -d build-tag-scan \
  samples/tag_scan -- -DEXTRA_DTC_OVERLAY_FILE=/path/to/my_board.overlay
west flash -d build-tag-scan
```

`tests/hw/` holds applications for a real board: `st25r3916_check` (brings the
chip up, sends REQA and an anticollision frame and sweeps the receiver
settings), `nfct_check` (listens as a Type 2 platform) and `three_radios`.

## Tests

The tests run in QEMU on `qemu_cortex_m3` and `mps2/an385`, the chip layers
against emulated chips written from the datasheets. Each `testcase.yaml` and
`sample.yaml` names its board.

```bash
west twister -T tests -T samples -p qemu_cortex_m3 -p mps2/an385
```

[CONTRIBUTING.md](CONTRIBUTING.md) says how to run the checks of a change, and [doc/testing.md](doc/testing.md) says where a test goes and how
the suites are built.

## Where things are

| Path | Contents |
|---|---|
| `include/nfc_stack/` | The public API: `stack.h`, `rw.h`, `xfer.h`, `ndef.h`, `ndef_wkt.h`, `ce.h`, `rf.h`, `errors.h`, `types.h`, `drivers/` and `test/` |
| `subsys/nfc_stack/core/` | Discovery pump, stop protocol, reader/writer path, argument checks |
| `subsys/nfc_stack/backend/` | The backends: `digital/` (host-side NFC digital protocol over `rf.h`) and the NCI backend's devicetree glue |
| `subsys/nfc_stack/nci/` | The chip-independent NCI 2.0 core and an emulated NCI controller |
| `subsys/nfc_stack/rf/` | The dispatch layer behind `rf.h` and the radio providers |
| `subsys/nfc_stack/tag/` | Tag layers: Type 2, Type 4, Type 5 |
| `subsys/nfc_stack/ce/` | Card emulation: the listen engine, the Type 2 and Type 4 tags |
| `subsys/nfc_stack/ndef/` | The NDEF record codec and the Text and URI payloads |
| `subsys/nfc_stack/test/` | The card model for application tests (`CONFIG_NFC_STACK_TEST_CARD_MODEL`) |
| `drivers/nfc/` | Chip layers: `st25r3916/`, `pn7160/`, `nfct/`, and the skeletons `skelfe/` and `skelnci/` |
| `dts/bindings/nfc/` | Devicetree bindings |
| `samples/`, `tests/` | The samples, and the suites with the applications for a real board in `tests/hw/` |
| `scripts/` | The checks (`verify.sh`, `check_gates.sh`, `check_headers.sh`, ...) |
| `doc/` | Documents, below |

| Document | Contents |
|---|---|
| [doc/status.md](doc/status.md) | Supported Zephyr versions, what was run on each radio, accepted limits, what has not run on hardware |
| [doc/porting.md](doc/porting.md) | Adding a chip, from the skeleton chips |
| [doc/testing.md](doc/testing.md) | Where a test goes, how small it is, the variants and shared helpers |
| [doc/footprint.md](doc/footprint.md) | Flash and RAM per profile |
| [doc/misra-deviations.md](doc/misra-deviations.md) | MISRA deviations |
| [doc/release.md](doc/release.md) | The release checklist |
| [CHANGELOG.md](CHANGELOG.md) | Changes to the public API; the version is in `include/nfc_stack/types.h` |
| [CONTRIBUTING.md](CONTRIBUTING.md) | Layout, commands, rules for a change |
| [PROVENANCE.md](PROVENANCE.md) | How this code is written: from public documents, and every file names the documents it was written from |

## Trademarks

Zephyr is a trademark of The Linux Foundation. MIFARE, MIFARE Classic, MIFARE
DESFire, MIFARE Ultralight and NTAG are trademarks of NXP B.V. FeliCa is a
registered trademark or a trademark of Sony Group Corporation or its
affiliates. NFC Forum and the NFC Forum logo are trademarks of the Near Field
Communication Forum. Other names are the trademarks of their owners. This
project is not affiliated with or endorsed by any of them; a card or chip is
named only to say what the code works with.

## Licence

Apache-2.0. See [LICENSE](LICENSE).

<!--
Copyright (c) 2026 zephyr-nfc-stack contributors
SPDX-License-Identifier: Apache-2.0
Sources: NXP PN7160/PN7161 data sheet Rev 4.2 Tables 19, 20, 30; NXP UM11495 Rev 1.8
         Table 98; NXP AN12988 Rev 1.6 section 7.5
-->

# Adding an NFC chip

This guide is for adding a new NFC chip. It describes the code as it is now
and says where something is missing. A port starts from one of the two
skeleton chips in the tree (section 2), which are built and run with every
other suite, so they keep working as the code changes.

The steps in short are in the skill `doc/skills/add-nfc-radio`. Adding a
poll technology and adding a card-emulation kind are sections 10 and 11, with
the skills `doc/skills/add-nfc-technology` and `doc/skills/add-ce-kind`.

## 1. Choosing the path

- **A register-level front end** (ST25R3916, the nRF54 NFCT peripheral) only
  moves frames. The host runs the protocol. You write a chip layer under
  `drivers/nfc/<chip>/` and a radio provider behind `include/nfc_stack/rf.h`.
- **An NCI controller** (PN7160) runs the protocol itself. You write a thin
  chip part under the shared NCI 2.0 core (`subsys/nfc_stack/nci/`): the
  transport, the reset pins and the chip's own start-up steps.

| | Front end | NCI controller |
|---|---|---|
| You write | Chip layer, devicetree binding, Kconfig, radio provider (`struct nfcs_rf_api`, `struct nfcs_rf_caps`), emulated chip or peripheral model, conformance target | Chip part: `struct nfcs_nci_chip_api`, `struct nfcs_nci_chip_desc`, transport, reset, vendor init, emulated personality, binding, Kconfig |
| You get | The `rf.h` dispatch layer and its checks, the conformance library `tests/rf/conformance/lib`, card emulation (`ce.h`) if the radio listens on NFC-A with `NFCS_RF_FEAT_LISTEN_AUTO_SDD` | The NCI core (`nci.h`): reset and init, segmentation, credits, abort. The NCI backend (`nci_backend.h`): NFC-A poll, Type 2 on the Frame RF Interface, ISO-DEP on the ISO-DEP RF Interface, the activation data. Then the tag layers, NDEF and `rw.h` on top |
| Registered as | `nfcs_rf_dt_<N>` (`NFCS_RF_DT_NAME()`) | `nfcs_backend_dt_<N>` (`NFCS_BACKEND_DT_NAME()`) in `subsys/nfc_stack/backend/nci_dt.c` |

`NFCS_STACK_DT_DEFINE(name, node)` names no chip and works on every radio
here: `tests/build/three_radios` builds and `tests/integration/three_radios`
runs one stack on an ST25R3916B, a PN7160 and an NFCT in one image.

### What is not there yet

- **Poll on a new front end gets the reader stack by one line.** The
  host-run backend (`subsys/nfc_stack/backend/digital/`) runs over any
  radio of `rf.h` with the RF tier for poll NFC-A and names no chip
  (`tests/backend/digital_fake` runs it over the fake radio with no chip
  layer built). A new poll front end adds its compatibles to
  `subsys/nfc_stack/backend/digital_dt.c`, as it adds them to the extern
  list of `rf.h`, and gets `rw.h`, the tag layers and NDEF above its radio.
- **Technologies.** Discovery on the ST25R3916 asks NFC-A, then NFC-B
  (106 kbit/s), NFC-F (212 and 424 kbit/s) and NFC-V, in the polling order
  of Activity 2.3. The PN7160 and the NFCT stay NFC-A at 106 kbit/s.
- **Roles of the existing radios:**

| Radio | Interface | Role | Tier |
|---|---|---|---|
| ST25R3916, ST25R3916B (`rf_st25r3916.c`) | `rf.h` | Poll NFC-A, NFC-B, NFC-F, NFC-V; listen NFC-A | `NFCS_TIER_RF`; features `NFCS_RF_FEAT_DIRECT_CLAIM`, `NFCS_RF_FEAT_COLLISION_POS`, `NFCS_RF_FEAT_POLL_CALLER_PARITY`, `NFCS_RF_FEAT_LPCD`, `NFCS_RF_FEAT_LISTEN_AUTO_SDD`, `NFCS_RF_FEAT_LISTEN_EXACT_A`, `NFCS_RF_FEAT_FIELD_INFO`; NFCID1 up to 7 bytes in listen |
| ST25R3916, ST25R3916B (digital backend over that radio) | backend | Poll NFC-A: Type 2, ISO-DEP; NFC-B: Type 4B; NFC-F: Type 3; NFC-V: Type 5 | - |
| NFCT (`rf_nfct.c`) | `rf.h` | Listen NFC-A | `NFCS_TIER_RF`; features `NFCS_RF_FEAT_DIRECT_CLAIM`, `NFCS_RF_FEAT_LISTEN_AUTO_SDD`, `NFCS_RF_FEAT_FIELD_INFO`, `NFCS_RF_FEAT_LISTEN_AUTO_SLEEP`, `NFCS_RF_FEAT_LISTEN_CALLER_PARITY` |
| PN7160 (NCI backend) | backend | Poll NFC-A: Type 2, ISO-DEP; with `CONFIG_NFC_STACK_PN7160_TAGCMD`, a target on its vendor RF interface (`NFCS_PROTO_VENDOR`) | - |

- Only the test fake (`tests/support/rf_fake.c`) has a session handle.

## 2. Starting from a skeleton

Two invented chips stand in for a real one. Each has a register map or
a facts file in place of a data sheet, an emulated chip written from that
file, and the suites a real chip must pass, green. Their compatibles use
the `vnd` prefix, which Zephyr keeps for examples and tests, and no board
has such a node, so they are built only by their own tests.

| | Front end: `skelfe` | NCI controller: `skelnci` |
|---|---|---|
| The chip's "data sheet" | `drivers/nfc/skelfe/skelfe_reg.h` | `drivers/nfc/skelnci/skelnci.h` |
| Chip layer or chip part | `drivers/nfc/skelfe/skelfe.c`, interface `include/nfc_stack/drivers/skelfe.h` | `drivers/nfc/skelnci/skelnci.c` |
| Emulated chip | `drivers/nfc/skelfe/skelfe_emul.c` (SPI, registers, FIFO, IRQ line, a queue of answers) and `skelfe_emul.h`, its interface to the tests | `drivers/nfc/skelnci/skelnci_emul.c` (I2C, IRQ and EN pins, one own command, in front of `nci_emul.h`) and `skelnci_emul.h` |
| Radio provider or backend | `subsys/nfc_stack/rf/rf_skelfe.c` | the `vnd_skelnci` line in `subsys/nfc_stack/backend/nci_dt.c` |
| Binding | `dts/bindings/nfc/vnd,skelfe.yaml` | `dts/bindings/nfc/vnd,skelnci.yaml` |
| Kconfig, CMake | `drivers/nfc/skelfe/`, `NFC_STACK_RF_SKELFE` in `subsys/nfc_stack/rf/Kconfig` | `drivers/nfc/skelnci/` |
| Registered in | the `vnd_skelfe` lines of `include/nfc_stack/rf.h` | `nci_dt.c` |
| Suites (the whole directory, `pm_runtime.overlay` included) | `tests/rf/skelfe`: suite `rf_conf` without PM, 130 cases, 66 run and 64 skip; suite `rf_skelfe_power` without PM, with PM, with runtime PM and with asynchronous runtime PM | `tests/drivers/skelnci`: suite `nci_core` (66 cases) without PM; the backend conformance suites `be_conf`, `be_conf_errors` and `be_conf_activation` (33 cases, 2 skip) and `skelnci_session` without PM, with PM, with runtime PM |
| Not covered | the chip layer's own cases (`tests/drivers/<chip>`), when the chip has behaviour the provider does not reach | end-to-end NDEF and `NFCS_STACK_DT_DEFINE()` on the node: write them in the shape of `tests/integration/pn7160_ndef` and `tests/integration/three_radios` |

Every `skelfe` skip is something the chip cannot do (listen, low-power card
detection, a session handle, NFC-B, NFC-F and NFC-V, caller parity), or a
fault the emulator can only give as `-EIO` on the bus
(`RF_CONF_FAIL_EXACT`, `RF_CONF_CLAIM_ENODEV`; as for the ST25R3916).

To start a port:

1. Pick the chip's name for files and symbols: lower case letters and
   digits, no underscore (the layering gate pairs `rf/rf_<chip>.c` with
   `<nfc_stack/drivers/<chip>.h>` by that name). `scripts/check_gates.sh`
   takes every directory name under `drivers/nfc/` as a chip name and looks
   for it, ignoring case, in the `#include` lines of the other chips and of
   `subsys/nfc_stack/`, and anywhere in `subsys/nfc_stack/nci/`. So the
   name must not be part of another chip's name, of a header name or of a
   word in the NCI core: `git grep -i <name>` must find nothing before you
   start.
2. Copy, renaming every file from the skeleton's name to the chip's:
   - front end: `drivers/nfc/skelfe/` to `drivers/nfc/<chip>/`,
     `include/nfc_stack/drivers/skelfe.h`, `subsys/nfc_stack/rf/rf_skelfe.c`,
     `dts/bindings/nfc/vnd,skelfe.yaml` and `tests/rf/skelfe/` to
     `tests/rf/<chip>/`;
   - NCI controller: `drivers/nfc/skelnci/` to `drivers/nfc/<chip>/`,
     `dts/bindings/nfc/vnd,skelnci.yaml` and `tests/drivers/skelnci/` to
     `tests/drivers/<chip>/`.

   In the copies, replace `skelfe` or `skelnci` and `SKELFE` or `SKELNCI`
   everywhere: the compatible `"vnd,skelfe"` becomes `"<vendor>,<chip>"`,
   and its macro form `vnd_skelfe` becomes `<vendor>_<chip>`. Then rewrite
   by hand the text that described the skeleton: the `SKELETON:` comments,
   the Kconfig prompts and help texts, and the descriptions in the binding
   and in `testcase.yaml`.
3. Add the same lines the skeleton adds to the shared files, each after the
   skeleton's own: `rsource` in `drivers/nfc/Kconfig`,
   `add_subdirectory_ifdef` in `drivers/nfc/CMakeLists.txt`, and, for a
   front end, the hidden `NFC_STACK_RF_<CHIP>` (with its own help text) in
   `subsys/nfc_stack/rf/Kconfig`, the source line in
   `subsys/nfc_stack/CMakeLists.txt` and the `NFCS_RF_DT_EXTERN` lines in
   `rf.h`; for an NCI controller, the line in `nci_dt.c`. Add the chip's
   own rows to the tables of `README.md` and `PROVENANCE.md`, as the
   skeleton has. `git grep -n -i skelfe` (or `skelnci`) lists every place.
4. Add the chip's `NFC_STACK_<CHIP>` and `NFC_STACK_<CHIP>_EMUL` to
   `kconfig_exempt` in `scripts/check_gates.sh`, and a line for each to the
   comment above it with the reason the real chips have ("follows the
   devicetree", "off only on a real board"); or give each a scenario that
   builds with it off.
5. Format: a rename that changes the name's length moves the aligned
   backslashes of the `*_DEFINE` macros and can push a line past 100
   columns. Run the pinned clang-format on every copied `.c` and `.h` file:
   `clang-format -i --style=file:$ZEPHYR_BASE/.clang-format <files>`, with
   version 23.1.5 (`CONTRIBUTING.md`; `pip install clang-format==23.1.5`).
6. Build and run the copied suite before changing anything else. It must
   give the counts of the table above:
   `west twister -T tests/rf/<chip> -p mps2/an385 -x CONFIG_COMPILER_WARNINGS_AS_ERRORS=y`
   (`tests/drivers/<chip>` for an NCI controller), and
   `scripts/check_gates.sh` and `scripts/check_headers.sh` pass; both also
   read files git does not know yet.
7. Then replace the data-sheet file with the chip's own and rewrite, from
   the data sheet, everything a `PORT` comment names, in the chip layer or
   part and in the emulator, keeping the suite green. Write what the table
   says is not covered, and finish with section 9.

## 3. What a chip offers: tiers and features

A chip advertises what it can do, as tiers and features, and nothing more:

- **A frame-level radio** states, per role and technology, the tiers it
  carries (`tiers[role][tech]` of `struct nfcs_rf_caps`) and its features:
  which technologies it polls or listens on, and, where the chip can,
  raw frames with the parity given by the caller
  (`NFCS_RF_FEAT_POLL_CALLER_PARITY`, `NFCS_RF_FEAT_LISTEN_CALLER_PARITY`).
- **A controller** offers its standard interfaces (for NCI, the Frame and
  ISO-DEP RF Interfaces), and any vendor RF interface it has as one more
  tier.

Card families and their ciphers live in the application, never in the
stack or in a chip part. The application tells families apart from the
activation data (`nfcs_target_nfca()`, `nfcs_target_iso_dep()`) and speaks
to them through the tier the chip offers. A port never adds a card-family
API, a family's name or a cipher.

Raw frames. A radio with the RF tier that can send and receive NFC-A
frames at 106 kbit/s with the caller's own parity bits (`NFCS_RF_CALLER_PARITY`)
advertises `NFCS_RF_FEAT_POLL_CALLER_PARITY`, `NFCS_RF_FEAT_LISTEN_CALLER_PARITY`
or both, and fills `max_frame_caller_parity[NFCS_TECH_A]` of its
`struct nfcs_rf_caps`: the largest such frame, read with
`NFCS_RF_LIMIT_MAX_FRAME_CALLER_PARITY`, at most its `max_frame` and 0
without the feature. It is smaller where the chip carries each parity bit
as one more bit of its buffer: 455 bytes on the ST25R3916 (poll), 228 on
the NFCT (listen). The dispatch layer refuses a longer caller-parity frame
with `-EMSGSIZE` (on a session handle, the provider does);
`tests/rf/conformance` checks both ends.

Vendor RF interface. A controller's chip part declares each vendor RF
interface in its `struct nfcs_nci_chip_desc`: `vendor_intfs` and
`vendor_intf_count` (at most `NFCS_NCI_VENDOR_INTF_MAX`), each a
`struct nfcs_nci_vendor_intf` with the RF Protocol and RF Interface (both
in 0x80 to 0xFE, NCI 2.0 Tables 133 and 134), `xchg_overhead`, and the
four byte-level functions of `struct nfcs_nci_vendor_ops`: `xchg_wrap` and
`xchg_unwrap` for a raw exchange, `op_wrap` and `op_unwrap` for a vendor
primitive by number. They build and read data messages only; the NCI
backend maps the interface in Poll Mode when `CORE_INIT_RSP` lists it,
reports the target as `NFCS_PROTO_VENDOR` and carries `nfcs_rw_exchange()`
and `nfcs_rw_vendor()`. `pn7160_tagcmd.c` behind
`CONFIG_NFC_STACK_PN7160_TAGCMD` is the example.

Card families stay in the application on both tiers: `scripts/check_gates.sh`
fails on a card-family word (mifare, desfire, crypto1, ntag, as whole
words) in `include/nfc_stack/` outside `drivers/`, in `subsys/`, or in
`tests/` outside `tests/drivers/`.

## 4. Front-end path

1. **Chip layer.** Create `drivers/nfc/<chip>/` with a `Kconfig` that
   defines `NFC_STACK_<CHIP>`, a `CMakeLists.txt`, and the driver. Hook them
   into `drivers/nfc/Kconfig` (`rsource`) and `drivers/nfc/CMakeLists.txt`
   (`add_subdirectory_ifdef`). Use the `DT_INST_…` macros and Zephyr
   device PM. The provider's view of the chip goes in
   `include/nfc_stack/drivers/<chip>.h` (as `st25r3916.h` and `nfct.h`).
   The chip layer includes nothing of the stack above it.
2. **Binding.** `dts/bindings/nfc/<vendor>,<chip>.yaml`, citing the
   datasheet sections of its properties (`st,st25r3916-common.yaml`). The
   NFCT uses Zephyr's own `nordic,nrf-nfct` bindings.
3. **Register access.** For a chip on SPI or I2C, a bus file
   (`st25r3916_bus.c`). For an on-chip peripheral, a small interface,
   `drivers/nfc/nfct/nfct_hw.h` (`nfct_hw_read()`, `nfct_hw_write()`, three
   clock calls), with `nfct_hw_soc.c` for the SoC and `nfct_model.c` for
   tests (`CONFIG_NFC_STACK_NFCT_MODEL`).
4. **Provider.** Write `subsys/nfc_stack/rf/rf_<chip>.c`. It includes
   `rf_provider.h` and fills two constant tables. Build it from
   `subsys/nfc_stack/CMakeLists.txt` under its own symbol: a hidden
   `NFC_STACK_RF_<CHIP>` in `subsys/nfc_stack/rf/Kconfig` (the ST25R3916
   pattern) or the driver's own symbol (the NFCT pattern).
   - `struct nfcs_rf_caps`: `tiers[role][tech]` (`NFCS_TIER_RF`,
     `NFCS_TIER_FRAME`, `NFCS_TIER_ISO_DEP`), `features` (a mask of
     `BIT(enum nfcs_rf_feature)`), `max_frame[tech]`, `nfcid1_max`,
     `reply_us[tech]`, `transport_ms`, `fwt_fc_max`,
     `bitrates[role][tech]`. Anything you do not set stays 0, which means
     "cannot".
   - `struct nfcs_rf_api`: `abort` is required. Every other operation may be
     NULL, but a NULL operation must match a zero capability, and a
     non-NULL one a non-zero capability:

| Operations | Non-NULL if and only if |
|---|---|
| `claim`, `release`, `set_mode`, `reset`, `chip_reset` | `NFCS_RF_FEAT_DIRECT_CLAIM` |
| `field`, `transceive` | a poll tier is non-zero (`field` is NULL on a session handle) |
| `lpcd_wait` | `NFCS_RF_FEAT_LPCD` |
| `listen_start_a`, `_b`, `_f`, `_v` | the listen tier of that technology is non-zero |
| `listen_wait`, `listen_send`, `listen_skip`, `listen_stop` | any listen tier is non-zero |

   `ready` is optional and may be non-NULL only where `claim` is: it
   says whether the chip device is ready, and `nfcs_rf_attach()` refuses a
   radio whose chip is not (NULL: always ready; any thread, no bus access,
   no blocking; `rf_provider.h`). The ST25R3916 provider sets it.

   `nfcs_rf_provider_check()` checks this rule; the conformance suite runs
   it. The top comment of `rf_provider.h` splits the other checks between
   the dispatch layer (`rf.c`) and the provider, which also wakes on abort
   (`nfcs_rf_abort_pending()`) and states the bound of each call that
   cannot be cut short. `field(true)` should do initial RF collision
   avoidance; the ST25R3916 provider does not yet. The provider may include
   its own chip's header, `<nfc_stack/drivers/<chip>.h>`, and no other.
5. **Register the radio.** For each enabled node, define
   `const struct nfcs_rf NFCS_RF_DT_NAME(node_id)` with `.api`, `.caps`,
   `.config`, `.data`, `.state` (a `struct nfcs_rf_state`), `.session =
   false` and `.radio = NULL`. Use `DT_FOREACH_STATUS_OKAY(<compat>, …)`, as
   the end of `rf_st25r3916.c` and `rf_nfct.c` does. Then add your
   `DT_FOREACH_STATUS_OKAY(<compat>, NFCS_RF_DT_EXTERN)` lines to
   `include/nfc_stack/rf.h`, under your Kconfig symbol. After that,
   `NFCS_RF_DT_GET(node)` works, and `NFCS_STACK_DT_DEFINE()` uses the
   radio (weakly referenced as `nfcs_rf_dt_<N>`) when no backend is
   registered for the node, so a stack on it emulates a card (`ce.h`).
   `subsys/nfc_stack/ce/ce_engine.c` needs `NFCS_RF_FEAT_LISTEN_AUTO_SDD`
   and an NFC-A listen tier, by kind of profile: `NFCS_TIER_RF` for a
   Type 2 image (`NFCS_CE_T2T`), `NFCS_TIER_RF` or `NFCS_TIER_FRAME` for a
   frame handler (`NFCS_CE_FRAME`, whose short frames need `NFCS_TIER_RF`)
   and for a Type 4 tag (`NFCS_CE_T4T`, built with
   `CONFIG_NFC_STACK_CE_T4T`).
6. **Emulated chip or model.** The suites run in QEMU on `mps2/an385`. The
   ST25R3916 emulator (`st25r3916_emul.c`) sits on Zephyr's emulated SPI
   and GPIO controllers (`tests/support/emul_buses.dtsi`); the NFCT model
   behind `nfct_hw.h`. Write yours from the datasheet, not from your
   driver; it counts host misuse as violations that a passing call would
   hide. NFC-A cards are in `tests/support/nfca_card*`.
7. **Conformance.** Add `tests/rf/<chip>/`:
   - `CMakeLists.txt` including `tests/rf/conformance/lib/rf_conf.cmake`
     (the 130 cases of suite `rf_conf`);
   - a `const struct rf_conf_target rf_conf_target` (`.rf =
     NFCS_RF_DT_GET(node)`, `.peer`, `.flags` and the others in
     `rf_conf.h`) and a `struct rf_conf_peer` with the far-end hooks your
     emulator can give, NULL for the rest;
   - `prj.conf`, `boards/mps2_an385.overlay`, `boards/mps2_an385.conf`
     (`CONFIG_QEMU_ICOUNT_SHIFT=0`), `testcase.yaml` with `timeout: 600`
     and one scenario each without PM, with `CONFIG_PM_DEVICE` and with
     runtime PM, whose `pm_runtime.overlay` sets
     `zephyr,pm-device-runtime-auto` on the node.

   A case skips what the capabilities exclude (`RF_CONF_NEED`) or a NULL
   hook cannot script (`RF_CONF_NEED_PEER`); each skip must be something
   the chip cannot do. Examples: `tests/rf/skelfe/src/target.c` (the
   skeleton), `tests/rf/st25r3916/src/target.c`,
   `tests/rf/nfct/src/nfct_target.c`.
8. **Green suites.** `tests/drivers/<chip>` (the chip layer, without device
   PM, with it, and with runtime PM; for a chip layer that only serves the
   provider, as `skelfe`'s, the power scenarios of `tests/rf/<chip>` stand
   for it), `tests/rf/<chip>`,
   `tests/rf/conformance` (the fake, unchanged), and the whole of
   `scripts/verify.sh`.

## 5. NCI path

1. **Chip interface.** In `drivers/nfc/<chip>/<chip>.c`, fill a
   `struct nfcs_nci_chip_api` (`subsys/nfc_stack/nci/nci.h`):
   - `ready`, `pending`, `write`, `read` and `hard_reset` are called without
     a NULL check (`ready` from `nfcs_nci_instance_init()`);
   - `vendor_init`, `ntf_hook`, `session_state` and `session_end` are
     optional (NULL: none). `session_state` is told each change of the
     session's state (discovering, a target, listening, an activated card)
     once, and sets the chip's power behaviour for it (the PN7160's Standby
     mode); `session_end`, called on every stop, gives the chip its
     power-saving mode back where the device stays powered; see "Power"
     below.

   The device's config struct starts with a `struct nfcs_nci_config`
   (`.desc`), and its data struct with a `struct nfcs_nci_data`. Device
   init calls `nfcs_nci_instance_init()` first. The IRQ handler calls
   `nfcs_nci_rx_signal()`. PM suspend calls `nfcs_nci_power_lost()`.
2. **Chip description.** Fill a `const struct nfcs_nci_chip_desc`:
   `boot_time_us`, `rsp_timeout_ms`, `config_rsp_timeout_ms`,
   `credit_timeout_ms`, `write_retries`, `write_retry_delay_ms`,
   `config_nonvolatile`, and for the backend `poll_devices_max`,
   `nak_presence_ok` and `discovery_period_ms`. NCI 2.0 gives no response
   or credit time. Cite your chip's document for each value, or mark it as
   chosen; `pn7160_desc` in `drivers/nfc/pn7160/pn7160.c` is the example.
   For `nak_presence_ok`, read the octet of RF_ISO_DEP_NAK_PRESENCE_NTF on
   the chip, with a card there and with it gone: the PN7160's user manual
   gives 01h for a card in the field (UM11495 Table 73), but the chip sends
   the Status of NCI 2.0 section 8.3.2.5, 00h (doc/status.md, finding 2).
3. **Transports.** One file per bus, each moving exactly one whole packet
   per call (`pn7160_bus.h`, `pn7160_bus_i2c.c`, `pn7160_bus_spi.c`). Built
   per bus with `$(dt_compat_on_bus,…)` in Kconfig. `write` returns
   `-EAGAIN` for a packet the chip refuses; the core then retries.
4. **Reset and vendor init.** `hard_reset` drives the reset or enable pin
   (VEN on the PN7160), busy-waiting at most for the reset pulse; the core
   then waits `boot_time_us`. `vendor_init` runs after `CORE_INIT_RSP` and
   returns `NFCS_NCI_VENDOR_INIT_AGAIN` on pass 0 when it wrote
   configuration that needs another reset (`pn7160_vendor.c`).
5. **Register the backend.** Add one `DT_FOREACH_STATUS_OKAY(<compat>,
   NCI_DT_DEFINE)` line to `subsys/nfc_stack/backend/nci_dt.c`. That file
   is the only place that names NCI chips, by compatible; it includes no
   chip header. `drivers/nfc/<chip>/Kconfig` selects `NFC_STACK_NCI`. A
   stack on the node is then `NFCS_STACK_DT_DEFINE(name, node)`, as for
   the PN7160 in `tests/integration/three_radios`.
6. **Emulated personality.** `pn7160_emul.c` puts the chip's buses, pins
   and own commands in front of the generic emulated controller
   (`nci_emul.h`, `nci_emul_rf.h`). Write yours from the user manual.
7. **Suites to pass.**
   - Core suite: `tests/drivers/pn7160` builds the shared cases of
     `tests/nci/src` and fills `nci_targets[NCI_TARGET_COUNT]` (2, one per
     transport) in `src/fixture.c`. `tests/nci` stays green.
   - Backend suite: the cases of `tests/nci_backend` (`src/test_conformance.c`)
     see the backend only through a `struct conf_desc` (`src/conformance.h`);
     a new chip needs its own application whose `fixture.c` fills one.
   - End-to-end NDEF: `tests/integration/pn7160_ndef`, also PN7160-only;
     a new chip needs its own of the same shape.

   `tests/drivers/skelnci` runs the core suite and the backend conformance
   library (`tests/backend/conformance/lib`, with the NCI fixture
   `tests/support/nci_be_conf.c`) in one application, on three nodes: the
   core suite on two, the conformance cases on the third through the
   backend `nci_dt.c` defines for it. Its `src/fixture.c` fills both
   `nci_targets[]` and `be_conf_target` (`NCI_BE_CONF_COMMON`), and declares
   the suites (`ZTEST_SUITE(nci_core, ...)`, `be_conf`, `be_conf_errors`,
   `be_conf_activation`), which the shared cases leave to the application.

### Declaring the supply voltage

The transmitter takes its supply from the chip's VDD(UP) pin. Declare the
voltage on that pin with `nxp,vdd-up-microvolt`, in microvolts. The driver
does not switch any supply.

- Give the board's supply voltage. With a DC-DC converter in reader mode,
  give the converter's output.
- With `nxp,txldo-config = "cfg1"`, VDD(UP) is tied to VBAT, so the same
  value is also VBAT.
- Allowed range: 2.8 V to 5.8 V (data sheet Table 30, reader mode). With
  `"cfg1"` the upper limit is 5.5 V. A value outside the range fails the build.

When the property is set, the driver reads the power configuration (PMU_CFG,
UM11495 Table 98) at initialisation and does three things:

1. It sets the transmitter voltage to the highest level the chip offers that
   is at most VDD(UP) minus 0.3 V (data sheet Tables 19 and 20, note 1). With
   `"cfg1"` the level is capped at 3.6 V. The level goes in the DC-DC field or
   the bypass field, whichever the chip's configuration uses in reader mode.
2. It turns the TXLDO check on only at exactly 3.6 V or 5 V, and off at any
   other voltage. With the check on at another voltage, the chip does not
   start the field (AN12988 section 7.5).
3. It writes only the values that differ. They go in one EEPROM write, with
   `nxp,txldo-config` if that differs too. The driver logs a warning, resets
   the chip and reads the settings back to check them.

Leave the property out and the driver does not read or write these settings.

A 3.3 V board:

```dts
&i2c0 {
	nfc: pn7160@28 {
		compatible = "nxp,pn7160";
		nxp,vdd-up-microvolt = <3300000>;
		/* irq-gpios, ven-gpios and the other properties as usual */
	};
};
```

The transmitter gets 3.0 V and the TXLDO check is off.

A 5 V board whose VDD(UP) comes from a separate supply or a DC-DC converter:

```dts
&i2c0 {
	nfc: pn7160@28 {
		compatible = "nxp,pn7160";
		nxp,txldo-config = "cfg2";
		nxp,vdd-up-microvolt = <5000000>;
		/* irq-gpios, ven-gpios and the other properties as usual */
	};
};
```

The transmitter gets 4.7 V and the TXLDO check is on.

## 6. Common to both paths

- **Activation data.** A backend fills `nfca` and `iso_dep` of its target
  with `NFCS_BE_EVT_ACTIVATED` (`backend.h`); the application reads them
  through `nfcs_target_nfca()` and `nfcs_target_iso_dep()` (`stack.h`).
  Both backends do so; a chip part under either gets it unchanged.
- **Card models for applications' tests.** `<nfc_stack/test/card_model.h>`
  (`CONFIG_NFC_STACK_TEST_CARD_MODEL`, `subsys/nfc_stack/test/README.md`)
  puts NFC-A, NFC-B, NFC-F and NFC-V cards, one or several, on the antenna of
  an emulated reader, so
  that an application tests its tag-handling code through the stack on each
  chip. A new chip's emulator presents them too: it registers one
  `struct nfcs_card_model_antenna` per instance at boot, with the
  reader's device and the `place`, `add` and `remove_card` functions (one card in
  place of the cards there, one card beside them, one card out), and calls the
  model from its frame path with its own lock held. A front-end emulator, which carries frames
  as they go on air, calls `nfcs_card_model_field()` and
  `nfcs_card_model_rf_a()` (and `_rf_b()`, `_rf_f()`, `_rf_v()` for the other
  technologies) and adds parity and the answer time itself
  (`drivers/nfc/st25r3916/st25r3916_emul_card.c`). A controller emulator on
  the NCI core gets it from `subsys/nfc_stack/nci/nci_emul_card.c`, which
  makes the card a target of the generic emulated controller, of the kind of
  its technology, from `nfcs_card_model_poll_res()` for NFC-B, NFC-F and
  NFC-V: the chip part
  only calls `nfcs_nci_emul_card_register()` at boot
  (`drivers/nfc/pn7160/pn7160_emul_card.c`). Run `tests/integration/card_model`
  with a node of the new chip added.
- **Power.** One rule for every radio (`rf.h`, "Power"): powered only
  while the stack state needs it, suspended otherwise. The holder (the NCI
  backend from start to stop, a radio provider from claim to release; never
  the chip layer) takes the runtime PM reference through the core's one
  helper, `subsys/nfc_stack/core/power.h` (`CONFIG_NFC_STACK_PM`). A put
  between two polls may be delayed by `CONFIG_NFC_STACK_PM_DWELL_MS`; the
  put at a stop is synchronous, and a provider whose claims end between
  polls finishes a delayed suspend in its `detach` op. The chip's PM
  suspend is its lowest-power state, refused with `-EBUSY` while the usage
  count is above 0 or, without runtime PM, while the chip is in use; its
  resume leaves it ready to be brought up; TURN_ON is handled.
  The rule holds where runtime PM is on for the device:
  `CONFIG_PM_DEVICE_RUNTIME` with `zephyr,pm-device-runtime-auto` on the
  node, or `CONFIG_PM_DEVICE_RUNTIME_DEFAULT_ENABLE` (set by nRF Connect
  SDK). The three chips today:

  | Chip | Suspend | Resume, and the bring-up after it | Without runtime PM |
  |---|---|---|---|
  | ST25R3916, ST25R3916B | Power-down mode (en off) | Ready mode: oscillator, regulators, (B) RC calibration; the digital backend claims per poll | Ready mode from boot |
  | PN7160 | VEN low, Hard Power Down | VEN stays low; the session's `nfcs_nci_init()` raises it and runs CORE_RESET, CORE_INIT and the proprietary activation; Standby mode follows the session's state (`session_state`) | VEN high; Standby mode back on at the stop (`session_end`), also when another user still holds the device; the next start skips the reset and initialisation (`nfcs_nci_ready()`) |
  | NFCT | TASKS_DISABLE | Nothing; `nfct_open()` programs the peripheral; the crystal (HFXO) is requested per field (`CONFIG_NFC_STACK_NFCT_CLOCK_PER_FIELD`, default y; n: from the listen start to its stop) | Disabled outside a session; `nfct_close()` gives the crystal back |

  A chip that a state of the session needs out of a power-saving mode (the
  PN7160's Standby mode while it polls or holds a target: the bench found a
  tag missed or late after the chip had entered it, `doc/status.md`) sets
  that in `session_state` and undoes it in `session_end`, never with a user
  option. Test the rule in the chip's own suites (with
  and without runtime PM) and add the node to the runtime PM scenario of
  `tests/integration/three_radios` (`src/test_power.c`).
- **Two Zephyr versions.** The module builds on Zephyr 4.5 and on Zephyr
  4.4 as shipped in nRF Connect SDK v3.4. Write against the 4.5 names.
  Where 4.4 has the same thing under an older name, add a rename to
  `include/nfc_stack/compat.h`, keyed on the symbol, never on a version
  number, and include `<nfc_stack/compat.h>` after the Zephyr header that
  defines it (`st25r3916.c`, `pn7160.c`). `CONTRIBUTING.md` has the rule.

## 7. Rules for every port

- Write from the data sheet, the user manual and the NFC Forum and ISO/IEC
  specifications only. Never open another implementation of these chips or
  of NFC, and never write one from memory (`CONTRIBUTING.md`, rules 1 and 2;
  `PROVENANCE.md`).
- Every constant from a chip or a standard cites its document and section
  next to it, for example `/* UM11495 Rev 1.8, Table 98 */`. A value no
  document gives is marked as chosen or as tuned on the bench.
- Every source, build and devicetree file starts with the copyright, SPDX
  and `Sources:` lines (`scripts/check_headers.sh`).
- `scripts/check_gates.sh` checks the layers. A chip layer includes no
  other chip's header and nothing of the stack: not `stack.h`, `rw.h`,
  `xfer.h`, `rf.h`, `ce.h`, `rf_provider.h` or a backend header (an NCI
  chip part includes the core's `nci.h`, which is its interface). Nothing under
  `subsys/nfc_stack/` includes a chip header, with one exact exemption: a
  provider `rf/rf_<chip>.c` its own chip's header only. `subsys/nfc_stack/nci/` names
  no chip. It also checks heap calls, citations of working documents and a
  `=n` scenario per Kconfig option.
- Similarity with known implementations and attribution lines are also
  checked on every change, by rules of the project run outside this
  repository.

## 8. Bench

A first hardware run should log the device ready and its identity read;
claim, mode and field (or listen start) returning 0; for a reader, an
activation with the NFCID1; for a listener, activation, the reader's frames
and timely answers; and a release that leaves the field off. A reader needs
a card (a real Type 2 tag, or an nRF54 NFCT peripheral emulating one); an
emulating radio needs a reader (the ST25R3916 or the PN7160).
`tests/hw/st25r3916_check` and `tests/hw/nfct_check` are the check
applications; each README says how to run it. The ST25R3916B has run
against real Type 2 tags and against cards emulated by the DK's own NFCT
peripheral. The stack's NFCT radio and the PN7160 part have not run on
hardware yet, and there is no check application for the PN7160.

## 9. Checklist

- [ ] `drivers/nfc/<chip>/` (driver, `NFC_STACK_<CHIP>`, CMake) hooked into
      `drivers/nfc/`; `dts/bindings/nfc/<vendor>,<chip>.yaml`
- [ ] Device PM; emulated chip or model, with violation counting
- [ ] Capabilities stated as tiers and features; no card-family API
- [ ] Front end: `subsys/nfc_stack/rf/rf_<chip>.c` with `struct nfcs_rf_caps`
      and `struct nfcs_rf_api`; `nfcs_rf_provider_check()` returns 0
- [ ] Front end: `NFCS_RF_DT_NAME()` defined per node; `NFCS_RF_DT_EXTERN`
      lines in `rf.h`; built from `subsys/nfc_stack/CMakeLists.txt`
- [ ] Front end: `tests/rf/<chip>/` with `rf_conf_target`; skips justified
- [ ] NCI: `struct nfcs_nci_chip_api`, `struct nfcs_nci_chip_desc`,
      transports, `hard_reset`, `vendor_init`; line in `nci_dt.c`
- [ ] NCI: core suite on the chip part, backend conformance, end-to-end NDEF
- [ ] `NFCS_STACK_DT_DEFINE()` on the new node builds and runs
- [ ] Without PM, with PM, with runtime PM: `tests/drivers/<chip>/` (an NCI
      controller; a front end whose chip layer has behaviour the provider
      does not reach), or the scenarios of `tests/rf/<chip>/` (a front end
      whose chip layer only serves the provider, as `skelfe`); and a
      build with the option off (or a reasoned exemption)
- [ ] Builds on Zephyr 4.5 and 4.4; renames only in `compat.h`
- [ ] Constants cited, file headers, `verify.sh` green
- [ ] `README.md` and `PROVENANCE.md` updated; a first bench run, its log kept

## 10. Adding a technology

This section is for a new poll technology on the host-run digital backend,
such as NFC-V was. The steps in short, as a list to work through, are in the
skill [add-nfc-technology](skills/add-nfc-technology/SKILL.md). Nothing in
the code lists the technologies in one place: a contributor touches each of
the places below, and the build or a test stops them if one is missed.

NFC-V is the model, because it needs every step. Read `activity_nfcv.c` and
`activity_nfcv.h` in `subsys/nfc_stack/backend/digital/` with this section.

1. **The name.** The technology is a value of `enum nfcs_tech` in
   `include/nfc_stack/types.h`, and a tag protocol of its own is a value of
   `enum nfcs_protocol`. Both change the public API, so the change comes with
   a `CHANGELOG.md` entry and `python3 scripts/check_api.py --update`.
2. **The activity file.** Its frames and its procedures are one pair of files
   next to the digital backend, written from the technology's documents:
   builders and checkers of frames that are plain functions of bytes, the
   radio mode, technology detection, collision resolution, and the exchange
   function the tag layer calls. Every constant cites its document and
   section, or is marked as chosen. The file reaches the radio through
   `rf.h` only.
3. **The Kconfig symbol.** `NFC_STACK_POLL_<T>` in the root `Kconfig`, which
   depends on the digital backend, with a help text that says what it does
   and cites its document, and its log module. The activity file is built
   from `subsys/nfc_stack/CMakeLists.txt` under that symbol and listed for
   the layering check beside the others.
4. **The discovery loop.** `digital_backend.c` polls the technology after
   NFC-A, in a fixed order: its bit joins the backend's technologies, a
   `poll_<t>()` resolves the devices and reports one, and `poll_one_tech()`
   sets the radio to the technology's bit rate and waits its guard time
   before the first frame.
5. **Candidates.** With several devices, or with manual selection, the
   backend reports the poll's result as candidates: the technology's devices
   are copied out with their identifier and the protocols they offer, and
   `nfcs_select()` accepts the technology's protocol. Whether anything goes
   on air to activate a device depends on the technology (a Type 5 device
   needs none: its commands carry the UID). The byte order of the identifier
   is documented in `stack.h`.
6. **The radio.** The provider says in its capability table what it can do
   for the technology (tier, largest frame, bit rates), and `rf.h` gets a bit
   rate or a frame option when the technology has one the others lack; the
   dispatch layer checks the option against the technology. An NCI controller
   is the other path: the NCI backend maps the technology's RF Protocol in
   the discovery map and reads its Poll Mode parameters.
7. **The tag layer.** A technology with an NDEF tag type adds its tag layer
   under its own symbols, and `core/rw.c` gets a check of the target and a
   dispatch on its protocol in the NDEF calls (Type 5 has the read and the
   write; the length and range calls dispatch Type 2 and Type 4 only and give
   `-ENOTSUP` for Type 5). The layer reaches the tag only through the
   exchange function the core hands it.
8. **The documents.** `rw.h`, `stack.h` and `errors.h` say what the
   technology adds, with the run context and the return codes of each call.
9. **The tests.** A modelled tag in `tests/support`, a suite for the backend
   part (`tests/backend/nfcv` is the shape: frames against the document's
   bytes, detection, collision resolution, the exchange and its resends, the
   tag layer on top, and a scenario that builds with the symbol off), a
   mutation case for each parser of received bytes, the radio's conformance
   cases unskipped for a radio that gains the technology, the core, tag
   layer and integration suites for the NDEF calls on the new tag, and a
   hardware scenario of `tests/hw/three_radios`.

What is not there yet: no table or macro lists the technologies, so the
places above are found by searching for the model's symbol
(`git grep -n -i POLL_V`, `git grep -n NFCS_TECH_V`). A technology on a radio
that does not poll through `rf.h` has no model in the tree.

## 11. Adding a card-emulation kind

This section is for a new kind of card the stack emulates, such as the APDU
kind was. The steps in short are in the skill
[add-ce-kind](skills/add-ce-kind/SKILL.md). The card-emulation engine
(`subsys/nfc_stack/ce/ce_engine.c`) is the one place that decides what a kind
needs from a radio and where a frame goes; the pieces around it are in other
files, as below.

The APDU kind (`NFCS_CE_APDU`) is the model for a kind with a handler of the
application; the Type 2 kind (`NFCS_CE_T2T`) is the model for a kind the stack
answers itself from a memory image.

1. **The kind and the profile macro.** A value of `enum nfcs_ce_kind` in
   `include/nfc_stack/ce.h`, appended at the end, its private fields in
   `struct nfcs_ce_profile`, and one profile macro per technology
   (`NFCS_CE_APDU_A_DEFINE()`). The macro defines the profile, not static,
   and the kind's session state beside it, and checks what it can at build
   time.
2. **The handler.** The application's function type, with the thread it runs
   in, how long it may take (the radio's reply time), and the actions it may
   return. A kind the stack answers itself has none.
3. **The profile check.** `check_profile()` refuses a malformed profile with
   `-EINVAL` and a kind that is not built with `-ENOTSUP`, before the radio
   is touched.
4. **The radio capability.** `radio_can()` says what the radio must offer for
   the kind: the listen tier and a listen bit rate for the technology, and
   for NFC-A its automatic collision resolution and, for some kinds, a tier or
   a feature (caller parity for the raw kind). A kind that needs something
   no radio offers adds a feature to `rf.h`, to the providers that have it,
   and a conformance case.
5. **The engine hook.** `on_frame()` routes the kind's frames, and
   `nfcs_listen_start()`, `nfcs_listen_process()` and `nfcs_listen_release()`
   start, drive and end its session. The protocol code of the kind is in its
   own file in `ce/` and the engine calls it through that file's header.
6. **A controller.** On an NCI controller the card is emulated through
   `core/listen_be.c`, which takes the ISO-DEP kinds only. A kind a
   controller cannot serve is refused there with `-ENOTSUP`.
7. **The symbol.** `NFC_STACK_CE_<KIND>` in the root `Kconfig`, inside
   the card-emulation block, with its size symbol when it has a buffer, built
   from `subsys/nfc_stack/CMakeLists.txt` under that symbol. Code two kinds
   share has a hidden symbol that defaults to `y` when either is on
   (`NFC_STACK_CE_ISODEP`).
8. **The documents.** The file comment of `ce.h` lists the kind, `stack.h`
   and `errors.h` the codes it adds, and a new symbol is a `CHANGELOG.md`
   entry with `python3 scripts/check_api.py --update`.
9. **The tests.** A suite in `tests/ce/src` over the scripted radio and,
   for ISO-DEP, the modelled reader, with a stub file for the build without
   the kind's symbol; scenarios in `tests/ce/testcase.yaml` without the
   symbol, without the code kinds share, and with a small buffer; the
   radio's conformance cases for a capability the kind adds; and a case in
   `tests/hw/three_radios/src/test_ce.c` where one radio presents the card
   and another reads it.

What is not there yet: there is no table of kinds. The engine, the profile
check, the controller path in `listen_be.c`, `ce.h`, the Kconfig symbols and
the suite's file list each name the kinds, so a new kind is found by
searching for the model's name (`git grep -n NFCS_CE_APDU`,
`git grep -n CE_APDU`). The frame and raw kinds have no Kconfig symbol of
their own.

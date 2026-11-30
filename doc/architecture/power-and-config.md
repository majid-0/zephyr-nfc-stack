<!--
Copyright (c) 2026 zephyr-nfc-stack contributors
SPDX-License-Identifier: Apache-2.0
Sources: none
-->

# Power and configuration

## Power model

One rule: a radio is powered only while somebody holds it. "Holds" is a Zephyr device runtime-PM
reference.

- The helper is `subsys/nfc_stack/core/power.c` (`nfcs_power_get`, `_put`, `_put_now`,
  `_settle`). It is built with `CONFIG_NFC_STACK_PM`; without it the calls are empty inlines that
  return 0 (`subsys/nfc_stack/core/power.h:91-113`).
- The callers are the radio providers, on claim and release, and the NCI backend, on
  discovery start and stop (`subsys/nfc_stack/nci/nci_backend.c:509-551`). The core itself never
  calls it.
- Each chip driver implements `SUSPEND` as its lowest-power mode and refuses it with `-EBUSY`
  while in use.

`CONFIG_NFC_STACK_PM` defaults to y when `PM_DEVICE_RUNTIME` is on (`Kconfig:215-229`). Do not
enable runtime PM on a radio node with `CONFIG_NFC_STACK_PM=n`: nothing would resume the chip.

`CONFIG_NFC_STACK_PM_DWELL_MS` (default 0) keeps a radio awake for a while after its last use
between polls, so a short poll period does not pay the oscillator start each time. It applies only
with asynchronous runtime PM (`subsys/nfc_stack/core/power.c:62-66`).

### Per radio

| Situation | ST25R3916 | PN7160 | NFCT |
|---|---|---|---|
| Stack stopped | Power-down | VEN low with runtime-PM auto on the node; else VEN high, chip in Standby (or Idle) | Disabled |
| Between polls | Power-down, or wake-up mode with LPCD | The controller's own discovery period; Standby only with LPCD | - |
| Polling, target active | Ready, field on | Standby off | - |
| Listening, no reader | Ready, field detector on | Standby off | Sense mode; crystal held (default) |
| Reader active | Ready | Active | Active |

Cost of waking the ST25R3916: oscillator start, regulator adjustment and, on the 3916B, RC
calibration, each bounded (100 ms, 10 ms, 10 ms) and each a few hundred microseconds to 2 ms on
the bench (`drivers/nfc/st25r3916/st25r3916_priv.h:31-47`).

### Low-power card detection

`CONFIG_NFC_STACK_POLL_LPCD` (`Kconfig:247-268`), off by default.

- **ST25R3916**: the wait between polls becomes the chip's wake-up mode
  ([radios.md](radios.md)). Needs `CONFIG_NFC_STACK_ST25R3916_WAKE_UP` (default y).
- **PN7160**: the chip's own tag detector does the job. Every PN7160 node must then declare
  `nxp,tag-detector = "on"`; the build fails otherwise (`drivers/nfc/pn7160/pn7160.c:503-512`).
  This is also the only case where the chip is allowed into Standby while discovering.

### PN7160 Standby

The PN7160 falls into Standby by itself after a timeout and wakes on host traffic or a field. The
driver steers it per session state (`drivers/nfc/pn7160/pn7160_vendor.c:1044-1078`):

| Session state | Standby |
|---|---|
| LISTENING | off |
| DISCOVERING | off; on only with `CONFIG_NFC_STACK_POLL_LPCD` |
| TARGET (candidates, active) | off |
| CARD_ACTIVE | off (nothing sent: already off) |
| Session ended | on again, unless the next step takes VEN low |

Why off while listening (`drivers/nfc/pn7160/pn7160_vendor.c:1050-1058`): once a reader has
activated the card the chip refuses the mode command, and in Standby the chip may NACK the host
on I2C, which ended a card session with a failed read on the bench. So Standby is switched off
*before* the listen discovery starts, not when a reader arrives.

Why off while polling without LPCD (`drivers/nfc/pn7160/pn7160_vendor.c:1059-1069`): the bench
found targets late or missed when Standby was used.

**`nxp,standby-disable`** (`dts/bindings/nfc/nxp,pn7160-common.yaml:93-126`). With this boolean
the driver sends "Standby disabled" at the end of every successful initialisation and never
switches it on again (`drivers/nfc/pn7160/pn7160_vendor.c:1226-1232`). The chip then idles in
Idle, not Standby, while VEN is high. Why: on a crystal-clocked board the crystal must restart
after every Standby, the restart can fail and be retried, and a soak test missed reads with
Standby after each session and none without. The price is the idle current.

`nxp,standby-timeout-ms` (default 1000) is the time before the chip enters Standby when allowed.

## Kconfig symbols

All symbols outside `tests/` and `samples/`. File and line of each definition are given once per
group.

### Roles and features (`Kconfig`)

| Symbol | Default | Effect |
|---|---|---|
| `NFC_STACK` | - | The module. (`Kconfig:5`) |
| `NFC_STACK_POLL` | y | Reader role. |
| `NFC_STACK_RW` | y | The `nfcs_rw_*` calls. |
| `NFC_STACK_TARGETS_MAX` | 4 (1..4) | Candidates one discovery holds. (`Kconfig:54`) |
| `NFC_STACK_CE` | y | Card emulation. (`Kconfig:270`) |
| `NFC_STACK_CE_T2T`, `_CE_T4T`, `_CE_APDU` | y | The emulation kinds. |
| `NFC_STACK_CE_ISODEP` | hidden | On when T4T or APDU is on. |
| `NFC_STACK_SHELL` | n | The `nfc` shell commands. (`Kconfig:379`) |

### Tags and NDEF (`Kconfig:67-197`)

`NFC_STACK_TAG_T2T`, `_T2T_WRITE`, `_T2T_DYNAMIC`, `NFC_STACK_TAG_T4T`, `_T4T_WRITE`,
`NFC_STACK_TAG_T5T`, `_T5T_WRITE`, `_T5T_EXTENDED`, `NFC_STACK_NDEF`, `_NDEF_BUILD`, `_NDEF_WKT`.
All default y. See [read-write.md](read-write.md).

### Digital backend (`Kconfig:405-590`)

| Symbol | Default | Effect |
|---|---|---|
| `NFC_STACK_DIGITAL` | y with a polling radio | The digital backend. |
| `NFC_STACK_POLL_A` | y | NFC-A poll on the host. |
| `NFC_STACK_POLL_B`, `_POLL_F`, `_POLL_V` | n | The other technologies. |
| `NFC_STACK_DIGITAL_POLL_PERIOD_MS` | 200 | Time between polls. |
| `NFC_STACK_DIGITAL_POLL_START_MS` | 300 | Length of the start window; 0 disables it. |
| `NFC_STACK_DIGITAL_POLL_START_PERIOD_MS` | 10 | Poll period inside the start window. |
| `NFC_STACK_DIGITAL_ISODEP` | y | ISO-DEP targets. |
| `NFC_STACK_DIGITAL_ISODEP_CHAINING` | y | Commands and answers longer than one block. |
| `NFC_STACK_DIGITAL_BUF_SIZE` | 512 with ISO-DEP, 255 with NFC-F, else 18 | The backend's one work buffer. |
| `NFC_STACK_DIGITAL_FIELD_TRACE` | n | Log each field on and off. |

### Buffers

| Symbol | Default | Range | Used for |
|---|---|---|---|
| `NFC_STACK_CE_FRAME_MAX` | 64 | 16..256 (30..256 with ISO-DEP) | Emulated frame buffers; bounds FSCI. (`Kconfig:290`) |
| `NFC_STACK_CE_T4T_APDU_MAX` | 260 | 17..260 | Emulated Type 4 APDU buffer. |
| `NFC_STACK_CE_APDU_MAX` | 261 | 5..4096 | APDU handler buffers. |
| `NFC_STACK_RF_FRAME_MAX` | 512 | 16..512 | ST25R3916 provider frame. (`subsys/nfc_stack/rf/Kconfig:38`) |
| `NFC_STACK_NCI_RX_BUF_SIZE` | 1032 with ISO-DEP, else 516 | 516..65535 | NCI core ring. (`subsys/nfc_stack/nci/Kconfig:25`) |
| `NFC_STACK_NCI_BACKEND_RX_BUF_SIZE` | 261 with ISO-DEP, else 255 | | Largest message the NCI backend takes in. |

Every buffer is static. Defaults follow the features that are on, so a small profile gets small
buffers without setting sizes by hand.

### Radio layer and NCI

`NFC_STACK_RF` (the frame radio), `NFC_STACK_RF_ST25R3916` and `NFC_STACK_RF_SKELFE` (hidden,
follow the devicetree), `NFC_STACK_NCI` (hidden, selected by a controller chip),
`NFC_STACK_NCI_BACKEND` (y), `NFC_STACK_NCI_TRACE` (n, readable trace of NCI control packets).

### ST25R3916 (`drivers/nfc/st25r3916/Kconfig`)

| Symbol | Default | Effect |
|---|---|---|
| `NFC_STACK_ST25R3916` | y with a node | The chip layer. |
| `NFC_STACK_ST25R3916_LISTEN` | y | Passive target mode. |
| `NFC_STACK_ST25R3916_LISTEN_F` | n | NFC-F listen; one passing bench run (2026-11-30, `doc/status.md`). |
| `NFC_STACK_ST25R3916_LISTEN_REPLY_US` | 4000 (500..77000) | Latest start of an NFC-A listen answer after its frame. Also sets the FWI floor of the ATS. |
| `NFC_STACK_ST25R3916_WAKE_UP` | y | Wake-up mode for LPCD. |
| `NFC_STACK_ST25R3916_LISTEN_TRACE` | n | Bench trace of the listen side. |
| `NFC_STACK_ST25R3916_INIT_PRIORITY` | 80 | |

### NFCT (`drivers/nfc/nfct/Kconfig`)

| Symbol | Default | Effect |
|---|---|---|
| `NFC_STACK_NFCT` | - | The driver. |
| `NFC_STACK_NFCT_SELRES_RFU` | n | Allow SEL_RES bits the datasheet reserves. |
| `NFC_STACK_NFCT_AUTOCOLRES_ALWAYS_ON` | y | Keep hardware collision resolution on while selected. |
| `NFC_STACK_NFCT_CLOCK_PER_FIELD` | n | Request the crystal per field, not per listen. |
| `NFC_STACK_NFCT_ACTIVATE_DELAY_US` | 0 (0..10000) | Delay before activation on parts with one erratum. |
| `NFC_STACK_NFCT_TRACE` | n | Bench trace. |
| `NFC_STACK_NFCT_INIT_PRIORITY` | 80 | |

### PN7160 (`drivers/nfc/pn7160/Kconfig`)

| Symbol | Default | Effect |
|---|---|---|
| `NFC_STACK_PN7160` | y with a node | The chip part; `_I2C` and `_SPI` follow the node's bus. |
| `NFC_STACK_PN7160_WRITE_CLOCK_CFG` | n | Permit writing clock parameters to the chip. |
| `NFC_STACK_PN7160_TOTAL_DURATION_MS` | 0 | If above 0, set the controller's discovery period. |
| `NFC_STACK_PN7160_XTAL_RETRY_NTF` | n | Ask the chip to report a retried crystal start. |
| `NFC_STACK_PN7160_XTAL_KICK_BOOST` | y | Higher voltage for the crystal start kick. |
| `NFC_STACK_PN7160_POLL_CFG_LOG` | n | Read and log the stored poll configuration at each start. |
| `NFC_STACK_PN7160_TAGCMD` | n | The TAG-CMD interface as a vendor RF interface. |
| `NFC_STACK_PN7160_INIT_PRIORITY` | 80 | |

### Test doubles and logging

`NFC_STACK_ST25R3916_EMUL`, `NFC_STACK_PN7160_EMUL`, `NFC_STACK_NCI_EMUL`,
`NFC_STACK_NFCT_MODEL`, `NFC_STACK_TEST_CARD_MODEL` and its four size symbols
(`subsys/nfc_stack/test/Kconfig:6-56`): tests only.

`NFC_STACK_LOG_DEFAULT_LEVEL` (`Kconfig:15`) sets the default of every module's own level symbol.

## Devicetree

### ST25R3916 (`dts/bindings/nfc/st,st25r3916-common.yaml`)

| Property | Meaning |
|---|---|
| `irq-gpios` (required) | The chip's IRQ output. Must support an edge interrupt. |
| `st,supply-mode` (required) | `"3v3"` or `"5v"`. Written to the chip before the regulators start. |
| `st,strong-io-drive` | Stronger output drive, for an I/O supply below 3.3 V. |
| `spi-max-frequency` | At most 10 MHz; above 5 MHz only with an I/O supply of 3.0 V or more (text in `dts/bindings/nfc/st,st25r3916.yaml:11-13`). |

Compatibles: `st,st25r3916` and `st,st25r3916b`. The driver checks the chip's identity against the
compatible and fails with `-ENODEV` on a mismatch (`drivers/nfc/st25r3916/st25r3916.c:51-74`).

### PN7160 (`dts/bindings/nfc/nxp,pn7160-common.yaml`)

| Property | Meaning |
|---|---|
| `irq-gpios`, `ven-gpios` (required) | Request line and reset/power line. |
| `dwl-req-gpios` | Download request; held inactive. |
| `nxp,clock` | Crystal or one of seven PLL input frequencies. Compared; written only with the Kconfig permission. |
| `nxp,txldo-config`, `nxp,vdd-up-microvolt` | Transmitter supply configuration. |
| `nxp,standby-timeout-ms` | Time before Standby (default 1000). |
| `nxp,standby-disable` | Never enter Standby. |
| `nxp,tag-detector`, `-threshold`, `-fallback-count`, `nxp,techdet-after-lpcd` | The chip's low-power tag detector. |
| `nxp,poll-profile` | NFC Forum or EMVCo polling. |
| `nxp,guard-time-nfca` | NFC-A guard time in the controller. |
| `nxp,rf-dlma-ctrl`, `-dlma-rssi`, `-dlma-tx`, `-rext-rssi`, `-rfld`, `-nfcld`, `-dpc` | RF settings blocks; a wrong length fails the build. |

Every property that is present is compared with the chip at start and written only if it differs
([radios.md](radios.md)). A property that is absent and has no default is never written. Two
details: the standby timeout has a default, so it is always compared
(`drivers/nfc/pn7160/pn7160_vendor.c:1126`); and the RF blocks are read and logged at every
start even when none is declared.

The bus-specific bindings add `zephyr,pm-device-runtime-auto` semantics: with it VEN goes low
when a session ends; without it VEN stays high
(`dts/bindings/nfc/nxp,pn7160-i2c.yaml:15-19`).

### NFCT

Uses Zephyr's own `nordic,nrf-nfct` and `nordic,nrf-nfct-v2` nodes. Behaviour is set by Kconfig
only.

## How a stack is tied to a node

`NFCS_STACK_DT_DEFINE(stack, DT_NODELABEL(nfc))`. The node's compatible decides which backend
and radio objects exist; the macro links to whichever is there
([modules.md](modules.md)).

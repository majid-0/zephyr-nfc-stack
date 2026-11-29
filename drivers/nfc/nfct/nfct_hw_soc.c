/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: Nordic nRF54LM20A/B Datasheet v1.0, sections 8.13.1 (HFXO before activation) and
 *          8.13.14 (register offsets);
 *          Zephyr 4.5 include/zephyr/drivers/clock_control/nrf_clock_control.h (clock requests);
 *          Zephyr 4.5 lib/utils/onoff.c (client lifetime);
 *          nrfx MDK nrf_erratas.h (nrf54l_errata_60())
 */

/*
 * The NFCT peripheral of the SoC behind nfct_hw.h: plain 32-bit accesses at
 * the devicetree base address, and the crystal oscillator through Zephyr's
 * nRF clock control. The offsets of nfct_hw.h, taken from the datasheet, are
 * checked against the register structure of the SoC's own headers, so that
 * a SoC whose NFCT differs fails to build instead of misbehaving.
 */

#include <errno.h>
#include <stddef.h>

#include <zephyr/device.h>
#include <zephyr/drivers/clock_control.h>
#include <zephyr/drivers/clock_control/nrf_clock_control.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/sys_io.h>

#include <hal/nrf_clock.h>
#include <hal/nrf_nfct.h>
#include <mdk/nrf_erratas.h>

#include "nfct_hw.h"

#if !NRF_NFCT_HAS_STOPTX_TASK || !NRF_NFCT_HAS_TAG_STATE_REG || !NRF_NFCT_HAS_SLEEP_STATE_REG ||   \
	!NRF_NFCT_HAS_AUTOCOLRES_CONFIG_REG
#error "this NFCT lacks a register of the nRF54LM20 NFCT that the driver uses"
#endif

#define NFCT_OFFSET_IS(member, off)                                                                \
	BUILD_ASSERT(offsetof(NRF_NFCT_Type, member) == (off), #member " is not at " #off)

NFCT_OFFSET_IS(TASKS_ACTIVATE, NFCT_TASKS_ACTIVATE);
NFCT_OFFSET_IS(TASKS_DISABLE, NFCT_TASKS_DISABLE);
NFCT_OFFSET_IS(TASKS_SENSE, NFCT_TASKS_SENSE);
NFCT_OFFSET_IS(TASKS_STARTTX, NFCT_TASKS_STARTTX);
NFCT_OFFSET_IS(TASKS_STOPTX, NFCT_TASKS_STOPTX);
NFCT_OFFSET_IS(TASKS_ENABLERXDATA, NFCT_TASKS_ENABLERXDATA);
NFCT_OFFSET_IS(TASKS_GOIDLE, NFCT_TASKS_GOIDLE);
NFCT_OFFSET_IS(TASKS_GOSLEEP, NFCT_TASKS_GOSLEEP);
NFCT_OFFSET_IS(EVENTS_READY, NFCT_EVENTS_READY);
NFCT_OFFSET_IS(EVENTS_FIELDDETECTED, NFCT_EVENTS_FIELDDETECTED);
NFCT_OFFSET_IS(EVENTS_FIELDLOST, NFCT_EVENTS_FIELDLOST);
NFCT_OFFSET_IS(EVENTS_TXFRAMESTART, NFCT_EVENTS_TXFRAMESTART);
NFCT_OFFSET_IS(EVENTS_TXFRAMEEND, NFCT_EVENTS_TXFRAMEEND);
NFCT_OFFSET_IS(EVENTS_RXFRAMESTART, NFCT_EVENTS_RXFRAMESTART);
NFCT_OFFSET_IS(EVENTS_RXFRAMEEND, NFCT_EVENTS_RXFRAMEEND);
NFCT_OFFSET_IS(EVENTS_ERROR, NFCT_EVENTS_ERROR);
NFCT_OFFSET_IS(EVENTS_RXERROR, NFCT_EVENTS_RXERROR);
NFCT_OFFSET_IS(EVENTS_ENDRX, NFCT_EVENTS_ENDRX);
NFCT_OFFSET_IS(EVENTS_ENDTX, NFCT_EVENTS_ENDTX);
NFCT_OFFSET_IS(EVENTS_AUTOCOLRESSTARTED, NFCT_EVENTS_AUTOCOLRESSTARTED);
NFCT_OFFSET_IS(EVENTS_COLLISION, NFCT_EVENTS_COLLISION);
NFCT_OFFSET_IS(EVENTS_SELECTED, NFCT_EVENTS_SELECTED);
NFCT_OFFSET_IS(EVENTS_STARTED, NFCT_EVENTS_STARTED);
NFCT_OFFSET_IS(SHORTS, NFCT_SHORTS);
NFCT_OFFSET_IS(INTEN, NFCT_INTEN);
NFCT_OFFSET_IS(INTENSET, NFCT_INTENSET);
NFCT_OFFSET_IS(INTENCLR, NFCT_INTENCLR);
NFCT_OFFSET_IS(ERRORSTATUS, NFCT_ERRORSTATUS);
NFCT_OFFSET_IS(FRAMESTATUS, NFCT_FRAMESTATUS_RX);
NFCT_OFFSET_IS(NFCTAGSTATE, NFCT_NFCTAGSTATE);
NFCT_OFFSET_IS(SLEEPSTATE, NFCT_SLEEPSTATE);
NFCT_OFFSET_IS(FIELDPRESENT, NFCT_FIELDPRESENT);
NFCT_OFFSET_IS(FRAMEDELAYMIN, NFCT_FRAMEDELAYMIN);
NFCT_OFFSET_IS(FRAMEDELAYMAX, NFCT_FRAMEDELAYMAX);
NFCT_OFFSET_IS(FRAMEDELAYMODE, NFCT_FRAMEDELAYMODE);
NFCT_OFFSET_IS(PACKETPTR, NFCT_PACKETPTR);
NFCT_OFFSET_IS(MAXLEN, NFCT_MAXLEN);
NFCT_OFFSET_IS(TXD, NFCT_TXD_FRAMECONFIG);
NFCT_OFFSET_IS(RXD, NFCT_RXD_FRAMECONFIG);
NFCT_OFFSET_IS(NFCID1, NFCT_NFCID1_LAST);
NFCT_OFFSET_IS(AUTOCOLRESCONFIG, NFCT_AUTOCOLRESCONFIG);
NFCT_OFFSET_IS(SENSRES, NFCT_SENSRES);
NFCT_OFFSET_IS(SELRES, NFCT_SELRES);

uint32_t nfct_hw_read(const struct nfct_hw *hw, uint32_t off)
{
	return sys_read32(hw->base + off);
}

void nfct_hw_write(const struct nfct_hw *hw, uint32_t off, uint32_t val)
{
	sys_write32(val, hw->base + off);
}

uint32_t nfct_hw_activate_delay_us(const struct nfct_hw *hw)
{
	ARG_UNUSED(hw);
	/* Bench candidate: see NFC_STACK_NFCT_ACTIVATE_DELAY_US. */
	return nrf54l_errata_60() ? (uint32_t)CONFIG_NFC_STACK_NFCT_ACTIVATE_DELAY_US : 0U;
}

#if defined(CONFIG_CLOCK_CONTROL_NRF)

/* The nRF clock driver with on-off managers per clock (nRF Connect SDK trees). */

bool nfct_hw_clock_ready(const struct nfct_hw *hw)
{
	ARG_UNUSED(hw);
	return z_nrf_clock_control_get_onoff(CLOCK_CONTROL_NRF_SUBSYS_HF) != NULL;
}

int nfct_hw_clock_on(const struct nfct_hw *hw, k_timeout_t timeout)
{
	struct onoff_manager *mgr = z_nrf_clock_control_get_onoff(CLOCK_CONTROL_NRF_SUBSYS_HF);
	k_timepoint_t end = sys_timepoint_calc(timeout);
	/*
	 * The manager keeps a client only while its request is pending: onoff_request() appends it
	 * to the manager's client list, and notifying it or onoff_cancel() unlinks it. Release
	 * takes no client. So on every return path below the manager no longer refers to this local
	 * (Zephyr lib/utils/onoff.c).
	 */
	struct onoff_client cli = {0};
	int res;
	int ret;

	ARG_UNUSED(hw);
	sys_notify_init_spinwait(&cli.notify);
	ret = onoff_request(mgr, &cli);
	if (ret < 0) {
		return -EIO;
	}
	while (sys_notify_fetch_result(&cli.notify, &res) == -EAGAIN) {
		if (sys_timepoint_expired(end)) {
			(void)onoff_cancel_or_release(mgr, &cli);
			return -EIO;
		}
		(void)k_sleep(K_USEC(50));
	}
	if (res < 0) {
		return -EIO;
	}
	return 0;
}

void nfct_hw_clock_off(const struct nfct_hw *hw)
{
	ARG_UNUSED(hw);
	(void)onoff_release(z_nrf_clock_control_get_onoff(CLOCK_CONTROL_NRF_SUBSYS_HF));
}

#else

/* One device per clock (the HFCLK or the XO node), as Zephyr 4.5 has it. */

#define NFCT_HFXO_DEV                                                                              \
	DEVICE_DT_GET_ONE(                                                                         \
		COND_CODE_1(NRF_CLOCK_HAS_HFCLK, (nordic_nrf_clock_hfclk),               \
				      (nordic_nrf_clock_xo)))

bool nfct_hw_clock_ready(const struct nfct_hw *hw)
{
	ARG_UNUSED(hw);
	return device_is_ready(NFCT_HFXO_DEV);
}

int nfct_hw_clock_on(const struct nfct_hw *hw, k_timeout_t timeout)
{
	ARG_UNUSED(hw);
	return (nrf_clock_control_request_sync(NFCT_HFXO_DEV, NULL, timeout) < 0) ? -EIO : 0;
}

void nfct_hw_clock_off(const struct nfct_hw *hw)
{
	ARG_UNUSED(hw);
	(void)nrf_clock_control_release(NFCT_HFXO_DEV, NULL);
}

#endif

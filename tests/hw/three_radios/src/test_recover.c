/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NXP UM11495 Rev 1.8 sections 5.2 and 6.1 (CORE_RESET, CORE_INIT), 11.1 (Standby),
 *          Table 98 and Table 101 (the stored settings and RF blocks the driver reads at each
 *          start); NXP PN7160 data sheet section 11.1.2.1 (Hard Power Down: VEN low);
 *          NFC Forum Type 2 Tag Operation 1.1 (2011-05-31) sections 2.1, 2.3, 6.1
 */

/*
 * Recovery of the PN7160 on the bench, with the NFCT presenting a Type 2 tag.
 *
 * - The PN7160 is reset through VEN in the middle of a session; the stack reports it, then stops
 *   and starts again and reads the card. VEN is the pin of the PN7160's own devicetree node: the
 *   case pulses it as a fault injection, beside the driver, which holds it as an output. This is
 *   the one place the suite takes more than the stack's public API.
 * - Start, find, read, stop, ten times: the starts after the first one are warm, with no
 *   CORE_RESET (the chip stays in Standby between them; stack.h, power), and each start's cost is
 *   printed. The cold start's cost, with the seven RF blocks it reads (UM11495 Table 101), is the
 *   first one; the blocks longer than 32 octets (DLMA_RSSI, DLMA_TX, DPC_CONFIG) are in the
 *   driver's log lines at the start of the console.
 *
 * Helpers and suite are those of test_paths.c.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/devicetree.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>
#include <zephyr/ztest.h>

#include <nfc_stack/ce.h>
#include <nfc_stack/rf.h>
#include <nfc_stack/rw.h>
#include <nfc_stack/stack.h>

extern struct nfcs_stack hw_nci_stack;
extern struct nfcs_stack hw_nfct_stack;
extern const uint8_t hw_msg_old[9];
extern const struct nfcs_discovery_cfg hw_poll_a;

int hw_emu_start(unsigned int slot, struct nfcs_stack *stack,
		 const struct nfcs_ce_profile *profile);
int hw_emu_stop(unsigned int slot);
void hw_skip_without_digital(void);
void hw_t2t_image(uint8_t mem[64], const struct nfcs_listen_a *id);
const struct nfcs_target *hw_find(struct nfcs_stack *reader, const struct nfcs_discovery_cfg *cfg,
				  const char *radio, const char *tech, struct nfcs_event *evt);
const struct nfcs_target *hw_wait_found(struct nfcs_stack *reader, struct nfcs_event *evt);

/* VEN of the PN7160 (dts/bindings/nfc/nxp,pn7160-common.yaml): low is Hard Power Down. */
static const struct gpio_dt_spec ven = GPIO_DT_SPEC_GET(DT_NODELABEL(nfc_nci), ven_gpios);

#define CYCLES    10
#define VEN_LOW   K_MSEC(20)
#define SETTLE_MS 500

static const struct nfcs_listen_a rec_id = {
	.sens_res = {0x44, 0x00},
	.sel_res = 0x00,
	.nfcid1_len = 7U,
	.nfcid1 = {0x04, 0x51, 0x5D, 0x6D, 0x7D, 0x8D, 0x9D},
};

static uint8_t rec_mem[64];
NFCS_CE_T2T_DEFINE(hw_rec_t2t, &rec_id, rec_mem, sizeof(rec_mem), false);

static void read_back(struct nfcs_stack *reader)
{
	uint8_t buf[64];
	size_t len = 0U;

	zassert_ok(nfcs_rw_read_ndef(reader, buf, sizeof(buf), &len));
	zassert_equal(len, sizeof(hw_msg_old), "length %zu", len);
	zassert_mem_equal(buf, hw_msg_old, sizeof(hw_msg_old));
}

/* The PN7160 loses its power in a session: the stack says so, and a stop and a start recover. */
ZTEST(three_radios_paths, test_pn7160_reset_through_ven_in_a_session)
{
	uint8_t buf[64];
	size_t len = 0U;
	struct nfcs_event evt = {0};
	int during;
	int stop;

	hw_skip_without_digital();
	hw_t2t_image(rec_mem, &rec_id);
	zassert_true(gpio_is_ready_dt(&ven), "VEN is not ready");
	zassert_ok(hw_emu_start(0U, &hw_nfct_stack, &hw_rec_t2t));
	(void)hw_find(&hw_nci_stack, &hw_poll_a, "pn7160", "A", &evt);
	read_back(&hw_nci_stack);

	/* VEN low and high again, with the target still active. */
	zassert_ok(gpio_pin_set_dt(&ven, 0));
	k_sleep(VEN_LOW);
	zassert_ok(gpio_pin_set_dt(&ven, 1));
	k_sleep(K_MSEC(SETTLE_MS));

	during = nfcs_rw_read_ndef(&hw_nci_stack, buf, sizeof(buf), &len);
	printk("NOTE ven reset: read after the reset %d\n", during);
	zassert_not_equal(during, 0, "a read after the reset worked");

	stop = nfcs_stop(&hw_nci_stack);
	printk("NOTE ven reset: stop %d\n", stop);

	(void)hw_find(&hw_nci_stack, &hw_poll_a, "pn7160", "A", &evt);
	read_back(&hw_nci_stack);
	zassert_ok(nfcs_rw_release(&hw_nci_stack, NFCS_RELEASE_DROP));
	zassert_ok(nfcs_stop(&hw_nci_stack));
	zassert_ok(hw_emu_stop(0U));
}

/*
 * Ten sessions in a row on the PN7160 with the NFCT presenting throughout: the first start is
 * the cold one, the others follow a stop. Each line has the time the start call took (the NCI
 * initialisation with the chip's settings read) and the time to the find.
 */
ZTEST(three_radios_paths, test_pn7160_starts_after_stop)
{
	struct nfcs_event evt = {0};
	int first_call = 0;
	int call_max = 0;

	hw_skip_without_digital();
	hw_t2t_image(rec_mem, &rec_id);
	zassert_ok(hw_emu_start(0U, &hw_nfct_stack, &hw_rec_t2t));
	for (int cycle = 0; cycle < CYCLES; cycle++) {
		int64_t t0 = k_uptime_get();
		int call;
		int find;

		zassert_ok(nfcs_start(&hw_nci_stack, &hw_poll_a));
		call = (int)(k_uptime_get() - t0);
		(void)hw_wait_found(&hw_nci_stack, &evt);
		find = (int)(k_uptime_get() - t0);
		printk("TIMING start pn7160 cycle=%d call=%d ms find=%d ms\n", cycle, call, find);
		if (cycle == 0) {
			first_call = call;
		} else {
			call_max = MAX(call_max, call);
		}
		read_back(&hw_nci_stack);
		zassert_ok(nfcs_rw_release(&hw_nci_stack, NFCS_RELEASE_DROP));
		zassert_ok(nfcs_stop(&hw_nci_stack));
	}
	printk("NOTE start cost: first call %d ms, largest later call %d ms\n", first_call,
	       call_max);
	zassert_ok(hw_emu_stop(0U));
}

/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3, sections 6.6.3 (Table 10, SENS_RES), 6.7.2 (cascade
 *          tag 88h), 6.8.2 (SEL_RES);
 *          NFC Forum Type 2 Tag Technical Specification 1.1, sections 2.1 (static memory,
 * Capability Container), 2.3 (TLV blocks), 5.1 (READ), 5.4 (NACK)
 */

/*
 * Bench check of the NFCT radio: listens with a fixed identity, prints every
 * event, and answers READ (30h) from a 64-byte Type 2 Tag image with an empty
 * NDEF message, NACKs any other command. Not a tag emulation: only what a
 * reader or a phone needs to see the listener activate and exchange frames.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/devicetree.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include <nfc_stack/rf.h>

LOG_MODULE_REGISTER(nfct_check, LOG_LEVEL_INF);

/* T2T READ command code and its answer of four blocks (T2T 1.1 section 5.1). */
#define T2T_READ       0x30U
#define T2T_READ_BYTES 16U
/* NACK, 4 bits (T2T 1.1 section 5.4). */
#define T2T_NACK       0x0U

/*
 * Double-size NFCID1 with a bit frame SDD of 00100b (Digital 2.3 Table 10),
 * SEL_RES 00h: Type 2 Tag platform (Digital 2.3 section 6.8.2).
 */
static const struct nfcs_listen_a id = {
	.sens_res = {0x44, 0x00},
	.sel_res = 0x00,
	.nfcid1_len = 7,
	.nfcid1 = {0x5F, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06},
};

/*
 * Blocks 0 to 15 of a static memory structure (T2T 1.1 section 2.1): the
 * NFCID1 with BCC0 (88h and the first three bytes) and BCC1 filled in by
 * main(), lock bytes 0, the Capability Container E1h 10h 06h 00h (version
 * 1.0, 48 bytes of data, read and write access), then an empty NDEF Message
 * TLV (03h 00h) and a Terminator TLV (FEh) (section 2.3).
 */
static uint8_t mem[64] = {
	0x5F, 0x01, 0x02, 0x00, 0x03, 0x04, 0x05, 0x06, 0x00, 0x00,
	0x00, 0x00, 0xE1, 0x10, 0x06, 0x00, 0x03, 0x00, 0xFE,
};

static const char *const names[] = {"FIELD", "ACTIVATED", "DATA", "DEACTIVATED"};

int main(void)
{
	const struct nfcs_rf *rf = NFCS_RF_DT_GET(DT_NODELABEL(nfct));
	static uint8_t rx[64];
	struct nfcs_rf_listen_evt evt;
	struct nfcs_rf_frame ans = {0};
	static uint8_t tx[T2T_READ_BYTES];
	static const uint8_t nack = T2T_NACK;
	int ret;

	mem[3] = 0x88U ^ mem[0] ^ mem[1] ^ mem[2];
	mem[8] = mem[4] ^ mem[5] ^ mem[6] ^ mem[7];
	ret = nfcs_rf_claim(rf);
	if (ret == 0) {
		ret = nfcs_rf_set_mode(rf, NFCS_RF_ROLE_LISTEN, NFCS_TECH_A, NFCS_BITRATE_106,
				       NFCS_BITRATE_106);
	}
	if (ret == 0) {
		ret = nfcs_rf_listen_start_a(rf, &id, 0U);
	}
	LOG_INF("nfct_check: listening: %d", ret);
	while (ret == 0) {
		evt = (struct nfcs_rf_listen_evt){.rx = rx, .rx_cap = sizeof(rx)};
		ret = nfcs_rf_listen_wait(rf, &evt, K_FOREVER);
		if (ret == -EMSGSIZE) {
			LOG_INF("frame too long, dropped");
			ret = 0;
			continue;
		}
		if (ret != 0) {
			break;
		}
		LOG_INF("%s field %d sleep %d bits %u", names[evt.type], evt.field_present,
			evt.to_sleep, (unsigned int)evt.rx_bits);
		if (evt.type != NFCS_RF_LISTEN_DATA) {
			continue;
		}
		LOG_HEXDUMP_INF(rx, DIV_ROUND_UP(evt.rx_bits, 8U), "rx");
		if ((evt.rx_bits == 16U) && (rx[0] == T2T_READ) && (rx[1] < 16U)) {
			for (size_t i = 0; i < T2T_READ_BYTES; i++) {
				tx[i] = mem[((rx[1] * 4U) + i) % sizeof(mem)];
			}
			ans = (struct nfcs_rf_frame){
				.flags = NFCS_RF_TX_CRC, .tx = tx, .tx_bits = 8U * T2T_READ_BYTES};
		} else {
			ans = (struct nfcs_rf_frame){
				.flags = NFCS_RF_SHORT_FRAME, .tx = &nack, .tx_bits = 4U};
		}
		ret = nfcs_rf_listen_send(rf, &ans);
		if (ret == -ETIMEDOUT) {
			LOG_INF("answer too late");
			ret = 0;
		}
	}
	LOG_INF("nfct_check: stopped: %d", ret);
	(void)nfcs_rf_release(rf);
	return 0;
}

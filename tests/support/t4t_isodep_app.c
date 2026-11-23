/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Type 4 Tag Operation 3.0 (T4TOP, 2014-01-23) Tables 2 and 24 (the INS
 *          byte of UpdateBinary); NFC Forum Digital Protocol 2.3 (2021-08-03) section 16.2.2
 *          (S(WTX) requests)
 */

/* The Type 4 tag model behind the ISO-DEP card model; see t4t_isodep_app.h. */

#include <string.h>

#include "t4t_isodep_app.h"

/* Index of INS in a command APDU: CLA INS P1 P2. T4TOP Table 2. */
#define APDU_INS 1U

void t4t_isodep_app_init(struct t4t_isodep_app *app, struct t4t_tag *tag,
			 struct isodep_card_config *cfg)
{
	memset(app, 0, sizeof(*app));
	app->tag = tag;
	app->cfg = cfg;
	app->timeout = K_MSEC(5000);
}

size_t t4t_isodep_app(void *ctx, const uint8_t *cmd, size_t len, uint8_t *ans, size_t cap)
{
	struct t4t_isodep_app *app = ctx;
	struct nfcs_xfer xfer = {
		.tx = cmd,
		.tx_len = len,
		.rx = ans,
		.rx_cap = cap,
		.timeout = app->timeout,
	};
	bool update = len > APDU_INS && cmd[APDU_INS] == T4T_TAG_INS_UPDATE;

	app->calls++;
	if (app->cfg != NULL) {
		app->cfg->wtx_answer = update ? app->wtx_update : app->wtx_other;
	}
	app->last_ret = t4t_tag_exchange(app->tag, &xfer);
	if (app->last_ret != 0) {
		app->errors++;
		return 0;
	}
	if (xfer.rx_last_bits != 0U) {
		app->partial++;
	}

	return MIN(xfer.rx_len, cap);
}

/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none
 */

/*
 * Build-only use of every call of the NCI core and of the PN7160 chip part,
 * so that they are compiled and linked. Not run: nothing answers on the
 * emulated buses.
 */

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/kernel.h>

#include <nfc_stack/drivers/pn7160.h>

#include "nci.h"

#define PN7160_NODE DT_COMPAT_GET_ANY_STATUS_OKAY(nxp_pn7160)

int main(void)
{
	const struct device *dev = DEVICE_DT_GET(PN7160_NODE);
	struct nfcs_nci_info info;
	struct pn7160_version ver;
	uint8_t buf[NFCS_NCI_CTRL_PAYLOAD_MAX];
	struct nfcs_nci_msg msg = {.payload = buf, .cap = sizeof(buf)};
	size_t len = 0U;
	int ret;

	ret = nfcs_nci_init(dev, false, &info);
	if (ret == 0) {
		ret = pn7160_version_get(dev, &ver);
	}
	if (ret == 0) {
		ret = nfcs_nci_cmd(dev, NFCS_NCI_GID_CORE, NFCS_NCI_OID_CORE_GET_CONFIG, NULL, 0U,
				   buf, sizeof(buf), &len);
	}
	if (ret == 0) {
		ret = nfcs_nci_wait_msg(dev, &msg, K_MSEC(10));
	}
	if (ret == 0) {
		ret = nfcs_nci_data_send(dev, buf, len);
	}

	nfcs_nci_abort(dev);
	nfcs_nci_abort_clear(dev);

	return ret;
}

/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum NCI 2.0 sections 3.4, 7.1 to 7.3, 8.2.1.2, Tables 66, 68, 70, 74, 78 and 96;
 *          subsys/nfc_stack/backend/backend.h and nci/nci_backend.h (the contracts under test);
 *          include/nfc_stack/errors.h
 */

/*
 * Mutated RF_DISCOVER_NTF and RF_INTF_ACTIVATED_NTF from the emulated controller into the NCI
 * backend's notification parsers (fixed seed), the backend in discovery.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include "fixture.h"
#include "mutate.h"

/* Opcodes. NCI 2.0 Table 139. */
#define OID_DISCOVER  0x03U
#define OID_ACTIVATED 0x05U

/* The payloads, and the room for a variant of them. */
#define PAYLOAD_MAX 32U

/*
 * RF_DISCOVER_NTF, a Type 2 tag, NFC-A poll, last notification: Discovery ID, RF Protocol,
 * Activation RF Technology and Mode, parameters length, SENS_RES, NFCID1 length and NFCID1,
 * SEL_RES length and SEL_RES, Notification Type. NCI 2.0 Tables 66 and 68.
 */
static const uint8_t discover_seed[] = {0x01, 0x02, 0x00, 0x09, 0x44, 0x00, 0x04,
					0x10, 0x20, 0x30, 0x40, 0x01, 0x00, 0x00};
/* The same with a 7-byte NFCID1, more notifications to follow. */
static const uint8_t discover7_seed[] = {0x02, 0x02, 0x00, 0x0C, 0x44, 0x00, 0x07, 0x04, 0x20,
					 0x30, 0x40, 0x50, 0x60, 0x70, 0x01, 0x00, 0x02};

/*
 * RF_INTF_ACTIVATED_NTF, Frame RF Interface, Type 2 tag, NFC-A poll: Discovery ID, RF Interface,
 * RF Protocol, Activation RF Technology and Mode, Max Data Packet Payload Size, Initial Number of
 * Credits, parameters length and the NFC-A parameters, Data Exchange RF Technology and Mode,
 * Transmit and Receive Bit Rate, Activation Parameters length. NCI 2.0 Table 78.
 */
static const uint8_t activated_seed[] = {0x01, 0x01, 0x02, 0x00, 0xFF, 0x01, 0x09,
					 0x44, 0x00, 0x04, 0x10, 0x20, 0x30, 0x40,
					 0x01, 0x00, 0x00, 0x00, 0x00, 0x00};

/*
 * The same for NFC-B with ISO-DEP (SENSB_RES Response of 11 octets, Table 70) and NFC-V with
 * Type 5 (RES_FLAG, DSFID and a UID of 8 octets, Table 74); the activation of NFC-B has the
 * ATTRIB Response of Table 96 as Activation Parameters. NCI 2.0 Tables 66, 70, 74, 78, 96.
 */
static const uint8_t discover_b_seed[] = {0x03, 0x04, 0x01, 0x0C, 0x0B, 0x11, 0x22, 0x33, 0x44,
					  0x00, 0x00, 0x00, 0x01, 0x00, 0x81, 0x80, 0x00};
static const uint8_t discover_v_seed[] = {0x04, 0x06, 0x06, 0x0A, 0x00, 0x5A, 0x01, 0x02,
					  0x03, 0x04, 0x05, 0x06, 0x07, 0xE0, 0x00};
static const uint8_t activated_b_seed[] = {0x01, 0x02, 0x04, 0x01, 0xFF, 0x01, 0x0C, 0x0B, 0x11,
					   0x22, 0x33, 0x44, 0x00, 0x00, 0x00, 0x01, 0x00, 0x81,
					   0x80, 0x01, 0x00, 0x00, 0x02, 0x01, 0x00};
static const uint8_t activated_v_seed[] = {0x01, 0x01, 0x06, 0x06, 0xFF, 0x01, 0x0A,
					   0x00, 0x5A, 0x01, 0x02, 0x03, 0x04, 0x05,
					   0x06, 0x07, 0xE0, 0x06, 0x20, 0x20, 0x00};

struct seed {
	const uint8_t *b;
	size_t len;
	uint8_t oid;
	/* Indexes of the length fields: the technology parameters', and an NFCID1's. */
	size_t len_at[2];
};

#define SEED(a, o, l0, l1)                                                                         \
	{                                                                                          \
		.b = (a), .len = sizeof(a), .oid = (o), .len_at = {(l0), (l1)}                     \
	}

static const struct seed seeds[] = {
	SEED(discover_seed, OID_DISCOVER, 3U, 6U),
	SEED(discover7_seed, OID_DISCOVER, 3U, 6U),
	SEED(activated_seed, OID_ACTIVATED, 6U, 9U),
	SEED(discover_b_seed, OID_DISCOVER, 3U, 4U),
	SEED(discover_v_seed, OID_DISCOVER, 3U, 3U),
	SEED(activated_b_seed, OID_ACTIVATED, 6U, 7U),
	SEED(activated_v_seed, OID_ACTIVATED, 6U, 6U),
};

/* Which seeds are RF_DISCOVER_NTFs and which RF_INTF_ACTIVATED_NTFs. */
static const uint8_t discover_seeds[] = {0U, 1U, 3U, 4U};
static const uint8_t activated_seeds[] = {2U, 5U, 6U};

static uint8_t variant[PAYLOAD_MAX];

/* Discovery for every technology the seeds are of. */
static void start_all(void)
{
	const struct nfcs_discovery_cfg cfg = {.poll_techs = NFCS_TECH_BIT(NFCS_TECH_A) |
							     NFCS_TECH_BIT(NFCS_TECH_B) |
							     NFCS_TECH_BIT(NFCS_TECH_V)};

	zassert_ok(fx_be->api->discovery_start(fx_be, &cfg));
}

/* Queue variant @p n of the notification and read what the backend makes of it. */
static void feed(struct mutate *m, uint32_t n, const struct seed *s, bool *event)
{
	struct nfcs_backend_event evt = {0};
	size_t len;
	int ret;

	len = mutate_variant(m, s->b, s->len, s->len_at[(n / 4U) % 2U], variant, n);
	start_all();
	if (s->oid == OID_ACTIVATED) {
		ret = nfcs_nci_emul_queue_activated(fx_nci(), variant, len, 0U);
	} else {
		ret = nfcs_nci_emul_queue_ntf(fx_nci(), 0x1U, s->oid, variant, len, 0U);
	}
	if (ret != 0) {
		/* The emulator takes 6 to 255 octets of an activation; a cut one is not queued. */
		zassert_equal(ret, -EINVAL, "variant %u: queue gave %d", n, ret);
		return;
	}
	ret = fx_be->api->wait_event(fx_be, &evt, K_NO_WAIT);
	zassert_true(mutate_is_code(ret), "variant %u: wait_event gave %d", n, ret);
	if (ret == 0) {
		*event = true;
		zassert_true((evt.type == NFCS_BE_EVT_DISCOVERED) ||
				     (evt.type == NFCS_BE_EVT_ACTIVATED) ||
				     (evt.type == NFCS_BE_EVT_DEACTIVATED),
			     "variant %u: event %d", n, evt.type);
		if (evt.type == NFCS_BE_EVT_DISCOVERED) {
			zassert_true(evt.count <= NFCS_NCI_BACKEND_CANDIDATES_MAX,
				     "variant %u: %u candidates", n, evt.count);
		}
	}
}

ZTEST(nci_mutate, test_rf_discover_ntf_gives_an_event_or_a_code)
{
	struct mutate m;
	bool event = false;

	mutate_init(&m);
	for (uint32_t n = 0U; n < MUTATE_N; n++) {
		feed(&m, n, &seeds[discover_seeds[n % ARRAY_SIZE(discover_seeds)]], &event);
		zassert_ok(fx_be->api->stop(fx_be), "variant %u", n);
	}
	zassert_true(event, "no variant gave an event");
}

ZTEST(nci_mutate, test_rf_intf_activated_ntf_gives_an_event_or_a_code)
{
	struct mutate m;
	bool event = false;

	mutate_init(&m);
	for (uint32_t n = 0U; n < MUTATE_N; n++) {
		feed(&m, n, &seeds[activated_seeds[n % ARRAY_SIZE(activated_seeds)]], &event);
		zassert_ok(fx_be->api->stop(fx_be), "variant %u", n);
	}
	zassert_true(event, "no variant gave an event");
}

/*
 * Well-formed notifications of an NFC-A target whose NFCID1 is 5 octets, a length Digital 2.3
 * section 6.7.2 does not give (4, 7 or 10): the backend cannot describe it, so it is not
 * reported, and it is no fault either (NCI 2.0 Tables 66, 68, 78). The activation is ended with
 * RF_DEACTIVATE_CMD; after the series the discovery goes on.
 */
static const uint8_t discover_odd_seed[] = {0x01, 0x02, 0x00, 0x0A, 0x44, 0x00, 0x05, 0x10,
					    0x20, 0x30, 0x40, 0x50, 0x01, 0x00, 0x00};
static const uint8_t activated_odd_seed[] = {0x01, 0x01, 0x02, 0x00, 0xFF, 0x01, 0x0A,
					     0x44, 0x00, 0x05, 0x10, 0x20, 0x30, 0x40,
					     0x50, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00};

ZTEST(nci_mutate, test_nfcid1_of_another_length_not_reported_no_fault)
{
	struct nfcs_backend_event evt = {0};
	uint32_t deacts;

	start_all();
	deacts = nfcs_nci_emul_cmd_count_of(fx_nci(), 0x1U, 0x06U);
	zassert_ok(nfcs_nci_emul_queue_activated(fx_nci(), activated_odd_seed,
						 sizeof(activated_odd_seed), 0U));
	zassert_equal(fx_be->api->wait_event(fx_be, &evt, K_MSEC(20)), -EAGAIN,
		      "an activation of a 5-octet NFCID1 reported or a fault");
	zassert_equal(nfcs_nci_emul_cmd_count_of(fx_nci(), 0x1U, 0x06U), deacts + 1U,
		      "the activation was not ended");
	zassert_ok(fx_be->api->stop(fx_be));

	start_all();
	zassert_ok(nfcs_nci_emul_queue_ntf(fx_nci(), 0x1U, OID_DISCOVER, discover_odd_seed,
					   sizeof(discover_odd_seed), 0U));
	zassert_equal(fx_be->api->wait_event(fx_be, &evt, K_MSEC(20)), -EAGAIN,
		      "a discovery of a 5-octet NFCID1 reported or a fault");
	zassert_ok(fx_be->api->stop(fx_be));
}

ZTEST_SUITE(nci_mutate, NULL, NULL, conf_before, conf_after, NULL);

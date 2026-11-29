/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none
 */

/*
 * Bring-up shell (CONFIG_NFC_STACK_SHELL): the command "nfc" with radios,
 * start, stop, poll and read, for a board whose radio is not yet known to
 * work.
 *
 * The shell defines one stack of its own on every devicetree node a polling
 * backend serves, so an application that defines a stack on such a node
 * with NFCS_STACK_DT_DEFINE() does not link with the shell (stack.h: one
 * stack per node). This file therefore lists the compatibles of those
 * nodes, as digital_dt.c and nci_dt.c do: a radio or chip part that polls
 * adds its compatible here too. The commands run in the shell's thread. That thread is
 * the pump the stack records at "nfc start", so start, poll, read and stop
 * must come from the same shell; from another thread each returns -EPERM.
 */

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>

#include <zephyr/devicetree.h>
#include <zephyr/kernel.h>
#include <zephyr/shell/shell.h>
#include <zephyr/sys/printk.h>
#include <zephyr/sys/util.h>

#include <nfc_stack/rf.h>
#include <nfc_stack/rw.h>
#include <nfc_stack/stack.h>

/* Bytes of an NDEF message "nfc read" prints; a longer one is reported by its length. */
#define READ_CAP 256U

/* CHOSEN: how long "nfc poll" waits when no time is given, and how long a selection may take. */
#define POLL_DEFAULT_MS   1000
#define SELECT_TIMEOUT_MS 1000

/* One entry of the table "nfc radios" lists: a radio, a stack, or both. */
struct sh_node {
	/* The node's name in the devicetree; NULL ends the table. */
	const char *name;
	/* The radio of the node; NULL on an NCI controller, which has no radio handle. */
	const struct nfcs_rf *rf;
	/* The shell's stack on the node; NULL when no backend polls on it. */
	struct nfcs_stack *stack;
};

/* Expanded first, so that the name is a token before it is pasted onto (as nci_dt.c does). */
#define SH_STACK_NAME(_node_id)                UTIL_CAT(nfcs_shell_stack_, DT_DEP_ORD(_node_id))
#define SH_STACK_DEFINE_NAMED(_name, _node_id) NFCS_STACK_DT_DEFINE(_name, _node_id)
#define SH_STACK_DEFINE(_node_id) SH_STACK_DEFINE_NAMED(SH_STACK_NAME(_node_id), _node_id);

#define SH_ENTRY_RF_STACK(_node_id)                                                                \
	{.name = DT_NODE_FULL_NAME(_node_id),                                                      \
	 .rf = NFCS_RF_DT_GET(_node_id),                                                           \
	 .stack = &SH_STACK_NAME(_node_id)},
#define SH_ENTRY_RF(_node_id) {.name = DT_NODE_FULL_NAME(_node_id), .rf = NFCS_RF_DT_GET(_node_id)},
#define SH_ENTRY_STACK(_node_id)                                                                   \
	{.name = DT_NODE_FULL_NAME(_node_id), .stack = &SH_STACK_NAME(_node_id)},

#if defined(CONFIG_NFC_STACK_DIGITAL) && defined(CONFIG_NFC_STACK_RF_ST25R3916)
DT_FOREACH_STATUS_OKAY(st_st25r3916, SH_STACK_DEFINE)
DT_FOREACH_STATUS_OKAY(st_st25r3916b, SH_STACK_DEFINE)
#endif
#if defined(CONFIG_NFC_STACK_NCI_BACKEND)
DT_FOREACH_STATUS_OKAY(nxp_pn7160, SH_STACK_DEFINE)
DT_FOREACH_STATUS_OKAY(vnd_skelnci, SH_STACK_DEFINE)
#endif

static const struct sh_node nodes[] = {
#if defined(CONFIG_NFC_STACK_RF_ST25R3916)
#if defined(CONFIG_NFC_STACK_DIGITAL)
	DT_FOREACH_STATUS_OKAY(st_st25r3916, SH_ENTRY_RF_STACK)
		DT_FOREACH_STATUS_OKAY(st_st25r3916b, SH_ENTRY_RF_STACK)
#else
	DT_FOREACH_STATUS_OKAY(st_st25r3916, SH_ENTRY_RF)
		DT_FOREACH_STATUS_OKAY(st_st25r3916b, SH_ENTRY_RF)
#endif
#endif
#if defined(CONFIG_NFC_STACK_NFCT)
			DT_FOREACH_STATUS_OKAY(nordic_nrf_nfct, SH_ENTRY_RF) DT_FOREACH_STATUS_OKAY(
				nordic_nrf_nfct_v2, SH_ENTRY_RF)
#endif
#if defined(CONFIG_NFC_STACK_RF_SKELFE)
				DT_FOREACH_STATUS_OKAY(vnd_skelfe, SH_ENTRY_RF)
#endif
#if defined(CONFIG_NFC_STACK_NCI_BACKEND)
					DT_FOREACH_STATUS_OKAY(nxp_pn7160, SH_ENTRY_STACK)
						DT_FOREACH_STATUS_OKAY(vnd_skelnci, SH_ENTRY_STACK)
#endif
							{.name = NULL},
};

/* Where the session of the shell stands between two commands. */
enum sh_phase {
	/* Started, nothing found, or no stack started. */
	PHASE_IDLE,
	/* A poll found targets that wait to be chosen (manual discovery). */
	PHASE_CANDIDATES,
	/* A target is activated and waits to be read and released. */
	PHASE_ACTIVE,
};

static struct {
	/* The node whose stack is started; NULL when none is. */
	const struct sh_node *node;
	enum sh_phase phase;
	/* Candidates of the last poll, while the phase is PHASE_CANDIDATES. */
	size_t count;
	struct nfcs_candidate cands[CONFIG_NFC_STACK_TARGETS_MAX];
} run;

static const char *const tech_names[NFCS_TECH_COUNT] = {"NFC-A", "NFC-B", "NFC-F", "NFC-V"};

static const char *tech_name(enum nfcs_tech tech)
{
	return ((unsigned int)tech < ARRAY_SIZE(tech_names)) ? tech_names[tech] : "?";
}

/* Writes @p len bytes of @p buf as lowercase hex to @p out, which holds @p cap bytes. */
static void to_hex(const uint8_t *buf, size_t len, char *out, size_t cap)
{
	static const char digits[] = "0123456789abcdef";
	size_t o = 0U;

	for (size_t i = 0U; (i < len) && ((o + 2U) < cap); i++) {
		out[o++] = digits[buf[i] >> 4];
		out[o++] = digits[buf[i] & 0x0FU];
	}
	out[o] = '\0';
}

/* Reports a failed call, and for the codes that need an action, what to do. */
static int fail(const struct shell *sh, const char *what, int ret)
{
	shell_error(sh, "%s: %d", what, ret);
	if (ret == -EPERM) {
		shell_error(sh, "not the pump thread: use one shell for start, poll, read, stop");
	} else if (ret == -EIO) {
		shell_error(sh, "the chip misbehaved: nfc stop, then nfc start");
	} else {
		/* No hint for the other errors. */
	}

	return ret;
}

#if defined(CONFIG_NFC_STACK_RF)
/* Writes the tiers of @p mask as "rf+frame+iso-dep", or "-" for none, to @p out. */
static void tiers_str(uint8_t mask, char *out, size_t cap)
{
	size_t len = 0U;

	out[0] = '\0';
	if ((mask & NFCS_TIER_RF) != 0U) {
		len += (size_t)snprintk(&out[len], cap - len, "rf");
	}
	if ((mask & NFCS_TIER_FRAME) != 0U) {
		len += (size_t)snprintk(&out[len], cap - len, "%sframe", (len != 0U) ? "+" : "");
	}
	if ((mask & NFCS_TIER_ISO_DEP) != 0U) {
		len += (size_t)snprintk(&out[len], cap - len, "%siso-dep", (len != 0U) ? "+" : "");
	}
	if (len == 0U) {
		(void)snprintk(out, cap, "-");
	}
}

static void print_rf(const struct shell *sh, const struct nfcs_rf *rf)
{
	static const char *const roles[] = {"poll", "listen"};
	static const struct {
		enum nfcs_rf_feature feature;
		const char *name;
	} features[] = {
		{NFCS_RF_FEAT_DIRECT_CLAIM, "direct-claim"},
		{NFCS_RF_FEAT_COLLISION_POS, "collision-pos"},
		{NFCS_RF_FEAT_POLL_CALLER_PARITY, "poll-caller-parity"},
		{NFCS_RF_FEAT_LISTEN_CALLER_PARITY, "listen-caller-parity"},
		{NFCS_RF_FEAT_LISTEN_AUTO_SDD, "listen-auto-sdd"},
		{NFCS_RF_FEAT_LISTEN_EXACT_A, "listen-exact-a"},
		{NFCS_RF_FEAT_FIELD_INFO, "field-info"},
		{NFCS_RF_FEAT_LPCD, "lpcd"},
		{NFCS_RF_FEAT_LISTEN_AUTO_SLEEP, "listen-auto-sleep"},
	};
	char tiers[NFCS_TECH_COUNT][20];
	char list[200];
	size_t len = 0U;

	for (size_t role = 0U; role < ARRAY_SIZE(roles); role++) {
		for (size_t t = 0U; t < (size_t)NFCS_TECH_COUNT; t++) {
			tiers_str(nfcs_rf_tiers(rf, (enum nfcs_rf_role)role, (enum nfcs_tech)t),
				  tiers[t], sizeof(tiers[t]));
		}
		shell_print(sh, "    %-6s A=%s B=%s F=%s V=%s", roles[role], tiers[NFCS_TECH_A],
			    tiers[NFCS_TECH_B], tiers[NFCS_TECH_F], tiers[NFCS_TECH_V]);
	}

	list[0] = '\0';
	for (size_t i = 0U; i < ARRAY_SIZE(features); i++) {
		if (nfcs_rf_has(rf, features[i].feature) && (len < (sizeof(list) - 1U))) {
			len += (size_t)snprintk(&list[len], sizeof(list) - len, "%s%s",
						(len != 0U) ? " " : "", features[i].name);
		}
	}
	shell_print(sh, "    features: %s", (len != 0U) ? list : "-");
}
#endif /* CONFIG_NFC_STACK_RF */

static int cmd_radios(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	if (nodes[0].name == NULL) {
		shell_print(sh, "no radio or controller in this build");
		return 0;
	}

	for (size_t i = 0U; nodes[i].name != NULL; i++) {
		shell_print(sh, "[%u] %s: %s, polling stack %s", (unsigned int)i, nodes[i].name,
			    (nodes[i].rf != NULL) ? "radio" : "NCI controller",
			    (nodes[i].stack != NULL) ? "yes" : "no");
#if defined(CONFIG_NFC_STACK_RF)
		if (nodes[i].rf != NULL) {
			print_rf(sh, nodes[i].rf);
		}
#endif
	}

	return 0;
}

/* Parses the decimal number in @p arg into @p out; false when it is not one or out of range. */
static bool parse_uint(const char *arg, unsigned long *out)
{
	char *end = NULL;
	bool in_range;

	errno = 0;
	*out = strtoul(arg, &end, 10);
	in_range = errno == 0;

	return in_range && (end != arg) && (*end == '\0');
}

static int cmd_start(const struct shell *sh, size_t argc, char **argv)
{
	struct nfcs_discovery_cfg cfg = {.poll_techs = NFCS_TECH_BIT(NFCS_TECH_A)};
	const struct sh_node *node = NULL;
	unsigned long index = 0UL;
	int ret;

	if (run.node != NULL) {
		shell_error(sh, "already started on %s: nfc stop first", run.node->name);
		return -EALREADY;
	}

	if (argc > 1U) {
		if (!parse_uint(argv[1], &index) || (index >= (ARRAY_SIZE(nodes) - 1U))) {
			shell_error(sh, "no radio %s: see nfc radios", argv[1]);
			return -EINVAL;
		}
		node = &nodes[index];
	} else {
		for (size_t i = 0U; (nodes[i].name != NULL) && (node == NULL); i++) {
			if (nodes[i].stack != NULL) {
				node = &nodes[i];
			}
		}
	}
	if ((node == NULL) || (node->stack == NULL)) {
		shell_error(sh, "no polling stack on that radio: see nfc radios");
		return -ENODEV;
	}

	if (IS_ENABLED(CONFIG_NFC_STACK_POLL_B)) {
		cfg.poll_techs |= NFCS_TECH_BIT(NFCS_TECH_B);
	}
	if (IS_ENABLED(CONFIG_NFC_STACK_POLL_F)) {
		cfg.poll_techs |= NFCS_TECH_BIT(NFCS_TECH_F);
	}
	if (IS_ENABLED(CONFIG_NFC_STACK_POLL_V)) {
		cfg.poll_techs |= NFCS_TECH_BIT(NFCS_TECH_V);
	}

	/* The poll lists its targets; a backend that cannot is started in automatic mode. */
	cfg.flags = NFCS_DISCOVERY_SELECT_MANUAL;
	ret = nfcs_start(node->stack, &cfg);
	if (ret == -ENOTSUP) {
		cfg.flags = 0U;
		ret = nfcs_start(node->stack, &cfg);
	}
	if (ret != 0) {
		return fail(sh, "nfcs_start", ret);
	}

	run.node = node;
	run.phase = PHASE_IDLE;
	shell_print(sh, "started on %s, %s selection", node->name,
		    (cfg.flags != 0U) ? "manual" : "automatic");

	return 0;
}

static int cmd_stop(const struct shell *sh, size_t argc, char **argv)
{
	int ret;

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	if (run.node == NULL) {
		shell_error(sh, "not started");
		return -EALREADY;
	}

	ret = nfcs_stop(run.node->stack);
	/* The stack is stopped even when the chip could not be brought to idle (stack.h). */
	run.node = NULL;
	run.phase = PHASE_IDLE;
	if (ret != 0) {
		return fail(sh, "nfcs_stop", ret);
	}
	shell_print(sh, "stopped");

	return 0;
}

static void print_target(const struct shell *sh, const char *what, enum nfcs_tech tech,
			 const uint8_t *id, uint8_t id_len)
{
	char hex[(2U * NFCS_TARGET_ID_MAX) + 1U];

	to_hex(id, MIN((size_t)id_len, (size_t)NFCS_TARGET_ID_MAX), hex, sizeof(hex));
	shell_print(sh, "%s %s id %s", what, tech_name(tech), (id_len != 0U) ? hex : "(none)");
}

static int cmd_poll(const struct shell *sh, size_t argc, char **argv)
{
	unsigned long ms = POLL_DEFAULT_MS;
	struct nfcs_event event;
	size_t count = 0U;
	int ret;

	if (run.node == NULL) {
		shell_error(sh, "not started: nfc start");
		return -EBUSY;
	}
	if ((argc > 1U) && (!parse_uint(argv[1], &ms) || (ms == 0UL))) {
		shell_error(sh, "milliseconds expected: %s", argv[1]);
		return -EINVAL;
	}
	if (run.phase == PHASE_ACTIVE) {
		shell_error(sh, "a target is active: nfc read releases it");
		return -EBUSY;
	}

	/* A poll while candidates are held drops them and polls again (stack.h). */
	run.phase = PHASE_IDLE;
	ret = nfcs_process(run.node->stack, &event, K_MSEC(ms));
	if (ret == -EAGAIN) {
		shell_print(sh, "nothing found in %lu ms", ms);
		return 0;
	}
	if (ret != 0) {
		return fail(sh, "nfcs_process", ret);
	}

	switch (event.type) {
	case NFCS_EVT_TARGETS_FOUND:
		ret = nfcs_targets(run.node->stack, run.cands, ARRAY_SIZE(run.cands), &count);
		if ((ret != 0) && (ret != -EMSGSIZE)) {
			return fail(sh, "nfcs_targets", ret);
		}
		run.count = MIN(count, ARRAY_SIZE(run.cands));
		for (size_t i = 0U; i < run.count; i++) {
			char what[24];

			(void)snprintk(what, sizeof(what), "candidate %u:", (unsigned int)i);
			print_target(sh, what, run.cands[i].tech, run.cands[i].id,
				     run.cands[i].id_len);
		}
		run.phase = PHASE_CANDIDATES;
		break;
	case NFCS_EVT_TARGET_FOUND:
		print_target(sh, "target:", event.target->tech, event.target->id,
			     event.target->id_len);
		run.phase = PHASE_ACTIVE;
		break;
	default:
		shell_print(sh, "event %d", (int)event.type);
		break;
	}

	return 0;
}

/* The lowest protocol a candidate offers, or NFCS_PROTO_NONE for a target that offers none. */
static enum nfcs_protocol first_protocol(const struct nfcs_candidate *cand)
{
	for (unsigned int p = 0U; p < 8U; p++) {
		if ((cand->protocols & BIT(p)) != 0U) {
			return (enum nfcs_protocol)p;
		}
	}

	return NFCS_PROTO_NONE;
}

static int cmd_read(const struct shell *sh, size_t argc, char **argv)
{
	static uint8_t msg[READ_CAP];
	const struct nfcs_target *target = NULL;
	unsigned long index = 0UL;
	size_t len = 0U;
	int ret;

	if (run.node == NULL) {
		shell_error(sh, "not started: nfc start");
		return -EBUSY;
	}
	if (run.phase == PHASE_IDLE) {
		shell_error(sh, "no target: nfc poll first");
		return -ENOTCONN;
	}

	if (run.phase == PHASE_CANDIDATES) {
		if ((argc > 1U) && (!parse_uint(argv[1], &index) || (index >= run.count))) {
			shell_error(sh, "no candidate %s", argv[1]);
			return -EINVAL;
		}
		ret = nfcs_select(run.node->stack, (uint8_t)index,
				  first_protocol(&run.cands[index]), K_MSEC(SELECT_TIMEOUT_MS),
				  &target);
		run.phase = (ret == 0) ? PHASE_ACTIVE : PHASE_IDLE;
		if (ret != 0) {
			return fail(sh, "nfcs_select", ret);
		}
	}

	ret = nfcs_rw_read_ndef(run.node->stack, msg, sizeof(msg), &len);
	if (ret == 0) {
		shell_print(sh, "NDEF message, %u bytes", (unsigned int)len);
		shell_hexdump(sh, msg, len);
	} else if (ret == -EMSGSIZE) {
		shell_error(sh, "the message is %u bytes, over the %u this command prints",
			    (unsigned int)len, (unsigned int)READ_CAP);
	} else {
		(void)fail(sh, "nfcs_rw_read_ndef", ret);
	}

	if (ret == -EIO) {
		/* Only nfc stop is legal now (stack.h). */
		return ret;
	}

	run.phase = PHASE_IDLE;
	if (nfcs_rw_release(run.node->stack, NFCS_RELEASE_SLEEP) != 0) {
		shell_error(sh, "release failed: nfc stop, then nfc start");
	}

	return ret;
}

SHELL_STATIC_SUBCMD_SET_CREATE(
	sub_nfc,
	SHELL_CMD_ARG(radios, NULL, "List the radios, their tiers and features", cmd_radios, 1, 0),
	SHELL_CMD_ARG(start, NULL, "Start polling on a radio [index of nfc radios]", cmd_start, 1,
		      1),
	SHELL_CMD_ARG(stop, NULL, "Stop the stack", cmd_stop, 1, 0),
	SHELL_CMD_ARG(poll, NULL, "One poll, lists the targets [milliseconds]", cmd_poll, 1, 1),
	SHELL_CMD_ARG(read, NULL, "Read the NDEF message of a target as hex [candidate]", cmd_read,
		      1, 1),
	SHELL_SUBCMD_SET_END);

SHELL_CMD_REGISTER(nfc, &sub_nfc, "NFC stack bring-up", NULL);

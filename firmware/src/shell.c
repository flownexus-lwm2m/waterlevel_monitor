/*
 * Copyright (c) 2026 Jonas Remmert
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdlib.h>
#include <string.h>

#include <zephyr/net/lwm2m.h>
#include <zephyr/shell/shell.h>
#if defined(CONFIG_MODEM_KEY_MGMT)
#include <modem/modem_key_mgmt.h>
#include <zephyr/sys/base64.h>
#include <zephyr/sys/crc.h>
#endif

#include "app.h"
#include "channels.h"

static int cmd_start(const struct shell *sh, size_t argc, char **argv)
{
	struct cmd_msg cmd = {.cmd = APP_CMD_START};
	int ret = 0;

	if (argc > 1) {
		strncpy(cmd.endpoint, argv[1], sizeof(cmd.endpoint) - 1);
	}
	if (argc > 2) {
		ret = lwm2m_set_string(&LWM2M_OBJ(0, 0, 0), argv[2]);
	}
	if (ret == 0) {
		ret = zbus_chan_pub(&cmd_chan, &cmd, K_MSEC(100));
	}
	if (ret < 0) {
		shell_error(sh, "start failed: %d", ret);
	}
	return ret;
}

static int cmd_stop(const struct shell *sh, size_t argc, char **argv)
{
	struct cmd_msg cmd = {.cmd = APP_CMD_STOP};
	int ret = zbus_chan_pub(&cmd_chan, &cmd, K_MSEC(100));

	if (ret < 0) {
		shell_error(sh, "stop failed: %d", ret);
		return ret;
	}
	shell_print(sh, "stop: ok");
	return 0;
}

#if defined(CONFIG_WATERLEVEL_SIM)
static int parse_double(const struct shell *sh, const char *arg, double *out)
{
	char *end;

	*out = strtod(arg, &end);
	if (end == arg || *end != '\0') {
		shell_error(sh, "invalid number: %s", arg);
		return -EINVAL;
	}
	return 0;
}

static int cmd_auto(const struct shell *sh, size_t argc, char **argv)
{
	if (strcmp(argv[1], "on") == 0) {
		sim_set_auto(true);
		return 0;
	}
	if (strcmp(argv[1], "off") == 0) {
		sim_set_auto(false);
		return 0;
	}
	shell_error(sh, "invalid mode: %s (expected on|off)", argv[1]);
	return -EINVAL;
}

static int cmd_set_pressure(const struct shell *sh, size_t argc, char **argv)
{
	double kpa;
	int ret;

	if (strcmp(argv[1], "0") != 0 && strcmp(argv[1], "1") != 0) {
		shell_error(sh, "invalid instance: %s (expected 0|1)", argv[1]);
		return -EINVAL;
	}

	ret = parse_double(sh, argv[2], &kpa);
	if (ret == 0) {
		ret = sim_set_pressure(argv[1][0] - '0', kpa);
		if (ret < 0) {
			shell_error(sh, "pressure out of range (26..406 kPa)");
		}
	}
	return ret;
}

static int cmd_set_depth(const struct shell *sh, size_t argc, char **argv)
{
	double metres;
	int ret = parse_double(sh, argv[1], &metres);

	if (ret == 0) {
		ret = sim_set_depth(metres);
		if (ret < 0) {
			shell_error(sh, "depth out of range (0..30 m)");
		}
	}
	return ret;
}

static int cmd_set_battery(const struct shell *sh, size_t argc, char **argv)
{
	char *end;
	long percent = strtol(argv[1], &end, 10);
	int ret = -EINVAL;

	if (end != argv[1] && *end == '\0' && percent >= 0 && percent <= 100) {
		ret = sim_set_battery((int)percent);
	}
	if (ret < 0) {
		shell_error(sh, "invalid battery level: %s (0..100)", argv[1]);
	}
	return ret;
}
#endif

static int cmd_status(const struct shell *sh, size_t argc, char **argv)
{
	struct sample_msg s = {0};
	struct cfg_msg cfg = {0};
	struct reg_msg reg = {0};

#ifdef CONFIG_WATERLEVEL_SIM
	struct sim_state sim;

	sim_get(&sim);
	shell_print(sh, "auto: %s", sim.auto_mode ? "on" : "off");
	shell_print(sh, "battery: %u %%", sim.battery);
	shell_print(sh, "sim: water %.3f kPa %.2f C, air %.3f kPa %.2f C, depth %.3f m",
		    sim.water_kpa, sim.water_c, sim.air_kpa, sim.air_c,
		    (sim.water_kpa - sim.air_kpa) / WATER_KPA_PER_M);
#endif
	(void)zbus_chan_read(&sample_chan, &s, K_MSEC(100));
	(void)zbus_chan_read(&cfg_chan, &cfg, K_MSEC(100));
	(void)zbus_chan_read(&reg_chan, &reg, K_MSEC(100));
	if (s.valid) {
		shell_print(sh, "sample: water %.3f kPa %.2f C, air %.3f kPa %.2f C, depth %.3f m",
			    s.water_kpa, s.water_c, s.air_kpa, s.air_c,
			    (s.water_kpa - s.air_kpa) / WATER_KPA_PER_M);
	} else {
		shell_print(sh, "sample: none");
	}
	shell_print(sh, "config: sampling %u s, report %u s, offset %.1f Pa", cfg.sampling_s,
		    cfg.report_s, cfg.offset_pa);
	shell_print(sh, "registered: %s", reg.registered ? "yes" : "no");
	shell_print(sh, "cached: %d samples", lwm2m_client_cached());
	return 0;
}

static int cmd_send(const struct shell *sh, size_t argc, char **argv)
{
	struct cmd_msg cmd = {.cmd = APP_CMD_REPORT_NOW};
	struct reg_msg reg = {0};
	int ret;

	if (zbus_chan_read(&reg_chan, &reg, K_MSEC(100)) < 0 || !reg.registered) {
		shell_error(sh, "send failed: not registered");
		return -ENOTCONN;
	}
	ret = zbus_chan_pub(&cmd_chan, &cmd, K_MSEC(100));
	if (ret < 0) {
		shell_error(sh, "send failed: %d", ret);
	}
	return ret;
}

#if defined(CONFIG_MODEM_KEY_MGMT)
/* The modem accepts credentials up to 4 KB; the PEM arrives in base64 chunks */
static uint8_t cred_buf[KB(4)];
static size_t cred_len;

static int cmd_cred_clear(const struct shell *sh, size_t argc, char **argv)
{
	cred_len = 0;
	shell_print(sh, "cred: ok 0");
	return 0;
}

static int cmd_cred_append(const struct shell *sh, size_t argc, char **argv)
{
	size_t len = 0;
	int ret = base64_decode(&cred_buf[cred_len], sizeof(cred_buf) - cred_len, &len, argv[1],
				strlen(argv[1]));

	if (ret < 0) {
		shell_print(sh, "cred: error %d", ret);
		return ret;
	}
	cred_len += len;
	shell_print(sh, "cred: ok %zu", cred_len);
	return 0;
}

static int cmd_cred_store(const struct shell *sh, size_t argc, char **argv)
{
	enum modem_key_mgmt_cred_type type;
	unsigned long crc;
	int ret = 0;

	if (strcmp(argv[1], "ca") == 0) {
		type = MODEM_KEY_MGMT_CRED_TYPE_CA_CHAIN;
	} else if (strcmp(argv[1], "cert") == 0) {
		type = MODEM_KEY_MGMT_CRED_TYPE_PUBLIC_CERT;
	} else {
		shell_print(sh, "cred: error %d", -EINVAL);
		return -EINVAL;
	}

	crc = shell_strtoul(argv[2], 16, &ret);
	if (ret == 0 && cred_len == 0) {
		ret = -ENODATA;
	} else if (ret == 0 && crc != crc32_ieee(cred_buf, cred_len)) {
		ret = -EBADMSG;
	}
	if (ret == 0) {
		ret = modem_key_mgmt_write(CONFIG_WATERLEVEL_SEC_TAG, type, cred_buf, cred_len);
	}
	if (ret != 0) {
		shell_print(sh, "cred: error %d", ret);
		return ret;
	}
	shell_print(sh, "cred: ok %zu", cred_len);
	cred_len = 0;
	return 0;
}

SHELL_STATIC_SUBCMD_SET_CREATE(sub_cred,
	SHELL_CMD_ARG(clear, NULL, "Empty the upload buffer", cmd_cred_clear, 1, 0),
	SHELL_CMD_ARG(append, NULL, "append <base64>\nAdd a chunk to the upload buffer",
		      cmd_cred_append, 2, 0),
	SHELL_CMD_ARG(store, NULL,
		      "store <ca|cert> <crc32>\nWrite the buffer to the modem (modem offline)",
		      cmd_cred_store, 3, 0),
	SHELL_SUBCMD_SET_END);
#endif

SHELL_STATIC_SUBCMD_SET_CREATE(sub_waterlevel,
	SHELL_CMD_ARG(start, NULL,
		      "start [endpoint [server-uri]]\nStart the RD client", cmd_start, 1, 2),
	SHELL_CMD_ARG(stop, NULL, "Stop the RD client and the network, no retries", cmd_stop, 1,
		      0),
#if defined(CONFIG_WATERLEVEL_SIM)
	SHELL_CMD_ARG(auto, NULL,
		      "auto <on|off>\nEnable or freeze the simulated profile", cmd_auto, 2, 0),
	SHELL_CMD_ARG(set-pressure, NULL,
		      "set-pressure <0|1> <kPa>\nSet water (0) or air (1) pressure, auto off",
		      cmd_set_pressure, 3, 0),
	SHELL_CMD_ARG(set-depth, NULL,
		      "set-depth <m>\nSet water pressure from depth and ambient, auto off",
		      cmd_set_depth, 2, 0),
	SHELL_CMD_ARG(set-battery, NULL,
		      "set-battery <percent>\nSet the battery level (3/0/9), auto off",
		      cmd_set_battery, 2, 0),
#endif
	SHELL_CMD_ARG(status, NULL, "Show simulation, last sample and config", cmd_status, 1,
		      0),
	SHELL_CMD_ARG(send, NULL, "Send the sensor values now", cmd_send, 1, 0),
#if defined(CONFIG_MODEM_KEY_MGMT)
	SHELL_CMD(cred, &sub_cred, "Upload modem credentials (scripts/provision_nrf9160.py)", NULL),
#endif
	SHELL_SUBCMD_SET_END);

SHELL_CMD_REGISTER(waterlevel, &sub_waterlevel, "Waterlevel monitor commands", NULL);

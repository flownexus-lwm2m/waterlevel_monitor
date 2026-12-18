/*
 * Copyright (c) 2026 Jonas Remmert
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdlib.h>
#include <string.h>

#include <zephyr/net/lwm2m.h>
#include <zephyr/shell/shell.h>

#include "app.h"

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

static int cmd_start(const struct shell *sh, size_t argc, char **argv)
{
	const char *endpoint = argc > 1 ? argv[1] : CONFIG_LWM2M_APP_ID;
	int ret = 0;

	if (argc > 2) {
		ret = lwm2m_set_string(&LWM2M_OBJ(0, 0, 0), argv[2]);
	}
	if (ret == 0) {
		ret = app_lwm2m_start(endpoint);
	}
	if (ret < 0) {
		shell_error(sh, "start failed: %d", ret);
	}
	return ret;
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

	if (end != argv[1] && *end == '\0') {
		ret = sim_set_battery(percent);
	}
	if (ret < 0) {
		shell_error(sh, "invalid battery level: %s (0..100)", argv[1]);
	}
	return ret;
}

static int cmd_status(const struct shell *sh, size_t argc, char **argv)
{
	struct sim_state sim;
	struct sample s;

	sim_get(&sim);
	sensors_last(&s);

	shell_print(sh, "auto: %s", sim.auto_mode ? "on" : "off");
	shell_print(sh, "battery: %u %%", sim.battery);
	shell_print(sh, "sim: water %.3f kPa %.2f C, air %.3f kPa, depth %.3f m", sim.water_kpa,
		    sim.water_c, sim.air_kpa, (sim.water_kpa - sim.air_kpa) / WATER_KPA_PER_M);
	if (s.valid) {
		shell_print(sh, "sample: water %.3f kPa %.2f C, air %.3f kPa, depth %.3f m",
			    s.water_kpa, s.water_c, s.air_kpa,
			    (s.water_kpa - s.air_kpa) / WATER_KPA_PER_M);
	} else {
		shell_print(sh, "sample: none");
	}
	shell_print(sh, "config: sampling %u s, report %u s, offset %.1f Pa",
		    sampler_cfg_sampling_interval(), sampler_cfg_report_interval(),
		    sampler_cfg_pressure_offset());
	return 0;
}

static int cmd_send(const struct shell *sh, size_t argc, char **argv)
{
	int ret = sensors_report_now();

	if (ret < 0) {
		shell_error(sh, "send failed: %d", ret);
	}
	return ret;
}

SHELL_STATIC_SUBCMD_SET_CREATE(sub_waterlevel,
	SHELL_CMD_ARG(start, NULL,
		      "start [endpoint [server-uri]]\nStart the RD client", cmd_start, 1, 2),
	SHELL_CMD_ARG(auto, NULL, "auto <on|off>\nEnable or freeze the simulated profile",
		      cmd_auto, 2, 0),
	SHELL_CMD_ARG(set-pressure, NULL,
		      "set-pressure <0|1> <kPa>\nSet water (0) or air (1) pressure, auto off",
		      cmd_set_pressure, 3, 0),
	SHELL_CMD_ARG(set-depth, NULL,
		      "set-depth <m>\nSet water pressure from depth and ambient, auto off",
		      cmd_set_depth, 2, 0),
	SHELL_CMD_ARG(set-battery, NULL,
		      "set-battery <percent>\nSet the battery level (3/0/9), auto off",
		      cmd_set_battery, 2, 0),
	SHELL_CMD_ARG(status, NULL, "Show simulation, last sample and config", cmd_status, 1,
		      0),
	SHELL_CMD_ARG(send, NULL, "Send the sensor values now", cmd_send, 1, 0),
	SHELL_SUBCMD_SET_END);

SHELL_CMD_REGISTER(waterlevel, &sub_waterlevel, "Waterlevel monitor commands", NULL);

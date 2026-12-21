/*
 * Copyright (c) 2026 Jonas Remmert
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef WATERLEVEL_CHANNELS_H_
#define WATERLEVEL_CHANNELS_H_

#include <stdbool.h>
#include <stdint.h>

#include <zephyr/zbus/zbus.h>

/* sensors -> lwm2m, shell */
struct sample_msg {
	double water_kpa;
	double air_kpa;
	double water_c;
	double air_c;
	/* NAN without a humidity sensor */
	double air_rh;
	/* Negative without a fuel gauge */
	int16_t battery_mv;
	int8_t battery_pct;
	bool valid;
};

/* object 42769 -> sensors, lwm2m, shell */
struct cfg_msg {
	uint32_t sampling_s;
	uint32_t report_s;
	double offset_pa;
};

enum net_state {
	NET_STATE_DOWN,
	NET_STATE_UP,
	/* The connection manager gave up after its connect timeout */
	NET_STATE_TIMEOUT,
};

/* network -> lwm2m */
struct net_msg {
	enum net_state state;
};

/* RD client -> lwm2m, shell */
struct reg_msg {
	bool registered;
	/* Full registration, not only an update */
	bool new_registration;
	/* The RD client stopped after its retries */
	bool failed;
};

enum app_cmd {
	APP_CMD_REPORT_NOW,
	/* lwm2m -> lwm2m: cached samples are left after an acknowledged Send */
	APP_CMD_FLUSH,
	/* send_cb -> lwm2m: first Send acknowledged, persist recovery & FOTA confirm */
	APP_CMD_DELIVERED,
	/* shell -> lwm2m: start RD client with endpoint */
	APP_CMD_START,
	/* shell -> lwm2m: stop RD client and network, no retries */
	APP_CMD_STOP,
};

/* shell/send_cb -> lwm2m */
struct cmd_msg {
	enum app_cmd cmd;
	char endpoint[40];
};

ZBUS_CHAN_DECLARE(sample_chan, cfg_chan, net_chan, reg_chan, cmd_chan);

#endif /* WATERLEVEL_CHANNELS_H_ */

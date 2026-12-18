/*
 * Copyright (c) 2026 Jonas Remmert
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "channels.h"

ZBUS_CHAN_DEFINE(sample_chan, struct sample_msg, NULL, NULL, ZBUS_OBSERVERS_EMPTY,
		 ZBUS_MSG_INIT(0));

ZBUS_CHAN_DEFINE(cfg_chan, struct cfg_msg, NULL, NULL, ZBUS_OBSERVERS_EMPTY,
		 ZBUS_MSG_INIT(.sampling_s = CONFIG_WATERLEVEL_SAMPLING_INTERVAL,
			       .report_s = CONFIG_WATERLEVEL_REPORT_INTERVAL, .offset_pa = 0.0));

ZBUS_CHAN_DEFINE(net_chan, struct net_msg, NULL, NULL, ZBUS_OBSERVERS_EMPTY,
		 ZBUS_MSG_INIT(.state = NET_STATE_DOWN));

ZBUS_CHAN_DEFINE(reg_chan, struct reg_msg, NULL, NULL, ZBUS_OBSERVERS_EMPTY,
		 ZBUS_MSG_INIT(.registered = false));

ZBUS_CHAN_DEFINE(cmd_chan, struct cmd_msg, NULL, NULL, ZBUS_OBSERVERS_EMPTY,
		 ZBUS_MSG_INIT(0));

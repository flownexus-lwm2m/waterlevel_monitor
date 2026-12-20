/*
 * Copyright (c) 2026 Jonas Remmert
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * Brings the default interface up and publishes the connectivity state on
 * net_chan. Connect attempts end after CONFIG_WATERLEVEL_NET_CONNECT_TIMEOUT_S.
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/net/conn_mgr_connectivity.h>
#include <zephyr/net/conn_mgr_monitor.h>
#include <zephyr/net/net_if.h>
#include <zephyr/net/net_mgmt.h>

#include "app.h"
#include "channels.h"

LOG_MODULE_REGISTER(app_network, LOG_LEVEL_INF);

#define L4_EVENT_MASK (NET_EVENT_L4_CONNECTED | NET_EVENT_L4_DISCONNECTED)
#define CONN_EVENT_MASK (NET_EVENT_CONN_IF_TIMEOUT | NET_EVENT_CONN_IF_FATAL_ERROR)

static struct net_mgmt_event_callback l4_cb;
static struct net_mgmt_event_callback conn_cb;

static void publish(enum net_state state)
{
	struct net_msg msg = {.state = state};

	if (zbus_chan_pub(&net_chan, &msg, K_MSEC(100)) < 0) {
		LOG_WRN("Failed to send network state");
	}
}

static void l4_event_handler(struct net_mgmt_event_callback *cb, uint64_t event,
			     struct net_if *iface)
{
	if (event == NET_EVENT_L4_CONNECTED) {
		LOG_INF("Network up");
		publish(NET_STATE_UP);
	} else if (event == NET_EVENT_L4_DISCONNECTED) {
		LOG_INF("Network down");
		publish(NET_STATE_DOWN);
	}
}

static void conn_event_handler(struct net_mgmt_event_callback *cb, uint64_t event,
			       struct net_if *iface)
{
	if (event == NET_EVENT_CONN_IF_TIMEOUT || event == NET_EVENT_CONN_IF_FATAL_ERROR) {
		LOG_WRN("Network connect %s", event == NET_EVENT_CONN_IF_TIMEOUT ? "timeout"
										   : "error");
		publish(NET_STATE_TIMEOUT);
	}
}

int network_connect(void)
{
	struct net_if *iface = net_if_get_default();
	int ret;

	if (iface == NULL) {
		return -ENODEV;
	}

	ret = net_if_up(iface);
	if (ret < 0 && ret != -EALREADY) {
		return ret;
	}
	return conn_mgr_if_connect(iface);
}

int network_disconnect(void)
{
	struct net_if *iface = net_if_get_default();

	if (iface == NULL) {
		return -ENODEV;
	}
	return conn_mgr_if_disconnect(iface);
}

int network_init(void)
{
	struct net_if *iface = net_if_get_default();
	int ret;

	if (iface == NULL) {
		return -ENODEV;
	}

	net_mgmt_init_event_callback(&l4_cb, l4_event_handler, L4_EVENT_MASK);
	net_mgmt_add_event_callback(&l4_cb);
	net_mgmt_init_event_callback(&conn_cb, conn_event_handler, CONN_EVENT_MASK);
	net_mgmt_add_event_callback(&conn_cb);
	conn_mgr_mon_resend_status();

	ret = conn_mgr_if_set_timeout(iface, CONFIG_WATERLEVEL_NET_CONNECT_TIMEOUT_S);
	if (ret < 0 && ret != -ENOTSUP) {
		LOG_WRN("Connect timeout not set (%d)", ret);
	}

	ret = network_connect();
	if (ret == -ENOTSUP || ret == -EALREADY) {
		return 0;
	}
	return ret;
}

/*
 * Copyright (c) 2026 Jonas Remmert
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <errno.h>
#include <stdio.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/net/lwm2m.h>
#include <zephyr/net/socket.h>
#include <zephyr/settings/settings.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/zbus/zbus.h>
#include <zephyr/ztest.h>

#include "app.h"
#include "channels.h"
#include "lwm2m_registry.h"

#define BASE_UNIX_TIME 1798300000
#define SAMPLE_STEP_S 60

static const struct lwm2m_obj_path cached_paths[] = {
	LWM2M_OBJ(IPSO_OBJECT_PRESSURE_ID, 0, 5700),
	LWM2M_OBJ(IPSO_OBJECT_PRESSURE_ID, 1, 5700),
	LWM2M_OBJ(IPSO_OBJECT_TEMP_SENSOR_ID, 1, 5700),
	LWM2M_OBJ(IPSO_OBJECT_HUMIDITY_SENSOR_ID, 0, 5700),
};

static int srv_fd = -1;
static uint16_t srv_port;
static atomic_t dp_packets;
static atomic_t max_dp_len;
static atomic_t registered;

static void coap_server_thread(void *p1, void *p2, void *p3)
{
	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	uint8_t rx[1500];
	uint8_t tx[64];

	while (true) {
		struct net_sockaddr_in peer;
		net_socklen_t peer_len = sizeof(peer);
		ssize_t n = zsock_recvfrom(srv_fd, rx, sizeof(rx), 0,
					   (struct net_sockaddr *)&peer, &peer_len);
		if (n < 4) {
			continue;
		}

		uint8_t tkl = rx[0] & 0x0f;
		uint8_t code = rx[1];

		if (n < 4 + tkl || code != 0x02) {
			continue;
		}

		size_t pos = 4 + tkl;
		bool is_rd = false;
		bool is_dp = false;

		if (pos + 3 <= (size_t)n && rx[pos] == 0xb2) {
			is_rd = memcmp(&rx[pos + 1], "rd", 2) == 0;
			is_dp = memcmp(&rx[pos + 1], "dp", 2) == 0;
		}

		tx[0] = 0x60 | tkl; /* ACK */
		tx[2] = rx[2];
		tx[3] = rx[3];
		memcpy(&tx[4], &rx[4], tkl);
		size_t tx_len = 4 + tkl;

		if (is_rd) {
			tx[1] = 0x41; /* 2.01 Created */
			tx[tx_len++] = 0x82; /* Location-Path "rd" */
			tx[tx_len++] = 'r';
			tx[tx_len++] = 'd';
			tx[tx_len++] = 0x01; /* Location-Path "1" */
			tx[tx_len++] = '1';
		} else if (is_dp) {
			tx[1] = 0x44; /* 2.04 Changed */
			atomic_inc(&dp_packets);
			atomic_val_t prev = atomic_get(&max_dp_len);

			if ((atomic_val_t)n > prev) {
				atomic_set(&max_dp_len, (atomic_val_t)n);
			}
		} else {
			tx[1] = 0x44;
		}

		(void)zsock_sendto(srv_fd, tx, tx_len, 0, (struct net_sockaddr *)&peer, peer_len);
	}
}

K_THREAD_DEFINE(coap_srv, 2048, coap_server_thread, NULL, NULL, NULL, 6, 0, SYS_FOREVER_MS);

static void reg_listener_cb(const struct zbus_channel *chan)
{
	const struct reg_msg *msg = zbus_chan_const_msg(chan);

	atomic_set(&registered, msg->registered ? 1 : 0);
}

ZBUS_LISTENER_DEFINE(test_reg_listener, reg_listener_cb);
ZBUS_CHAN_ADD_OBS(reg_chan, test_reg_listener, 3);

static void fill_cache(size_t count)
{
	lwm2m_registry_lock();
	for (size_t c = 0; c < ARRAY_SIZE(cached_paths); c++) {
		struct lwm2m_time_series_resource *entry =
			lwm2m_cache_entry_get_by_object(&cached_paths[c]);

		zassert_not_null(entry);
		zassert_true(ring_buf_is_empty(&entry->rb));

		for (size_t i = 0; i < count; i++) {
			struct lwm2m_time_series_elem elem = {
				.t = BASE_UNIX_TIME + (time_t)(i * SAMPLE_STEP_S),
				.f = 98.123456 + (double)c * 2.1 + (double)i * 0.013,
			};
			uint32_t written = ring_buf_put(&entry->rb, (uint8_t *)&elem, sizeof(elem));

			zassert_equal(written, sizeof(elem));
		}
	}
	lwm2m_registry_unlock();
}

static bool wait_cache_empty(int timeout_ms)
{
	int waited = 0;

	while (waited < timeout_ms) {
		if (lwm2m_client_cached() == 0) {
			return true;
		}
		k_msleep(50);
		waited += 50;
	}
	return lwm2m_client_cached() == 0;
}

static bool wait_dp_packets(int min_count, int timeout_ms)
{
	int waited = 0;

	while (waited < timeout_ms) {
		if (atomic_get(&dp_packets) >= min_count) {
			return true;
		}
		k_msleep(50);
		waited += 50;
	}
	return atomic_get(&dp_packets) >= min_count;
}

static void trigger_report(void)
{
	struct cmd_msg cmd = {.cmd = APP_CMD_REPORT_NOW};

	zassert_ok(zbus_chan_pub(&cmd_chan, &cmd, K_MSEC(500)));
}

static void *cache_split_setup(void)
{
	struct net_sockaddr_in addr = {
		.sin_family = NET_AF_INET,
		.sin_port = 0,
		.sin_addr.s_addr = net_htonl(0x7f000001U),
	};
	net_socklen_t addr_len = sizeof(addr);
	char uri[48];

	srv_fd = zsock_socket(NET_AF_INET, NET_SOCK_DGRAM, NET_IPPROTO_UDP);
	zassert_true(srv_fd >= 0);
	zassert_ok(zsock_bind(srv_fd, (struct net_sockaddr *)&addr, sizeof(addr)));
	zassert_ok(zsock_getsockname(srv_fd, (struct net_sockaddr *)&addr, &addr_len));
	srv_port = net_ntohs(addr.sin_port);
	k_thread_start(coap_srv);

	zassert_ok(watchdog_init());
	zassert_ok(settings_subsys_init());
	zassert_ok(device_obj_init());
	zassert_ok(lwm2m_client_init(0));

	snprintf(uri, sizeof(uri), "coap://127.0.0.1:%u", srv_port);
	zassert_ok(lwm2m_set_string(&LWM2M_OBJ(0, 0, 0), uri));

	struct sample_msg sample = {
		.water_kpa = 104.887135,
		.air_kpa = 98.052,
		.water_c = 5.89,
		.air_c = 6.57,
		.air_rh = 85.114,
		.battery_pct = 88,
		.battery_mv = 4106,
		.valid = true,
	};
	zassert_ok(zbus_chan_pub(&sample_chan, &sample, K_MSEC(500)));

	struct cmd_msg start = {.cmd = APP_CMD_START, .endpoint = "cache-split-test"};

	zassert_ok(zbus_chan_pub(&cmd_chan, &start, K_MSEC(500)));

	int waited = 0;

	while (!atomic_get(&registered) && waited < 5000) {
		k_msleep(50);
		waited += 50;
	}
	zassert_equal(atomic_get(&registered), 1, "client failed to register");

	/* Let the post-registration Send drain the setup sample */
	zassert_true(wait_cache_empty(5000), "setup sample did not drain");
	k_msleep(200);
	return NULL;
}

ZTEST(cache_split, test_small_composite_report)
{
	atomic_set(&dp_packets, 0);
	atomic_set(&max_dp_len, 0);

	fill_cache(15);
	zassert_equal(lwm2m_client_cached(), 15);
	trigger_report();

	zassert_true(wait_cache_empty(5000), "15-sample cache did not drain (%d left)",
		     lwm2m_client_cached());
	zassert_true(wait_dp_packets(2, 5000), "expected >=2 /dp packets, got %ld",
		     (long)atomic_get(&dp_packets));
	zassert_true(atomic_get(&max_dp_len) <= CONFIG_LWM2M_COAP_MAX_MSG_SIZE);
}

ZTEST(cache_split, test_one_hour_backlog)
{
	atomic_set(&dp_packets, 0);
	atomic_set(&max_dp_len, 0);

	fill_cache(60);
	zassert_equal(lwm2m_client_cached(), 60);
	trigger_report();

	zassert_true(wait_cache_empty(10000), "60-sample cache did not drain (%d left)",
		     lwm2m_client_cached());
	zassert_true(wait_dp_packets(9, 5000), "expected >=9 /dp packets, got %ld",
		     (long)atomic_get(&dp_packets));
	zassert_true(atomic_get(&max_dp_len) <= CONFIG_LWM2M_COAP_MAX_MSG_SIZE);
}

ZTEST(cache_split, test_full_cache_backlog)
{
	atomic_set(&dp_packets, 0);
	atomic_set(&max_dp_len, 0);

	fill_cache(CONFIG_WATERLEVEL_CACHE_ENTRIES);
	zassert_equal(lwm2m_client_cached(), CONFIG_WATERLEVEL_CACHE_ENTRIES);
	trigger_report();

	zassert_true(wait_cache_empty(15000), "120-sample cache did not drain (%d left)",
		     lwm2m_client_cached());
	zassert_true(wait_dp_packets(21, 5000), "expected >=21 /dp packets, got %ld",
		     (long)atomic_get(&dp_packets));
	zassert_true(atomic_get(&max_dp_len) <= CONFIG_LWM2M_COAP_MAX_MSG_SIZE);
}

ZTEST_SUITE(cache_split, NULL, cache_split_setup, NULL, NULL, NULL);

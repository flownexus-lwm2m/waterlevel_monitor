/*
 * Copyright (c) 2026 Jonas Remmert
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * LwM2M active object: owns the RD client and the connection back-off,
 * mirrors samples into the LwM2M objects and sends them at the report
 * interval of object 42769. The engine cache keeps each sample with its
 * timestamp until a Send carries it, also while the device is offline.
 */

#include <math.h>
#include <stdio.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/logging/log.h>
#include <zephyr/logging/log_ctrl.h>
#include <zephyr/net/lwm2m.h>
#include <zephyr/sys/reboot.h>
#include <zephyr/task_wdt/task_wdt.h>

#if defined(CONFIG_MODEM_INFO)
#include <modem/modem_info.h>
#endif

#include "lwm2m_obj_server.h"

#include "app.h"
#include "channels.h"

LOG_MODULE_REGISTER(app_lwm2m, LOG_LEVEL_INF);

#define SENSOR_VALUE_RID 5700
#define MIN_RANGE_RID 5603
#define MAX_RANGE_RID 5604
#define SENSOR_UNITS_RID 5701
#define APPLICATION_TYPE_RID 5750

#define WATER_INST 0
#define AIR_INST 1

/* The engine is still in its handler when the registration event arrives */
#define CONFIG_SEND_DELAY K_MSEC(100)
/* Collects the acknowledgements of one multi-message Send into one flush */
#define FLUSH_DELAY K_SECONDS(1)
/* Samples before the first time sync would carry a timestamp near 1970 */
#define CACHE_MIN_UNIX_TIME 1700000000

#define BACKOFF_MIN_S CONFIG_WATERLEVEL_BACKOFF_MIN_S
#define BACKOFF_MAX_S CONFIG_WATERLEVEL_BACKOFF_MAX_S
/* From this many boots without delivered data, retry only at BACKOFF_MAX_S */
#define BOOTS_BEFORE_SLOW_RETRY 3U

#define WDT_FEED_PERIOD K_MSEC(CONFIG_WATERLEVEL_WDT_TIMEOUT_MS / 3)
#define DELIVERY_TIMEOUT_MS ((uint32_t)CONFIG_WATERLEVEL_DELIVERY_TIMEOUT_H * 3600U * 1000U)

struct ipso_inst {
	uint16_t obj_id;
	uint16_t inst_id;
	const char *units;
	const char *app_type;
	double min_range;
	double max_range;
};

/* Pressure ranges follow the LPS28DFW full-scale modes chosen in the devicetree */
static const struct ipso_inst ipso_insts[] = {
	{IPSO_OBJECT_PRESSURE_ID, WATER_INST, "kPa", "water", 26.0, 406.0},
	{IPSO_OBJECT_PRESSURE_ID, AIR_INST, "kPa", "ambient", 26.0, 126.0},
	{IPSO_OBJECT_TEMP_SENSOR_ID, WATER_INST, "Celsius", "water", -40.0, 85.0},
	{IPSO_OBJECT_TEMP_SENSOR_ID, AIR_INST, "Celsius", "ambient", -40.0, 85.0},
#if defined(CONFIG_LWM2M_IPSO_HUMIDITY_SENSOR)
	{IPSO_OBJECT_HUMIDITY_SENSOR_ID, 0, "%RH", "ambient", 0.0, 100.0},
#endif
};

static const struct lwm2m_obj_path report_paths[] = {
	LWM2M_OBJ(IPSO_OBJECT_PRESSURE_ID, WATER_INST, SENSOR_VALUE_RID),
	LWM2M_OBJ(IPSO_OBJECT_PRESSURE_ID, AIR_INST, SENSOR_VALUE_RID),
	LWM2M_OBJ(IPSO_OBJECT_TEMP_SENSOR_ID, WATER_INST, SENSOR_VALUE_RID),
	LWM2M_OBJ(IPSO_OBJECT_TEMP_SENSOR_ID, AIR_INST, SENSOR_VALUE_RID),
	LWM2M_OBJ(3, 0, 9),
#if defined(CONFIG_LWM2M_IPSO_HUMIDITY_SENSOR)
	LWM2M_OBJ(IPSO_OBJECT_HUMIDITY_SENSOR_ID, 0, SENSOR_VALUE_RID),
#endif
#if defined(CONFIG_ADP536X)
	LWM2M_OBJ(3, 0, 7, 0),
#endif
#if defined(CONFIG_LWM2M_CLIENT_UTILS_CONN_MON_OBJ_SUPPORT)
	/* Radio signal strength and cell ID */
	LWM2M_OBJ(4, 0, 2),
	LWM2M_OBJ(4, 0, 8),
#endif
};

#if defined(CONFIG_LWM2M_RESOURCE_DATA_CACHE_SUPPORT)
static const struct lwm2m_obj_path cached_paths[] = {
	LWM2M_OBJ(IPSO_OBJECT_PRESSURE_ID, WATER_INST, SENSOR_VALUE_RID),
	LWM2M_OBJ(IPSO_OBJECT_PRESSURE_ID, AIR_INST, SENSOR_VALUE_RID),
	LWM2M_OBJ(IPSO_OBJECT_TEMP_SENSOR_ID, WATER_INST, SENSOR_VALUE_RID),
	LWM2M_OBJ(IPSO_OBJECT_TEMP_SENSOR_ID, AIR_INST, SENSOR_VALUE_RID),
	LWM2M_OBJ(3, 0, 9),
#if defined(CONFIG_LWM2M_IPSO_HUMIDITY_SENSOR)
	LWM2M_OBJ(IPSO_OBJECT_HUMIDITY_SENSOR_ID, 0, SENSOR_VALUE_RID),
#endif
#if defined(CONFIG_ADP536X)
	LWM2M_OBJ(3, 0, 7, 0),
#endif
};

static struct lwm2m_time_series_elem cache_buf[ARRAY_SIZE(cached_paths)]
					       [CONFIG_WATERLEVEL_CACHE_ENTRIES];
#endif

static const struct lwm2m_obj_path config_paths[] = {
	LWM2M_OBJ(WATERLEVEL_CFG_OBJ_ID, 0, WATERLEVEL_CFG_SAMPLING_INTERVAL_RID),
	LWM2M_OBJ(WATERLEVEL_CFG_OBJ_ID, 0, WATERLEVEL_CFG_REPORT_INTERVAL_RID),
	LWM2M_OBJ(WATERLEVEL_CFG_OBJ_ID, 0, WATERLEVEL_CFG_PRESSURE_OFFSET_RID),
};

static struct lwm2m_ctx client_ctx;
/* The last Send left cached samples behind (engine message pool exhausted) */
static atomic_t backlog;
static int delivery_wdt = -1;
static uint32_t boots_without_delivery;

ZBUS_MSG_SUBSCRIBER_DEFINE(lwm2m_sub);
ZBUS_CHAN_ADD_OBS(sample_chan, lwm2m_sub, 3);
ZBUS_CHAN_ADD_OBS(cfg_chan, lwm2m_sub, 3);
ZBUS_CHAN_ADD_OBS(net_chan, lwm2m_sub, 3);
ZBUS_CHAN_ADD_OBS(reg_chan, lwm2m_sub, 3);
ZBUS_CHAN_ADD_OBS(cmd_chan, lwm2m_sub, 3);

/* State of the active object; only lwm2m_thread() and the shell start path use it */
static struct {
	bool net_up;
	bool started;
	bool paused;
	bool registered;
	uint32_t backoff_s;
	k_timepoint_t retry_at;
} link;

static void publish_reg(bool registered, bool new_registration, bool failed)
{
	struct reg_msg msg = {
		.registered = registered,
		.new_registration = new_registration,
		.failed = failed,
	};

	if (zbus_chan_pub(&reg_chan, &msg, K_MSEC(100)) < 0) {
		LOG_WRN("Registration state publish failed");
	}
}

static void rd_client_event(struct lwm2m_ctx *client, enum lwm2m_rd_client_event event)
{
	switch (event) {
	case LWM2M_RD_CLIENT_EVENT_REGISTRATION_COMPLETE:
		LOG_INF("Registration complete");
		publish_reg(true, true, false);
		break;
	case LWM2M_RD_CLIENT_EVENT_REG_UPDATE_COMPLETE:
		LOG_INF("Registration update complete");
		publish_reg(true, false, false);
		break;
	case LWM2M_RD_CLIENT_EVENT_REGISTRATION_FAILURE:
		LOG_WRN("Registration failure");
		publish_reg(false, false, false);
		break;
	case LWM2M_RD_CLIENT_EVENT_DEREGISTER:
	case LWM2M_RD_CLIENT_EVENT_DISCONNECT:
		LOG_INF("Disconnected (%d)", event);
		publish_reg(false, false, false);
		break;
	case LWM2M_RD_CLIENT_EVENT_NETWORK_ERROR:
		LOG_ERR("Network error, RD client stopped");
		publish_reg(false, false, true);
		break;
	default:
		LOG_DBG("RD client event %d", event);
		break;
	}
}

static void observe_cb(enum lwm2m_observe_event event, struct lwm2m_obj_path *path,
		       void *user_data)
{
	char buf[LWM2M_MAX_PATH_STR_SIZE];

	switch (event) {
	case LWM2M_OBSERVE_EVENT_OBSERVER_ADDED:
		LOG_INF("Observer added for %s", lwm2m_path_log_buf(buf, path));
		break;
	case LWM2M_OBSERVE_EVENT_OBSERVER_REMOVED:
		LOG_INF("Observer removed for %s", lwm2m_path_log_buf(buf, path));
		break;
	case LWM2M_OBSERVE_EVENT_NOTIFY_TIMEOUT:
		LOG_INF("Notify timeout for %s, trying registration update",
			lwm2m_path_log_buf(buf, path));
		lwm2m_rd_client_update();
		break;
	default:
		break;
	}
}

#if defined(CONFIG_LWM2M_RESOURCE_DATA_CACHE_SUPPORT)
static bool cache_filter(const struct lwm2m_obj_path *path,
			 const struct lwm2m_time_series_elem *element)
{
	return element->t >= CACHE_MIN_UNIX_TIME;
}

static int cache_init(void)
{
	for (size_t i = 0; i < ARRAY_SIZE(cached_paths); i++) {
		int ret = lwm2m_enable_cache(&cached_paths[i], cache_buf[i],
					     CONFIG_WATERLEVEL_CACHE_ENTRIES);

		if (ret == 0) {
			ret = lwm2m_set_cache_filter(&cached_paths[i], cache_filter);
		}
		if (ret < 0) {
			LOG_ERR("Cache for path %zu failed (%d)", i, ret);
			return ret;
		}
	}
	return 0;
}
#else
static int cache_init(void)
{
	return 0;
}
#endif

/* Largest number of samples that one cached resource holds */
int lwm2m_client_cached(void)
{
	int cached = 0;

#if defined(CONFIG_LWM2M_RESOURCE_DATA_CACHE_SUPPORT)
	ARRAY_FOR_EACH_PTR(cached_paths, p) {
		int free_slots = lwm2m_cache_free_slots_get(p);

		if (free_slots >= 0) {
			cached = MAX(cached, CONFIG_WATERLEVEL_CACHE_ENTRIES - free_slots);
		}
	}
#endif
	return cached;
}

static void send_cb(enum lwm2m_send_status status)
{
	if (status != LWM2M_SEND_STATUS_SUCCESS) {
		LOG_WRN("Send failed (%d)", status);
		return;
	}
	task_wdt_feed(delivery_wdt);
	recovery_delivered();

	if (atomic_get(&backlog)) {
		struct cmd_msg cmd = {.cmd = APP_CMD_FLUSH};

		(void)zbus_chan_pub(&cmd_chan, &cmd, K_NO_WAIT);
	}
}

static void delivery_expired(int channel_id, void *user_data)
{
	LOG_ERR("No data delivered for %d h, rebooting", CONFIG_WATERLEVEL_DELIVERY_TIMEOUT_H);
	LOG_PANIC();
	sys_reboot(SYS_REBOOT_COLD);
}

static int send_paths(const struct lwm2m_obj_path *paths, size_t count)
{
	int ret = lwm2m_send_cb(&client_ctx, paths, count, send_cb);

	if (ret < 0) {
		LOG_WRN("Send of %zu paths failed (%d)", count, ret);
	}
	return ret;
}

static void report(void)
{
	if (send_paths(report_paths, ARRAY_SIZE(report_paths)) == 0) {
		LOG_INF("Sent %zu resources", ARRAY_SIZE(report_paths));
	}
	atomic_set(&backlog, lwm2m_client_cached() > 0);
}

static void report_config(void)
{
	if (send_paths(config_paths, ARRAY_SIZE(config_paths)) == 0) {
		LOG_INF("Sent /42769/0/0, /42769/0/1, /42769/0/2");
	}
}

static void update_resources(const struct sample_msg *s)
{
	if (!s->valid) {
		return;
	}
	lwm2m_set_f64(&LWM2M_OBJ(IPSO_OBJECT_PRESSURE_ID, WATER_INST, SENSOR_VALUE_RID),
		      s->water_kpa);
	lwm2m_set_f64(&LWM2M_OBJ(IPSO_OBJECT_PRESSURE_ID, AIR_INST, SENSOR_VALUE_RID),
		      s->air_kpa);
	lwm2m_set_f64(&LWM2M_OBJ(IPSO_OBJECT_TEMP_SENSOR_ID, WATER_INST, SENSOR_VALUE_RID),
		      s->water_c);
	lwm2m_set_f64(&LWM2M_OBJ(IPSO_OBJECT_TEMP_SENSOR_ID, AIR_INST, SENSOR_VALUE_RID),
		      s->air_c);
#if defined(CONFIG_LWM2M_IPSO_HUMIDITY_SENSOR)
	if (!isnan(s->air_rh)) {
		lwm2m_set_f64(&LWM2M_OBJ(IPSO_OBJECT_HUMIDITY_SENSOR_ID, 0, SENSOR_VALUE_RID),
			      s->air_rh);
	}
#endif
	if (s->battery_pct >= 0) {
		device_set_battery(s->battery_pct, s->battery_mv);
	}
}

static const char *endpoint_name(void)
{
#if defined(CONFIG_LWM2M_APP_ID_FROM_IMEI)
	static char endpoint_buf[40];
	char imei[20];
	int ret = modem_info_string_get(MODEM_INFO_IMEI, imei, sizeof(imei));

	if (ret > 0) {
		snprintf(endpoint_buf, sizeof(endpoint_buf), "urn:imei:%s", imei);
		device_set_serial(imei);
		return endpoint_buf;
	}
	LOG_WRN("IMEI read failed (%d), using %s", ret, CONFIG_LWM2M_APP_ID);
#endif
	return CONFIG_LWM2M_APP_ID;
}

static void client_start(void)
{
	if (link.paused) {
		lwm2m_engine_resume();
		link.paused = false;
	}
	lwm2m_server_reset_timestamps();
	link.started = lwm2m_client_start(endpoint_name()) == 0;
}

/* Bring the link up: first the network, then the RD client */
static void link_start(void)
{
	if (!link.net_up) {
		int ret = network_connect();

		if (ret != -ENOTSUP && ret != -EALREADY) {
			if (ret < 0) {
				LOG_WRN("Network connect failed (%d)", ret);
			}
			return;
		}
	}
	if (!link.started) {
		client_start();
	}
}

static void link_failed(const char *reason)
{
	LOG_WRN("%s, next attempt in %u s", reason, link.backoff_s);

	if (link.started) {
		lwm2m_rd_client_stop(&client_ctx, NULL, false);
		link.started = false;
	}
	link.registered = false;
	(void)network_disconnect();

	link.retry_at = sys_timepoint_calc(K_SECONDS(link.backoff_s));
	link.backoff_s = MIN(link.backoff_s * 2U, BACKOFF_MAX_S);
}

static bool retry_pending(void)
{
	return !K_TIMEOUT_EQ(sys_timepoint_timeout(link.retry_at), K_FOREVER);
}

static void on_network(const struct net_msg *msg)
{
	/* Without it, the interface does not report L4 connectivity (native_sim) */
	if (!IS_ENABLED(CONFIG_LWM2M_APP_WAIT_FOR_NETWORK)) {
		return;
	}

	switch (msg->state) {
	case NET_STATE_UP:
		link.net_up = true;
		if (link.started) {
			if (link.paused) {
				lwm2m_engine_resume();
				link.paused = false;
			}
		} else if (IS_ENABLED(CONFIG_LWM2M_APP_AUTOSTART) && !retry_pending()) {
			client_start();
		}
		break;
	case NET_STATE_DOWN:
		link.net_up = false;
		if (link.started && !link.paused) {
			lwm2m_engine_pause();
			link.paused = true;
		}
		break;
	case NET_STATE_TIMEOUT:
		link.net_up = false;
		link_failed("Network connect timeout");
		break;
	}
}

static void on_registration(const struct reg_msg *msg, k_timepoint_t *config_due)
{
	link.registered = msg->registered;
	if (msg->new_registration) {
		link.backoff_s = BACKOFF_MIN_S;
		*config_due = sys_timepoint_calc(CONFIG_SEND_DELAY);
	}
	if (msg->failed) {
		link.started = false;
		link_failed("Server not reachable");
	}
}

union lwm2m_ao_msg {
	struct sample_msg sample;
	struct cfg_msg cfg;
	struct net_msg net;
	struct reg_msg reg;
	struct cmd_msg cmd;
};

static k_timepoint_t earliest(k_timepoint_t a, k_timepoint_t b)
{
	return sys_timepoint_cmp(a, b) < 0 ? a : b;
}

static void lwm2m_thread(void *p1, void *p2, void *p3)
{
	const struct zbus_channel *chan;
	union lwm2m_ao_msg msg;
	struct cfg_msg cfg;
	k_timepoint_t next_report;
	k_timepoint_t config_due = sys_timepoint_calc(K_FOREVER);
	k_timepoint_t flush_due = sys_timepoint_calc(K_FOREVER);
	int wdt = task_wdt_add(CONFIG_WATERLEVEL_WDT_TIMEOUT_MS, NULL, NULL);

	zbus_chan_read(&cfg_chan, &cfg, K_FOREVER);
	next_report = sys_timepoint_calc(K_SECONDS(cfg.report_s));

	link.backoff_s = boots_without_delivery >= BOOTS_BEFORE_SLOW_RETRY ? BACKOFF_MAX_S
									   : BACKOFF_MIN_S;
	link.retry_at = sys_timepoint_calc(K_FOREVER);

	if (IS_ENABLED(CONFIG_LWM2M_APP_AUTOSTART) &&
	    !IS_ENABLED(CONFIG_LWM2M_APP_WAIT_FOR_NETWORK)) {
		link.net_up = true;
		client_start();
	} else if (IS_ENABLED(CONFIG_LWM2M_APP_WAIT_FOR_NETWORK)) {
		LOG_INF("Waiting for network");
	}

	while (true) {
		k_timepoint_t next = earliest(earliest(earliest(next_report, config_due), flush_due),
					      earliest(link.retry_at,
						       sys_timepoint_calc(WDT_FEED_PERIOD)));

		task_wdt_feed(wdt);
		if (zbus_sub_wait_msg(&lwm2m_sub, &chan, &msg, sys_timepoint_timeout(next)) == 0) {
			if (chan == &sample_chan) {
				update_resources(&msg.sample);
			} else if (chan == &cfg_chan) {
				k_timepoint_t t = sys_timepoint_calc(K_SECONDS(msg.cfg.report_s));

				cfg = msg.cfg;
				next_report = earliest(t, next_report);
				if (link.registered) {
					report_config();
				}
			} else if (chan == &net_chan) {
				on_network(&msg.net);
			} else if (chan == &reg_chan) {
				on_registration(&msg.reg, &config_due);
			} else if (chan == &cmd_chan && msg.cmd.cmd == APP_CMD_REPORT_NOW) {
				if (link.registered) {
					report();
				}
			} else if (chan == &cmd_chan && msg.cmd.cmd == APP_CMD_FLUSH) {
				if (K_TIMEOUT_EQ(sys_timepoint_timeout(flush_due), K_FOREVER)) {
					flush_due = sys_timepoint_calc(FLUSH_DELAY);
				}
			}
			continue;
		}

		if (sys_timepoint_expired(link.retry_at)) {
			link.retry_at = sys_timepoint_calc(K_FOREVER);
			LOG_INF("Retrying connection");
			link_start();
		}
		if (sys_timepoint_expired(config_due)) {
			config_due = sys_timepoint_calc(K_FOREVER);
			if (link.registered) {
				report_config();
				if (lwm2m_client_cached() > 0) {
					report();
				}
			}
		}
		if (sys_timepoint_expired(flush_due)) {
			flush_due = sys_timepoint_calc(K_FOREVER);
			if (link.registered && link.net_up && lwm2m_client_cached() > 0) {
				LOG_INF("Flushing %d cached samples", lwm2m_client_cached());
				report();
			}
		}
		if (sys_timepoint_expired(next_report)) {
			next_report = sys_timepoint_calc(K_SECONDS(cfg.report_s));
			if (link.registered && link.net_up) {
				report();
			} else {
				LOG_INF("Offline, %d samples cached", lwm2m_client_cached());
			}
		}
	}
}

K_THREAD_DEFINE(lwm2m_ao, 4096, lwm2m_thread, NULL, NULL, NULL, 7, 0, SYS_FOREVER_MS);

static int ipso_init(const struct ipso_inst *s)
{
	size_t units_len = strlen(s->units) + 1;
	size_t type_len = strlen(s->app_type) + 1;
	int ret;

	ret = lwm2m_create_object_inst(&LWM2M_OBJ(s->obj_id, s->inst_id));
	if (ret < 0) {
		LOG_ERR("Cannot create object %u/%u (%d)", s->obj_id, s->inst_id, ret);
		return ret;
	}

	lwm2m_set_res_buf(&LWM2M_OBJ(s->obj_id, s->inst_id, SENSOR_UNITS_RID), (void *)s->units,
			  units_len, units_len, LWM2M_RES_DATA_FLAG_RO);
	lwm2m_set_res_buf(&LWM2M_OBJ(s->obj_id, s->inst_id, APPLICATION_TYPE_RID),
			  (void *)s->app_type, type_len, type_len, LWM2M_RES_DATA_FLAG_RO);
	lwm2m_set_f64(&LWM2M_OBJ(s->obj_id, s->inst_id, MIN_RANGE_RID), s->min_range);
	lwm2m_set_f64(&LWM2M_OBJ(s->obj_id, s->inst_id, MAX_RANGE_RID), s->max_range);
	return 0;
}

int lwm2m_client_start(const char *endpoint)
{
	LOG_INF("Start LwM2M Client: %s", endpoint);
	return lwm2m_rd_client_start(&client_ctx, endpoint, 0, rd_client_event, observe_cb);
}

int lwm2m_client_init(uint32_t boots)
{
	boots_without_delivery = boots;

	lwm2m_set_string(&LWM2M_OBJ(0, 0, 0), CONFIG_LWM2M_APP_SERVER);
	lwm2m_set_u8(&LWM2M_OBJ(0, 0, 2), 3);
	lwm2m_set_u16(&LWM2M_OBJ(0, 0, 10), CONFIG_LWM2M_SERVER_DEFAULT_SSID);
	lwm2m_set_u16(&LWM2M_OBJ(1, 0, 0), CONFIG_LWM2M_SERVER_DEFAULT_SSID);

	ARRAY_FOR_EACH_PTR(ipso_insts, s) {
		int ret = ipso_init(s);

		if (ret < 0) {
			return ret;
		}
	}

	int ret = cache_init();

	if (ret < 0) {
		return ret;
	}

	delivery_wdt = task_wdt_add(DELIVERY_TIMEOUT_MS, delivery_expired, NULL);
	if (delivery_wdt < 0) {
		LOG_ERR("Delivery watchdog failed (%d)", delivery_wdt);
		return delivery_wdt;
	}

	k_thread_start(lwm2m_ao);
	return 0;
}

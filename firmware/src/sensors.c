/*
 * Copyright (c) 2026 Jonas Remmert
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <string.h>

#include <zephyr/device.h>
#include <zephyr/drivers/sensor.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/net/lwm2m.h>
#include <zephyr/sys/atomic.h>

#include "app.h"

LOG_MODULE_REGISTER(app_sensors, LOG_LEVEL_INF);

#define SENSOR_VALUE_RID 5700
#define MIN_RANGE_RID 5603
#define MAX_RANGE_RID 5604
#define SENSOR_UNITS_RID 5701
#define APPLICATION_TYPE_RID 5750

#define WATER_INST 0
#define AIR_INST 1

struct ipso_inst {
	uint16_t obj_id;
	uint16_t inst_id;
	const char *units;
	const char *app_type;
	double min_range;
	double max_range;
};

/* Ranges follow the LPS28DFW full-scale modes chosen in the devicetree */
static const struct ipso_inst ipso_insts[] = {
	{IPSO_OBJECT_PRESSURE_ID, WATER_INST, "kPa", "water", 26.0, 406.0},
	{IPSO_OBJECT_PRESSURE_ID, AIR_INST, "kPa", "ambient", 26.0, 126.0},
	{IPSO_OBJECT_TEMP_SENSOR_ID, WATER_INST, "Celsius", "water", -40.0, 85.0},
};

static const struct lwm2m_obj_path report_paths[] = {
	LWM2M_OBJ(IPSO_OBJECT_PRESSURE_ID, WATER_INST, SENSOR_VALUE_RID),
	LWM2M_OBJ(IPSO_OBJECT_PRESSURE_ID, AIR_INST, SENSOR_VALUE_RID),
	LWM2M_OBJ(IPSO_OBJECT_TEMP_SENSOR_ID, WATER_INST, SENSOR_VALUE_RID),
	LWM2M_OBJ(3, 0, 9),
};

static const struct lwm2m_obj_path config_paths[] = {
	LWM2M_OBJ(WATERLEVEL_CFG_OBJ_ID, 0, WATERLEVEL_CFG_SAMPLING_INTERVAL_RID),
	LWM2M_OBJ(WATERLEVEL_CFG_OBJ_ID, 0, WATERLEVEL_CFG_REPORT_INTERVAL_RID),
	LWM2M_OBJ(WATERLEVEL_CFG_OBJ_ID, 0, WATERLEVEL_CFG_PRESSURE_OFFSET_RID),
};

static const struct device *const water_dev = DEVICE_DT_GET(DT_NODELABEL(water_sensor));
static const struct device *const air_dev = DEVICE_DT_GET(DT_NODELABEL(air_sensor));

static K_MUTEX_DEFINE(sample_lock);
static struct sample last;
static atomic_t registered;

static void sample_work_fn(struct k_work *work);
static void report_work_fn(struct k_work *work);
static void config_work_fn(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(config_work, config_work_fn);
static K_WORK_DELAYABLE_DEFINE(sample_work, sample_work_fn);
static K_WORK_DELAYABLE_DEFINE(report_work, report_work_fn);

static int read_sensor(const struct device *dev, double *kpa, double *celsius)
{
	struct sensor_value val;
	int ret;

	ret = sensor_sample_fetch(dev);
	if (ret < 0) {
		return ret;
	}

	ret = sensor_channel_get(dev, SENSOR_CHAN_PRESS, &val);
	if (ret < 0) {
		return ret;
	}
	*kpa = sensor_value_to_double(&val);

	if (celsius != NULL) {
		ret = sensor_channel_get(dev, SENSOR_CHAN_AMBIENT_TEMP, &val);
		if (ret < 0) {
			return ret;
		}
		*celsius = sensor_value_to_double(&val);
	}
	return 0;
}

static void sample_work_fn(struct k_work *work)
{
	struct sample s = {0};
	int ret;

	ret = read_sensor(water_dev, &s.water_kpa, &s.water_c);
	if (ret == 0) {
		ret = read_sensor(air_dev, &s.air_kpa, NULL);
	}

	if (ret < 0) {
		LOG_ERR("Sensor read failed (%d)", ret);
	} else {
		s.water_kpa += sampler_cfg_pressure_offset() / 1000.0;
		s.valid = true;

		lwm2m_set_f64(&report_paths[0], s.water_kpa);
		lwm2m_set_f64(&report_paths[1], s.air_kpa);
		lwm2m_set_f64(&report_paths[2], s.water_c);

		k_mutex_lock(&sample_lock, K_FOREVER);
		last = s;
		k_mutex_unlock(&sample_lock);

		LOG_INF("Sample: water %.3f kPa %.2f C, air %.3f kPa, depth %.3f m",
			s.water_kpa, s.water_c, s.air_kpa,
			(s.water_kpa - s.air_kpa) / WATER_KPA_PER_M);
	}

	k_work_reschedule(&sample_work, K_SECONDS(sampler_cfg_sampling_interval()));
}

static void send_cb(enum lwm2m_send_status status)
{
	if (status != LWM2M_SEND_STATUS_SUCCESS) {
		LOG_WRN("Send failed (%d)", status);
	} else {
		LOG_DBG("Send acknowledged");
	}
}

int sensors_report_now(void)
{
	struct lwm2m_ctx *ctx = lwm2m_rd_client_ctx();
	int ret;

	if (ctx == NULL || !atomic_get(&registered)) {
		return -ENOTCONN;
	}

	ret = lwm2m_send_cb(ctx, report_paths, ARRAY_SIZE(report_paths), send_cb);
	if (ret == 0) {
		LOG_INF("Sent /3323/0/5700, /3323/1/5700, /3303/0/5700, /3/0/9");
	}
	return ret;
}

static void report_work_fn(struct k_work *work)
{
	int ret = sensors_report_now();

	if (ret == -ENOTCONN) {
		LOG_DBG("Not registered, skipping report");
	} else if (ret < 0) {
		LOG_WRN("Report failed (%d)", ret);
	}

	k_work_reschedule(&report_work, K_SECONDS(sampler_cfg_report_interval()));
}

/* Runs from a work item: the engine is still in the write or registration
 * handler when the callbacks request the report.
 */
static void config_work_fn(struct k_work *work)
{
	struct lwm2m_ctx *ctx = lwm2m_rd_client_ctx();
	int ret;

	if (ctx == NULL || !atomic_get(&registered)) {
		return;
	}

	ret = lwm2m_send_cb(ctx, config_paths, ARRAY_SIZE(config_paths), send_cb);
	if (ret < 0) {
		LOG_WRN("Config report failed (%d)", ret);
	} else {
		LOG_INF("Sent /42769/0/0, /42769/0/1, /42769/0/2");
	}
}

void sensors_report_config(void)
{
	k_work_reschedule(&config_work, K_MSEC(100));
}

void sensors_config_changed(void)
{
	sensors_report_config();
	k_work_reschedule(&sample_work, K_SECONDS(sampler_cfg_sampling_interval()));
	k_work_reschedule(&report_work, K_SECONDS(sampler_cfg_report_interval()));
}

void sensors_set_registered(bool state)
{
	atomic_set(&registered, state ? 1 : 0);
}

void sensors_last(struct sample *out)
{
	k_mutex_lock(&sample_lock, K_FOREVER);
	*out = last;
	k_mutex_unlock(&sample_lock);
}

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

int sensors_init(void)
{
	const struct device *const devs[] = {water_dev, air_dev};
	const char *const roles[] = {"water", "air"};

	for (size_t i = 0; i < ARRAY_SIZE(devs); i++) {
		if (!device_is_ready(devs[i])) {
			LOG_ERR("%s sensor %s not ready", roles[i], devs[i]->name);
			return -ENODEV;
		}
		LOG_INF("%s sensor %s ready", roles[i], devs[i]->name);
	}

	ARRAY_FOR_EACH_PTR(ipso_insts, s) {
		int ret = ipso_init(s);

		if (ret < 0) {
			return ret;
		}
	}

	k_work_reschedule(&sample_work, K_NO_WAIT);
	k_work_reschedule(&report_work, K_SECONDS(sampler_cfg_report_interval()));
	return 0;
}

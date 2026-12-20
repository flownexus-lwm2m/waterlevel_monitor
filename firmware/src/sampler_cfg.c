/*
 * Copyright (c) 2026 Jonas Remmert
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/* LwM2M object 42769 "Waterlevel Sampler Config", single instance 0 */

#include <math.h>
#include <string.h>

#include <zephyr/logging/log.h>
#include <zephyr/net/lwm2m.h>
#include <zephyr/settings/settings.h>

#include "lwm2m_engine.h"
#include "lwm2m_object.h"
#include "lwm2m_registry.h"

#include "app.h"
#include "channels.h"

LOG_MODULE_REGISTER(app_sampler_cfg, LOG_LEVEL_INF);

#define OBJ_VERSION_MAJOR 1
#define OBJ_VERSION_MINOR 0
#define NUMBER_OF_OBJ_FIELDS 3
#define RESOURCE_INSTANCE_COUNT NUMBER_OF_OBJ_FIELDS
#define REPORT_INTERVAL_MAX                                                                        \
	MIN(WATERLEVEL_CFG_INTERVAL_MAX, (uint32_t)CONFIG_WATERLEVEL_DELIVERY_TIMEOUT_H * 1800U)

static uint32_t sampling_interval = CONFIG_WATERLEVEL_SAMPLING_INTERVAL;
static uint32_t report_interval = CONFIG_WATERLEVEL_REPORT_INTERVAL;
static double pressure_offset;

#define SETTINGS_SUBTREE "wl"
#define SETTINGS_NAME "cfg"
#define SETTINGS_KEY SETTINGS_SUBTREE "/" SETTINGS_NAME

struct cfg_record {
	uint32_t sampling_s;
	uint32_t report_s;
	double offset_pa;
};

static struct lwm2m_engine_obj cfg_obj;
static struct lwm2m_engine_obj_field fields[] = {
	OBJ_FIELD_DATA(WATERLEVEL_CFG_SAMPLING_INTERVAL_RID, RW, U32),
	OBJ_FIELD_DATA(WATERLEVEL_CFG_REPORT_INTERVAL_RID, RW, U32),
	OBJ_FIELD_DATA(WATERLEVEL_CFG_PRESSURE_OFFSET_RID, RW, FLOAT),
};

static struct lwm2m_engine_obj_inst inst;
static struct lwm2m_engine_res res[NUMBER_OF_OBJ_FIELDS];
static struct lwm2m_engine_res_inst res_inst[RESOURCE_INSTANCE_COUNT];

static int interval_validate_cb(uint16_t obj_inst_id, uint16_t res_id, uint16_t res_inst_id,
				uint8_t *data, uint16_t data_len, bool last_block,
				size_t total_size, size_t offset)
{
	uint32_t max_val = res_id == WATERLEVEL_CFG_REPORT_INTERVAL_RID
				   ? REPORT_INTERVAL_MAX
				   : WATERLEVEL_CFG_INTERVAL_MAX;
	uint32_t value;

	if (data_len != sizeof(value)) {
		return -EINVAL;
	}
	memcpy(&value, data, sizeof(value));
	if (value == 0U || value > max_val) {
		return -EINVAL;
	}
	return 0;
}

static int offset_validate_cb(uint16_t obj_inst_id, uint16_t res_id, uint16_t res_inst_id,
			      uint8_t *data, uint16_t data_len, bool last_block,
			      size_t total_size, size_t offset)
{
	double value;

	if (data_len != sizeof(value)) {
		return -EINVAL;
	}
	memcpy(&value, data, sizeof(value));
	return isfinite(value) ? 0 : -EINVAL;
}

static int publish_cfg(void)
{
	struct cfg_msg msg = {
		.sampling_s = sampling_interval,
		.report_s = report_interval,
		.offset_pa = pressure_offset,
	};

	LOG_INF("Config: sampling %u s, report %u s, pressure offset %.1f Pa", msg.sampling_s,
		msg.report_s, msg.offset_pa);
	return zbus_chan_pub(&cfg_chan, &msg, K_MSEC(100));
}

static int cfg_settings_set(const char *name, size_t len, settings_read_cb read_cb,
			    void *cb_arg)
{
	struct cfg_record rec;
	ssize_t n;

	if (strcmp(name, SETTINGS_NAME) != 0) {
		return -ENOENT;
	}
	if (len != sizeof(rec)) {
		LOG_WRN("Ignoring stored config of size %zu", len);
		return 0;
	}

	n = read_cb(cb_arg, &rec, sizeof(rec));
	if (n < 0) {
		return n;
	}
	if (n != sizeof(rec) || rec.sampling_s == 0U ||
	    rec.sampling_s > WATERLEVEL_CFG_INTERVAL_MAX || rec.report_s == 0U ||
	    rec.report_s > REPORT_INTERVAL_MAX || !isfinite(rec.offset_pa)) {
		LOG_WRN("Ignoring invalid stored config");
		return 0;
	}

	sampling_interval = rec.sampling_s;
	report_interval = rec.report_s;
	pressure_offset = rec.offset_pa;
	return 0;
}

static int cfg_settings_commit(void)
{
	return publish_cfg();
}

SETTINGS_STATIC_HANDLER_DEFINE(waterlevel_cfg, SETTINGS_SUBTREE, NULL, cfg_settings_set,
			       cfg_settings_commit, NULL);

int sampler_cfg_reset(void)
{
	return settings_delete(SETTINGS_KEY);
}

static int cfg_post_write_cb(uint16_t obj_inst_id, uint16_t res_id, uint16_t res_inst_id,
			     uint8_t *data, uint16_t data_len, bool last_block, size_t total_size,
			     size_t offset)
{
	struct cfg_record rec = {
		.sampling_s = sampling_interval,
		.report_s = report_interval,
		.offset_pa = pressure_offset,
	};
	int ret = settings_save_one(SETTINGS_KEY, &rec, sizeof(rec));

	if (ret < 0) {
		LOG_ERR("Config save failed (%d)", ret);
	}
	return publish_cfg();
}

static struct lwm2m_engine_obj_inst *cfg_create(uint16_t obj_inst_id)
{
	int i = 0;
	int j = 0;

	if (inst.obj != NULL) {
		LOG_ERR("Only one instance supported");
		return NULL;
	}

	(void)memset(res, 0, sizeof(res));
	init_res_instance(res_inst, ARRAY_SIZE(res_inst));

	INIT_OBJ_RES(WATERLEVEL_CFG_SAMPLING_INTERVAL_RID, res, i, res_inst, j, 1, false, true,
		     &sampling_interval, sizeof(sampling_interval), NULL, NULL,
		     interval_validate_cb, cfg_post_write_cb, NULL);
	INIT_OBJ_RES(WATERLEVEL_CFG_REPORT_INTERVAL_RID, res, i, res_inst, j, 1, false, true,
		     &report_interval, sizeof(report_interval), NULL, NULL,
		     interval_validate_cb, cfg_post_write_cb, NULL);
	INIT_OBJ_RES(WATERLEVEL_CFG_PRESSURE_OFFSET_RID, res, i, res_inst, j, 1, false, true,
		     &pressure_offset, sizeof(pressure_offset), NULL, NULL, offset_validate_cb,
		     cfg_post_write_cb, NULL);

	inst.resources = res;
	inst.resource_count = i;
	return &inst;
}

static int sampler_cfg_init(void)
{
	struct lwm2m_engine_obj_inst *obj_inst = NULL;
	int ret;

	cfg_obj.obj_id = WATERLEVEL_CFG_OBJ_ID;
	cfg_obj.version_major = OBJ_VERSION_MAJOR;
	cfg_obj.version_minor = OBJ_VERSION_MINOR;
	cfg_obj.is_core = false;
	cfg_obj.fields = fields;
	cfg_obj.field_count = ARRAY_SIZE(fields);
	cfg_obj.max_instance_count = 1U;
	cfg_obj.create_cb = cfg_create;
	lwm2m_register_obj(&cfg_obj);

	ret = lwm2m_create_obj_inst(WATERLEVEL_CFG_OBJ_ID, 0, &obj_inst);
	if (ret < 0) {
		LOG_ERR("Create sampler config instance failed (%d)", ret);
	}
	return ret;
}

LWM2M_OBJ_INIT(sampler_cfg_init);

/*
 * Copyright (c) 2026 Jonas Remmert
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/* LwM2M object 42769 "Waterlevel Sampler Config", single instance 0 */

#include <string.h>

#include <zephyr/logging/log.h>
#include <zephyr/net/lwm2m.h>

#include "lwm2m_engine.h"
#include "lwm2m_object.h"
#include "lwm2m_registry.h"

#include "app.h"

LOG_MODULE_REGISTER(app_sampler_cfg, LOG_LEVEL_INF);

#define OBJ_VERSION_MAJOR 1
#define OBJ_VERSION_MINOR 0
#define NUMBER_OF_OBJ_FIELDS 3
#define RESOURCE_INSTANCE_COUNT NUMBER_OF_OBJ_FIELDS

static uint32_t sampling_interval = CONFIG_WATERLEVEL_SAMPLING_INTERVAL;
static uint32_t report_interval = CONFIG_WATERLEVEL_REPORT_INTERVAL;
static double pressure_offset;

static struct lwm2m_engine_obj cfg_obj;
static struct lwm2m_engine_obj_field fields[] = {
	OBJ_FIELD_DATA(WATERLEVEL_CFG_SAMPLING_INTERVAL_RID, RW, U32),
	OBJ_FIELD_DATA(WATERLEVEL_CFG_REPORT_INTERVAL_RID, RW, U32),
	OBJ_FIELD_DATA(WATERLEVEL_CFG_PRESSURE_OFFSET_RID, RW, FLOAT),
};

static struct lwm2m_engine_obj_inst inst;
static struct lwm2m_engine_res res[NUMBER_OF_OBJ_FIELDS];
static struct lwm2m_engine_res_inst res_inst[RESOURCE_INSTANCE_COUNT];

uint32_t sampler_cfg_sampling_interval(void)
{
	return sampling_interval;
}

uint32_t sampler_cfg_report_interval(void)
{
	return report_interval;
}

double sampler_cfg_pressure_offset(void)
{
	return pressure_offset;
}

static int interval_validate_cb(uint16_t obj_inst_id, uint16_t res_id, uint16_t res_inst_id,
				uint8_t *data, uint16_t data_len, bool last_block,
				size_t total_size, size_t offset)
{
	uint32_t value;

	if (data_len != sizeof(value)) {
		return -EINVAL;
	}
	memcpy(&value, data, sizeof(value));
	if (value == 0U || value > WATERLEVEL_CFG_INTERVAL_MAX) {
		return -EINVAL;
	}
	return 0;
}

static int cfg_post_write_cb(uint16_t obj_inst_id, uint16_t res_id, uint16_t res_inst_id,
			     uint8_t *data, uint16_t data_len, bool last_block, size_t total_size,
			     size_t offset)
{
	LOG_INF("Config: sampling %u s, report %u s, pressure offset %.1f Pa",
		sampling_interval, report_interval, pressure_offset);
	sensors_config_changed();
	return 0;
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
		     &pressure_offset, sizeof(pressure_offset), NULL, NULL, NULL,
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

/*
 * Copyright (c) 2017 Linaro Limited
 * Copyright (c) 2017-2019 Foundries.io
 * Copyright (c) 2026 Jonas Remmert
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/logging/log_ctrl.h>
#include <zephyr/net/lwm2m.h>
#include <zephyr/sys/reboot.h>

#if defined(CONFIG_LTE_LINK_CONTROL)
#include <modem/lte_lc.h>
#endif

#include "app.h"

LOG_MODULE_REGISTER(app_device, LOG_LEVEL_INF);

#define MANUFACTURER "flownexus"
#define MODEL_NUMBER "waterlevel-monitor"
#define SERIAL_NUMBER "WL-000001"
#define HARDWARE_VER "1.0.0"

static uint8_t pwr_src = LWM2M_DEVICE_PWR_SRC_TYPE_BAT_INT;
#if defined(CONFIG_ADP536X)
static int pwr_mv;
#endif
static uint8_t battery_level = 100;
static char utc_offset[16] = "+00:00";
static const char firmware_ver[] = CONFIG_LWM2M_APP_FIRMWARE_VERSION;

/* Delay so that the engine can acknowledge the Execute before the reset */
#define REBOOT_DELAY K_SECONDS(2)

void app_reboot(void)
{
	(void)lwm2m_engine_pause();
#if defined(CONFIG_LTE_LINK_CONTROL)
	(void)lte_lc_power_off();
#endif
	LOG_PANIC();
	sys_reboot(SYS_REBOOT_COLD);
}

static void reboot_work_fn(struct k_work *work)
{
	app_reboot();
}

static K_WORK_DELAYABLE_DEFINE(reboot_work, reboot_work_fn);

static int reboot_cb(uint16_t obj_inst_id, uint8_t *args, uint16_t args_len)
{
	LOG_INF("Reboot requested (3/0/4)");
	k_work_schedule(&reboot_work, REBOOT_DELAY);
	return 0;
}

static int factory_default_cb(uint16_t obj_inst_id, uint8_t *args, uint16_t args_len)
{
	int ret;

	LOG_INF("Factory reset requested (3/0/5)");
	ret = sampler_cfg_reset();
	if (ret < 0) {
		LOG_ERR("Config reset failed (%d)", ret);
		return ret;
	}
	k_work_schedule(&reboot_work, REBOOT_DELAY);
	return 0;
}

static void set_ro_string(const struct lwm2m_obj_path *path, const char *value, uint16_t len)
{
	lwm2m_set_res_buf(path, (void *)value, len, len, LWM2M_RES_DATA_FLAG_RO);
}

int device_set_battery(uint8_t percent, int millivolts)
{
#if defined(CONFIG_ADP536X)
	if (millivolts >= 0) {
		lwm2m_set_s32(&LWM2M_OBJ(3, 0, 7, 0), millivolts);
	}
#else
	ARG_UNUSED(millivolts);
#endif
	return lwm2m_set_u8(&LWM2M_OBJ(3, 0, 9), percent);
}

void device_set_serial(const char *serial)
{
	static char buf[24];

	strncpy(buf, serial, sizeof(buf) - 1);
	buf[sizeof(buf) - 1] = '\0';
	set_ro_string(&LWM2M_OBJ(3, 0, 2), buf, strlen(buf) + 1);
}

int device_obj_init(void)
{
	set_ro_string(&LWM2M_OBJ(3, 0, 0), MANUFACTURER, sizeof(MANUFACTURER));
	set_ro_string(&LWM2M_OBJ(3, 0, 1), MODEL_NUMBER, sizeof(MODEL_NUMBER));
	set_ro_string(&LWM2M_OBJ(3, 0, 2), SERIAL_NUMBER, sizeof(SERIAL_NUMBER));
	set_ro_string(&LWM2M_OBJ(3, 0, 3), firmware_ver, sizeof(firmware_ver));
	set_ro_string(&LWM2M_OBJ(3, 0, 17), CONFIG_BOARD, sizeof(CONFIG_BOARD));
	set_ro_string(&LWM2M_OBJ(3, 0, 18), HARDWARE_VER, sizeof(HARDWARE_VER));

	lwm2m_register_exec_callback(&LWM2M_OBJ(3, 0, 4), reboot_cb);
	lwm2m_register_exec_callback(&LWM2M_OBJ(3, 0, 5), factory_default_cb);

	lwm2m_create_res_inst(&LWM2M_OBJ(3, 0, 6, 0));
	lwm2m_set_res_buf(&LWM2M_OBJ(3, 0, 6, 0), &pwr_src, sizeof(pwr_src), sizeof(pwr_src), 0);
#if defined(CONFIG_ADP536X)
	lwm2m_create_res_inst(&LWM2M_OBJ(3, 0, 7, 0));
	lwm2m_set_res_buf(&LWM2M_OBJ(3, 0, 7, 0), &pwr_mv, sizeof(pwr_mv), sizeof(pwr_mv), 0);
#endif

	lwm2m_set_res_buf(&LWM2M_OBJ(3, 0, 9), &battery_level, sizeof(battery_level),
			  sizeof(battery_level), 0);

	return lwm2m_set_res_buf(&LWM2M_OBJ(3, 0, 14), utc_offset, sizeof(utc_offset),
				 strlen(utc_offset) + 1, 0);
}

/*
 * Copyright (c) 2017 Linaro Limited
 * Copyright (c) 2017-2019 Foundries.io
 * Copyright (c) 2026 Jonas Remmert
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/settings/settings.h>

#include "app.h"

LOG_MODULE_REGISTER(app_main, LOG_LEVEL_INF);

int main(void)
{
	uint32_t boots;
	int ret;

	ret = watchdog_init();
	if (ret < 0) {
		LOG_ERR("Watchdog init failed (%d)", ret);
		return ret;
	}

	ret = settings_subsys_init();
	if (ret == 0) {
		ret = settings_load();
	}
	if (ret < 0) {
		LOG_WRN("Settings load failed (%d), using defaults", ret);
	}
	boots = recovery_boot();

	ret = device_obj_init();
	if (ret == 0 && IS_ENABLED(CONFIG_WATERLEVEL_SIM)) {
		ret = sim_init();
	}
	if (ret == 0) {
		sensors_start();
		ret = lwm2m_client_init(boots);
	}
	if (ret == 0) {
		ret = network_init();
	}
	if (ret < 0) {
		LOG_ERR("Application setup failed (%d)", ret);
		return ret;
	}

	LOG_INF("Waterlevel monitor initialized");
	return 0;
}

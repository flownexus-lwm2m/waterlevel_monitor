/*
 * Copyright (c) 2026 Jonas Remmert
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/* Sets the LwM2M device time (3/0/13) from the NCS date_time library */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/net/lwm2m.h>

#include <date_time.h>

LOG_MODULE_REGISTER(app_clock, LOG_LEVEL_INF);

static void date_time_evt(const struct date_time_evt *evt)
{
	int64_t ms;

	if (evt->type == DATE_TIME_NOT_OBTAINED || date_time_now(&ms) < 0) {
		return;
	}
	lwm2m_set_time(&LWM2M_OBJ(3, 0, 13), (time_t)(ms / MSEC_PER_SEC));
	LOG_INF("Device time set (source %d)", evt->type);
}

static int clock_init(void)
{
	date_time_register_handler(date_time_evt);
	return 0;
}

SYS_INIT(clock_init, APPLICATION, CONFIG_APPLICATION_INIT_PRIORITY);

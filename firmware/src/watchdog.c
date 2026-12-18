/*
 * Copyright (c) 2026 Jonas Remmert
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zephyr/device.h>
#include <zephyr/task_wdt/task_wdt.h>

#include "app.h"

int watchdog_init(void)
{
	return task_wdt_init(DEVICE_DT_GET_OR_NULL(DT_ALIAS(watchdog0)));
}

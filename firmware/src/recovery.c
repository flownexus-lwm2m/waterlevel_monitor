/*
 * Copyright (c) 2026 Jonas Remmert
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * Counts boots without an acknowledged Send in the settings key wlrec/boots.
 * The LwM2M active object uses the count to select its back-off.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/logging/log.h>
#include <zephyr/settings/settings.h>
#include <zephyr/sys/atomic.h>

#include "app.h"

LOG_MODULE_REGISTER(app_recovery, LOG_LEVEL_INF);

#define SUBTREE "wlrec"
#define NAME "boots"
#define KEY SUBTREE "/" NAME

static uint32_t boots;
static atomic_t delivered;

static int boots_set(const char *name, size_t len, settings_read_cb read_cb, void *cb_arg)
{
	if (strcmp(name, NAME) != 0) {
		return -ENOENT;
	}
	if (len == sizeof(boots) && read_cb(cb_arg, &boots, sizeof(boots)) == sizeof(boots)) {
		return 0;
	}
	boots = 0;
	return 0;
}

SETTINGS_STATIC_HANDLER_DEFINE(waterlevel_boots, SUBTREE, NULL, boots_set, NULL, NULL);

/* Call after settings_load() */
uint32_t recovery_boot(void)
{
	uint32_t prev = boots;
	uint32_t next = prev + 1U;

	if (settings_save_one(KEY, &next, sizeof(next)) < 0) {
		LOG_WRN("Boot counter save failed");
	}
	if (prev > 0U) {
		LOG_WRN("%u boot(s) without delivered data", prev);
	}
	return prev;
}

void recovery_delivered(void)
{
	uint32_t zero = 0U;

	if (atomic_set(&delivered, 1) == 0) {
		(void)settings_save_one(KEY, &zero, sizeof(zero));
	}
}

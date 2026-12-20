/*
 * Copyright (c) 2026 Jonas Remmert
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <errno.h>
#include <math.h>
#include <stdint.h>

#include <zephyr/net/lwm2m.h>
#include <zephyr/settings/settings.h>
#include <zephyr/zbus/zbus.h>
#include <zephyr/ztest.h>

#include "app.h"
#include "channels.h"

#define REPORT_MAX (CONFIG_WATERLEVEL_DELIVERY_TIMEOUT_H * 1800U)

struct stored_cfg {
	uint32_t sampling_s;
	uint32_t report_s;
	double offset_pa;
};

static const struct lwm2m_obj_path sampling_path =
	LWM2M_OBJ(WATERLEVEL_CFG_OBJ_ID, 0, WATERLEVEL_CFG_SAMPLING_INTERVAL_RID);
static const struct lwm2m_obj_path report_path =
	LWM2M_OBJ(WATERLEVEL_CFG_OBJ_ID, 0, WATERLEVEL_CFG_REPORT_INTERVAL_RID);
static const struct lwm2m_obj_path offset_path =
	LWM2M_OBJ(WATERLEVEL_CFG_OBJ_ID, 0, WATERLEVEL_CFG_PRESSURE_OFFSET_RID);

static void *persistence_setup(void)
{
	zassert_ok(settings_subsys_init());
	(void)settings_delete("wl/cfg");
	(void)settings_delete("wlrec/boots");
	zassert_ok(settings_load());
	return NULL;
}

ZTEST(persistence, test_sampler_cfg_validation)
{
	struct cfg_msg msg;
	uint32_t u32;
	double f64;

	zassert_ok(lwm2m_set_u32(&sampling_path, 1U));
	zassert_ok(lwm2m_set_u32(&sampling_path, WATERLEVEL_CFG_INTERVAL_MAX));
	zassert_ok(lwm2m_set_u32(&report_path, 1U));
	zassert_ok(lwm2m_set_u32(&report_path, REPORT_MAX));
	zassert_ok(lwm2m_set_f64(&offset_path, -123.5));

	zassert_equal(lwm2m_set_u32(&sampling_path, 0U), -EINVAL);
	zassert_equal(lwm2m_set_u32(&sampling_path, WATERLEVEL_CFG_INTERVAL_MAX + 1U), -EINVAL);
	zassert_equal(lwm2m_set_u32(&report_path, 0U), -EINVAL);
	zassert_equal(lwm2m_set_u32(&report_path, REPORT_MAX + 1U), -EINVAL);
	zassert_equal(lwm2m_set_f64(&offset_path, (double)NAN), -EINVAL);
	zassert_equal(lwm2m_set_f64(&offset_path, (double)INFINITY), -EINVAL);
	zassert_equal(lwm2m_set_f64(&offset_path, -(double)INFINITY), -EINVAL);

	zassert_ok(lwm2m_get_u32(&sampling_path, &u32));
	zassert_equal(u32, WATERLEVEL_CFG_INTERVAL_MAX);
	zassert_ok(lwm2m_get_u32(&report_path, &u32));
	zassert_equal(u32, REPORT_MAX);
	zassert_ok(lwm2m_get_f64(&offset_path, &f64));
	zassert_within(f64, -123.5, 0.001);

	zassert_ok(zbus_chan_read(&cfg_chan, &msg, K_MSEC(100)));
	zassert_equal(msg.sampling_s, WATERLEVEL_CFG_INTERVAL_MAX);
	zassert_equal(msg.report_s, REPORT_MAX);
	zassert_within(msg.offset_pa, -123.5, 0.001);
}

ZTEST(persistence, test_sampler_cfg_persistence_and_reset)
{
	struct cfg_msg msg;
	struct stored_cfg bad;
	uint8_t short_blob[4] = {1, 2, 3, 4};

	zassert_ok(lwm2m_set_u32(&sampling_path, 120U));
	zassert_ok(lwm2m_set_u32(&report_path, 1800U));
	zassert_ok(lwm2m_set_f64(&offset_path, 250.5));

	zassert_ok(settings_load());
	zassert_ok(zbus_chan_read(&cfg_chan, &msg, K_MSEC(100)));
	zassert_equal(msg.sampling_s, 120U);
	zassert_equal(msg.report_s, 1800U);
	zassert_within(msg.offset_pa, 250.5, 0.001);

	/* Corrupt size or out-of-range records in flash must be ignored */
	zassert_ok(settings_save_one("wl/cfg", short_blob, sizeof(short_blob)));
	zassert_ok(settings_load());
	zassert_ok(zbus_chan_read(&cfg_chan, &msg, K_MSEC(100)));
	zassert_equal(msg.sampling_s, 120U);

	bad = (struct stored_cfg){.sampling_s = 60U, .report_s = REPORT_MAX + 1U, .offset_pa = 0.0};
	zassert_ok(settings_save_one("wl/cfg", &bad, sizeof(bad)));
	zassert_ok(settings_load());
	zassert_ok(zbus_chan_read(&cfg_chan, &msg, K_MSEC(100)));
	zassert_equal(msg.report_s, 1800U);

	bad = (struct stored_cfg){.sampling_s = 60U, .report_s = 600U, .offset_pa = (double)NAN};
	zassert_ok(settings_save_one("wl/cfg", &bad, sizeof(bad)));
	zassert_ok(settings_load());
	zassert_ok(zbus_chan_read(&cfg_chan, &msg, K_MSEC(100)));
	zassert_within(msg.offset_pa, 250.5, 0.001);

	zassert_ok(sampler_cfg_reset());
}

ZTEST(persistence, test_recovery_boot_counter)
{
	uint8_t bad_blob = 0xff;

	/* Corrupt record resets the boot counter to 0 */
	zassert_ok(settings_save_one("wlrec/boots", &bad_blob, sizeof(bad_blob)));
	zassert_ok(settings_load());
	zassert_equal(recovery_boot(), 0U);

	zassert_ok(settings_load());
	zassert_equal(recovery_boot(), 1U);

	zassert_ok(settings_load());
	zassert_equal(recovery_boot(), 2U);

	recovery_delivered();
	zassert_ok(settings_load());
	zassert_equal(recovery_boot(), 0U);
}

ZTEST_SUITE(persistence, NULL, persistence_setup, NULL, NULL, NULL);

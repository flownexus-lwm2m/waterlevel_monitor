/*
 * Copyright (c) 2026 Jonas Remmert
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * Sensor active object: reads the water and air sensors at the sampling
 * interval of object 42769 and publishes each sample on sample_chan.
 */

#include <math.h>
#include <stdlib.h>

#include <zephyr/device.h>
#include <zephyr/drivers/sensor.h>
#include <zephyr/task_wdt/task_wdt.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#if defined(CONFIG_ADP536X)
#include <adp536x.h>
#endif

#include "app.h"
#include "channels.h"

LOG_MODULE_REGISTER(app_sensors, LOG_LEVEL_INF);

static const struct device *const water_dev = DEVICE_DT_GET(DT_NODELABEL(water_sensor));
static const struct device *const air_dev = DEVICE_DT_GET(DT_NODELABEL(air_sensor));

#define BURST_PERIOD_MS (1000 / CONFIG_WATERLEVEL_BURST_HZ)
#define MAX_OVERSAMPLES MAX(CONFIG_WATERLEVEL_WATER_OVERSAMPLES, CONFIG_WATERLEVEL_AIR_OVERSAMPLES)
#define WDT_FEED_PERIOD K_MSEC(CONFIG_WATERLEVEL_WDT_TIMEOUT_MS / 3)
#define INIT_RETRY_PERIOD K_SECONDS(10)

struct sensor_role {
	const struct device *dev;
	const char *name;
	int oversamples;
};

static const struct sensor_role roles[] = {
	{water_dev, "water", CONFIG_WATERLEVEL_WATER_OVERSAMPLES},
	{air_dev, "air", CONFIG_WATERLEVEL_AIR_OVERSAMPLES},
};

static double press_buf[MAX_OVERSAMPLES];
static double temp_buf[MAX_OVERSAMPLES];
static double rh_buf[MAX_OVERSAMPLES];

ZBUS_MSG_SUBSCRIBER_DEFINE(sensors_sub);
ZBUS_CHAN_ADD_OBS(cfg_chan, sensors_sub, 3);

/* rh is NAN if the sensor has no humidity channel */
static int read_sensor(const struct device *dev, double *kpa, double *celsius, double *rh)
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

	*rh = sensor_channel_get(dev, SENSOR_CHAN_HUMIDITY, &val) == 0
		      ? sensor_value_to_double(&val)
		      : (double)NAN;
	return 0;
}

static int cmp_double(const void *a, const void *b)
{
	double x = *(const double *)a;
	double y = *(const double *)b;

	return (x > y) - (x < y);
}

static double median(double *v, int n)
{
	qsort(v, n, sizeof(*v), cmp_double);
	return (n % 2) ? v[n / 2] : (v[n / 2 - 1] + v[n / 2]) / 2.0;
}

static int set_odr(const struct device *dev, int hz)
{
	struct sensor_value val = {.val1 = hz};

	return sensor_attr_set(dev, SENSOR_CHAN_ALL, SENSOR_ATTR_SAMPLING_FREQUENCY, &val);
}

/* Median of a burst of readings; a minority of failed readings is tolerated */
static int read_median(const struct sensor_role *r, double *kpa, double *celsius, double *rh)
{
	bool burst = set_odr(r->dev, CONFIG_WATERLEVEL_BURST_HZ) == 0;
	int got = 0;
	int ret = 0;

	if (burst) {
		k_msleep(2 * BURST_PERIOD_MS);
	}

	for (int i = 0; i < r->oversamples; i++) {
		ret = read_sensor(r->dev, &press_buf[got], &temp_buf[got], &rh_buf[got]);
		if (ret == 0) {
			got++;
		}
		if (burst && i + 1 < r->oversamples) {
			k_msleep(BURST_PERIOD_MS);
		}
	}

	if (burst) {
		(void)set_odr(r->dev, 0);
	}

	if (got == 0 || got < (r->oversamples + 1) / 2) {
		LOG_ERR("%s sensor: %d of %d readings failed (%d)", r->name, r->oversamples - got,
			r->oversamples, ret);
		return ret < 0 ? ret : -EIO;
	}

	*kpa = median(press_buf, got);
	*celsius = median(temp_buf, got);
	*rh = isnan(rh_buf[0]) ? (double)NAN : median(rh_buf, got);
	return 0;
}

static void read_battery(struct sample_msg *s)
{
	s->battery_mv = -1;
	s->battery_pct = -1;
#if defined(CONFIG_ADP536X)
	uint8_t pct;
	uint16_t mv;

	if (adp536x_fg_soc(&pct) == 0 && adp536x_fg_volts(&mv) == 0) {
		s->battery_pct = MIN(pct, 100);
		s->battery_mv = mv;
	} else {
		LOG_WRN("Fuel gauge read failed");
	}
#endif
}

static void sample(const struct cfg_msg *cfg)
{
	struct sample_msg s = {0};
	int ret;

	double unused_rh;

	ret = read_median(&roles[0], &s.water_kpa, &s.water_c, &unused_rh);
	if (ret == 0) {
		ret = read_median(&roles[1], &s.air_kpa, &s.air_c, &s.air_rh);
	}
	if (ret < 0) {
		LOG_ERR("Sensor read failed (%d)", ret);
		return;
	}

	s.water_kpa += cfg->offset_pa / 1000.0;
	read_battery(&s);
	s.valid = true;

	LOG_INF("Sample: water %.3f kPa %.2f C, air %.3f kPa %.2f C %.1f %%RH, depth %.3f m, "
		"battery %d %% %d mV",
		s.water_kpa, s.water_c, s.air_kpa, s.air_c, s.air_rh,
		(s.water_kpa - s.air_kpa) / WATER_KPA_PER_M, s.battery_pct, s.battery_mv);

	ret = zbus_chan_pub(&sample_chan, &s, K_MSEC(100));
	if (ret < 0) {
		LOG_WRN("Sample publish failed (%d)", ret);
	}
}

/* Devices marked zephyr,deferred-init are initialised here, so a sensor that
 * is missing at boot does not stop the application.
 */
static bool sensors_ready(void)
{
	bool ready = true;

	ARRAY_FOR_EACH_PTR(roles, r) {
		if (device_is_ready(r->dev)) {
			continue;
		}
		int ret = device_init(r->dev);

		if (ret == 0 || device_is_ready(r->dev)) {
			LOG_INF("%s sensor %s ready", r->name, r->dev->name);
		} else {
			LOG_WRN("%s sensor %s not ready (%d), retrying", r->name, r->dev->name, ret);
			ready = false;
		}
	}
	return ready;
}

static void sensors_thread(void *p1, void *p2, void *p3)
{
	const struct zbus_channel *chan;
	struct cfg_msg cfg;
	struct cfg_msg msg;
	k_timepoint_t next = sys_timepoint_calc(K_NO_WAIT);
	int wdt = task_wdt_add(CONFIG_WATERLEVEL_WDT_TIMEOUT_MS, NULL, NULL);
	bool ready = false;

	zbus_chan_read(&cfg_chan, &cfg, K_FOREVER);

	while (true) {
		k_timepoint_t feed = sys_timepoint_calc(WDT_FEED_PERIOD);
		k_timepoint_t wake = sys_timepoint_cmp(next, feed) < 0 ? next : feed;

		task_wdt_feed(wdt);
		if (zbus_sub_wait_msg(&sensors_sub, &chan, &msg, sys_timepoint_timeout(wake)) ==
		    0) {
			if (chan == &cfg_chan) {
				k_timepoint_t t = sys_timepoint_calc(K_SECONDS(msg.sampling_s));

				cfg = msg;
				if (sys_timepoint_cmp(t, next) < 0) {
					next = t;
				}
			}
			continue;
		}
		if (!sys_timepoint_expired(next)) {
			continue;
		}

		if (!ready) {
			ready = sensors_ready();
			if (!ready) {
				next = sys_timepoint_calc(INIT_RETRY_PERIOD);
				continue;
			}
		}

		next = sys_timepoint_calc(K_SECONDS(cfg.sampling_s));
		task_wdt_feed(wdt);
		sample(&cfg);
	}
}

K_THREAD_DEFINE(sensors_ao, 2048, sensors_thread, NULL, NULL, NULL, 7, 0, SYS_FOREVER_MS);

void sensors_start(void)
{
	k_thread_start(sensors_ao);
}

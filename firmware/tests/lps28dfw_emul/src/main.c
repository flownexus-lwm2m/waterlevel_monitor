/*
 * Copyright (c) 2026 Jonas Remmert
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <math.h>

#include <zephyr/device.h>
#include <zephyr/drivers/emul.h>
#include <zephyr/drivers/sensor.h>
#include <zephyr/ztest.h>

#include <lps28dfw_emul.h>

#define KPA_TOL 0.01
#define DEGC_TOL 0.1

struct fixture_dev {
	const struct device *dev;
	const struct emul *emul;
};

static const struct fixture_dev sensors[] = {
	{DEVICE_DT_GET(DT_NODELABEL(water_sensor)), EMUL_DT_GET(DT_NODELABEL(water_sensor))},
	{DEVICE_DT_GET(DT_NODELABEL(air_sensor)), EMUL_DT_GET(DT_NODELABEL(air_sensor))},
};

static void check_readback(const struct fixture_dev *s, double kpa, double celsius)
{
	struct sensor_value val;
	double got;

	lps28dfw_emul_set(s->emul, kpa, celsius);
	zassert_ok(sensor_sample_fetch(s->dev), "%s: fetch failed", s->dev->name);

	zassert_ok(sensor_channel_get(s->dev, SENSOR_CHAN_PRESS, &val));
	got = sensor_value_to_double(&val);
	zassert_within(got, kpa, KPA_TOL, "%s: pressure %f != %f", s->dev->name, got, kpa);

	zassert_ok(sensor_channel_get(s->dev, SENSOR_CHAN_AMBIENT_TEMP, &val));
	got = sensor_value_to_double(&val);
	zassert_within(got, celsius, DEGC_TOL, "%s: temperature %f != %f", s->dev->name, got,
		       celsius);
}

ZTEST(lps28dfw_emul, test_devices_ready)
{
	ARRAY_FOR_EACH_PTR(sensors, s) {
		zassert_true(device_is_ready(s->dev), "%s not ready", s->dev->name);
	}
}

ZTEST(lps28dfw_emul, test_water_sensor_fs4060)
{
	const struct fixture_dev *s = &sensors[0];

	check_readback(s, 101.325, 12.0);
	check_readback(s, 140.551, 4.5);
	check_readback(s, 395.0, 25.37);
}

ZTEST(lps28dfw_emul, test_air_sensor_fs1260)
{
	const struct fixture_dev *s = &sensors[1];

	check_readback(s, 101.325, 21.5);
	check_readback(s, 95.432, -3.25);
	check_readback(s, 125.9, 40.0);
}

ZTEST(lps28dfw_emul, test_instances_independent)
{
	struct sensor_value val;

	lps28dfw_emul_set(sensors[0].emul, 120.0, 10.0);
	lps28dfw_emul_set(sensors[1].emul, 100.0, 20.0);

	zassert_ok(sensor_sample_fetch(sensors[0].dev));
	zassert_ok(sensor_channel_get(sensors[0].dev, SENSOR_CHAN_PRESS, &val));
	zassert_within(sensor_value_to_double(&val), 120.0, KPA_TOL);

	zassert_ok(sensor_sample_fetch(sensors[1].dev));
	zassert_ok(sensor_channel_get(sensors[1].dev, SENSOR_CHAN_PRESS, &val));
	zassert_within(sensor_value_to_double(&val), 100.0, KPA_TOL);
}

ZTEST_SUITE(lps28dfw_emul, NULL, NULL, NULL, NULL, NULL);

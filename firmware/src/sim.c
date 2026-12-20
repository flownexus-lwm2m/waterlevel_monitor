/*
 * Copyright (c) 2026 Jonas Remmert
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * Drives the LPS28DFW emulators: a slow tide-like water depth profile
 * (0.3..1.7 m, 10 min period), ambient pressure with a small drift and an
 * almost constant water temperature, and a battery that drains by 1 % every
 * 6 min from 100 to 5 % and starts again. With auto mode off, values stay
 * fixed until changed through the shell.
 */

#include <math.h>
#include <time.h>

#include <zephyr/device.h>
#include <zephyr/drivers/emul.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/clock.h>

#include <lps28dfw_emul.h>

#if defined(CONFIG_BOARD_NATIVE_SIM)
#include "native_rtc.h"
#endif

#include "app.h"

LOG_MODULE_REGISTER(app_sim, LOG_LEVEL_INF);

#define PI 3.14159265358979323846

#define DEPTH_MEAN_M 1.0
#define DEPTH_AMPL_M 0.7
#define DEPTH_PERIOD_S 600.0
#define AIR_MEAN_KPA 101.3
#define AIR_AMPL_KPA 0.05
#define AIR_PERIOD_S 3600.0
#define WATER_MEAN_C 12.0
#define WATER_AMPL_C 0.2
#define WATER_PERIOD_S 1800.0
#define AIR_C 15.0
#define BATTERY_DRAIN_S 360
#define BATTERY_MIN 5

static const struct emul *const water_emul = EMUL_DT_GET(DT_NODELABEL(water_sensor));
static const struct emul *const air_emul = EMUL_DT_GET(DT_NODELABEL(air_sensor));

static K_MUTEX_DEFINE(sim_lock);
static struct sim_state state = {
	.auto_mode = true,
	.air_c = AIR_C,
	.battery = 100,
};

static void sim_work_fn(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(sim_work, sim_work_fn);

static double wave(double mean, double ampl, double period_s, double t)
{
	return mean + ampl * sin(2.0 * PI * t / period_s);
}

/* Caller holds sim_lock */
static void apply(void)
{
	lps28dfw_emul_set(water_emul, state.water_kpa, state.water_c);
	lps28dfw_emul_set(air_emul, state.air_kpa, state.air_c);

	/* Update 3/0/9 only when the battery percentage changes */
	static int last_battery = -1;

	if (state.battery != last_battery) {
		last_battery = state.battery;
		device_set_battery(state.battery, -1);
	}
}

static void update_profile(void)
{
	double t = k_uptime_get() / 1000.0;

	state.air_kpa = wave(AIR_MEAN_KPA, AIR_AMPL_KPA, AIR_PERIOD_S, t);
	state.water_kpa = state.air_kpa +
			  WATER_KPA_PER_M * wave(DEPTH_MEAN_M, DEPTH_AMPL_M, DEPTH_PERIOD_S, t);
	state.water_c = wave(WATER_MEAN_C, WATER_AMPL_C, WATER_PERIOD_S, t);
	state.battery = 100 - (uint32_t)(t / BATTERY_DRAIN_S) % (100 - BATTERY_MIN + 1);
}

static void sim_work_fn(struct k_work *work)
{
	k_mutex_lock(&sim_lock, K_FOREVER);
	if (state.auto_mode) {
		update_profile();
		apply();
	}
	k_mutex_unlock(&sim_lock);

	k_work_reschedule(&sim_work, K_MSEC(CONFIG_WATERLEVEL_SIM_TICK_MS));
}

void sim_set_auto(bool enabled)
{
	k_mutex_lock(&sim_lock, K_FOREVER);
	state.auto_mode = enabled;
	k_mutex_unlock(&sim_lock);
	LOG_INF("Simulation auto mode %s", enabled ? "on" : "off");
}

int sim_set_pressure(int inst, double kpa)
{
	if (inst < 0 || inst > 1 || !isfinite(kpa) || kpa < 26.0 || kpa > 406.0) {
		return -EINVAL;
	}

	k_mutex_lock(&sim_lock, K_FOREVER);
	state.auto_mode = false;
	if (inst == 0) {
		state.water_kpa = kpa;
	} else {
		/* Keep the water column: the water sensor also sees the air pressure */
		state.water_kpa += kpa - state.air_kpa;
		state.air_kpa = kpa;
	}
	apply();
	k_mutex_unlock(&sim_lock);
	return 0;
}

int sim_set_depth(double metres)
{
	if (!isfinite(metres) || metres < 0.0 || metres > 30.0) {
		return -EINVAL;
	}

	k_mutex_lock(&sim_lock, K_FOREVER);
	state.auto_mode = false;
	state.water_kpa = state.air_kpa + WATER_KPA_PER_M * metres;
	apply();
	k_mutex_unlock(&sim_lock);
	return 0;
}

int sim_set_battery(int percent)
{
	if (percent < 0 || percent > 100) {
		return -EINVAL;
	}

	k_mutex_lock(&sim_lock, K_FOREVER);
	state.auto_mode = false;
	state.battery = percent;
	apply();
	k_mutex_unlock(&sim_lock);
	return 0;
}

void sim_get(struct sim_state *out)
{
	k_mutex_lock(&sim_lock, K_FOREVER);
	*out = state;
	k_mutex_unlock(&sim_lock);
}

/* The engine cache needs a Unix timestamp; the nRF9160 gets it from the modem */
static void set_clock_from_host(void)
{
#if defined(CONFIG_BOARD_NATIVE_SIM)
	struct timespec ts;
	uint64_t sec;
	uint32_t nsec;

	native_rtc_gettime(RTC_CLOCK_PSEUDOHOSTREALTIME, &nsec, &sec);
	ts.tv_sec = (time_t)sec;
	ts.tv_nsec = nsec;
	if (sys_clock_settime(SYS_CLOCK_REALTIME, &ts) < 0) {
		LOG_WRN("Cannot set the clock from the host");
	}
#endif
}

int sim_init(void)
{
	set_clock_from_host();
	k_mutex_lock(&sim_lock, K_FOREVER);
	update_profile();
	apply();
	k_mutex_unlock(&sim_lock);

	k_work_reschedule(&sim_work, K_MSEC(CONFIG_WATERLEVEL_SIM_TICK_MS));
	return 0;
}

/*
 * Copyright (c) 2026 Jonas Remmert
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef WATERLEVEL_APP_H_
#define WATERLEVEL_APP_H_

#include <stdbool.h>
#include <stdint.h>

#define WATERLEVEL_CFG_OBJ_ID 42769
#define WATERLEVEL_CFG_SAMPLING_INTERVAL_RID 0
#define WATERLEVEL_CFG_REPORT_INTERVAL_RID 1
#define WATERLEVEL_CFG_PRESSURE_OFFSET_RID 2
/* Range of the interval resources in lwm2m-models/42769-1_0.xml */
#define WATERLEVEL_CFG_INTERVAL_MAX 86400U

/* Water density 1000 kg/m^3 times standard gravity, in kPa per metre */
#define WATER_KPA_PER_M (1000.0 * 9.80665 / 1000.0)

struct sample {
	double water_kpa;
	double air_kpa;
	double water_c;
	bool valid;
};

struct sim_state {
	bool auto_mode;
	double water_kpa;
	double air_kpa;
	double water_c;
	double air_c;
	uint8_t battery;
};

int device_obj_init(void);
int device_set_battery(uint8_t percent);
int app_lwm2m_start(const char *endpoint);

uint32_t sampler_cfg_sampling_interval(void);
uint32_t sampler_cfg_report_interval(void);
double sampler_cfg_pressure_offset(void);

int sensors_init(void);
void sensors_config_changed(void);
void sensors_set_registered(bool registered);
int sensors_report_now(void);
void sensors_report_config(void);
void sensors_last(struct sample *out);

int sim_init(void);
void sim_set_auto(bool enabled);
int sim_set_pressure(int inst, double kpa);
int sim_set_depth(double metres);
int sim_set_battery(int percent);
void sim_get(struct sim_state *out);

#endif /* WATERLEVEL_APP_H_ */

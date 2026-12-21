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

#define WDT_FEED_PERIOD K_MSEC(CONFIG_WATERLEVEL_WDT_TIMEOUT_MS / 3)

struct sim_state {
	bool auto_mode;
	double water_kpa;
	double air_kpa;
	double water_c;
	double air_c;
	uint8_t battery;
};

int device_obj_init(void);
int device_set_battery(uint8_t percent, int millivolts);
void device_set_serial(const char *serial);
void app_reboot(void);

int network_init(void);
int network_connect(void);
int network_disconnect(void);
void network_rf_rail_set(bool on);

uint32_t recovery_boot(void);
void recovery_delivered(void);

int sampler_cfg_reset(void);
int watchdog_init(void);

void sensors_start(void);

int lwm2m_client_init(uint32_t boots_without_delivery);
int lwm2m_client_start(const char *endpoint);
int lwm2m_client_cached(void);

#if defined(CONFIG_FOTA_DOWNLOAD)
int fota_init(void);
void fota_confirm_image(void);
#else
static inline int fota_init(void)
{
	return 0;
}
static inline void fota_confirm_image(void)
{
}
#endif

int sim_init(void);
void sim_set_auto(bool enabled);
int sim_set_pressure(int inst, double kpa);
int sim_set_depth(double metres);
int sim_set_battery(int percent);
void sim_get(struct sim_state *out);

#endif /* WATERLEVEL_APP_H_ */

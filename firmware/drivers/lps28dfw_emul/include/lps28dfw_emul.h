/*
 * Copyright (c) 2026 Jonas Remmert
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef LPS28DFW_EMUL_H_
#define LPS28DFW_EMUL_H_

#include <zephyr/drivers/emul.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Set the simulated pressure and temperature of an LPS28DFW emulator.
 *
 * Values are converted with the full-scale mode currently selected in CTRL_REG2.
 *
 * @param target Emulator instance, e.g. EMUL_DT_GET(DT_NODELABEL(water_sensor))
 * @param kpa Pressure in kPa
 * @param celsius Temperature in degrees Celsius
 */
void lps28dfw_emul_set(const struct emul *target, double kpa, double celsius);

/**
 * @brief Get the simulated pressure and temperature of an LPS28DFW emulator.
 *
 * @param target Emulator instance
 * @param kpa Pressure in kPa, may be NULL
 * @param celsius Temperature in degrees Celsius, may be NULL
 */
void lps28dfw_emul_get(const struct emul *target, double *kpa, double *celsius);

#ifdef __cplusplus
}
#endif

#endif /* LPS28DFW_EMUL_H_ */

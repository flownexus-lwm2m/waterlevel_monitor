/*
 * Copyright (c) 2026 Jonas Remmert
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#define DT_DRV_COMPAT st_lps28dfw

#include <math.h>
#include <string.h>

#include <zephyr/device.h>
#include <zephyr/drivers/emul.h>
#include <zephyr/drivers/i2c.h>
#include <zephyr/drivers/i2c_emul.h>
#include <zephyr/logging/log.h>
#include <zephyr/spinlock.h>
#include <zephyr/sys/util.h>

#include <lps28dfw_emul.h>

LOG_MODULE_REGISTER(lps28dfw_emul, CONFIG_SENSOR_LOG_LEVEL);

#define REG_COUNT 0x80
#define REG_ADDR_MASK 0x7F

#define REG_WHO_AM_I 0x0F
#define REG_CTRL_REG1 0x10
#define REG_CTRL_REG2 0x11
#define REG_CTRL_REG3 0x12
#define REG_INT_SOURCE 0x24
#define REG_STATUS 0x27
#define REG_PRESS_OUT_XL 0x28
#define REG_TEMP_OUT_H 0x2C

#define WHO_AM_I_VAL 0xB4
#define CTRL_REG2_ONESHOT BIT(0)
#define CTRL_REG2_SWRESET BIT(2)
#define CTRL_REG2_FS_MODE BIT(6)
#define CTRL_REG2_BOOT BIT(7)
#define CTRL_REG3_IF_ADD_INC BIT(0)
#define INT_SOURCE_BOOT_ON BIT(7)
#define STATUS_P_DA BIT(0)
#define STATUS_T_DA BIT(1)

/* Sensitivity: 4096 LSB/hPa (FS 1260 hPa) or 2048 LSB/hPa (FS 4060 hPa), 100 LSB/degC */
#define LSB_PER_HPA_FS1260 4096.0
#define LSB_PER_HPA_FS4060 2048.0
#define LSB_PER_DEGC 100.0

#define PRESS_RAW_MAX ((1 << 23) - 1)
#define PRESS_RAW_MIN (-(1 << 23))

struct lps28dfw_emul_data {
	struct k_spinlock lock;
	uint8_t regs[REG_COUNT];
	double kpa;
	double celsius;
};

static void reset_regs(struct lps28dfw_emul_data *data)
{
	memset(data->regs, 0, sizeof(data->regs));
	data->regs[REG_WHO_AM_I] = WHO_AM_I_VAL;
	data->regs[REG_CTRL_REG3] = CTRL_REG3_IF_ADD_INC;
}

static void update_outputs(struct lps28dfw_emul_data *data)
{
	bool fs4060 = (data->regs[REG_CTRL_REG2] & CTRL_REG2_FS_MODE) != 0U;
	double lsb = fs4060 ? LSB_PER_HPA_FS4060 : LSB_PER_HPA_FS1260;
	int32_t press = (int32_t)lround(data->kpa * 10.0 * lsb);
	int32_t temp = (int32_t)lround(data->celsius * LSB_PER_DEGC);

	press = CLAMP(press, PRESS_RAW_MIN, PRESS_RAW_MAX);
	temp = CLAMP(temp, INT16_MIN, INT16_MAX);

	data->regs[REG_PRESS_OUT_XL] = (uint8_t)press;
	data->regs[REG_PRESS_OUT_XL + 1] = (uint8_t)(press >> 8);
	data->regs[REG_PRESS_OUT_XL + 2] = (uint8_t)(press >> 16);
	data->regs[REG_PRESS_OUT_XL + 3] = (uint8_t)temp;
	data->regs[REG_PRESS_OUT_XL + 4] = (uint8_t)(temp >> 8);
	data->regs[REG_STATUS] |= STATUS_P_DA | STATUS_T_DA;
}

static void write_reg(struct lps28dfw_emul_data *data, uint8_t reg, uint8_t val)
{
	switch (reg) {
	case REG_WHO_AM_I:
	case REG_INT_SOURCE:
	case REG_STATUS:
	case REG_PRESS_OUT_XL ... REG_TEMP_OUT_H:
		/* read-only */
		return;
	case REG_CTRL_REG2:
		if (val & CTRL_REG2_SWRESET) {
			reset_regs(data);
			update_outputs(data);
			return;
		}
		/* BOOT and ONESHOT complete instantly and self-clear */
		data->regs[reg] = val & ~(CTRL_REG2_BOOT | CTRL_REG2_ONESHOT);
		data->regs[REG_INT_SOURCE] &= ~INT_SOURCE_BOOT_ON;
		update_outputs(data);
		return;
	default:
		data->regs[reg] = val;
		return;
	}
}

static uint8_t read_reg(struct lps28dfw_emul_data *data, uint8_t reg)
{
	uint8_t val = data->regs[reg];

	if (reg == REG_TEMP_OUT_H) {
		data->regs[REG_STATUS] &= ~(STATUS_P_DA | STATUS_T_DA);
	}
	return val;
}

static int lps28dfw_emul_transfer(const struct emul *target, struct i2c_msg *msgs, int num_msgs,
				  int addr)
{
	struct lps28dfw_emul_data *data = target->data;
	k_spinlock_key_t key;
	uint8_t reg;

	i2c_dump_msgs_rw(target->dev, msgs, num_msgs, addr, false);

	if (num_msgs < 1 || num_msgs > 2 || msgs[0].len < 1 ||
	    (msgs[0].flags & I2C_MSG_READ) != 0U) {
		LOG_ERR("unsupported transfer (%d msgs)", num_msgs);
		return -EIO;
	}

	key = k_spin_lock(&data->lock);
	reg = msgs[0].buf[0] & REG_ADDR_MASK;

	if (num_msgs == 1) {
		for (uint32_t i = 1; i < msgs[0].len; i++) {
			write_reg(data, (reg + i - 1) & REG_ADDR_MASK, msgs[0].buf[i]);
		}
	} else if ((msgs[1].flags & I2C_MSG_READ) != 0U) {
		for (uint32_t i = 0; i < msgs[1].len; i++) {
			msgs[1].buf[i] = read_reg(data, (reg + i) & REG_ADDR_MASK);
		}
	} else {
		for (uint32_t i = 0; i < msgs[1].len; i++) {
			write_reg(data, (reg + i) & REG_ADDR_MASK, msgs[1].buf[i]);
		}
	}

	k_spin_unlock(&data->lock, key);
	return 0;
}

void lps28dfw_emul_set(const struct emul *target, double kpa, double celsius)
{
	struct lps28dfw_emul_data *data = target->data;
	k_spinlock_key_t key = k_spin_lock(&data->lock);

	data->kpa = kpa;
	data->celsius = celsius;
	update_outputs(data);
	k_spin_unlock(&data->lock, key);
}

void lps28dfw_emul_get(const struct emul *target, double *kpa, double *celsius)
{
	struct lps28dfw_emul_data *data = target->data;
	k_spinlock_key_t key = k_spin_lock(&data->lock);

	if (kpa != NULL) {
		*kpa = data->kpa;
	}
	if (celsius != NULL) {
		*celsius = data->celsius;
	}
	k_spin_unlock(&data->lock, key);
}

static int lps28dfw_emul_init(const struct emul *target, const struct device *parent)
{
	struct lps28dfw_emul_data *data = target->data;

	ARG_UNUSED(parent);

	data->kpa = 101.325;
	data->celsius = 20.0;
	reset_regs(data);
	update_outputs(data);
	return 0;
}

static const struct i2c_emul_api lps28dfw_emul_api_i2c = {
	.transfer = lps28dfw_emul_transfer,
};

#define LPS28DFW_EMUL_DEFINE(inst)                                                                 \
	static struct lps28dfw_emul_data lps28dfw_emul_data_##inst;                                \
	EMUL_DT_INST_DEFINE(inst, lps28dfw_emul_init, &lps28dfw_emul_data_##inst, NULL,            \
			    &lps28dfw_emul_api_i2c, NULL);

DT_INST_FOREACH_STATUS_OKAY(LPS28DFW_EMUL_DEFINE)

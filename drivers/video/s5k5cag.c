/*
 * Copyright (c) 2026 The Zephyr Project Contributors
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#define DT_DRV_COMPAT samsung_s5k5cag

#include <string.h>
#include "video_common.h"
#include <zephyr/kernel.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/i2c.h>
#include <zephyr/drivers/video.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/util.h>
#include <zephyr/video/video.h>

#include "s5k5cag_regs.h"

LOG_MODULE_REGISTER(video_s5k5cag, CONFIG_VIDEO_LOG_LEVEL);

struct s5k5cag_config {
	struct i2c_dt_spec i2c;
#if DT_ANY_INST_HAS_PROP_STATUS_OKAY(reset_gpios)
	struct gpio_dt_spec reset;
#endif
#if DT_ANY_INST_HAS_PROP_STATUS_OKAY(pwdn_gpios)
	struct gpio_dt_spec pwdn;
#endif
};

struct s5k5cag_data {
	struct video_format fmt;
};

struct s5k5cag_mode {
	uint16_t width;
	uint16_t height;
	const uint16_t (*regs)[2];
	size_t num_regs;
};

#define S5K5CAG_FORMAT_CAP(width, height) \
	{ \
		.pixelformat = VIDEO_PIX_FMT_YUYV, \
		.width_min = (width), \
		.width_max = (width), \
		.height_min = (height), \
		.height_max = (height), \
	}

static const struct video_format_cap s5k5cag_format_caps[] = {
	S5K5CAG_FORMAT_CAP(160, 120),
	S5K5CAG_FORMAT_CAP(320, 240),
	S5K5CAG_FORMAT_CAP(480, 272),
	S5K5CAG_FORMAT_CAP(640, 480),
	{ 0 },
};

static const struct s5k5cag_mode s5k5cag_modes[] = {
	{
		.width = 160,
		.height = 120,
		.regs = s5k5cag_160x120_regs,
		.num_regs = ARRAY_SIZE(s5k5cag_160x120_regs),
	},
	{
		.width = 320,
		.height = 240,
		.regs = s5k5cag_320x240_regs,
		.num_regs = ARRAY_SIZE(s5k5cag_320x240_regs),
	},
	{
		.width = 480,
		.height = 272,
		.regs = s5k5cag_480x272_regs,
		.num_regs = ARRAY_SIZE(s5k5cag_480x272_regs),
	},
	{
		.width = 640,
		.height = 480,
		.regs = s5k5cag_640x480_regs,
		.num_regs = ARRAY_SIZE(s5k5cag_640x480_regs),
	},
};

static int s5k5cag_write_reg(const struct device *dev, uint16_t addr, uint16_t value)
{
	const struct s5k5cag_config *config = dev->config;
	uint8_t buf[4];
	int ret;

	sys_put_be16(addr, &buf[0]);
	sys_put_be16(value, &buf[2]);

	for (int i = 0;; i++) {
		ret = i2c_write_dt(&config->i2c, buf, sizeof(buf));
		if (ret == 0) {
			return 0;
		}
		if (i == CONFIG_VIDEO_I2C_RETRY_NUM) {
			LOG_ERR("Failed to write register 0x%04x: %d", addr, ret);
			return ret;
		}

		k_sleep(K_MSEC(1));
	}
}

static int s5k5cag_read_reg(const struct device *dev, uint16_t addr, uint16_t *value)
{
	const struct s5k5cag_config *config = dev->config;
	uint8_t addr_buf[2];
	uint8_t data_buf[2];
	int ret;

	sys_put_be16(addr, addr_buf);

	for (int i = 0;; i++) {
		ret = i2c_write_read_dt(&config->i2c, addr_buf, sizeof(addr_buf), data_buf,
					sizeof(data_buf));
		if (ret == 0) {
			*value = sys_get_be16(data_buf);
			return 0;
		}
		if (i == CONFIG_VIDEO_I2C_RETRY_NUM) {
			LOG_ERR("Failed to read register 0x%04x: %d", addr, ret);
			return ret;
		}

		k_sleep(K_MSEC(1));
	}
}

static int s5k5cag_write_registers(const struct device *dev, const uint16_t regs[][2],
				   size_t num_regs)
{
	int ret;

	for (size_t i = 0; i < num_regs; i++) {
		if (regs[i][0] == UINT16_MAX) {
			k_msleep(regs[i][1]);
			continue;
		}

		ret = s5k5cag_write_reg(dev, regs[i][0], regs[i][1]);
		if (ret < 0) {
			return ret;
		}

		k_msleep(1);
	}

	return 0;
}

static int s5k5cag_get_caps(const struct device *dev, struct video_caps *caps)
{
	caps->format_caps = s5k5cag_format_caps;

	return 0;
}

static const struct s5k5cag_mode *s5k5cag_find_mode(uint16_t width, uint16_t height)
{
	for (size_t i = 0; i < ARRAY_SIZE(s5k5cag_modes); i++) {
		if (s5k5cag_modes[i].width == width && s5k5cag_modes[i].height == height) {
			return &s5k5cag_modes[i];
		}
	}

	return NULL;
}

static int s5k5cag_set_fmt(const struct device *dev, struct video_format *fmt)
{
	struct s5k5cag_data *data = dev->data;
	const struct s5k5cag_mode *mode;
	int ret;

	if (fmt->pixelformat != VIDEO_PIX_FMT_YUYV) {
		return -ENOTSUP;
	}

	mode = s5k5cag_find_mode(fmt->width, fmt->height);
	if (mode == NULL) {
		return -ENOTSUP;
	}

	if (memcmp(&data->fmt, fmt, sizeof(*fmt)) == 0) {
		return 0;
	}

	ret = s5k5cag_write_registers(dev, s5k5cag_common_regs,
				      ARRAY_SIZE(s5k5cag_common_regs));
	if (ret < 0) {
		return ret;
	}

	ret = s5k5cag_write_registers(dev, mode->regs, mode->num_regs);
	if (ret < 0) {
		return ret;
	}

	memcpy(&data->fmt, fmt, sizeof(*fmt));

	return 0;
}

static int s5k5cag_get_fmt(const struct device *dev, struct video_format *fmt)
{
	const struct s5k5cag_data *data = dev->data;

	memcpy(fmt, &data->fmt, sizeof(*fmt));

	return 0;
}

static int s5k5cag_set_stream(const struct device *dev, bool enable, enum video_buf_type type)
{
	return 0;
}

static int s5k5cag_get_frmival(const struct device *dev, struct video_frmival *frmival)
{
	frmival->numerator = 1;
	frmival->denominator = 15;

	return 0;
}

static int s5k5cag_set_frmival(const struct device *dev, struct video_frmival *frmival)
{
	if (frmival->numerator != 1 || frmival->denominator != 15) {
		return -ENOTSUP;
	}

	return 0;
}

static int s5k5cag_enum_frmival(const struct device *dev, struct video_frmival_enum *fie)
{
	if (fie->index != 0) {
		return -EINVAL;
	}

	fie->type = VIDEO_FRMIVAL_TYPE_DISCRETE;
	fie->discrete.numerator = 1;
	fie->discrete.denominator = 15;

	return 0;
}

static int s5k5cag_init(const struct device *dev)
{
	const struct s5k5cag_config *config = dev->config;
	struct s5k5cag_data *data = dev->data;
	struct video_format fmt = {
		.pixelformat = VIDEO_PIX_FMT_YUYV,
		.width = 320,
		.height = 240,
	};
	uint16_t chip_id = 0;
	int ret;

	if (!i2c_is_ready_dt(&config->i2c)) {
		return -ENODEV;
	}

#if DT_ANY_INST_HAS_PROP_STATUS_OKAY(pwdn_gpios)
	if (config->pwdn.port != NULL) {
		if (!gpio_is_ready_dt(&config->pwdn)) {
			return -ENODEV;
		}

		ret = gpio_pin_configure_dt(&config->pwdn, GPIO_OUTPUT_INACTIVE);
		if (ret < 0) {
			LOG_ERR("Failed to configure power-down GPIO: %d", ret);
			return ret;
		}

		ret = gpio_pin_set_dt(&config->pwdn, 1);
		if (ret < 0) {
			LOG_ERR("Failed to assert power-down GPIO: %d", ret);
			return ret;
		}
	}
#endif

#if DT_ANY_INST_HAS_PROP_STATUS_OKAY(reset_gpios)
	if (config->reset.port != NULL) {
		if (!gpio_is_ready_dt(&config->reset)) {
			return -ENODEV;
		}

		ret = gpio_pin_configure_dt(&config->reset, GPIO_OUTPUT_INACTIVE);
		if (ret < 0) {
			LOG_ERR("Failed to configure reset GPIO: %d", ret);
			return ret;
		}

		ret = gpio_pin_set_dt(&config->reset, 1);
		if (ret < 0) {
			LOG_ERR("Failed to assert reset GPIO: %d", ret);
			return ret;
		}
	}
#endif

	k_msleep(100);

#if DT_ANY_INST_HAS_PROP_STATUS_OKAY(pwdn_gpios)
	if (config->pwdn.port != NULL) {
		ret = gpio_pin_set_dt(&config->pwdn, 0);
		if (ret < 0) {
			LOG_ERR("Failed to deassert power-down GPIO: %d", ret);
			return ret;
		}
	}
#endif

	k_msleep(3);

#if DT_ANY_INST_HAS_PROP_STATUS_OKAY(reset_gpios)
	if (config->reset.port != NULL) {
		ret = gpio_pin_set_dt(&config->reset, 0);
		if (ret < 0) {
			LOG_ERR("Failed to deassert reset GPIO: %d", ret);
			return ret;
		}
	}
#endif

	k_msleep(6);

	ret = s5k5cag_write_reg(dev, 0xFCFC, 0x0000);
	if (ret < 0) {
		LOG_ERR("Failed to select sensor register page");
		return ret;
	}

	ret = s5k5cag_read_reg(dev, 0x0040, &chip_id);
	if (ret < 0) {
		LOG_ERR("Failed to read sensor ID: %d", ret);
		return ret;
	}

	if (chip_id != 0x05CA) {
		LOG_ERR("Unexpected sensor ID 0x%04x", chip_id);
		return -ENODEV;
	}

	ret = s5k5cag_set_fmt(dev, &fmt);
	if (ret < 0) {
		return ret;
	}

	memcpy(&data->fmt, &fmt, sizeof(fmt));

	return 0;
}

static DEVICE_API(video, s5k5cag_api) = {
	.set_format = s5k5cag_set_fmt,
	.get_format = s5k5cag_get_fmt,
	.get_caps = s5k5cag_get_caps,
	.set_stream = s5k5cag_set_stream,
	.set_frmival = s5k5cag_set_frmival,
	.get_frmival = s5k5cag_get_frmival,
	.enum_frmival = s5k5cag_enum_frmival,
};

#if DT_ANY_INST_HAS_PROP_STATUS_OKAY(reset_gpios)
#define S5K5CAG_RESET_GPIO(inst) .reset = GPIO_DT_SPEC_INST_GET_OR(inst, reset_gpios, {}),
#else
#define S5K5CAG_RESET_GPIO(inst)
#endif

#if DT_ANY_INST_HAS_PROP_STATUS_OKAY(pwdn_gpios)
#define S5K5CAG_PWDN_GPIO(inst) .pwdn = GPIO_DT_SPEC_INST_GET_OR(inst, pwdn_gpios, {}),
#else
#define S5K5CAG_PWDN_GPIO(inst)
#endif

#define S5K5CAG_INIT(inst) \
	static const struct s5k5cag_config s5k5cag_config_##inst = { \
		.i2c = I2C_DT_SPEC_INST_GET(inst), \
		S5K5CAG_RESET_GPIO(inst) \
		S5K5CAG_PWDN_GPIO(inst) \
	}; \
	static struct s5k5cag_data s5k5cag_data_##inst; \
	DEVICE_DT_INST_DEFINE(inst, s5k5cag_init, NULL, &s5k5cag_data_##inst, \
			      &s5k5cag_config_##inst, POST_KERNEL, \
			      CONFIG_VIDEO_INIT_PRIORITY, &s5k5cag_api); \
	VIDEO_DEVICE_DEFINE(s5k5cag_##inst, &DEVICE_DT_NAME_GET(DT_DRV_INST(inst)), NULL);

DT_INST_FOREACH_STATUS_OKAY(S5K5CAG_INIT)

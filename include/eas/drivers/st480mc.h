/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef EAS_DRIVERS_ST480MC_H
#define EAS_DRIVERS_ST480MC_H

#include <stdint.h>

#include <eas/device.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief ST480MC 3-axis magnetometer driver.
 *
 * I2C device on the board's soft-I2C bus.  Unlike standard
 * register-addressed sensors, the ST480MC uses command codes
 * (0x4F read data, 0x3F single-measure, 0x50/0x60 register
 * access) written as one-byte commands to address 0x0C.
 *
 * The caller passes the I2C controller device after the bus has
 * been initialized.
 */

/**
 * @brief Initialize the magnetometer (reset via soft command).
 *
 * @param i2c  The I2C controller device.
 *
 * @return 0 on success, -1 on a bus error.
 */
int st480mc_init(const struct device *i2c);

/**
 * @brief Trigger a single measurement and read X/Y/Z (gauss).
 *
 * Takes ~15 ms (the sensor's internal conversion time); the
 * caller must not sleep between the trigger and this return --
 * the wait happens inside.
 *
 * @param i2c  The I2C controller device.
 * @param x    Receives the X-axis field in milli-gauss.
 * @param y    Receives the Y-axis field in milli-gauss.
 * @param z    Receives the Z-axis field in milli-gauss.
 *
 * @return 0 on success, -1 on a bus error or a failed conversion.
 */
int st480mc_read_gauss(const struct device *i2c, int *x, int *y, int *z);

/**
 * @brief Read the internal temperature sensor (degC).
 *
 * @param i2c     The I2C controller device.
 * @param degc    Receives the temperature.
 *
 * @return 0 on success, -1 on a bus error.
 */
int st480mc_read_temp(const struct device *i2c, float *degc);

#ifdef __cplusplus
}
#endif

#endif /* EAS_DRIVERS_ST480MC_H */

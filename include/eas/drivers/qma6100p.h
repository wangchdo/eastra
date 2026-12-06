/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef EAS_DRIVERS_QMA6100P_H
#define EAS_DRIVERS_QMA6100P_H

#include <stdint.h>

#include <eas/device.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief QMA6100P 3-axis accelerometer driver.
 *
 * I2C device (soft-I2C1 bus on the Explorer, 7-bit address 0x12).
 * +-8 g range, 100 Hz ODR.  The caller passes the I2C controller
 * device (e.g. DT_I2C1) after the bus itself has been initialized
 * (dt_init_early does that at EARLY prio 0).
 */

/**
 * @brief Initialize the accelerometer (reset, range/ODR config).
 *
 * Idempotent: safe to call again.
 *
 * @param i2c  The I2C controller device.
 *
 * @return 0 on success (chip ID verified), -1 on no-ACK/ID mismatch.
 */
int qma6100p_init(const struct device *i2c);

/**
 * @brief Read the acceleration in g.
 *
 * @param i2c  The I2C controller device.
 * @param g    Receives X/Y/Z in g units.
 *
 * @return 0 on success, -1 on a bus error or a failed measurement.
 */
int qma6100p_read_g(const struct device *i2c, float g[3]);

#ifdef __cplusplus
}
#endif

#endif /* EAS_DRIVERS_QMA6100P_H */

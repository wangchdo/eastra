/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef EAS_DRIVERS_DHT11_H
#define EAS_DRIVERS_DHT11_H

#include <stdint.h>

#include <eas/device.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief DHT11 digital temperature/humidity sensor (single-wire).
 *
 * The data line is board-wired (Explorer: PG9).  The driver owns
 * the pin direction switching; the caller passes the GPIO bank
 * and pin at init.
 */

/**
 * @brief Bind the DHT11 data pin.
 *
 * @param gpio_dev  GPIO bank the data line is on (e.g. DT_GPIOG).
 * @param pin       Pin number on that bank.
 *
 * @return 0 always (state is purely pin bookkeeping).
 */
int dht11_init(const struct device *gpio_dev, unsigned int pin);

/**
 * @brief One measurement cycle (~25 ms, mostly busy-waited bit
 *        edges -- do not call from ISR context).
 *
 * @param humidity_x10  Receives relative humidity *10 (%).
 * @param temp_x10      Receives temperature *10 (degC).
 *
 * @return 0 on success (checksum verified), -1 on no response or
 *         checksum mismatch.
 */
int dht11_read(uint16_t *humidity_x10, uint16_t *temp_x10);

#ifdef __cplusplus
}
#endif

#endif /* EAS_DRIVERS_DHT11_H */

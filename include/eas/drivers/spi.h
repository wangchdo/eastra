/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Generic SPI controller driver API
 *
 * Minimal full-duplex master-mode API in the style of the UART one.
 * A controller instance owns the bus; chip-select handling is left to
 * the controller where the hardware has dedicated CS lines, or is
 * not modelled at all (as on QEMU's raspi4b, whose SPI0 never drives
 * CS -- see the driver notes).
 *
 * Transfers are full-duplex and synchronous (polled): @ref spi_transceive
 * shifts out @p tx while shifting in @p rx, byte for byte.  Half-duplex
 * use is trivial -- pass @p tx = NULL to clock in idle bytes, or
 * @p rx = NULL to discard what comes back.
 *
 * All wrappers are header-inline; missing ops return @c -ENOSYS.
 */

#ifndef EAS_DRIVERS_SPI_H
#define EAS_DRIVERS_SPI_H

#include <errno.h>
#include <stddef.h>
#include <stdint.h>

#include <eas/device.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Clock phase/polarity presets (@c SPI_MODE_x = CPOL<<1 | CPHA). */
#define SPI_MODE_0 0u /* CPOL=0, CPHA=0 */
#define SPI_MODE_1 1u /* CPOL=0, CPHA=1 */
#define SPI_MODE_2 2u /* CPOL=1, CPHA=0 */
#define SPI_MODE_3 3u /* CPOL=1, CPHA=1 */

/** Per-transfer parameters for @ref spi_configure. */
struct spi_config {
	uint32_t max_hz; /**< Requested SCLK rate (controller rounds down). */
	uint8_t mode;    /**< @ref SPI_MODE_0 .. @ref SPI_MODE_3.           */
};

/** Driver ops table. */
struct spi_driver_ops {
	/**
	 * @brief Latch transfer parameters (mode, clock divider).
	 * Called once before a series of @ref spi_transceive calls.
	 */
	int (*configure)(const struct device *dev, const struct spi_config *cfg);

	/**
	 * @brief Full-duplex exchange of exactly @p len bytes.
	 *
	 * @param tx  Bytes to shift out (NULL = shift out zeros).
	 * @param rx  Buffer for shifted-in bytes (NULL = discard).
	 * @return 0 on success, a negative errno otherwise.
	 */
	int (*transceive)(const struct device *dev, const uint8_t *tx, uint8_t *rx, size_t len);
};

/** Fetch the SPI ops table attached to a device (NULL-safe). */
static inline const struct spi_driver_ops *spi_ops(const struct device *dev)
{
	return dev ? (const struct spi_driver_ops *)dev->api : NULL;
}

/** @brief Latch mode / clock settings for subsequent transfers. */
static inline int spi_configure(const struct device *dev, const struct spi_config *cfg)
{
	const struct spi_driver_ops *ops = spi_ops(dev);
	if (ops == NULL || ops->configure == NULL)
		return -ENOSYS;
	return ops->configure(dev, cfg);
}

/**
 * @brief Full-duplex exchange of @p len bytes (polled).
 *
 * tx == NULL clocks out 0x00 bytes; rx == NULL discards received
 * bytes.
 */
static inline int spi_transceive(const struct device *dev, const uint8_t *tx, uint8_t *rx,
				 size_t len)
{
	const struct spi_driver_ops *ops = spi_ops(dev);
	if (ops == NULL || ops->transceive == NULL)
		return -ENOSYS;
	return ops->transceive(dev, tx, rx, len);
}

#ifdef __cplusplus
}
#endif

#endif /* EAS_DRIVERS_SPI_H */

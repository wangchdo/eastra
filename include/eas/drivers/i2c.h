/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Generic I2C controller driver API
 *
 * Message-oriented master-mode API in the style of the UART one: a
 * controller instance speaks 7-bit-addressed I2C.  Every call maps to
 * one complete bus transaction (START ... STOP), driven synchronously
 * by polling -- the correct default for controllers whose IRQ line
 * may not be routed (as on QEMU's raspi4b, where the BSC interrupt
 * never reaches the GIC).
 *
 * The four primitives cover all common device protocols:
 *
 *   - @ref i2c_write          pure write (register load)
 *   - @ref i2c_read           pure read (streaming)
 *   - @ref i2c_write_read     write then read -- the classic
 *                             "set pointer register, read data"
 *                             pattern of EEPROMs and sensors
 *                             (each half is its own STOP)
 *   - @ref i2c_probe          zero-length "Quick" transaction to
 *                             test for a slave's ACK
 *
 * All wrappers are header-inline; missing ops return @c -ENOSYS.
 */

#ifndef EAS_DRIVERS_I2C_H
#define EAS_DRIVERS_I2C_H

#include <errno.h>
#include <stddef.h>
#include <stdint.h>

#include <eas/device.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Driver ops table (master mode, 7-bit addressing). */
struct i2c_driver_ops {
	/**
	 * @brief Write @p len bytes: START, addr+WR, payload, STOP.
	 * @return 0 on success, -EIO if the slave NACKs (address or
	 *         data), -ETIMEDOUT on a stuck controller.
	 */
	int (*write)(const struct device *dev, uint8_t addr, const uint8_t *buf, size_t len);

	/** @brief Read @p len bytes: START, addr+RD, read len, STOP. */
	int (*read)(const struct device *dev, uint8_t addr, uint8_t *buf, size_t len);

	/**
	 * @brief Combined write-then-read transaction.
	 *
	 * Two independent transactions (STOP in between): the write
	 * usually selects a device register ("pointer"), the read then
	 * streams its contents.  Slaves keep their pointer register
	 * across STOP, so this matches SMBus read-word/block semantics.
	 */
	int (*write_read)(const struct device *dev, uint8_t addr, const uint8_t *wbuf, size_t wlen,
			  uint8_t *rbuf, size_t rlen);

	/**
	 * @brief Probe for a slave at @p addr (zero-length Quick).
	 * @retval 0       ACK -- a slave answered this address.
	 * @retval -ENODEV NACK -- no slave responded.
	 */
	int (*probe)(const struct device *dev, uint8_t addr);
};

/** Fetch the I2C ops table attached to a device (NULL-safe). */
static inline const struct i2c_driver_ops *i2c_ops(const struct device *dev)
{
	return dev ? (const struct i2c_driver_ops *)dev->api : NULL;
}

/** @brief Pure write transaction (START ... STOP). */
static inline int i2c_write(const struct device *dev, uint8_t addr, const uint8_t *buf, size_t len)
{
	const struct i2c_driver_ops *ops = i2c_ops(dev);
	if (ops == NULL || ops->write == NULL)
		return -ENOSYS;
	return ops->write(dev, addr, buf, len);
}

/** @brief Pure read transaction (START ... STOP). */
static inline int i2c_read(const struct device *dev, uint8_t addr, uint8_t *buf, size_t len)
{
	const struct i2c_driver_ops *ops = i2c_ops(dev);
	if (ops == NULL || ops->read == NULL)
		return -ENOSYS;
	return ops->read(dev, addr, buf, len);
}

/** @brief Write @p wlen bytes then read @p rlen bytes (two STOPs). */
static inline int i2c_write_read(const struct device *dev, uint8_t addr, const uint8_t *wbuf,
				 size_t wlen, uint8_t *rbuf, size_t rlen)
{
	const struct i2c_driver_ops *ops = i2c_ops(dev);
	if (ops == NULL || ops->write_read == NULL)
		return -ENOSYS;
	return ops->write_read(dev, addr, wbuf, wlen, rbuf, rlen);
}

/** @brief Probe: 0 = slave ACKed, -ENODEV = NACK. */
static inline int i2c_probe(const struct device *dev, uint8_t addr)
{
	const struct i2c_driver_ops *ops = i2c_ops(dev);
	if (ops == NULL || ops->probe == NULL)
		return -ENOSYS;
	return ops->probe(dev, addr);
}

#ifdef __cplusplus
}
#endif

#endif /* EAS_DRIVERS_I2C_H */

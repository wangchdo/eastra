/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Generic Ethernet NIC driver API
 *
 * A minimal, Zephyr-inspired Ethernet NIC abstraction sized for the
 * net stack's net_dev layer.  Drivers publish a @ref
 * ethernet_driver_ops table and stash it in @c device.api; consumers
 * speak only to @c struct device plus plain buffers.  Like the UART
 * subsystem's @c struct uart_driver_ops, no net-stack types (net_dev,
 * nbuf) appear in the ops signatures -- gluing the ops to the stack
 * (buffer ownership, hwaddr/mtu backfill) is the net_dev layer's
 * job, not the driver's.
 *
 * All wrappers are header-inline so that no library needs to link
 * against a driver library just to call through an ops table.
 */

#ifndef EAS_DRIVERS_ETHERNET_H
#define EAS_DRIVERS_ETHERNET_H

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <eas/device.h>
#include <eas/net/err.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Ethernet NIC driver ops table.
 *
 * Hooks model what a NIC provides to the stack:
 *
 *  - @c start   Probe and bring up the hardware (PCI/MAC/rings).
 *               Called once before any other hook.
 *  - @c send    Transmit one fully-framed Ethernet packet.  The
 *               buffer is plain memory; the caller keeps ownership
 *               (drivers that DMA from a ring copy internally).
 *  - @c get_mac Report the device MAC address (ETH_ADDR_LEN = 6
 *               bytes) into @p mac.
 *  - @c get_mtu Report the device MTU (frame payload size).
 *  - @c irq_rx_enable
 *               Gate the RX interrupt at the device (e.g. IMS on the
 *               e1000); pair with the driver's device.irq_register
 *               hook for the controller side.
 *
 * All hooks except @c start and @c send are optional; the wrappers
 * return an error when a hook is @c NULL.
 */
struct ethernet_driver_ops {
	net_err_t (*start)(const struct device *dev);
	net_err_t (*send)(const struct device *dev, const void *buf, size_t len);
	void (*get_mac)(const struct device *dev, uint8_t *mac);
	uint16_t (*get_mtu)(const struct device *dev);
	void (*irq_rx_enable)(const struct device *dev, bool enable);
};

/**
 * @brief Fetch the Ethernet ops table attached to a device.
 *
 * Returns @c NULL when @p dev is @c NULL or has no ops installed.
 */
static inline const struct ethernet_driver_ops *ethernet_ops(const struct device *dev)
{
	return dev ? (const struct ethernet_driver_ops *)dev->api : NULL;
}

/**
 * @brief Start (probe + bring up) an Ethernet device.
 */
static inline net_err_t ethernet_start(const struct device *dev)
{
	const struct ethernet_driver_ops *ops = ethernet_ops(dev);
	if (ops == NULL || ops->start == NULL)
		return NET_ERR_IF;
	return ops->start(dev);
}

/**
 * @brief Transmit one framed packet via an Ethernet device.
 *
 * @p buf points at a complete Ethernet frame (header + payload); the
 * caller retains ownership of the memory.
 */
static inline net_err_t ethernet_send(const struct device *dev, const void *buf, size_t len)
{
	const struct ethernet_driver_ops *ops = ethernet_ops(dev);
	if (ops == NULL || ops->send == NULL)
		return NET_ERR_IF;
	return ops->send(dev, buf, len);
}

/**
 * @brief Gate the RX interrupt at the device.
 * @return 0 on success, -ENOSYS if the driver has no IRQ support.
 */
static inline int ethernet_irq_rx_enable(const struct device *dev, bool enable)
{
	const struct ethernet_driver_ops *ops = ethernet_ops(dev);
	if (ops == NULL || ops->irq_rx_enable == NULL)
		return -ENOSYS;
	ops->irq_rx_enable(dev, enable);
	return 0;
}

/**
 * @brief Query the device MAC address (6 bytes into @p mac).
 * @return 0 on success, -ENOSYS if the driver cannot report it.
 */
static inline int ethernet_get_mac(const struct device *dev, uint8_t *mac)
{
	const struct ethernet_driver_ops *ops = ethernet_ops(dev);
	if (ops == NULL || ops->get_mac == NULL)
		return -ENOSYS;
	ops->get_mac(dev, mac);
	return 0;
}

/**
 * @brief Query the device MTU.
 * @return The MTU, or 0 if the driver cannot report it.
 */
static inline uint16_t ethernet_get_mtu(const struct device *dev)
{
	const struct ethernet_driver_ops *ops = ethernet_ops(dev);
	if (ops == NULL || ops->get_mtu == NULL)
		return 0;
	return ops->get_mtu(dev);
}

static inline void *ethernet_get_send_fn(const struct device *dev)
{
	const struct ethernet_driver_ops *ops = ethernet_ops(dev);
	if (ops == NULL || ops->send == NULL)
		return NULL;
	return ops->send;
}

#ifdef __cplusplus
}
#endif

#endif /* EAS_DRIVERS_ETHERNET_H */

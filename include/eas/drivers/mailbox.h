/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Generic mailbox (doorbell) driver API
 *
 * The notification primitive for inter-processor links: a thin,
 * signal-oriented contract any doorbell source can implement --
 * a hardware mailbox peripheral (on the nRF5340: the IPC
 * peripheral), cross-core software-generated interrupts routed
 * through the interrupt controller, or a dedicated IRQ line
 * between cores.  Channels carry doorbell events only; bulk data
 * belongs to shared RAM protocols peers agree on themselves (see
 * the RPMsg subsystem).
 *
 * Drivers publish an ops table in @c device.api; consumers speak
 * only to @c struct device, resolved through devicetree.
 */

#ifndef EAS_DRIVERS_MAILBOX_H
#define EAS_DRIVERS_MAILBOX_H

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>

#include <eas/device.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Channel callback signature.
 *
 * Invoked in ISR context with interrupts of the same priority
 * masked; keep it short and defer work to a thread.
 *
 * @param dev     Mailbox device that received the signal.
 * @param channel Channel the signal arrived on.
 * @param user_data Opaque argument given at subscribe time.
 */
typedef void (*mailbox_callback_t)(const struct device *dev, unsigned int channel, void *user_data);

/** Driver ops table. */
struct mailbox_driver_ops {
	/** Pulse the doorbell on @p channel (ISR-safe). */
	void (*signal)(const struct device *dev, unsigned int channel);

	/**
	 * Register (cb != NULL) or remove (cb == NULL) the channel
	 * callback; registering also enables the channel's receive
	 * interrupt.
	 */
	int (*subscribe)(const struct device *dev, unsigned int channel, mailbox_callback_t cb,
			 void *user_data);

	/**
	 * Release the peer processor of this link from reset, when
	 * the driver controls it.  The peer starts booting as soon
	 * as this returns; callers sharing memory with the peer must
	 * have published it fully first.
	 */
	int (*release_peer)(const struct device *dev);
};

static inline const struct mailbox_driver_ops *mailbox_ops(const struct device *dev)
{
	return dev ? (const struct mailbox_driver_ops *)dev->api : NULL;
}

/**
 * @brief Pulse a channel doorbell towards the peer core.
 *
 * Callable from thread and ISR context.
 */
static inline void mailbox_signal(const struct device *dev, unsigned int channel)
{
	const struct mailbox_driver_ops *ops = mailbox_ops(dev);

	if (ops && ops->signal)
		ops->signal(dev, channel);
}

/**
 * @brief Subscribe to (or unsubscribe from) a channel.
 *
 * @return 0 on success, -ENOSYS when the driver has no subscribe
 *         hook, -EINVAL on a bad channel.
 */
static inline int mailbox_subscribe(const struct device *dev, unsigned int channel,
				    mailbox_callback_t cb, void *user_data)
{
	const struct mailbox_driver_ops *ops = mailbox_ops(dev);

	if (ops == NULL || ops->subscribe == NULL)
		return -ENOSYS;
	return ops->subscribe(dev, channel, cb, user_data);
}

/**
 * @brief Release the peer core of this link from reset.
 *
 * Optional op: drivers that do not control peer power return
 * -ENOSYS.  The peer starts booting immediately -- shared memory
 * it expects must already be initialized (the RPMsg link bring-up
 * relies on this ordering after a warm reset).
 *
 * @return 0 on success, -ENOSYS when the driver has no
 *         release_peer hook.
 */
static inline int mailbox_release_peer(const struct device *dev)
{
	const struct mailbox_driver_ops *ops = mailbox_ops(dev);

	if (ops == NULL || ops->release_peer == NULL)
		return -ENOSYS;
	return ops->release_peer(dev);
}

#ifdef __cplusplus
}
#endif

#endif /* EAS_DRIVERS_MAILBOX_H */

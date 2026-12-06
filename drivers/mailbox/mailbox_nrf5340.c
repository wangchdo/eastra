/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Nordic nRF5340 IPC (inter-processor communication) driver
 *
 * The nRF5340 IPC peripheral is a 16-channel software mailbox between
 * the application and network cores: a "signal" on channel n is a
 * TASKS_SEND[n] task trigger that surfaces as EVENTS_RECEIVE[m] on
 * the peer, for every m whose RECEIVE_CNF includes channel n.  It
 * carries no payload -- peers exchange data through shared RAM and
 * use the signals purely as doorbells (that is exactly how the
 * RPMsg-over-IPC transport with the network core's Zephyr hci_ipc
 * firmware works).
 *
 * This port wires each signal/task index n 1:1 to IPC channel n
 * (SEND_CNF[n] = RECEIVE_CNF[n] = BIT(n)), matching the mapping the
 * Zephyr mbox-nrfx-ipc driver on the peer expects:
 *
 *   app core --TASKS_SEND[0]-->            net core channel 0
 *   net core --TASKS_SEND[0]--> EVENTS_RECEIVE[1] app core
 *
 * (each core owns its own SEND/RECEIVE wiring; channel 0 carries
 * app->net kicks, channel 1 carries net->app kicks).
 *
 * Register map (nRF5340 PS; 32-bit registers, offsets from base):
 *
 *   TASKS_SEND[16]     0x000  write 1 to pulse the channel signal
 *   EVENTS_RECEIVE[16] 0x100  latched by the peer's signal; write 0
 *                            to clear
 *   INTEN/INTENSET/CLR 0x300  EVENTS_RECEIVE[n] = bit n
 *   INTPEND            0x30c  pending bitmap (read-only)
 *   SEND_CNF[16]       0x510  channels driven by TASKS_SEND[n]
 *   RECEIVE_CNF[16]    0x590  channels watched by EVENTS_RECEIVE[n]
 *   GPMEM[2]           0x610  general-purpose scratch (unused here)
 */

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>

#include <eas/arch.h>
#include <eas/config.h>
#include <eas/device.h>
#include <eas/drivers/mailbox.h>
#include <eas/irq.h>
#include <eas/kernel.h>
#include <sys_io.h>
#include "mailbox_nrf5340_prv.h"

#define IPC_TASKS_SEND(n)     (0x000u + 0x4u * (n))
#define IPC_EVENTS_RECEIVE(n) (0x100u + 0x4u * (n))
#define IPC_INTEN             0x300u
#define IPC_INTENSET          0x304u
#define IPC_INTENCLR          0x308u
#define IPC_INTPEND           0x30cu
#define IPC_SEND_CNF(n)       (0x510u + 0x4u * (n))
#define IPC_RECEIVE_CNF(n)    (0x590u + 0x4u * (n))

/* RESET manager (application core): the network core is held
 * force-off out of reset; writing 0 to NET.FORCEOFF releases it
 * to boot its firmware. */
#define NRF_RESET_BASE         0x50005000u
#define NRF_RESET_NET_FORCEOFF (NRF_RESET_BASE + 0x614u)

#define IPC_CHAN_BIT(n) (1u << (n))

static const struct mailbox_nrf5340_config *cfg_of(const struct device *dev)
{
	return (const struct mailbox_nrf5340_config *)dev->config;
}

static inline struct mailbox_nrf5340_data *data_of(const struct device *dev)
{
	return (struct mailbox_nrf5340_data *)dev->data;
}

static inline uint32_t rd(const struct device *dev, unsigned reg)
{
	return sys_read32(cfg_of(dev)->base + reg);
}

static inline void wr(const struct device *dev, unsigned reg, uint32_t v)
{
	sys_write32(cfg_of(dev)->base + reg, v);
}

static void mailbox_nrf5340_isr(int irq, void *arg)
{
	const struct device *dev = arg;
	struct mailbox_nrf5340_data *d = data_of(dev);
	uint32_t pending;

	(void)irq;
	pending = rd(dev, IPC_INTPEND);
	while (pending) {
		unsigned ch = __builtin_ctz(pending);

		pending &= ~IPC_CHAN_BIT(ch);
		wr(dev, IPC_EVENTS_RECEIVE(ch), 0);
		if (d->cb[ch])
			d->cb[ch](dev, ch, d->cb_arg[ch]);
	}
}

static void mailbox_nrf5340_signal(const struct device *dev, unsigned int channel)
{
	if (channel >= MAILBOX_NRFX_CHANNELS)
		return;
	wr(dev, IPC_TASKS_SEND(channel), 1);
}

static int mailbox_nrf5340_subscribe(const struct device *dev, unsigned int channel,
				     mailbox_callback_t cb, void *arg)
{
	struct mailbox_nrf5340_data *d = data_of(dev);

	if (channel >= MAILBOX_NRFX_CHANNELS)
		return -EINVAL;

	unsigned int key = eas_enter_critical();

	d->cb[channel] = cb;
	d->cb_arg[channel] = arg;

	if (cb) {
		wr(dev, IPC_RECEIVE_CNF(channel), IPC_CHAN_BIT(channel));
		wr(dev, IPC_EVENTS_RECEIVE(channel), 0);
		wr(dev, IPC_INTENSET, IPC_CHAN_BIT(channel));
	} else {
		wr(dev, IPC_INTENCLR, IPC_CHAN_BIT(channel));
		wr(dev, IPC_RECEIVE_CNF(channel), 0);
	}

	eas_exit_critical(key);
	return 0;
}

static int mailbox_nrf5340_release_peer(const struct device *dev)
{
	(void)dev;

	/* The peer boots immediately: callers sharing memory with it
	 * must have it fully published before calling (see the
	 * Bluetooth transport's bring-up ordering). */
	sys_write32(NRF_RESET_NET_FORCEOFF, 0);
	return 0;
}

const struct mailbox_driver_ops mailbox_nrf5340_ops = {
	.signal = mailbox_nrf5340_signal,
	.subscribe = mailbox_nrf5340_subscribe,
	.release_peer = mailbox_nrf5340_release_peer,
};

int mailbox_nrf5340_device_init(struct device *dev)
{
	const struct mailbox_nrf5340_config *cfg = cfg_of(dev);
	struct mailbox_nrf5340_data *d = data_of(dev);

	if (dev == NULL || cfg == NULL || cfg->base == 0 || cfg->irq == 0)
		return -1;

	/* Route every TASKS_SEND[n] 1:1 onto channel n (the peer's
	 * RECEIVE_CNF decides which of its events a channel reaches).
	 * Clear latched events and disable all receive interrupts
	 * until a subscriber arrives. */
	for (unsigned ch = 0; ch < MAILBOX_NRFX_CHANNELS; ch++) {
		wr(dev, IPC_SEND_CNF(ch), IPC_CHAN_BIT(ch));
		wr(dev, IPC_EVENTS_RECEIVE(ch), 0);
		d->cb[ch] = NULL;
		d->cb_arg[ch] = NULL;
	}
	wr(dev, IPC_INTENCLR, ~0u);

	dev->state = EAS_DEVICE_STATE_READY;

	eas_irq_connect(cfg->irq, 1, mailbox_nrf5340_isr, dev);

	return 0;
}

/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Network stack initialization and net thread
 *
 * The net thread is the heart of the TCP/IP thread model: it owns all
 * protocol-layer state.  Received packets are posted to its mailbox
 * and processed in thread context, avoiding ISR-level concurrency
 * issues.  Periodic timers (ARP aging, TCP retransmit) are also
 * handled here.
 *
 * Application threads that call into the stack (e.g. udp_sendto) must
 * hold the core mutex (@c net_lock) to serialize against the net
 * thread.
 */

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <eas/clock.h>
#include <eas/config.h>
#include <eas/init.h>
#include <eas/mm.h>
#include <eas/msgq.h>
#include <eas/mutex.h>
#include <eas/sys/printk.h>
#include <eas/thread.h>

#include <eas/net/arp.h>
#include <eas/net/err.h>
#include <eas/net/ethernet.h>
#include <eas/net/ipv4.h>
#include <eas/net/net.h>
#include <eas/net/net_if.h>
#include <eas/net/nbuf.h>
#include <eas/net/tcp.h>
#include <eas/net/udp.h>

#include "tcp.h"
#include "udp.h"
#include "timer.h"

#include <generated/dt_devices.h>
#include <eas/log.h>

/* Shared across the net TUs (config.c declares it): one module,
 * one runtime filter. */
EAS_LOG_MODULE_DEFINE(net, CONFIG_NET_LOG_LEVEL);

/* ---- Core lock ----------------------------------------------------------*/

static struct eas_mutex net_core_mutex;

void net_lock(void)
{
	eas_mutex_lock(&net_core_mutex, EAS_MUTEX_WAIT_FOREVER);
}

void net_unlock(void)
{
	eas_mutex_unlock(&net_core_mutex);
}

/* ---- Ephemeral port allocation ------------------------------------------*/

#define EPHEMERAL_PORT_MIN 49152u
#define EPHEMERAL_PORT_MAX 65535u

uint16_t net_ephemeral_port(void)
{
	static uint16_t next = EPHEMERAL_PORT_MIN;

	for (uint16_t i = 0; i <= (EPHEMERAL_PORT_MAX - EPHEMERAL_PORT_MIN); i++) {
		uint16_t port = next;
		next = (next >= EPHEMERAL_PORT_MAX) ? EPHEMERAL_PORT_MIN : (uint16_t)(next + 1u);
		if (!tcp_port_in_use(port, 0) && !udp_port_in_use(port, 0))
			return port;
	}
	return 0;
}

/* ---- Net thread ---------------------------------------------------------*/

#define NET_MBOX_SIZE CONFIG_NET_MBOX_SIZE

static struct eas_msgq net_mbox;
static struct net_event net_mbox_storage[NET_MBOX_SIZE];

/* The net thread is a permanent fixture: static TCB and stack, so
 * its 4 KB+ footprint never comes out of the kernel heap (which
 * internal RAM only has a few KB of after .bss -- and the net
 * stack itself is heap-resident). */
static struct eas_thread net_thread_cb;
static char net_thread_stack[CONFIG_NET_THREAD_STACK_SIZE];

bool net_is_net_thread(void)
{
	return eas_thread_current() == &net_thread_cb;
}

/* Periodic timers polled by the net thread. */
#define NET_ARP_TMR_INTERVAL_MS 1000u
#define NET_TCP_TMR_INTERVAL_MS CONFIG_TCP_TMR_INTERVAL_MS
static struct ntimer arp_timer;
static struct ntimer tcp_timer;

static eas_tick_t net_process_timers(void)
{
	/* Under the core lock: the timer sweeps mutate the same
	 * protocol state (socket lists, unacked queues) as the
	 * application-facing APIs, which all take net_lock().  Without
	 * it a retransmit-exhaustion teardown racing an application's
	 * tcp_close()/tcp_remove() on the same socket frees memory the
	 * other side is still walking. */
	net_lock();
	if (ntimer_check(&arp_timer)) {
		arp_tmr();
	}
	if (ntimer_check(&tcp_timer)) {
		tcp_tmr();
	}
	net_unlock();

	eas_tick_t now = eas_tick_get();
	eas_tick_t next_timer_remaining = ntimer_remaining(&arp_timer, now);
	if (ntimer_remaining(&tcp_timer, now) < next_timer_remaining)
		next_timer_remaining = ntimer_remaining(&tcp_timer, now);

	return next_timer_remaining;
}

static void net_thread_main(void *arg)
{
	(void)arg;

	EAS_LOG_INF(net, "thread started");

	ntimer_start(&arp_timer, EAS_MS_TO_TICKS(NET_ARP_TMR_INTERVAL_MS),
		     EAS_MS_TO_TICKS(NET_ARP_TMR_INTERVAL_MS));
	ntimer_start(&tcp_timer, EAS_MS_TO_TICKS(NET_TCP_TMR_INTERVAL_MS),
		     EAS_MS_TO_TICKS(NET_TCP_TMR_INTERVAL_MS));

	for (;;) {
		eas_tick_t wait_ticks = net_process_timers();

		struct net_event evt;
		int ret = eas_msgq_get(&net_mbox, &evt, wait_ticks);

		if (ret == 0) {
			/* Drain the mailbox in one lock window: under load
			 * this halves the lock round-trips per packet and
			 * keeps the timer bookkeeping off the hot path. */
			net_lock();
			do {
				if (evt.type == NET_EVENT_RX) {
					if (evt.nb != NULL && evt.iface != NULL)
						net_ethernet_in(evt.nb, evt.iface);
					else
						nbuf_free(evt.nb);
				} else {
					nbuf_free(evt.nb);
				}
			} while (eas_msgq_get(&net_mbox, &evt, EAS_MSGQ_NO_WAIT) == 0);
			net_unlock();
		}
	}
}

/* ---- Public API ---------------------------------------------------------*/

int net_input(struct net_if *iface, struct nbuf *nb)
{
	if (iface == NULL || nb == NULL)
		return -EINVAL;

	struct net_event evt;

	evt.type = NET_EVENT_RX;
	evt.iface = iface;
	evt.nb = nb;

	int ret = eas_msgq_put(&net_mbox, &evt, EAS_MSGQ_NO_WAIT);
	if (ret != 0) {
		nbuf_free(nb);
		return -ENOMEM;
	}
	return 0;
}

int net_init(void)
{
	eas_mutex_init(&net_core_mutex);

	int ret =
		eas_msgq_init(&net_mbox, sizeof(struct net_event), NET_MBOX_SIZE, net_mbox_storage);
	if (ret != 0) {
		EAS_LOG_ERR(net, "mbox init failed");
		return -ENOMEM;
	}

	nbuf_init();
	arp_init();
	udp_init();
	tcp_init();

#ifdef DT_ETH_DEVICE_COUNT
	/* Bind every DT-contributed ethernet device to its companion
	 * interface (the DT_ETH_DEVICES table gen_dt aggregates from
	 * the NIC templates): the L2 setup makes the pair a working
	 * net_if, unaddressed -- the board's deployment config
	 * (net_config_init) addresses and raises it.  Binding lives
	 * here, stack-side only; the drivers never call into the
	 * stack at init, the stack never calls into them (data-plane
	 * hooks were wired by net_eth_dev_init above).  Frames that
	 * reached a NIC before this point were dropped in
	 * net_if_rx(). */
	for (unsigned int i = 0; i < DT_ETH_DEVICE_COUNT; i++) {
		net_if_add(DT_ETH_DEVICES[i].iface, DT_ETH_DEVICES[i].dev, net_eth_dev_init, NULL,
			   0u, 0u, 0u);
	}
#endif

	if (eas_thread_create(&net_thread_cb, "eas_net", CONFIG_NET_THREAD_PRIORITY,
			      net_thread_stack, sizeof(net_thread_stack), net_thread_main,
			      NULL) == NULL) {
		/* Most likely the priority is outside CONFIG_NR_PRIORITIES. */
		EAS_LOG_ERR(net, "thread create failed (prio %d, NR_PRIORITIES %d)",
			    CONFIG_NET_THREAD_PRIORITY, CONFIG_NR_PRIORITIES);
		return -1;
	}

	EAS_LOG_INF(net, "initialized");
	return 0;
}

/* SYSTEM-level auto-start (prio 30): first step of the net chain.
 * The board's NIC facts (e.g. a PHY hard-reset release) register
 * between this and the late DT phase (eas_dt, prio 50); the
 * deployment config (net_config_init, prio 60) closes it.  The
 * net library is CONFIG_NET-gated, so boards without the stack
 * carry no entry at all. */
EAS_SYS_INIT(net_init, SYSTEM, 30);

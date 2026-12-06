/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Intel e1000 (82540EM) Ethernet driver for the QEMU virt machine
 *
 * Ported from little-os's xv6-derived e1000 driver, reworked for the
 * eastra net stack (net_if model) and device framework.
 *
 * Differences from the original:
 *   - Registers with the stack through a @c struct net_if bound to
 *     this device; RX frames are handed to @c net_input() via the
 *     stack's net thread instead of littleIP's event queue.
 *   - PCI enumeration is done inline (no PCI subsystem yet): scan bus
 *     0 of the QEMU virt ECAM window for 8086:100e, enable bus
 *     master + memory access, and program BAR0.
 *   - TX buffers are copied into bounce buffers so the stack keeps
 *     ownership of its nbufs and the DMA ring only references
 *     driver-owned memory.
 *   - RX buffers are allocated with @c nbuf_alloc() and recycled; the
 *     net thread frees the delivered nbuf after processing.
 *
 * The driver registers its ISR inside the device.init hook; the
 * ISR resolves its net_if through the DT-generated companion
 * object wired into the config (bound stack-side by net_init()).
 *
 * Device model: each NIC is a DT-generated @c struct device (name
 * from the node label) carrying the compile-time @c struct
 * e1000_config in @c device.config, the mutable @c struct e1000_data
 * in @c device.data, and a @ref ethernet_driver_ops table in
 * @c device.api.  The ops only see the device and plain buffers
 * (<eas/drivers/ethernet.h>); the interface the stack routes through
 * is the net_if the board binds via net_if_add().
 */

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <eas/config.h>
#include <eas/device.h>
#include <eas/irq.h>
#include <eas/mm.h>
#include <sys_io.h>

#include <eas/net/net_if.h>

#include <eas/drivers/ethernet.h>

#include "e1000_prv.h"
#include <eas/log.h>

EAS_LOG_REGISTER(e1000, CONFIG_E1000_LOG_LEVEL);

/* ---------------- e1000 hardware definitions ------------------------ */
/* Registers, from the Intel 82540EP/EM manual.  Indices are in 32-bit
 * words (register byte offset / 4). */

#define E1000_CTL   (0x00000 / 4) /* Device Control - RW          */
#define E1000_ICR   (0x000C0 / 4) /* Interrupt Cause Read - R     */
#define E1000_IMS   (0x000D0 / 4) /* Interrupt Mask Set - RW      */
#define E1000_RCTL  (0x00100 / 4) /* RX Control - RW              */
#define E1000_TCTL  (0x00400 / 4) /* TX Control - RW              */
#define E1000_TIPG  (0x00410 / 4) /* TX Inter-packet gap - RW     */
#define E1000_RDBAL (0x02800 / 4) /* RX Descriptor Base Low - RW  */
#define E1000_RDLEN (0x02808 / 4) /* RX Descriptor Length - RW    */
#define E1000_RDH   (0x02810 / 4) /* RX Descriptor Head - RW      */
#define E1000_RDT   (0x02818 / 4) /* RX Descriptor Tail - RW      */
#define E1000_RDTR  (0x02820 / 4) /* RX Delay Timer               */
#define E1000_RADV  (0x0282C / 4) /* RX Int Absolute Delay Timer  */
#define E1000_TDBAL (0x03800 / 4) /* TX Descriptor Base Low - RW  */
#define E1000_TDLEN (0x03808 / 4) /* TX Descriptor Length - RW    */
#define E1000_TDH   (0x03810 / 4) /* TX Descriptor Head - RW      */
#define E1000_TDT   (0x03818 / 4) /* TX Descriptor Tail - RW      */
#define E1000_MTA   (0x05200 / 4) /* Multicast Table Array - RW   */
#define E1000_RA    (0x05400 / 4) /* Receive Address - RW Array   */

/* Device Control */
#define E1000_CTL_SLU 0x00000040u /* set link up          */
#define E1000_CTL_RST 0x00400000u /* full reset           */

/* Transmit Control */
#define E1000_TCTL_EN         0x00000002u /* enable tx                */
#define E1000_TCTL_PSP        0x00000008u /* pad short packets        */
#define E1000_TCTL_CT_SHIFT   4           /* collision threshold      */
#define E1000_TCTL_COLD_SHIFT 12          /* collision distance       */

/* Receive Control */
#define E1000_RCTL_EN    0x00000002u /* enable receiver     */
#define E1000_RCTL_BAM   0x00008000u /* broadcast enable    */
#define E1000_RCTL_SECRC 0x04000000u /* strip Ethernet CRC  */

/* Interrupt Cause / Mask: RXDW - Receiver Descriptor Write Back. */
#define E1000_IRQ_RXDW (1u << 7)

#define E1000_TXD_CMD_EOP  0x01u /* End of Packet       */
#define E1000_TXD_CMD_RS   0x08u /* Report Status       */
#define E1000_TXD_STAT_DD  0x01u /* Descriptor Done     */
#define E1000_RXD_STAT_DD  0x01u /* Descriptor Done     */
#define E1000_RXD_STAT_EOP 0x02u /* End of Packet      */

/* ---------------- driver configuration ------------------------------ */

/** QEMU's e1000 MAC (52:54:00:12:34:56); RAL/RAH programming below. */
static const uint8_t e1000_mac[NET_IF_MAC_LEN] = {0x52, 0x54, 0x00, 0x12, 0x34, 0x56};

/* ---------------- per-instance state -------------------------------- */

/* ---------------- accessors ----------------------------------------- */

static inline const struct e1000_config *cfg_of(const struct device *dev)
{
	return (const struct e1000_config *)dev->config;
}

static inline struct e1000_data *data_of(const struct device *dev)
{
	return (struct e1000_data *)dev->data;
}

/* ---------------- MMIO helpers --------------------------------------- */

static inline uint32_t e1000_rd(struct e1000_data *d, unsigned int reg)
{
	return sys_read32((uintptr_t)&d->regs[reg]);
}

static inline void e1000_wr(struct e1000_data *d, unsigned int reg, uint32_t v)
{
	sys_write32((uintptr_t)&d->regs[reg], v);
}

/* ---------------- PCI enumeration (inline, QEMU virt) ---------------- */

/*
 * QEMU virt places the PCIe ECAM window at CONFIG_E1000_ECAM_BASE.
 * There is no PCI subsystem yet, so probe inline: scan device 0..31 of
 * bus 0 for the e1000's 8086:100e ID, then program BAR0 with the MMIO
 * address from Kconfig and enable the device.
 */

#define PCI_REG_VENDOR_ID 0x0
#define PCI_REG_COMMAND   0x1
#define PCI_REG_BAR0      0x4

#define PCI_CMD_MEM_ENABLE 0x2u
#define PCI_CMD_BUS_MASTER 0x4u

#define E1000_PCI_VENDOR_DEVICE 0x100e8086u

/** Returns the e1000 MMIO base, or 0 if the device was not found. */
static uintptr_t e1000_pci_probe(const struct e1000_config *cfg)
{
	volatile uint32_t *ecam = (volatile uint32_t *)cfg->ecam_base;
	uintptr_t mmio = cfg->mmio_base;

	for (unsigned int dev = 0; dev < 32; dev++) {
		/* Config word 0 (bus,dev,func 0): [31:16] device, [15:0] vendor. */
		uint32_t off = (dev << 11);
		uint32_t id = ecam[off + PCI_REG_VENDOR_ID];
		if (id != E1000_PCI_VENDOR_DEVICE)
			continue;

		/* Command register (word 1): I/O + memory + bus master. */
		ecam[off + PCI_REG_COMMAND] = PCI_CMD_MEM_ENABLE | PCI_CMD_BUS_MASTER;

		/* Program BAR0 (word 4) with our MMIO address. */
		ecam[off + PCI_REG_BAR0] = (uint32_t)mmio;
		return mmio;
	}
	return 0;
}

/* ---------------- RX ring management --------------------------------- */

/** Re-arm descriptor @p i with its driver-owned DMA buffer. */
static void e1000_rx_refill(struct e1000_data *d, unsigned int i)
{
	d->rx_ring[i].addr = (uint64_t)(uintptr_t)d->rx_bufs[i];
	d->rx_ring[i].status = 0;
}

/* ---------------- ethernet_driver_ops --------------------------------- */

/** start op: probe PCI, reset, and set up both rings. */
static net_err_t e1000_start(const struct device *dev)
{
	const struct e1000_config *cfg = cfg_of(dev);
	struct e1000_data *d = data_of(dev);
	uintptr_t mmio;

	mmio = e1000_pci_probe(cfg);
	if (mmio == 0) {
		EAS_LOG_ERR(e1000, "PCI device 8086:100e not found");
		return NET_ERR_IF;
	}
	d->regs = (volatile uint32_t *)mmio;

	/* Reset the device, interrupts masked. */
	e1000_wr(d, E1000_IMS, 0);
	e1000_wr(d, E1000_CTL, e1000_rd(d, E1000_CTL) | E1000_CTL_RST);
	e1000_wr(d, E1000_IMS, 0);

	memset(d->tx_ring, 0, sizeof(d->tx_ring));
	for (unsigned int i = 0; i < E1000_TX_RING_SIZE; i++)
		d->tx_ring[i].status = E1000_TXD_STAT_DD;

	memset(d->rx_ring, 0, sizeof(d->rx_ring));
	for (unsigned int i = 0; i < E1000_RX_RING_SIZE; i++)
		e1000_rx_refill(d, i);

	/* [E1000 14.5] Transmit initialization. */
	e1000_wr(d, E1000_TDBAL, (uint32_t)(uintptr_t)d->tx_ring);
	e1000_wr(d, E1000_TDLEN, sizeof(d->tx_ring));
	e1000_wr(d, E1000_TDH, 0);
	e1000_wr(d, E1000_TDT, 0);
	e1000_wr(d, E1000_TCTL,
		 E1000_TCTL_EN | E1000_TCTL_PSP | (0x10u << E1000_TCTL_CT_SHIFT) |
			 (0x40u << E1000_TCTL_COLD_SHIFT));
	e1000_wr(d, E1000_TIPG, 10u | (8u << 10) | (6u << 20));

	/* [E1000 14.4] Receive initialization. */
	e1000_wr(d, E1000_RDBAL, (uint32_t)(uintptr_t)d->rx_ring);
	e1000_wr(d, E1000_RDLEN, sizeof(d->rx_ring));
	e1000_wr(d, E1000_RDH, 0);
	e1000_wr(d, E1000_RDT, E1000_RX_RING_SIZE - 1);
	e1000_wr(d, E1000_RCTL, E1000_RCTL_EN | E1000_RCTL_BAM | E1000_RCTL_SECRC);

	/* Program the unicast MAC filter (RAL/RAH), AVEN bit set. */
	e1000_wr(d, E1000_RA,
		 (uint32_t)e1000_mac[0] | ((uint32_t)e1000_mac[1] << 8) |
			 ((uint32_t)e1000_mac[2] << 16) | ((uint32_t)e1000_mac[3] << 24));
	e1000_wr(d, E1000_RA + 1,
		 (uint32_t)e1000_mac[4] | ((uint32_t)e1000_mac[5] << 8) | (1u << 31));

	/* Zero the multicast table array. */
	for (unsigned int i = 0; i < 4096 / 32; i++)
		e1000_wr(d, E1000_MTA + i, 0);

	/* Interrupt after every received packet (no delay timers). */
	e1000_wr(d, E1000_RDTR, 0);
	e1000_wr(d, E1000_RADV, 0);

	return NET_ERR_OK;
}

/** send op: enqueue one plain frame on the TX ring (copied). */
static net_err_t e1000_send(const struct device *dev, const void *buf, size_t len)
{
	struct e1000_data *d = data_of(dev);
	uint32_t tail = e1000_rd(d, E1000_TDT);
	uint32_t next = (tail + 1) % E1000_TX_RING_SIZE;

	if (buf == NULL || len > E1000_RX_BUF_SIZE)
		return NET_ERR_BUF;

	/* The previous transmit on this slot must have completed. */
	if (!(d->tx_ring[tail].status & E1000_TXD_STAT_DD) || next == e1000_rd(d, E1000_TDH))
		return NET_ERR_IF;

	memcpy(d->tx_bufs[tail], buf, len);
	d->tx_ring[tail].addr = (uint64_t)(uintptr_t)d->tx_bufs[tail];
	d->tx_ring[tail].length = len;
	/* RS makes the hardware write DD back once the frame is on the
	 * wire, so the busy check above keeps working after the first
	 * lap around the ring. */
	d->tx_ring[tail].cmd = E1000_TXD_CMD_EOP | E1000_TXD_CMD_RS;
	d->tx_ring[tail].status = 0;

	e1000_wr(d, E1000_TDT, next);
	return NET_ERR_OK;
}

/** get_mac op: report the MAC programmed into RAL/RAH. */
static void e1000_get_mac(const struct device *dev, uint8_t *mac)
{
	(void)dev;
	memcpy(mac, e1000_mac, NET_IF_MAC_LEN);
}

/** get_mtu op: report the configured MTU. */
static uint16_t e1000_get_mtu(const struct device *dev)
{
	return cfg_of(dev)->mtu;
}

/* ---------------- RX processing --------------------------------------- */

/**
 * Harvest completed RX descriptors and hand each frame to the stack
 * via net_if_rx() (copies into a stack-owned nbuf and posts to the
 * net thread; safe from ISR context).
 */
static void e1000_recv(struct net_if *iface, struct e1000_data *d)
{
	unsigned int i = (e1000_rd(d, E1000_RDT) + 1) % E1000_RX_RING_SIZE;

	while (d->rx_ring[i].status & E1000_RXD_STAT_DD) {
		uint16_t len = d->rx_ring[i].length;

		if (len > 0)
			net_if_rx(iface, d->rx_bufs[i], len);

		e1000_rx_refill(d, i);
		i = (i + 1) % E1000_RX_RING_SIZE;
	}

	e1000_wr(d, E1000_RDT, (i + E1000_RX_RING_SIZE - 1) % E1000_RX_RING_SIZE);
}

/* ---------------- IRQ -------------------------------------------------- */

static void e1000_irq_entry(int irq, void *arg);

/** irq_rx_enable op: gate the RX interrupt at the device (IMS). */
static void e1000_irq_rx_enable(const struct device *dev, bool enable)
{
	struct e1000_data *d = data_of(dev);
	e1000_wr(d, E1000_IMS, enable ? E1000_IRQ_RXDW : 0);
}

static void e1000_irq_entry(int irq, void *arg)
{
	const struct device *dev = arg;
	struct e1000_data *d = data_of(dev);

	(void)irq;

	/* The interface is the DT-generated companion object wired into
	 * this instance's config; net_init() binds it to the stack.  A
	 * frame arriving before that binding is dropped inside
	 * net_if_rx() -- nothing here depends on stack init order. */

	/* Ack all causes (ICR is write-1-to-clear); without this the
	 * e1000 won't raise further interrupts. */
	e1000_wr(d, E1000_ICR, 0xffffffffu);

	e1000_recv(cfg_of(dev)->iface, d);
}

/* ---------------- ops table ------------------------------------------ */

const struct ethernet_driver_ops e1000_driver_ops = {
	.start = e1000_start,
	.send = e1000_send,
	.get_mac = e1000_get_mac,
	.get_mtu = e1000_get_mtu,
	.irq_rx_enable = e1000_irq_rx_enable,
};

/* ---------------- public entry points ---------------------------------- */

int e1000_device_init(struct device *dev)
{
	struct e1000_data *d = data_of(dev);

	if (dev == NULL)
		return -1;

	memset(d, 0, sizeof(*d));

	if (ethernet_start(dev) != NET_ERR_OK)
		return -1;

	dev->state = EAS_DEVICE_STATE_READY;
	EAS_LOG_INF(e1000, "net device up (mmio %p)", d->regs);

	/* Register the ISR and open the RX path: pure hardware, no
	 * stack interaction (the interface is the config-wired
	 * companion object; frames arriving before net_init() binds
	 * it are dropped inside net_if_rx()). */
	eas_irq_connect(cfg_of(dev)->irq, 1, e1000_irq_entry, dev);
	e1000_wr(d, E1000_IMS, E1000_IRQ_RXDW);

	return 0;
}

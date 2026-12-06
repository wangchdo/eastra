/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief e1000 driver-private declarations
 *
 * Shared between the driver implementation (e1000.c) and the
 * device-tree-generated instance code (e1000_dt.c, rendered from
 * e1000.dt.jinja2).  Not installed for general consumption: boards
 * interact with instances through @c struct device and the generated
 * dt_devices.h macros.
 */

#ifndef EAS_DRIVERS_E1000_PRV_H
#define EAS_DRIVERS_E1000_PRV_H

#include <stdint.h>

#include <eas/device.h>
#include <eas/drivers/ethernet.h>
#include <eas/net/net_if.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Ring sizes; 128-byte aligned as the e1000 requires. */
#define E1000_TX_RING_SIZE 16u
#define E1000_RX_RING_SIZE 16u

/** Buffer size for both rings (also the RCTL buffer-size encoding). */
#define E1000_RX_BUF_SIZE 2048u
#define E1000_TX_BUF_SIZE E1000_RX_BUF_SIZE

/* Transmit Descriptor (legacy) [E1000 3.3.3] */
struct e1000_tx_desc {
	uint64_t addr;    /* DMA address of the buffer            */
	uint16_t length;  /* bytes to transmit                    */
	uint8_t cso;      /* checksum offset                      */
	uint8_t cmd;      /* command bits                         */
	uint8_t status;   /* status bits                          */
	uint8_t css;      /* checksum start                       */
	uint16_t special; /* offload fields                       */
};

/* Receive Descriptor [E1000 3.2.3] */
struct e1000_rx_desc {
	uint64_t addr;    /* DMA address of the buffer            */
	uint16_t length;  /* bytes DMAed in                       */
	uint16_t csum;    /* packet checksum                      */
	uint8_t status;   /* status bits                          */
	uint8_t errors;   /* error bits                           */
	uint16_t special; /* offload fields                       */
};

/** Compile-time hardware descriptor for an e1000 instance. */
struct e1000_config {
	uintptr_t ecam_base;  /* PCIe ECAM config-window base    */
	uintptr_t mmio_base;  /* Address programmed into BAR0    */
	unsigned int irq;     /* PLIC source id                  */
	struct net_if *iface; /* companion storage (DT-generated) */
	uint16_t mtu;         /* Frame MTU (payload, no header)  */
};

/**
 * Driver-private runtime state.  Doubles as the struct device "data"
 * slot; the net stack routes through the net_if paired with this
 * device by the generated DT_ETH_DEVICES table (bound in net_init).
 */
struct e1000_data {
	volatile uint32_t *regs; /* MMIO register window        */
	struct e1000_tx_desc tx_ring[E1000_TX_RING_SIZE] __attribute__((aligned(16)));
	struct e1000_rx_desc rx_ring[E1000_RX_RING_SIZE] __attribute__((aligned(16)));
	uint8_t tx_bufs[E1000_TX_RING_SIZE][E1000_TX_BUF_SIZE] __attribute__((aligned(16)));
	uint8_t rx_bufs[E1000_RX_RING_SIZE][E1000_RX_BUF_SIZE] __attribute__((aligned(16)));
};

/** Driver ops table; instances reference it from device.api. */
extern const struct ethernet_driver_ops e1000_driver_ops;

/** Uniform device.init hook: probes PCI, resets the device,
 * registers a net_dev, and wires the ISR.  Requires net_init() to
 * have run; the interrupt controller is up by then (dt_init_early()
 * runs the interrupt-controller instances before the devices whose
 * lines they carry). */
int e1000_device_init(struct device *dev);

/**
 * @brief Declare one e1000 instance.
 *
 * Expands to the config/data/device triple; DT-generated code emits
 * one per board.dts node.  @p ... is the brace initializer for
 * struct e1000_config (variadic so commas inside the initializer
 * survive the macro).
 *
 * @param node  Symbol base; the @c struct device is named @p node.
 */
#define E1000_DEVICE_DEFINE(node, dev_name, ...)                     \
	static const struct e1000_config node##_cfg = {__VA_ARGS__}; \
	static struct e1000_data node##_data;                        \
	struct device node = {                                       \
		.name = (dev_name),                                  \
		.api = &e1000_driver_ops,                            \
		.config = &node##_cfg,                               \
		.data = &node##_data,                                \
		.init = e1000_device_init,                           \
	}

#ifdef __cplusplus
}
#endif

#endif /* EAS_DRIVERS_E1000_PRV_H */

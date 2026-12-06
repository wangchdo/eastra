/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief STM32 MAC+DMA Ethernet driver-private declarations
 *
 * Shared between the driver implementation (eth_stm32.c) and the
 * device-tree-generated instance code (eth_stm32_dt.c, rendered from
 * eth_stm32.dt.jinja2).  Not installed for general consumption.
 */

#ifndef EAS_DRIVERS_ETH_STM32_PRV_H
#define EAS_DRIVERS_ETH_STM32_PRV_H

#include <stdint.h>

#include <stdbool.h>

#include <eas/device.h>
#include <eas/drivers/ethernet.h>
#include <eas/drivers/pinctrl.h>
#include <eas/net/net_if.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Ring sizes; the DMA walks the descriptors through their next
 * pointers, so the ring is circular by construction. */
#define ETH_STM32_TX_RING_SIZE 8u
#define ETH_STM32_RX_RING_SIZE 8u

/** One DMA buffer; fits a max-size untagged frame. */
#define ETH_STM32_BUF_SIZE 1536u

/* DMA Transmit Descriptor [RM0090 35.3.1] */
struct eth_stm32_tx_desc {
	volatile uint32_t tdes0; /* status / control                   */
	volatile uint32_t tdes1; /* buffer sizes, checksum control     */
	volatile uint32_t tdes2; /* buffer 1 address                   */
	volatile uint32_t tdes3; /* buffer 2 / next descriptor address */
};

/* DMA Receive Descriptor [RM0090 35.3.2] */
struct eth_stm32_rx_desc {
	volatile uint32_t rdes0; /* status                             */
	volatile uint32_t rdes1; /* buffer sizes, control              */
	volatile uint32_t rdes2; /* buffer 1 address                   */
	volatile uint32_t rdes3; /* buffer 2 / next descriptor address */
};

/** Compile-time hardware descriptor for an ETH instance. */
struct eth_stm32_config {
	uintptr_t base;                   /* ETH register block base (MAC + DMA)  */
	unsigned int irq;                 /* NVIC external line (ETH)             */
	struct net_if *iface;             /* companion storage (DT-generated)     */
	int phy_addr;                     /* MDIO PHY address, -1 = scan 0..31    */
	uint16_t mtu;                     /* Frame MTU (payload, no header)       */
	const struct pinctrl_group *pins; /* DT pin group (pinctrl-0), applied at init */
};

/**
 * Driver-private runtime state.  Doubles as the struct device "data"
 * slot; the net stack routes through the net_if paired with this
 * device by the generated DT_ETH_DEVICES table (bound in net_init).
 */
struct eth_stm32_data {
	volatile uint32_t *regs; /* MMIO register window                 */
	int phy_addr;            /* resolved MDIO PHY address            */
	unsigned int tx_head;    /* next descriptor to fill              */
	unsigned int rx_next;    /* next descriptor to harvest           */
	bool use_bb;             /* MAC MDIO engine dead: bit-bang PA2/PC1 */
	struct eth_stm32_tx_desc tx_ring[ETH_STM32_TX_RING_SIZE] __attribute__((aligned(4)));
	struct eth_stm32_rx_desc rx_ring[ETH_STM32_RX_RING_SIZE] __attribute__((aligned(4)));
	uint8_t tx_bufs[ETH_STM32_TX_RING_SIZE][ETH_STM32_BUF_SIZE] __attribute__((aligned(4)));
	uint8_t rx_bufs[ETH_STM32_RX_RING_SIZE][ETH_STM32_BUF_SIZE] __attribute__((aligned(4)));
};

/** Driver ops table; instances reference it from device.api. */
extern const struct ethernet_driver_ops eth_stm32_driver_ops;

/** Uniform device.init hook: resets the MAC, waits for the PHY link,
 * sets up both DMA rings and wires the ISR.  Requires net_init() and
 * the board's clock/pin bring-up to have run. */
int eth_stm32_device_init(struct device *dev);

/**
 * @brief Declare one ETH instance.
 *
 * Expands to the config/data/device triple; DT-generated code emits
 * one per board.dts node.  @p ... is the brace initializer for
 * struct eth_stm32_config.
 *
 * @param node  Symbol base; the @c struct device is named @p node.
 */
#define ETH_STM32_DEVICE_DEFINE(node, dev_name, ...)                     \
	static const struct eth_stm32_config node##_cfg = {__VA_ARGS__}; \
	static struct eth_stm32_data node##_data;                        \
	struct device node = {                                           \
		.name = (dev_name),                                      \
		.api = &eth_stm32_driver_ops,                            \
		.config = &node##_cfg,                                   \
		.data = &node##_data,                                    \
		.init = eth_stm32_device_init,                           \
	}

#ifdef __cplusplus
}
#endif

#endif /* EAS_DRIVERS_ETH_STM32_PRV_H */

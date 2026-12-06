/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Ethernet framing layer
 *
 * Handles Ethernet header construction (TX) and demultiplexing (RX).
 * On RX, @c net_ethernet_in() strips the Ethernet header and passes
 * the payload to the appropriate upper-layer input (ARP or IPv4).
 * On TX, @c net_ethernet_out() prepends the Ethernet header and sends
 * the frame through the bound device's send op.
 *
 * NIC drivers are @c struct device drivers publishing>.
 */

#ifndef NET_ETHERNET_H
#define NET_ETHERNET_H

#include <stdint.h>

#include <eas/net/err.h>
#include <eas/net/net_if.h>
#include <eas/net/prot.h>

#ifdef __cplusplus
extern "C" {
#endif

struct nbuf;

void net_eth_dev_init(struct net_if *iface);

/**
 * @brief Process a received Ethernet frame.
 *
 * Strips the Ethernet header and dispatches to the ARP or IPv4 input
 * function based on the EtherType.  The nbuf is consumed (freed) by
 * this call in all cases.
 *
 * @param nb    Received frame (Ethernet header at head).
 * @param iface Interface that received the frame.
 */
void net_ethernet_in(struct nbuf *nb, struct net_if *iface);

/**
 * @brief Transmit an nbuf as an Ethernet frame.
 *
 * Prepends the Ethernet header (src/dst MAC + EtherType) and sends
 * the frame through the bound device's send op.  The nbuf is
 * consumed (freed) by this call on success; on failure the caller
 * retains ownership.
 *
 * @param iface    Interface to transmit on.
 * @param dst_mac  Destination MAC address (ETH_ADDR_LEN bytes).
 * @param nb       Payload (IP or ARP data at head).
 * @param type     EtherType (ETH_TYPE_*).
 * @return NET_ERR_OK on success, error code on failure.
 */
net_err_t net_ethernet_out(struct net_if *iface, const uint8_t *dst_mac, struct nbuf *nb,
			   uint16_t type);

#ifdef __cplusplus
}
#endif

#endif /* NET_ETHERNET_H */

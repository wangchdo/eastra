/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief On-wire protocol header definitions
 *
 * Packed structs matching the byte layout of Ethernet, ARP, IPv4, TCP,
 * and UDP headers as they appear on the wire.  All multi-byte fields
 * are in network byte order (big-endian); use the byte-order helpers
 * in <eas/net/net.h> for conversion.
 *
 * These structs are cast directly onto nbuf payload pointers, so they
 * must be exactly the right size with no padding.
 */

#ifndef NET_PROT_H
#define NET_PROT_H

#include <stdint.h>

#include <eas/compiler.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- Ethernet -----------------------------------------------------------*/

#define ETH_ADDR_LEN 6u
#define ETH_HDR_LEN  14u

struct eth_hdr {
	uint8_t dst[ETH_ADDR_LEN];
	uint8_t src[ETH_ADDR_LEN];
	uint16_t type; /**< EtherType (network byte order). */
} __attribute__((packed));

#define ETH_TYPE_IPv4 0x0800u
#define ETH_TYPE_ARP  0x0806u
#define ETH_TYPE_IPv6 0x86DDu

/* ---- ARP ----------------------------------------------------------------*/

#define ARP_HW_ETHERNET 1u
#define ARP_REQUEST     1u
#define ARP_REPLY       2u

struct etharp_hdr {
	uint16_t hwtype;  /**< ARP_HW_ETHERNET (network byte order). */
	uint16_t proto;   /**< ETH_TYPE_IPv4 (network byte order).   */
	uint8_t hwlen;    /**< 6.                                    */
	uint8_t protolen; /**< 4.                                    */
	uint16_t opcode;  /**< ARP_REQUEST / ARP_REPLY.              */
	uint8_t shwaddr[ETH_ADDR_LEN];
	uint32_t sipaddr; /**< Sender IP (network byte order).       */
	uint8_t dhwaddr[ETH_ADDR_LEN];
	uint32_t dipaddr; /**< Target IP (network byte order).       */
} __attribute__((packed));

#define ETHARP_HDR_LEN 28u

/* ---- IPv4 ---------------------------------------------------------------*/

#define IPv4_HDR_LEN    20u
#define IPv4_PROTO_ICMP 1u
#define IPv4_PROTO_TCP  6u
#define IPv4_PROTO_UDP  17u

/** Don't-Fragment flag in ipv4_hdr.frag_off.  Always set on output:
 * this stack has no reassembly, so a fragment would be lost -- better
 * to force an ICMP frag-needed error from the path MTU bottleneck. */
#define IPv4_FLAG_DF 0x4000u

struct ipv4_hdr {
	uint8_t ver_ihl;   /**< Version (4) + IHL (header len / 4).   */
	uint8_t tos;       /**< Type of service.                       */
	uint16_t tot_len;  /**< Total length (header + data).          */
	uint16_t id;       /**< Identification.                        */
	uint16_t frag_off; /**< Flags + fragment offset.               */
	uint8_t ttl;       /**< Time to live.                          */
	uint8_t proto;     /**< Protocol (IPv4_PROTO_*).               */
	uint16_t chksum;   /**< Header checksum.                       */
	uint32_t src;      /**< Source IP (network byte order).        */
	uint32_t dst;      /**< Destination IP (network byte order).   */
} __attribute__((packed));

/* ---- ICMP ---------------------------------------------------------------*/

#define ICMP_HDR_LEN      4u
#define ICMP_ECHO_HDR_LEN 8u

#define ICMP_TYPE_ECHO_REPLY    0u
#define ICMP_TYPE_DST_UNREACH   3u
#define ICMP_TYPE_SOURCE_QUENCH 4u
#define ICMP_TYPE_REDIRECT      5u
#define ICMP_TYPE_ECHO          8u
#define ICMP_TYPE_TIME_EXCEEDED 11u

/* Destination-unreachable codes. */
#define ICMP_CODE_NET_UNREACH   0u
#define ICMP_CODE_HOST_UNREACH  1u
#define ICMP_CODE_PROTO_UNREACH 2u
#define ICMP_CODE_PORT_UNREACH  3u
/* Time-exceeded codes. */
#define ICMP_CODE_TTL_EXCEEDED     0u
#define ICMP_CODE_REASSEM_EXCEEDED 1u

struct icmp_hdr {
	uint8_t type;
	uint8_t code;
	uint16_t chksum;
	/**< Echo: id + seq follow; errors: a 4-byte unused field
	 * followed by the quoted datagram. */
} __attribute__((packed));

struct icmp_echo_hdr {
	uint8_t type;
	uint8_t code;
	uint16_t chksum;
	uint16_t id;  /**< Identifier (network byte order).  */
	uint16_t seq; /**< Sequence number (network byte order). */
} __attribute__((packed));

/* ---- UDP ----------------------------------------------------------------*/

#define UDP_HDR_LEN 8u

struct udp_hdr {
	uint16_t src_port;
	uint16_t dst_port;
	uint16_t len;    /**< Header + data length.                  */
	uint16_t chksum; /**< Checksum (0 = none).                   */
} __attribute__((packed));

/* ---- TCP ----------------------------------------------------------------*/

#define TCP_HDR_LEN 20u

#define TCP_FIN 0x01u
#define TCP_SYN 0x02u
#define TCP_RST 0x04u
#define TCP_PSH 0x08u
#define TCP_ACK 0x10u
#define TCP_URG 0x20u

struct tcp_hdr {
	uint16_t src_port;
	uint16_t dst_port;
	uint32_t seq;
	uint32_t ack;
	uint8_t data_off; /**< (header_len / 4) << 4.                  */
	uint8_t flags;    /**< TCP_* flag bits.                        */
	uint16_t window;
	uint16_t chksum;
	uint16_t urg_ptr;
} __attribute__((packed));

#ifdef __cplusplus
}
#endif

#endif /* NET_PROT_H */

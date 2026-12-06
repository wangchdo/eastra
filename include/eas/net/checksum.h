/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Internet checksum (RFC 1071)
 *
 * Provides the one's-complement sum used by IP, ICMP, TCP, and UDP
 * headers.  The checksum is computed as:
 *
 *   1. Sum all 16-bit words (odd trailing byte is zero-padded).
 *   2. Fold any carry above 16 bits back into the low 16 bits.
 *   3. Take the one's complement.
 *
 * For TCP and UDP, the checksum includes a 12-byte pseudo-header
 * (source IP, destination IP, protocol, length) prepended to the
 * segment data.
 */

#ifndef NET_CHECKSUM_H
#define NET_CHECKSUM_H

#include <stdbool.h>
#include <stdint.h>

#include <eas/net/nbuf.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Compute the Internet checksum over a contiguous buffer.
 *
 * @param data  Start of data.
 * @param len   Length in bytes.
 * @return Checksum value (inverted, ready for the header field).
 */
uint16_t net_chksum(const void *data, uint16_t len);

/**
 * @brief Compute the IP header checksum.
 *
 * Convenience wrapper that returns the inverted checksum for direct
 * placement into the IP header's @c checksum field.
 *
 * @param ip_hdr  Pointer to the IP header.
 * @param len     IP header length in bytes (typically 20).
 * @return Checksum value.
 */
uint16_t net_chksum_ip(const void *ip_hdr, uint16_t len);

/**
 * @brief Compute the TCP checksum (with pseudo-header) over an nbuf.
 *
 * @param nb        nbuf whose data starts at the TCP header.
 * @param src_ip    Source IPv4 address in network byte order.
 * @param dst_ip    Destination IPv4 address in network byte order.
 * @param tcp_len   Total TCP segment length (header + data).
 * @return Checksum value (inverted).
 */
uint16_t net_chksum_tcp(const struct nbuf *nb, uint32_t src_ip, uint32_t dst_ip, uint16_t tcp_len);

/**
 * @brief Compute the UDP checksum (with pseudo-header) over an nbuf.
 *
 * @param nb        nbuf whose data starts at the UDP header.
 * @param src_ip    Source IPv4 address in network byte order.
 * @param dst_ip    Destination IPv4 address in network byte order.
 * @param udp_len   Total UDP segment length (header + data).
 * @return Checksum value (inverted); 0xFFFF if the computed value is 0
 *         (per RFC 768, a 0x0000 checksum is transmitted as 0xFFFF).
 */
uint16_t net_chksum_udp(const struct nbuf *nb, uint32_t src_ip, uint32_t dst_ip, uint16_t udp_len);

/**
 * @brief Verify a received UDP checksum (fold-to-zero test).
 *
 * Sums the pseudo-header and the whole datagram -- checksum field
 * included -- and checks the fold: 0xFFFF means valid.  Distinct from
 * @c net_chksum_udp, which computes a field value for transmission
 * (checksum still zero) and applies the RFC 768 0 -> 0xFFFF remap.
 *
 * @param nb        nbuf whose data starts at the UDP header.
 * @param src_ip    Source IPv4 address in network byte order.
 * @param dst_ip    Destination IPv4 address in network byte order.
 * @param udp_len   Total UDP segment length (header + data).
 * @return true when the datagram's checksum is valid.
 */
bool net_chksum_udp_verify(const struct nbuf *nb, uint32_t src_ip, uint32_t dst_ip,
			   uint16_t udp_len);

#ifdef __cplusplus
}
#endif

#endif /* NET_CHECKSUM_H */

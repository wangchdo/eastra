/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief ICMP (Internet Control Message Protocol) layer
 *
 * The receive path answers echo requests (the server half of ping)
 * and reports unknown IP protocols.  This header exposes the client
 * half: sending echo requests and collecting the matching replies,
 * enough to build a ping utility.  One ping at a time: replies are
 * latched per identifier/sequence pair and consumed by take().
 */

#ifndef NET_ICMP_H
#define NET_ICMP_H

#include <stdbool.h>
#include <stdint.h>

#include <eas/net/err.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Send one ICMP echo request.
 *
 * @param dst_ip Destination address (network byte order).
 * @param id     Echo identifier (host byte order); pair with @p seq.
 * @param seq    Echo sequence number (host byte order).
 * @return NET_ERR_OK when the request went to the link layer.
 */
net_err_t icmp_echo_request(uint32_t dst_ip, uint16_t id, uint16_t seq);

/**
 * @brief Consume the latched echo reply matching @p id/@p seq.
 *
 * Replies arrive in net-thread context and are latched there; poll
 * this from the pinging thread.  A new reply for a different
 * sequence overwrites a stale one (single outstanding ping).
 *
 * @param id      Echo identifier to match (host byte order).
 * @param seq     Echo sequence number to match (host byte order).
 * @param src_ip  Set to the replier's address (may be NULL).
 * @return true when a matching reply was pending.
 */
bool icmp_echo_reply_take(uint16_t id, uint16_t seq, uint32_t *src_ip);

#ifdef __cplusplus
}
#endif

#endif /* NET_ICMP_H */

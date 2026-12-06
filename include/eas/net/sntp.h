/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief SNTP client (RFC 4330)
 */

#ifndef SNTP_H
#define SNTP_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief One SNTP query against @p server.
 *
 * Sends a single 48-byte SNTPv4 request over UDP and waits (up to
 * ~3 s, blocking) for the server's reply; the transmit timestamp is
 * returned as seconds since 1970.  Server choice, port and retry
 * policy stay with the application -- this is the protocol, not the
 * deployment.
 *
 * @param server  Dotted-quad server address ("a.b.c.d").
 * @param port    Server UDP port (0 selects the standard 123).
 * @param utc_out Set to the server's UTC time (seconds since 1970).
 *
 * @return true when a valid server reply was processed.
 */
bool sntp_query(const char *server, uint16_t port, unsigned int *utc_out);

#ifdef __cplusplus
}
#endif

#endif /* SNTP_H */

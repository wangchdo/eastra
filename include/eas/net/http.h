/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief HTTP client (HTTP/1.0, GET) over the BSD socket layer
 */

#ifndef EAS_NET_HTTP_H
#define EAS_NET_HTTP_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** One HTTP response: status line parsed, body pointers set. */
struct eas_http_response {
	uint16_t status;   /**< HTTP status code (200, 404, ...).     */
	uint16_t redirect; /**< 301/302 target port when redirecting. */
	const char *body;  /**< Response body (inside the caller's buffer). */
	size_t body_len;   /**< Body byte count.                      */
};

/**
 * @brief Blocking HTTP GET (HTTP/1.0, Connection: close).
 *
 * Parses @p url (http://host[:port]/path), resolves the host,
 * connects, sends one GET, reads the whole response into @p body,
 * and separates headers from body.  The body is NOT
 * NUL-terminated; use @c body_len.
 *
 * HTTP/1.0 means no chunked encoding and no keep-alive: the server
 * closes after sending, which bounds the read.  Redirects (301/302)
 * are reported, not followed.
 *
 * @param url      Full URL ("http://host[:port]/path").
 * @param body     Caller-provided buffer for the raw response.
 * @param body_cap Buffer capacity.
 * @param resp     Parsed response info (may be NULL to ignore).
 *
 * @return 0 when a complete HTTP response arrived (including
 *         4xx/5xx); -1 on transport failure (DNS, connect,
 *         timeout, buffer too small for the headers).
 */
int eas_http_get(const char *url, char *body, size_t body_cap, struct eas_http_response *resp);

#ifdef __cplusplus
}
#endif

#endif /* EAS_NET_HTTP_H */

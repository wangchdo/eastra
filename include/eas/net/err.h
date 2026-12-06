/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Network stack error codes
 *
 * Internal error type used throughout the network stack.  These are
 * mapped to errno values at the socket API boundary so that callers
 * see familiar POSIX-style negative errno returns.
 *
 * The convention mirrors lwIP: a small signed enum with ERR_OK == 0
 * and negative values for failures.  Keeping it separate from errno
 * lets protocol-internal code distinguish "no route" from "bad arg"
 * without overloading errno.
 */

#ifndef NET_ERR_H
#define NET_ERR_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
	NET_ERR_OK = 0,          /**< No error, operation succeeded.    */
	NET_ERR_MEM = -1,        /**< Out of memory.                    */
	NET_ERR_BUF = -2,        /**< Buffer error (too small / empty). */
	NET_ERR_TIMEOUT = -3,    /**< Operation timed out.              */
	NET_ERR_RTE = -4,        /**< Routing problem, no route.        */
	NET_ERR_INPROGRESS = -5, /**< Operation in progress.            */
	NET_ERR_VAL = -6,        /**< Illegal value.                    */
	NET_ERR_WOULDBLOCK = -7, /**< Operation would block.            */
	NET_ERR_USE = -8,        /**< Address already in use.           */
	NET_ERR_ALREADY = -9,    /**< Connection already in progress.   */
	NET_ERR_ISCONN = -10,    /**< Already connected.                */
	NET_ERR_CONN = -11,      /**< Not connected.                    */
	NET_ERR_IF = -12,        /**< Low-level interface error.        */
	NET_ERR_ABRT = -13,      /**< Connection aborted.               */
	NET_ERR_RST = -14,       /**< Connection reset.                 */
	NET_ERR_CLSD = -15,      /**< Connection closed.                */
	NET_ERR_ARG = -16        /**< Illegal argument.                 */
} net_err_t;

/**
 * @brief Map an internal net error to a negative errno value.
 */
int net_err_to_errno(net_err_t err);

#ifdef __cplusplus
}
#endif

#endif /* NET_ERR_H */

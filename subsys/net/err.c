/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Network error code to errno mapping
 */

#include <errno.h>

#include <eas/net/err.h>

int net_err_to_errno(net_err_t err)
{
	switch (err) {
		case NET_ERR_OK:
			return 0;
		case NET_ERR_MEM:
			return -ENOMEM;
		case NET_ERR_BUF:
			return -EMSGSIZE; /* header/headroom did not fit */
		case NET_ERR_TIMEOUT:
			return -ETIMEDOUT;
		case NET_ERR_RTE:
			return -EHOSTUNREACH;
		case NET_ERR_INPROGRESS:
			return -EINPROGRESS;
		case NET_ERR_VAL:
		case NET_ERR_ARG:
			return -EINVAL;
		case NET_ERR_WOULDBLOCK:
			return -EAGAIN;
		case NET_ERR_USE:
			return -EADDRINUSE;
		case NET_ERR_ALREADY:
			return -EALREADY;
		case NET_ERR_ISCONN:
			return -EISCONN;
		case NET_ERR_CONN:
			return -ENOTCONN;
		case NET_ERR_IF:
			return -EIO;
		case NET_ERR_ABRT:
			return -ECONNABORTED;
		case NET_ERR_RST:
			return -ECONNRESET;
		case NET_ERR_CLSD:
			return -EPIPE;
		default:
			return -EIO;
	}
}

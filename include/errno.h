/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Minimal errno definitions
 *
 * The bare-metal riscv64-unknown-elf toolchain has no libc headers, so
 * we provide just the errno constants the kernel uses.  On hosted
 * builds (host tests) the system <errno.h> is preferred via the
 * __has_include guard below.
 */

#ifndef EAS_ERRNO_H
#define EAS_ERRNO_H

#ifndef __ASSEMBLER__

#if defined(__has_include_next)
#if __has_include_next(<errno.h>)
#include_next <errno.h>
#endif
#endif

#ifndef EINVAL
#define EINVAL 22
#endif

#ifndef ENOMEM
#define ENOMEM 12
#endif

#ifndef ENOSPC
#define ENOSPC 28
#endif

#ifndef ETIMEDOUT
#define ETIMEDOUT 110
#endif

#ifndef ENOSYS
#define ENOSYS 38
#endif

#ifndef ENOTSUP
#define ENOTSUP 95
#endif

#ifndef EBUSY
#define EBUSY 16
#endif

#ifndef EIO
#define EIO 5
#endif

#ifndef EAGAIN
#define EAGAIN 11
#endif

#ifndef ENETDOWN
#define ENETDOWN 100
#endif

#ifndef ECONNABORTED
#define ECONNABORTED 103
#endif

#ifndef ECONNRESET
#define ECONNRESET 104
#endif

#ifndef ENOTCONN
#define ENOTCONN 107
#endif

#ifndef ESHUTDOWN
#define ESHUTDOWN 108
#endif

#ifndef ECONNREFUSED
#define ECONNREFUSED 111
#endif

#ifndef EHOSTDOWN
#define EHOSTDOWN 112
#endif

#ifndef EHOSTUNREACH
#define EHOSTUNREACH 113
#endif

#ifndef EINPROGRESS
#define EINPROGRESS 115
#endif

#ifndef EALREADY
#define EALREADY 114
#endif

#ifndef EDESTADDRREQ
#define EDESTADDRREQ 89
#endif

#ifndef EMSGSIZE
#define EMSGSIZE 90
#endif

#ifndef EADDRINUSE
#define EADDRINUSE 98
#endif

#ifndef EISCONN
#define EISCONN 106
#endif

#ifndef EPIPE
#define EPIPE 32
#endif

#endif /* __ASSEMBLER__ */

#endif /* EAS_ERRNO_H */

/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Syscall shim for the toolchain-provided libc
 *
 * newlib/picolibc call back into the embedding system for I/O,
 * heap growth and process lifecycle.  The mappings:
 *
 *   _write -> console_write() (stdout/stderr, the kernel console)
 *   _sbrk  -> a small private arena (CONFIG_LIBC_SBRK_SIZE); the
 *             kernel's real heap is the TLSF one behind
 *             eas_malloc(), which libc internals never touch
 *   everything else -> -1 with a suitable errno (no filesystem,
 *             no processes on a bare-metal kernel)
 *
 * Reentrancy: newlib threads its state through _impure_ptr; the
 * kernel does not switch it per thread, so libc state (errno
 * aside) must only be used from one thread at a time -- the
 * current call sites (boot-time string helpers, the studio
 * worker) satisfy that.
 */

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/stat.h>
#include <sys/types.h>

#include <eas/config.h>
#include <eas/console.h>
#include <eas/arch.h>

/* Link-time existence proof for unreachable-but-referenced
 * lifecycle calls: hanging mirrors the kernel's own abort path
 * (there is nowhere to return to). */
static __attribute__((noreturn)) void hang(void)
{
	for (;;)
		arch_cpu_idle();
}

int _write(int fd, const void *buf, size_t len)
{
	if (fd != 1 && fd != 2) {
		errno = EBADF;
		return -1;
	}
	return (int)console_write((void *)buf, len);
}

int _read(int fd, void *buf, size_t len)
{
	(void)fd;
	(void)buf;
	(void)len;
	errno = ENOSYS;
	return -1;
}

int _close(int fd)
{
	(void)fd;
	errno = EBADF;
	return -1;
}

off_t _lseek(int fd, off_t off, int whence)
{
	(void)fd;
	(void)off;
	(void)whence;
	errno = ESPIPE;
	return -1;
}

int _fstat(int fd, struct stat *st)
{
	(void)fd;
	st->st_mode = S_IFCHR;
	return 0;
}

int _isatty(int fd)
{
	(void)fd;
	return 1;
}

void _exit(int status)
{
	(void)status;
	hang();
}

int _kill(int pid, int sig)
{
	(void)pid;
	(void)sig;
	errno = ENOSYS;
	return -1;
}

pid_t _getpid(void)
{
	return 1;
}

/* The libc allocator's heap.  Aligned for the widest type newlib
 * fetches through this path; sized by Kconfig (small -- kernel
 * code allocates through eas_malloc instead). */
static uint8_t sbrk_arena[CONFIG_LIBC_SBRK_SIZE] __attribute__((aligned(8)));

void *_sbrk(ptrdiff_t incr)
{
	static uint8_t *brk;
	uint8_t *prev;

	if (brk == NULL)
		brk = sbrk_arena;
	prev = brk;
	if (brk + incr > sbrk_arena + sizeof(sbrk_arena) || brk + incr < sbrk_arena) {
		errno = ENOMEM;
		return (void *)-1;
	}
	brk += incr;
	return prev;
}

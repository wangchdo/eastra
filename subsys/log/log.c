/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Structured logging core: ring, drain thread, console backend
 *
 * Every accepted message is formatted at the call site into a small
 * stack buffer and copied into a byte ring under an IRQ lock; a
 * low-priority drain thread (woken by a counting semaphore) writes
 * complete messages to the backend.  The emitting context never
 * blocks and never takes the console lock: logging from an ISR or a
 * workqueue callback is safe, and a flooding module degrades to
 * dropped-and-counted messages instead of back-pressure.
 *
 * Ring entry layout (byte-packed, whole entries only):
 *
 *   +0  u32 tick            eas_tick_get() at enqueue
 *   +4  u8  level
 *   +5  u8  text_len
 *   +6  u16 reserved
 *   +8  module-name pointer (pointer-width, stable static storage)
 *   text[text_len] follows the header
 *
 * Output format (console backend):
 *
 *   [    3.142] <W> gt9: bus wedged, resetting controller
 */

#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <eas/arch.h>
#include <eas/clock.h>
#include <eas/compiler.h>
#include <eas/config.h>
#include <eas/console.h>
#include <eas/init.h>
#include <eas/kernel.h>
#include <eas/log.h>
#include <eas/semaphore.h>
#include <eas/shell.h>
#include <eas/sys/printk.h>
#include <eas/thread.h>

/* ---------------- module registry (for "log list") -------------------- */

struct log_mod_node {
	struct eas_log_module *mod;
	struct log_mod_node *next;
};

static struct log_mod_node *g_log_mods;

/** First-use registration: called with the IRQ lock held. */
static void module_register(struct eas_log_module *mod)
{
	for (struct log_mod_node *n = g_log_mods; n; n = n->next) {
		if (n->mod == mod)
			return;
	}
	/* Static pool: modules are few and registration is
	 * write-once; the pool is sized generously and simply
	 * refuses extras (their logging still works, they just do
	 * not show up in "log list"). */
	static struct log_mod_node pool[CONFIG_LOG_MAX_MODULES];
	static unsigned int used;

	if (used >= sizeof(pool) / sizeof(pool[0]))
		return;
	pool[used].mod = mod;
	pool[used].next = g_log_mods;
	g_log_mods = &pool[used];
	used++;
}

/* ---------------- ring ------------------------------------------------ */

/* 4-byte tick, level, len, 2 pad, then the module-name pointer:
 * the size must follow the pointer width (16 bytes on 64-bit
 * targets -- a fixed 12 overran the header buffer there). */
#define HEADER_BYTES (8u + sizeof(const char *))

struct log_ring {
	uint8_t buf[CONFIG_LOG_BUFFER_SIZE];
	volatile unsigned int head;
	volatile unsigned int tail;
	volatile unsigned int dropped;
};

static struct log_ring g_log_ring EAS_EXT_RAM;
static struct eas_sem g_log_drain_sem;
static struct eas_thread g_log_thread;
static char g_log_stack[CONFIG_LOG_THREAD_STACK];

/* EAS_EXT_RAM placement is NOLOAD (never cleared at boot), so the
 * ring's indices zero lazily on the first emit -- which may happen
 * as early as dt_init_early's driver logs, long before any init
 * hook could run.  .bss boards pay one flag test per emit. */
static bool g_log_ring_ready;

static void ring_ensure_ready(void)
{
	if (!g_log_ring_ready) {
		g_log_ring.head = 0;
		g_log_ring.tail = 0;
		g_log_ring.dropped = 0;
		g_log_ring_ready = true;
	}
}

/** Drain-side line assembly buffer (drain thread only). */
static char g_line_scratch[CONFIG_LOG_MAX_LINE + 64];

static unsigned int ring_used(void)
{
	unsigned int head = g_log_ring.head;
	unsigned int tail = g_log_ring.tail;

	return head >= tail ? head - tail : sizeof(g_log_ring.buf) - tail + head;
}

static unsigned int ring_free(void)
{
	/* One byte stays unused so head == tail means empty. */
	return sizeof(g_log_ring.buf) - 1u - ring_used();
}

static void ring_put(unsigned int pos, const void *data, unsigned int len)
{
	for (unsigned int i = 0; i < len; i++)
		g_log_ring.buf[(pos + i) % sizeof(g_log_ring.buf)] = ((const uint8_t *)data)[i];
}

static void ring_get(unsigned int pos, void *data, unsigned int len)
{
	for (unsigned int i = 0; i < len; i++)
		((uint8_t *)data)[i] = g_log_ring.buf[(pos + i) % sizeof(g_log_ring.buf)];
}

/* ---------------- mini formatter --------------------------------------
 *
 * Minimal printf for the log path: %c %s %p %% and %d/%i/%u/%x/%X
 * with h/hh/l/ll/z length modifiers.  The minimal libc has no
 * vsnprintf, and printk's emitter writes straight to the console;
 * the log path needs a bounded, buffer-directed formatter.
 * --------------------------------------------------------------------- */

struct fmt_out {
	char *buf;
	size_t cap;
	size_t len;
	bool overflow;
};

static void fmt_putc(struct fmt_out *o, char c)
{
	if (o->len + 1 < o->cap)
		o->buf[o->len++] = c;
	else
		o->overflow = true;
}

static void fmt_pad(struct fmt_out *o, int width, int len, bool zero_pad)
{
	for (int p = len; p < width; p++)
		fmt_putc(o, zero_pad ? '0' : ' ');
}

static void fmt_puts(struct fmt_out *o, const char *s, int width, bool left)
{
	if (s == NULL)
		s = "(null)";
	size_t len = 0;

	while (s[len])
		len++;
	if (!left)
		fmt_pad(o, width, (int)len, false);
	while (*s)
		fmt_putc(o, *s++);
	if (left)
		fmt_pad(o, width, (int)len, false);
}

static void fmt_uint(struct fmt_out *o, uint64_t v, unsigned int base, bool upper, int width,
		     bool zero_pad)
{
	char tmp[24];
	int n = 0;
	const char *digits = upper ? "0123456789ABCDEF" : "0123456789abcdef";

	do {
		tmp[n++] = digits[v % base];
		v /= base;
	} while (v != 0 && n < (int)sizeof(tmp));
	fmt_pad(o, width, n, zero_pad);
	while (n > 0)
		fmt_putc(o, tmp[--n]);
}

static int log_vformat(char *out, size_t outsz, const char *fmt, va_list ap)
{
	struct fmt_out o = {.buf = out, .cap = outsz};

	for (const char *f = fmt; *f; f++) {
		if (*f != '%') {
			fmt_putc(&o, *f);
			continue;
		}
		f++;
		if (*f == '%') {
			fmt_putc(&o, '%');
			continue;
		}
		if (*f == '\0')
			break;

		/* flags ('-' left-align, '0' zero-pad) and width */
		bool left = false;
		bool zero_pad = false;

		while (*f == '-' || *f == '0') {
			if (*f == '-')
				left = true;
			else
				zero_pad = true;
			f++;
		}
		int width = 0;

		while (*f >= '0' && *f <= '9') {
			width = width * 10 + (*f - '0');
			f++;
		}

		/* length modifier */
		enum {
			LEN_INT,
			LEN_LONG,
			LEN_LONG_LONG,
			LEN_SIZE_T,
			LEN_HALF,
		} lenmod = LEN_INT;

		if (f[0] == 'z') {
			lenmod = LEN_SIZE_T;
			f++;
		} else if (f[0] == 'l') {
			f++;
			if (f[0] == 'l') {
				lenmod = LEN_LONG_LONG;
				f++;
			} else {
				lenmod = LEN_LONG;
			}
		} else if (f[0] == 'h') {
			f++;
			if (f[0] == 'h')
				f++;
		}

		switch (*f) {
			case 'c':
				fmt_putc(&o, (char)va_arg(ap, int));
				break;
			case 's':
				fmt_puts(&o, va_arg(ap, const char *), left ? -width : width, left);
				break;
			case 'p':
				fmt_puts(&o, "0x", 0, false);
				fmt_uint(&o, (uintptr_t)va_arg(ap, void *), 16, false, width,
					 zero_pad);
				break;
			case 'd':
			case 'i': {
				int64_t v;

				switch (lenmod) {
					case LEN_LONG_LONG:
						v = (int64_t)va_arg(ap, long long);
						break;
					case LEN_SIZE_T:
						v = (int64_t)va_arg(ap, size_t);
						break;
					case LEN_LONG:
						v = (int64_t)va_arg(ap, long);
						break;
					default:
						v = (int64_t)va_arg(ap, int);
						break;
				}
				if (v < 0) {
					fmt_putc(&o, '-');
					fmt_uint(&o, (uint64_t)(-v), 10, false, left ? 0 : width,
						 zero_pad);
				} else {
					fmt_uint(&o, (uint64_t)v, 10, false, width, zero_pad);
				}
				break;
			}
			case 'u':
			case 'x':
			case 'X': {
				unsigned int base = (*f == 'u') ? 10u : 16u;
				uint64_t v;

				switch (lenmod) {
					case LEN_LONG_LONG:
						v = (uint64_t)va_arg(ap, unsigned long long);
						break;
					case LEN_SIZE_T:
						v = (uint64_t)va_arg(ap, size_t);
						break;
					case LEN_LONG:
						v = (uint64_t)va_arg(ap, unsigned long);
						break;
					default:
						v = (uint64_t)va_arg(ap, unsigned int);
						break;
				}
				fmt_uint(&o, v, base, *f == 'X', width, zero_pad);
				break;
			}
			default:
				fmt_putc(&o, '%');
				fmt_putc(&o, *f);
				break;
		}
	}
	out[o.len] = '\0';
	return o.overflow ? -(int)outsz : (int)o.len;
}

/* ---------------- emit ------------------------------------------------ */

void eas_log_emit(struct eas_log_module *mod, unsigned int level, const char *fmt, ...)
{
	char text[CONFIG_LOG_MAX_LINE];
	va_list ap;
	int len;

	va_start(ap, fmt);
	len = log_vformat(text, sizeof(text), fmt, ap);
	va_end(ap);
	if (len < 0)
		len = (int)sizeof(text) - 1;

	unsigned int key = eas_enter_critical();

	ring_ensure_ready();
	module_register(mod);

	unsigned int need = HEADER_BYTES + (unsigned int)len;

	if (ring_free() < need) {
		g_log_ring.dropped++;
		eas_exit_critical(key);
		return;
	}

	uint32_t tick = (uint32_t)eas_tick_get();
	uint8_t hdr[HEADER_BYTES] = {
		(uint8_t)tick,
		(uint8_t)(tick >> 8),
		(uint8_t)(tick >> 16),
		(uint8_t)(tick >> 24),
		(uint8_t)level,
		(uint8_t)len,
		0,
		0,
	};

	/* The module-name pointer rides the header as two bytes of
	 * padding + a 4-byte pointer field.  memcpy instead of a
	 * direct punning store: newer GCCs diagnose the latter as an
	 * out-of-bounds array subscript (-Warray-bounds). */
	memcpy(&hdr[8], &mod->name, sizeof(mod->name));

	ring_put(g_log_ring.head, hdr, HEADER_BYTES);
	ring_put((g_log_ring.head + HEADER_BYTES) % sizeof(g_log_ring.buf), text,
		 (unsigned int)len);
	g_log_ring.head = (g_log_ring.head + need) % sizeof(g_log_ring.buf);
	eas_exit_critical(key);

	eas_sem_give(&g_log_drain_sem);
}

/* ---------------- backend + drain thread ------------------------------ */

/** Wire-synchronous line output.  printk writes through
 *  uart_poll_send (arch_putc) while console_write merely queues
 *  into the TX ring -- the ISR drains that ring on its own
 *  schedule, so a locked ring-insert can still interleave with a
 *  locked polled write ON THE WIRE.  The line lock therefore
 *  only serializes properly if both paths write the wire
 *  synchronously; the drain thread polls its bytes out under
 *  the lock, exactly like printk does. */
static void emit_line_polled(const char *s, unsigned int len)
{
	console_line_lock();
	for (unsigned int i = 0; i < len; i++)
		arch_putc(s[i]);
	console_line_unlock();
}

static char level_char(unsigned int level)
{
	switch (level) {
		case EAS_LOG_LEVEL_ERR:
			return 'E';
		case EAS_LOG_LEVEL_WRN:
			return 'W';
		case EAS_LOG_LEVEL_INF:
			return 'I';
		case EAS_LOG_LEVEL_DBG:
			return 'D';
		default:
			return '?';
	}
}

static void backend_uint(struct fmt_out *o, unsigned int v)
{
	char num[10];
	int n = 0;

	do {
		num[n++] = (char)('0' + v % 10u);
		v /= 10u;
	} while (v && n < (int)sizeof(num));
	while (n > 0)
		fmt_putc(o, num[--n]);
}

static void drain_one(void)
{
	uint8_t hdr[HEADER_BYTES];
	char text[CONFIG_LOG_MAX_LINE];

	ring_get(g_log_ring.tail, hdr, HEADER_BYTES);
	{
		unsigned int len = hdr[5];
		uint32_t tick = (uint32_t)hdr[0] | ((uint32_t)hdr[1] << 8) |
				((uint32_t)hdr[2] << 16) | ((uint32_t)hdr[3] << 24);
		/* memcpy read matching the emit-side store (see
		 * eas_log_emit): avoids the type-punned pointer load
		 * newer GCCs diagnose (-Warray-bounds). */
		const char *mod;
		memcpy(&mod, &hdr[8], sizeof(mod));

		ring_get((g_log_ring.tail + HEADER_BYTES) % sizeof(g_log_ring.buf), text, len);

		unsigned int key = eas_enter_critical();

		g_log_ring.tail = (g_log_ring.tail + HEADER_BYTES + len) % sizeof(g_log_ring.buf);
		eas_exit_critical(key);

		/* Build the whole line, then write it to the wire
		 * synchronously under the line lock (poll, like
		 * printk -- see emit_line_polled). */
		struct fmt_out o = {
			.buf = g_line_scratch,
			.cap = sizeof(g_line_scratch),
		};

		fmt_putc(&o, '[');
		backend_uint(&o, tick / CONFIG_TICKS_PER_SEC);
		fmt_putc(&o, '.');
		fmt_putc(&o, (char)('0' + (tick % 1000u) / 100u));
		fmt_putc(&o, (char)('0' + (tick % 100u) / 10u));
		fmt_putc(&o, (char)('0' + tick % 10u));
		fmt_putc(&o, ']');
		fmt_putc(&o, ' ');
		fmt_putc(&o, '<');
		fmt_putc(&o, level_char(hdr[4]));
		fmt_putc(&o, '>');
		fmt_putc(&o, ' ');
		fmt_puts(&o, mod, 0, false);
		fmt_puts(&o, ": ", 0, false);
		for (unsigned int i = 0; i < len; i++)
			fmt_putc(&o, text[i]);
		fmt_puts(&o, "\r\n", 0, false);
		emit_line_polled(g_line_scratch, (unsigned int)o.len);
	}
}

static void drain_all(void)
{
	for (;;) {
		unsigned int key = eas_enter_critical();
		unsigned int used = ring_used();
		unsigned int dropped = g_log_ring.dropped;

		g_log_ring.dropped = 0;
		eas_exit_critical(key);

		if (dropped != 0) {
			struct fmt_out o = {
				.buf = g_line_scratch,
				.cap = sizeof(g_line_scratch),
			};

			fmt_puts(&o, "log: ", 0, false);
			backend_uint(&o, dropped);
			fmt_puts(&o, " message(s) dropped\r\n", 0, false);
			emit_line_polled(g_line_scratch, (unsigned int)o.len);
		}
		if (used == 0)
			return;
		drain_one();
	}
}

static void log_thread_entry(void *arg)
{
	(void)arg;
	for (;;) {
		eas_sem_take(&g_log_drain_sem, EAS_SEM_WAIT_FOREVER);
		drain_all();
	}
}

/* ---------------- level control ---------------------------------------- */

int eas_log_level_parse(const char *name)
{
	static const struct {
		const char *name;
		int level;
	} names[] = {
		{"off", EAS_LOG_LEVEL_OFF}, {"0", EAS_LOG_LEVEL_OFF},   {"err", EAS_LOG_LEVEL_ERR},
		{"1", EAS_LOG_LEVEL_ERR},   {"wrn", EAS_LOG_LEVEL_WRN}, {"2", EAS_LOG_LEVEL_WRN},
		{"inf", EAS_LOG_LEVEL_INF}, {"3", EAS_LOG_LEVEL_INF},   {"dbg", EAS_LOG_LEVEL_DBG},
		{"4", EAS_LOG_LEVEL_DBG},
	};

	for (unsigned int i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
		const char *a = name;
		const char *b = names[i].name;

		while (*a == *b && *a) {
			a++;
			b++;
		}
		if (*a == '\0' && *b == '\0')
			return names[i].level;
	}
	return -1;
}

static const char *level_name(unsigned int level)
{
	switch (level) {
		case EAS_LOG_LEVEL_OFF:
			return "off";
		case EAS_LOG_LEVEL_ERR:
			return "err";
		case EAS_LOG_LEVEL_WRN:
			return "wrn";
		case EAS_LOG_LEVEL_INF:
			return "inf";
		case EAS_LOG_LEVEL_DBG:
			return "dbg";
		default:
			return "?";
	}
}

static int str_eq(const char *a, const char *b)
{
	while (*a == *b && *a) {
		a++;
		b++;
	}
	return *a == '\0' && *b == '\0';
}

/* ---------------- shell command ---------------------------------------- */

static void log_cmd(struct eas_shell_cmd *self, uint32_t argc, char *argv[])
{
	(void)self;

	if (argc >= 2 && str_eq(argv[1], "list")) {
		printk("module        run  max\n");
		for (struct log_mod_node *n = g_log_mods; n; n = n->next)
			printk("%-12s %4s %4s\n", n->mod->name, level_name(n->mod->runtime_level),
			       level_name(n->mod->compile_level));
		return;
	}
	if (argc >= 4 && str_eq(argv[1], "level")) {
		int level = eas_log_level_parse(argv[3]);

		if (level < 0) {
			printk("log: bad level '%s'\n", argv[3]);
			return;
		}
		unsigned int set = 0;

		for (struct log_mod_node *n = g_log_mods; n; n = n->next) {
			if (!str_eq(argv[2], "all") && !str_eq(argv[2], n->mod->name))
				continue;
			/* Runtime filtering can only narrow, never
			 * widen past the compile-time ceiling. */
			n->mod->runtime_level = (level <= n->mod->compile_level)
							? (unsigned char)level
							: n->mod->compile_level;
			set++;
		}
		printk("log: %u module(s) set to %s\n", set, level_name((unsigned)level));
		return;
	}
	if (argc >= 2 && str_eq(argv[1], "stats")) {
		printk("log: ring %u/%u used, %u dropped\n", ring_used(),
		       (unsigned)sizeof(g_log_ring.buf), g_log_ring.dropped);
		return;
	}
	printk("usage: log list | log level <module|all> <off|err|wrn|inf|dbg> | log stats\n");
}

EAS_SHELL_CMD_ADD(log, log_cmd, "log: logging control (list/level/stats)");

/* ---------------- init -------------------------------------------------- */

int eas_log_init(void)
{
	static bool inited;

	if (inited)
		return 0;
	inited = true;
	eas_sem_init(&g_log_drain_sem, 0, UINT32_MAX);
	if (eas_thread_create(&g_log_thread, "log", 8, g_log_stack, sizeof(g_log_stack),
			      log_thread_entry, NULL) == NULL)
		return -1;
	return 0;
}

/* SYSTEM-level auto-start (prio 5, before the shell at 10): the
 * drain thread owns the console output path.  Entries logged
 * before this point sit in the ring and flush once the thread
 * runs; before, the shell started this through an extern -- which
 * also left SHELL=n builds without a drain thread at all.  The
 * idempotence above keeps a manual call harmless. */
EAS_SYS_INIT(eas_log_init, SYSTEM, 5);

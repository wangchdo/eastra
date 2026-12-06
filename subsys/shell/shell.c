/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Command-line shell task
 *
 * Reads a line one byte at a time (via console_read) so the shell can
 * echo each character and handle backspace, then splits the line on
 * whitespace and looks up the first token in the linker-collected
 * command table.  The table is delimited by the symbols
 * @c __eas_shell_cmd_start__ / @c __eas_shell_cmd_end__ defined in the
 * board linker script.
 *
 * With CONFIG_SHELL_HISTORY, the up/down arrow keys (VT100 ESC[A /
 * ESC[B) walk the remembered command lines -- see history.c for the
 * storage side; this file owns the escape-sequence parsing and the
 * line redraw.
 */

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <eas/config.h>
#include <eas/arch.h>
#include <eas/console.h>
#include <eas/init.h>
#include <eas/thread.h>
#include <eas/sys/printk.h>

#include <eas/shell.h>

#include "history.h"

#define EAS_SHELL_STACK_SIZE CONFIG_SHELL_STACK_SIZE
#define EAS_SHELL_MAX_ARGC   10

extern const struct eas_shell_cmd __eas_shell_cmd_start__[];
extern const struct eas_shell_cmd __eas_shell_cmd_end__[];

static struct eas_thread eas_shell_thread;
static char eas_shell_stack[EAS_SHELL_STACK_SIZE];

static inline int shell_read(char *buf, int size)
{
	return console_read(buf, size);
}

/* Echo a single character back to the console. */
static inline void shell_echo(char c)
{
	arch_putc(c);
}

/*
 * Read one line into @p buf (NUL-terminated), echoing characters as
 * they arrive.  Stops at CR or LF.  Supports backspace / DEL to rub
 * out the last character, and -- with CONFIG_SHELL_HISTORY -- the
 * up/down arrow keys to walk the command history.
 *
 * @return the line length (>= 0, excluding the NUL); a negative
 *         value signals EOF / read error and tells the caller to stop.
 */
#ifdef CONFIG_SHELL_HISTORY
/* Rub out the on-screen line, then print @p s as the new one. */
static void line_replace(char *buf, int *len, const char *s)
{
	while (*len > 0) {
		shell_echo(0x08);
		shell_echo(' ');
		shell_echo(0x08);
		(*len)--;
	}
	while (*len < EAS_SHELL_CMDLINE_SIZE - 1 && s[*len] != '\0') {
		buf[*len] = s[*len];
		shell_echo(s[*len]);
		(*len)++;
	}
	buf[*len] = '\0';
}

/* Read one byte, waiting briefly: arrow keys arrive as back-to-back
 * escape-sequence bytes, but a lone ESC press must not wedge the
 * shell, so give up after ~20 ms. */
static int shell_read_soon(char *c)
{
	int waited = 0;

	while (shell_read(c, 1) == 0) {
		if (++waited > 20)
			return 0;
		eas_thread_sleep(1);
	}
	return 1;
}
#endif /* CONFIG_SHELL_HISTORY */

static int shell_get_cmdline(char *buf, int size)
{
	int len = 0;

	printk("$ ");

	while (len < size - 1) {
		char c;
		int n = shell_read(&c, 1);
		if (n < 0)
			return -1;
		if (n == 0)
			continue;

		if (c == '\r' || c == '\n') {
			shell_echo('\n');
			shell_echo('\r');
#ifdef CONFIG_SHELL_HISTORY
			shell_history_add(buf);
#endif
			break;
		}

		if (c == 0x08 || c == 0x7f) {
			/* Backspace (BS) or Delete (DEL). */
			if (len > 0) {
				len--;
				/* VT100: move left, overwrite with space, move left. */
				shell_echo(0x08);
				shell_echo(' ');
				shell_echo(0x08);
			}
			continue;
		}

#ifdef CONFIG_SHELL_HISTORY
		if (c == 0x1b) {
			/* ESC [ A -- up: older; ESC [ B -- down: newer.
			 * A lone ESC is discarded by the timeout. */
			char seq[2];

			if (shell_read_soon(&seq[0]) == 1 && seq[0] == '[' &&
			    shell_read_soon(&seq[1]) == 1) {
				const char *h = NULL;

				if (seq[1] == 'A')
					h = shell_history_prev();
				else if (seq[1] == 'B')
					h = shell_history_next();
				if (h != NULL)
					line_replace(buf, &len, h);
			}
			continue;
		}
#endif

		buf[len++] = c;
		shell_echo(c);
	}

	buf[len] = '\0';
	return len;
}

static uint32_t shell_parse_cmdline(char *cmd_line, char *argv[], uint32_t count)
{
	uint32_t s = 0, e = 0;
	uint32_t argc = 0;

	while (s < count) {
		if (cmd_line[s] == ' ' || cmd_line[s] == '\t') {
			s++;
			continue;
		}

		e = s;
		while (e < count && cmd_line[e] != ' ' && cmd_line[e] != '\t') {
			e++;
		}

		if (argc >= EAS_SHELL_MAX_ARGC)
			break;

		argv[argc++] = &cmd_line[s];
		cmd_line[e] = '\0';
		s = e + 1;
	}

	return argc;
}

static void shell_execute(uint32_t argc, char *argv[])
{
	const struct eas_shell_cmd *cmd;

	if (argc == 0)
		return;

	for (cmd = __eas_shell_cmd_start__; cmd < __eas_shell_cmd_end__; cmd++) {
		if (strcmp(argv[0], cmd->name) == 0) {
			if (cmd->entry != NULL)
				cmd->entry((struct eas_shell_cmd *)cmd, argc, argv);
			return;
		}
	}

	printk("no command found: %s (try 'help')\n", argv[0]);
}

static void shell_entry(void *arg)
{
	static char cmd_line[EAS_SHELL_CMDLINE_SIZE];
	char *argv[EAS_SHELL_MAX_ARGC];
	uint32_t argc;
	int count;

	(void)arg;

	while ((count = shell_get_cmdline(cmd_line, sizeof(cmd_line))) >= 0) {
		argc = shell_parse_cmdline(cmd_line, argv, (uint32_t)count);
		shell_execute(argc, argv);
	}

	printk("shell: input closed, exiting\n");
}

static void shell_cmd_help(struct eas_shell_cmd *self, uint32_t argc, char *argv[])
{
	const struct eas_shell_cmd *cmd;

	(void)self;
	(void)argc;
	(void)argv;

	for (cmd = __eas_shell_cmd_start__; cmd < __eas_shell_cmd_end__; cmd++)
		printk("%s:  %s\n", cmd->name, cmd->info ? cmd->info : "");
}

EAS_SHELL_CMD_ADD(help, shell_cmd_help, "list registered commands");

int eas_shell_init(void)
{
	if (eas_thread_create(&eas_shell_thread, "shell", EAS_THREAD_PRIO_SHELL, eas_shell_stack,
			      sizeof(eas_shell_stack), shell_entry, NULL) == NULL)
		return -1;
	return 0;
}

/* SYSTEM-level auto-start (prio 10): the shell thread needs the
 * scheduler and the console, both up when the levels run in the
 * main thread -- the boards used to call this by hand.  The
 * logging drain thread registers itself (subsys/log, prio 5)
 * instead of riding along here. */
EAS_SYS_INIT(eas_shell_init, SYSTEM, 10);

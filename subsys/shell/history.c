/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Shell command history storage
 *
 * A ring of the last CONFIG_SHELL_HISTORY_ENTRIES command lines.
 * The shell (shell.c) parses the arrow-key escape sequences and
 * edits the visible line; this file only owns the storage and the
 * browse order: logic position 0 is the newest entry, and the
 * browse cursor -1 means the live (empty) prompt line.  Empty
 * lines and consecutive duplicates are not remembered.
 */

#include <string.h>

#include <eas/config.h>

#include "history.h"

#ifdef CONFIG_SHELL_HISTORY

#define EAS_SHELL_HISTORY_DEPTH CONFIG_SHELL_HISTORY_ENTRIES

static char history_lines[EAS_SHELL_HISTORY_DEPTH][EAS_SHELL_CMDLINE_SIZE];
static unsigned int history_head;  /* slot the next line goes into */
static unsigned int history_count; /* valid slots (<= DEPTH) */
static int history_pos;            /* browse cursor, -1 = live line */

/* The line @p pos entries back from the newest (pos 0 = newest). */
static const char *history_at(unsigned int pos)
{
	unsigned int slot =
		(history_head + EAS_SHELL_HISTORY_DEPTH - 1u - pos) % EAS_SHELL_HISTORY_DEPTH;

	return history_lines[slot];
}

void shell_history_add(const char *line)
{
	unsigned int last = (history_head + EAS_SHELL_HISTORY_DEPTH - 1u) % EAS_SHELL_HISTORY_DEPTH;

	if (line[0] == '\0')
		return;
	if (history_count > 0 && strcmp(history_lines[last], line) == 0)
		return;

	strncpy(history_lines[history_head], line, EAS_SHELL_CMDLINE_SIZE - 1);
	history_lines[history_head][EAS_SHELL_CMDLINE_SIZE - 1] = '\0';
	history_head = (history_head + 1u) % EAS_SHELL_HISTORY_DEPTH;
	if (history_count < EAS_SHELL_HISTORY_DEPTH)
		history_count++;
	history_pos = -1;
}

const char *shell_history_prev(void)
{
	if (history_count == 0)
		return NULL;
	if (history_pos < 0)
		history_pos = 0;
	else if (history_pos + 1 < (int)history_count)
		history_pos++;
	else
		return NULL; /* oldest reached */
	return history_at((unsigned int)history_pos);
}

const char *shell_history_next(void)
{
	if (history_pos < 0)
		return NULL; /* already at the live line */
	if (history_pos == 0) {
		history_pos = -1;
		return ""; /* back to the empty prompt */
	}
	history_pos--;
	return history_at((unsigned int)history_pos);
}

#endif /* CONFIG_SHELL_HISTORY */

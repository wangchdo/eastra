/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Shell command history (internal to subsys/shell)
 *
 * A ring of the last executed command lines, browsed with the
 * up/down arrow keys (the VT100 sequences ESC[A / ESC[B -- the
 * shell parses those and calls in here).  Logic position 0 is
 * the newest entry; the browse cursor -1 means the live (empty)
 * prompt line.
 *
 * Compiled out without CONFIG_SHELL_HISTORY: the declarations
 * vanish and the shell falls back to plain line input.
 */

#ifndef EAS_SUBSYS_HISTORY_H
#define EAS_SUBSYS_HISTORY_H

#ifdef __cplusplus
extern "C" {
#endif

/* Internal: the shell's line buffer size, shared by the input
 * editing (shell.c) and the history entries (shell_history.c). */
#define EAS_SHELL_CMDLINE_SIZE 128

#ifdef CONFIG_SHELL_HISTORY

/** Commit a line to the history.  Empty lines and an exact
 *  repeat of the previous command are ignored. */
void shell_history_add(const char *line);

/** Step one entry towards older commands.
 *
 *  @return the line, or NULL when the oldest entry is already
 *          on screen. */
const char *shell_history_prev(void);

/** Step one entry towards newer commands.
 *
 *  @return the line, or "" when the browse cursor was at the
 *          newest entry (back to the empty prompt), or NULL when
 *          already at the live line. */
const char *shell_history_next(void);

#endif /* CONFIG_SHELL_HISTORY */

#ifdef __cplusplus
}
#endif

#endif /* EAS_SUBSYS_HISTORY_H */

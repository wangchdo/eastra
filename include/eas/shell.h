/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Minimal command-line shell
 *
 * Commands are registered at link time via @ref EAS_SHELL_CMD_ADD: each
 * invocation emits a @c eas_shell_cmd instance into a dedicated
 * @c .eas.shell.cmd.* section.  The linker script collects them between
 * the symbols @c __eas_shell_cmd_start__ and @c __eas_shell_cmd_end__,
 * and the shell task iterates that array to resolve command names.
 */

#ifndef EAS_SUBSYS_SHELL_H
#define EAS_SUBSYS_SHELL_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct eas_shell_cmd;

/** Command entry-point signature. */
typedef void (*eas_shell_cmd_fn)(struct eas_shell_cmd *cmd, uint32_t argc, char *argv[]);

/** Descriptor emitted by @ref EAS_SHELL_CMD_ADD. */
struct eas_shell_cmd {
	const char *name;
	eas_shell_cmd_fn entry;
	const char *info;
};

/**
 * @brief Register a shell command.
 *
 * Places a @ref eas_shell_cmd record into the @c .eas.shell.cmd.<name>
 * section so the linker script can gather it into the command table.
 *
 * @param _name  Bare command identifier (also its typed-in name).
 * @param _fn    Command entry function.
 * @param _info  Short help string.
 */
#define EAS_SHELL_CMD_ADD(_name, _fn, _info)                                                       \
	__attribute__((used, section(".eas.shell.cmd." #_name))) static const struct eas_shell_cmd \
		__eas_shell_cmd_##_name = {                                                        \
			.name = #_name,                                                            \
			.entry = (_fn),                                                            \
			.info = (_info),                                                           \
	}

/**
 * @brief Start the shell task.
 *
 * Spawns a kernel thread that reads a line, tokenises it, and dispatches
 * to a registered command.  Registered as a SYSTEM-level EAS_SYS_INIT
 * entry (prio 10), so it starts with the system automatically; calling
 * it by hand stays valid after the scheduler is running.
 *
 * @return 0 on success, -1 when the thread could not be created.
 */
int eas_shell_init(void);

#ifdef __cplusplus
}
#endif

#endif /* EAS_SUBSYS_SHELL_H */

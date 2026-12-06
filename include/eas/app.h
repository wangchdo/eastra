/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Application entry (main)
 *
 * @c int main(void) is THE application entry: the board's main
 * thread calls it once the system is up -- the shell, networking
 * and every APP-level @ref EAS_SYS_INIT entry have already run.
 * It is not the reset-time entry (the arch boot code and kernel
 * initialization run long before it), and returning from it does
 * not exit the system: the main thread idles on.
 *
 * A linked application overrides the board's weak default.  The
 * library carrying the strong definition must be linked
 * WHOLE_ARCHIVE: nothing references the symbol, so a plain
 * archive would leave the weak default in place silently.  Only
 * one strong main may be linked (a duplicate fails the link) --
 * N auto-starting modules that must coexist register
 * @ref EAS_SYS_INIT at the APP level instead of defining main.
 */

#ifndef EAS_APP_H
#define EAS_APP_H

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief The application entry point.
 *
 * Runs in the main thread with every system service available;
 * may create threads, sleep, or return.
 *
 * @return 0 on success; a nonzero return is printed on the console.
 */
int main(void);

#ifdef __cplusplus
}
#endif

#endif /* EAS_APP_H */

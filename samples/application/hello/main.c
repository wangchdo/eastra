/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 *   SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Hello world -- the first application for a board bring-up
 *
 * An application sample: overrides the board's weak main()
 * (eas/app.h) and starts at boot.  Everything is printk on purpose:
 * synchronous, polled console output that needs nothing but the
 * console device -- no log drain thread, no interrupt, no scheduler.
 * The banner therefore appears as soon as early boot and the console
 * work.  The one-second heartbeat that follows then proves the rest
 * of the kernel: it needs the timer interrupt, the tick and the
 * scheduler.  That split is the diagnostic value of the sample:
 *
 *   nothing at all          the image never ran (boot medium, entry
 *                           state, or a dead console)
 *   banner, then silence    the console works but the tick does not
 *                           (timer / interrupt controller)
 *   banner + heartbeat     the board is up; the shell ('help')
 *                           answers on the same console
 *
 * Deliberately board-agnostic: no driver beyond the console, so the
 * same sample is the first one to run on any port.
 *
 * Build it as the application entry (build/<app>/ holds the image):
 *
 *   python build.py --app hello <board>
 */

#include <stdint.h>

#include <eas/app.h>
#include <eas/clock.h>
#include <eas/config.h>
#include <eas/heap.h>
#include <eas/mm.h>
#include <eas/sys/printk.h>
#include <eas/thread.h>

int main(void)
{
	uint32_t seconds = 0;
	struct eas_heap_info hi;

	printk("\n[hello] eastra says hello\n");
	if (eas_malloc_info(&hi) == 0)
		printk("[hello] RAM at 0x%x, kernel heap %u KB; tick %u Hz\n",
		       (unsigned)CONFIG_RAM_BASE, (unsigned)(hi.total / 1024u),
		       (unsigned)CONFIG_TICKS_PER_SEC);
	else
		printk("[hello] RAM at 0x%x (no heap); tick %u Hz\n", (unsigned)CONFIG_RAM_BASE,
		       (unsigned)CONFIG_TICKS_PER_SEC);
	printk("[hello] heartbeat every second -- stopping here means the tick is dead\n");

	for (;;) {
		eas_thread_sleep(1000);
		seconds++;
		if (eas_malloc_info(&hi) == 0)
			printk("[hello] alive %u s (tick %u, heap %u KB free)\n", seconds,
			       (unsigned)eas_tick_get(), (unsigned)(hi.free / 1024u));
		else
			printk("[hello] alive %u s (tick %u)\n", seconds, (unsigned)eas_tick_get());
	}

	return 0;
}

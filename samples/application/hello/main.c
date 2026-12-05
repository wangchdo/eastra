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
 * work.  The heartbeats that follow then prove the rest of the
 * kernel: main() sleeps a second at a time and prints the tick after
 * every sleep.
 *
 *   the first beat comes back   the timer interrupt, the tick and
 *                               the scheduler work
 *   the second one too          the tick re-armed itself -- a tick
 *                               that fires once and stops is a real
 *                               failure on a new board, and one beat
 *                               cannot tell it apart
 *   their spacing, the last
 *   line                       the tick runs at CONFIG_TICKS_PER_SEC
 *
 * That split is the diagnostic value of the sample:
 *
 *   nothing at all          the image never ran (boot medium, entry
 *                           state, or a dead console)
 *   banner, then silence    the console works but the first sleep
 *                           never returned (timer / interrupts)
 *   fewer beats than
 *   configured              the tick fired once and did not re-arm
 *   all beats + rate line   the board is up; the shell ('help')
 *                           answers on the same console
 *
 * CONFIG_SAMPLE_HELLO_HEARTBEATS beats, three by default, and then
 * main() returns and leaves the console to the shell: an endless
 * heartbeat interleaves with every command typed there.  Set the
 * count to 0 for a liveness line every second, to watch a board
 * idle.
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
	const uint32_t beats = CONFIG_SAMPLE_HELLO_HEARTBEATS;
	uint32_t beat, start, tick = 0;
	struct eas_heap_info hi;

	printk("\n[hello] eastra says hello\n");
	if (eas_malloc_info(&hi) == 0)
		printk("[hello] RAM at 0x%x, kernel heap %u KB; tick %u Hz\n",
		       (unsigned)CONFIG_RAM_BASE, (unsigned)(hi.total / 1024u),
		       (unsigned)CONFIG_TICKS_PER_SEC);
	else
		printk("[hello] RAM at 0x%x (no heap); tick %u Hz\n", (unsigned)CONFIG_RAM_BASE,
		       (unsigned)CONFIG_TICKS_PER_SEC);

	start = (unsigned)eas_tick_get();
	for (beat = 1; beats == 0u || beat <= beats; beat++) {
		eas_thread_sleep(1000);
		tick = (unsigned)eas_tick_get();
		if (beats == 0u)
			printk("[hello] beat %u: tick %u\n", beat, tick);
		else
			printk("[hello] beat %u/%u: tick %u\n", beat, beats, tick);
	}
	printk("[hello] %u ticks per beat at %u Hz -- done\n", (tick - start) / beats,
	       (unsigned)CONFIG_TICKS_PER_SEC);

	return 0;
}

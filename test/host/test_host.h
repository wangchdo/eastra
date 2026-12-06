/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 *
 * Host-side test helpers for the arch stub layer.
 */

#ifndef EAS_TEST_HOST_H
#define EAS_TEST_HOST_H

#include <stdbool.h>

/*
 * Set the ISR context flag used by the host arch_in_isr() stub.
 * Tests call this to simulate running inside / outside an interrupt.
 */
void eas_host_set_isr(bool in_isr);

/* Suite-runner thread priorities: the cases rely on the relative
 * order only (EXTRA < LOW < MEDIUM < HIGH); all stay below
 * CONFIG_NR_PRIORITIES. */
#define TEST_PRIO_EXTRA  5
#define TEST_PRIO_LOW    10
#define TEST_PRIO_MEDIUM 20
#define TEST_PRIO_HIGH   30

#endif /* EAS_TEST_HOST_H */

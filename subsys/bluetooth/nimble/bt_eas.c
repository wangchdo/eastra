/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Bluetooth subsystem lifecycle on eastra
 *
 * Brings up the NimBLE host stack on the eastra kernel:
 *
 *   eas_bt_init
 *     -> nimble_port_init: NPL eventq, msys pools, transport pools,
 *        ble_hs_init (reads the caller's ble_hs_cfg) and, through
 *        ble_transport_ll_init, the RPMsg/IPC link
 *
 *   eas_bt_run
 *     -> start the host thread (nimble_port_run: default eventq)
 *
 * The application registers its NimBLE services between the two:
 * ble_hs_init has already run (services may add themselves to the
 * GATT registry) while the start event is still parked on the
 * default event queue, waiting for eas_bt_run's thread.
 */

#include <errno.h>

#include <eas/bluetooth.h>
#include <eas/config.h>
#include <eas/kernel.h>
#include <eas/thread.h>

#include <nimble/nimble_port.h>
#include <eas/log.h>

EAS_LOG_REGISTER(bt, CONFIG_BLUETOOTH_LOG_LEVEL);

static struct eas_thread g_bt_host_thread;
static char g_bt_host_stack[CONFIG_BT_HOST_STACK_SIZE];

static void bt_host_entry(void *arg)
{
	(void)arg;

	nimble_port_run();
}

int eas_bt_init(void)
{
	nimble_port_init();

	EAS_LOG_INF(bt, "NimBLE host initialized");
	return 0;
}

int eas_bt_run(void)
{
	if (eas_thread_create(&g_bt_host_thread, "bt_host", CONFIG_BT_HOST_PRIORITY,
			      g_bt_host_stack, sizeof(g_bt_host_stack), bt_host_entry,
			      NULL) == NULL)
		return -ENOMEM;

	return 0;
}

/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief BLE peripheral application sample (NimBLE host, network-core controller)
 *
 * An application sample: overrides the board's weak main()
 * (eas/app.h) to bring up the NimBLE host at boot -- on controller
 * sync the device starts advertising as CONFIG_BT_DEVICE_NAME and
 * accepts a single connection, restarting advertising on
 * disconnect.  The name travels in the scan response, so an active
 * scanner is needed to see it; on connect the device asks the
 * central for a 30..50 ms connection interval.  The 'bt' shell
 * command stays available for manual control:
 *
 *   bt init        bring up host + HCI link (once)
 *   bt adv on|off  start/stop connectable advertising
 *   bt info        sync state and identity address
 *
 * The command's replies are printk (the user is waiting for them);
 * what the stack does on its own -- controller sync, host resets,
 * connect/disconnect, connection parameter updates, MTU exchange,
 * advertising restarts -- arrives from the host thread's callbacks
 * and goes through the log subsystem as the 'bleprph' module
 * (CONFIG_SAMPLE_BT_BLEPRPH_LOG_LEVEL).
 *
 * See the Bluetooth subsystem Kconfig help for building/flashing
 * the network-core controller firmware.
 */

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <eas/app.h>
#include <eas/bluetooth.h>
#include <eas/config.h>
#include <eas/log.h>
#include <eas/shell.h>
#include <eas/sys/printk.h>

#include <host/ble_gap.h>
#include <host/ble_hs.h>
#include <host/ble_hs_id.h>
#include <host/util/util.h>
#include <services/gap/ble_svc_gap.h>

EAS_LOG_REGISTER(bleprph, CONFIG_SAMPLE_BT_BLEPRPH_LOG_LEVEL);

static bool bt_initialized;
static bool bt_advertising;

/* ---- advertising ---------------------------------------------------- */

static int bleprph_gap_event(struct ble_gap_event *event, void *arg);

static uint8_t bleprph_own_addr_type;

static void bleprph_advertise(void)
{
	struct ble_gap_adv_params params;
	struct ble_hs_adv_fields adv;
	struct ble_hs_adv_fields rsp;
	int rc;

	/* The advertising PDU carries flags and Tx power; the name lives
	 * in the scan response, so only an active scanner (one that
	 * answers with SCAN_REQ) gets to see it. */
	memset(&adv, 0, sizeof(adv));
	adv.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
	adv.tx_pwr_lvl_is_present = 1;
	adv.tx_pwr_lvl = BLE_HS_ADV_TX_PWR_LVL_AUTO;

	rc = ble_gap_adv_set_fields(&adv);
	if (rc != 0) {
		EAS_LOG_ERR(bleprph, "adv fields failed: %d", rc);
		return;
	}

	memset(&rsp, 0, sizeof(rsp));
	rsp.name = (const uint8_t *)ble_svc_gap_device_name();
	rsp.name_len = strlen((const char *)rsp.name);
	rsp.name_is_complete = 1;

	rc = ble_gap_adv_rsp_set_fields(&rsp);
	if (rc != 0) {
		EAS_LOG_ERR(bleprph, "scan response fields failed: %d", rc);
		return;
	}

	memset(&params, 0, sizeof(params));
	params.conn_mode = BLE_GAP_CONN_MODE_UND;
	params.disc_mode = BLE_GAP_DISC_MODE_GEN;

	rc = ble_gap_adv_start(bleprph_own_addr_type, NULL, BLE_HS_FOREVER, &params,
			       bleprph_gap_event, NULL);
	if (rc == 0) {
		bt_advertising = true;
		EAS_LOG_INF(bleprph, "advertising as '%s'", ble_svc_gap_device_name());
	} else if (rc == BLE_HS_EALREADY) {
		/* Racing the sync callback's auto-start (e.g. 'bt adv
		 * on' issued as the first command): advertising is
		 * already running, so treat this as success. */
		bt_advertising = true;
	} else {
		EAS_LOG_ERR(bleprph, "adv start failed: %d", rc);
	}
}

/* A peripheral may ask the central for other connection parameters; the
 * central decides, and BLE_GAP_EVENT_CONN_UPDATE reports the outcome. */
static void bleprph_request_conn_params(uint16_t conn_handle)
{
	struct ble_gap_upd_params params;
	int rc;

	memset(&params, 0, sizeof(params));
	params.itvl_min = 24; /* 30 ms (units of 1.25 ms) */
	params.itvl_max = 40; /* 50 ms */
	params.latency = 0;
	params.supervision_timeout = 600; /* 6 s */

	rc = ble_gap_update_params(conn_handle, &params);
	if (rc != 0)
		EAS_LOG_WRN(bleprph, "conn params request failed: %d", rc);
}

static void bleprph_on_connect(int status, uint16_t conn_handle)
{
	struct ble_gap_conn_desc desc;

	bt_advertising = false;
	if (status != 0) {
		EAS_LOG_ERR(bleprph, "connect failed: %d", status);
		bleprph_advertise();
		return;
	}

	if (ble_gap_conn_find(conn_handle, &desc) == 0) {
		EAS_LOG_INF(bleprph, "connect: %02x:%02x:%02x:%02x:%02x:%02x (addr type %d)",
			    desc.peer_id_addr.val[5], desc.peer_id_addr.val[4],
			    desc.peer_id_addr.val[3], desc.peer_id_addr.val[2],
			    desc.peer_id_addr.val[1], desc.peer_id_addr.val[0],
			    desc.peer_id_addr.type);
	}

	bleprph_request_conn_params(conn_handle);
}

static int bleprph_gap_event(struct ble_gap_event *event, void *arg)
{
	(void)arg;

	switch (event->type) {
		case BLE_GAP_EVENT_CONNECT:
			bleprph_on_connect(event->connect.status, event->connect.conn_handle);
			return 0;

		case BLE_GAP_EVENT_DISCONNECT:
			EAS_LOG_INF(bleprph, "disconnect: reason=%d, restarting advertising",
				    event->disconnect.reason);
			bleprph_advertise();
			return 0;

		case BLE_GAP_EVENT_ADV_COMPLETE:
			bleprph_advertise();
			return 0;

		case BLE_GAP_EVENT_CONN_UPDATE_REQ:
			/* The central wants other parameters; a peripheral can only
			 * accept or refuse.  Accept. */
			EAS_LOG_INF(bleprph, "conn params: central asks itvl %u..%u",
				    event->conn_update_req.peer_params->itvl_min,
				    event->conn_update_req.peer_params->itvl_max);
			*event->conn_update_req.self_params = *event->conn_update_req.peer_params;
			return 0;

		case BLE_GAP_EVENT_CONN_UPDATE:
			if (event->conn_update.status == 0) {
				struct ble_gap_conn_desc desc;

				if (ble_gap_conn_find(event->conn_update.conn_handle, &desc) == 0)
					EAS_LOG_INF(bleprph,
						    "conn params: itvl=%u (%u ms) latency=%u "
						    "timeout=%u",
						    desc.conn_itvl, desc.conn_itvl * 5 / 4,
						    desc.conn_latency, desc.supervision_timeout);
			} else {
				EAS_LOG_WRN(bleprph, "conn params update failed: %d",
					    event->conn_update.status);
			}
			return 0;

		case BLE_GAP_EVENT_MTU:
			/* One ATT MTU exchange per connection, started by whoever
			 * needs the bigger MTU -- here usually the central. */
			EAS_LOG_INF(bleprph, "mtu: %u", event->mtu.value);
			return 0;

		default:
			return 0;
	}
}

/* ---- host callbacks -------------------------------------------------- */

static void bleprph_on_sync(void)
{
	uint8_t addr[6];
	int rc;

	/* The controller reports its identity; make sure the host
	 * has one to advertise with. */
	rc = ble_hs_util_ensure_addr(0);
	if (rc != 0) {
		EAS_LOG_ERR(bleprph, "no identity address: %d", rc);
		return;
	}
	rc = ble_hs_id_infer_auto(0, &bleprph_own_addr_type);
	if (rc != 0) {
		EAS_LOG_ERR(bleprph, "cannot infer own address: %d", rc);
		return;
	}

	ble_hs_id_copy_addr(bleprph_own_addr_type, addr, NULL);
	EAS_LOG_INF(bleprph, "synced, addr %02x:%02x:%02x:%02x:%02x:%02x", addr[5], addr[4],
		    addr[3], addr[2], addr[1], addr[0]);

	bleprph_advertise();
}

static void bleprph_on_reset(int reason)
{
	EAS_LOG_WRN(bleprph, "host reset: %d", reason);
	/* Nothing survives a host reset: the controller has dropped
	 * the advertising the callback below may still remember. */
	bt_advertising = false;
}

/* ---- shell ----------------------------------------------------------- */

static int bleprph_start(void)
{
	if (bt_initialized)
		return 0;

	ble_hs_cfg.sync_cb = bleprph_on_sync;
	ble_hs_cfg.reset_cb = bleprph_on_reset;

	if (eas_bt_init() != 0)
		return -1;
	ble_svc_gap_init();
	if (eas_bt_run() != 0)
		return -1;

	bt_initialized = true;
	EAS_LOG_INF(bleprph, "host started, waiting for controller sync...");
	return 0;
}

/* Application entry (eas/app.h): overrides the board's weak
 * main() -- brings the host up with the system; advertising starts
 * from the controller-sync callback.  Only one application sample
 * may be linked into an image. */
int main(void)
{
	return bleprph_start();
}

static void bt_cmd(struct eas_shell_cmd *cmd, uint32_t argc, char *argv[])
{
	(void)cmd;

	if (argc < 2) {
		printk("bt init | adv on|off | info\n");
		return;
	}

	if (strcmp(argv[1], "init") == 0) {
		if (bleprph_start() != 0)
			printk("[bt] init failed\n");
		return;
	}

	/* Everything below needs the stack up. */
	if (!bt_initialized) {
		if (bleprph_start() != 0) {
			printk("[bt] init failed\n");
			return;
		}
	}

	/* ... and the controller answering for anything that goes through
	 * HCI: ble_gap_adv_start()/stop() with no controller block the
	 * shell thread for good (observed: "bt adv on" before the first
	 * sync silenced the console).  The sync callback starts
	 * advertising on its own, so there is nothing to force here. */
	if (strcmp(argv[1], "adv") == 0 && argc >= 3) {
		if (!ble_hs_synced()) {
			printk("[bt] controller not synced yet\n");
			return;
		}
		if (strcmp(argv[2], "on") == 0) {
			if (!bt_advertising)
				bleprph_advertise();
			else
				printk("[bt] already advertising\n");
		} else if (strcmp(argv[2], "off") == 0) {
			if (!bt_advertising) {
				printk("[bt] not advertising\n");
			} else if (ble_gap_adv_stop() == 0) {
				bt_advertising = false;
				printk("[bt] advertising stopped\n");
			} else {
				printk("[bt] adv stop failed\n");
			}
		} else {
			printk("bt adv on|off\n");
		}
	} else if (strcmp(argv[1], "info") == 0) {
		printk("[bt] initialized=%d synced=%d advertising=%d name='%s'\n", bt_initialized,
		       ble_hs_synced(), bt_advertising, ble_svc_gap_device_name());
	} else {
		printk("bt init | adv on|off | info\n");
	}
}

EAS_SHELL_CMD_ADD(bt, bt_cmd, "bt init | adv on|off | info: BLE peripheral demo");

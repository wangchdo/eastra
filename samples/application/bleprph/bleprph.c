/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief BLE peripheral demo sample (NimBLE host, network-core controller)
 *
 * An application sample: overrides the board's weak main()
 * (eas/app.h) to bring up the NimBLE host at boot -- on controller
 * sync the device starts advertising as CONFIG_BT_DEVICE_NAME and
 * accepts a single connection, restarting advertising on
 * disconnect.  Besides the GAP service it hosts two services of its
 * own (gatt_svc.c): the Nordic UART Service, which echoes what the
 * client writes to RX back out of TX, and an "eastra demo" service
 * exercising the other GATT operations -- read, write with and
 * without a response, notification, indication.  On connect the
 * device asks the central for a 30..50 ms connection interval, and
 * the life cycle -- connect, parameter update, MTU exchange,
 * subscriptions, acknowledgements -- is logged as the 'bleprph'
 * module (CONFIG_SAMPLE_BT_BLEPRPH_LOG_LEVEL).  The 'bt' shell
 * command stays available for manual control:
 *
 *   bt init        bring up host + HCI link (once)
 *   bt adv on|off  start/stop connectable advertising
 *   bt info        sync state, connection, subscriptions, counters
 *   bt nus <text>  push a line to the client through NUS TX
 *   bt demo get | set <0-1000> | indicate
 *                  drive the demo service from the peripheral side
 *
 * The command's replies are printk (the user is waiting for them).
 *
 * See the Bluetooth subsystem Kconfig help for building/flashing
 * the network-core controller firmware.
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <eas/app.h>
#include <eas/bluetooth.h>
#include <eas/config.h>
#include <eas/log.h>
#include <eas/shell.h>
#include <eas/sys/printk.h>
#include <eas/thread.h>

#include <host/ble_gap.h>
#include <host/ble_hs.h>
#include <host/ble_hs_id.h>
#include <host/util/util.h>
#include <services/gap/ble_svc_gap.h>

#include "gatt_svc.h"

EAS_LOG_REGISTER(bleprph, CONFIG_SAMPLE_BT_BLEPRPH_LOG_LEVEL);

static bool bt_initialized;
static bool bt_advertising;

static struct eas_thread g_hb_thread;
static char g_hb_stack[CONFIG_SAMPLE_BT_BLEPRPH_HB_STACK_SIZE];

/* ---- advertising ---------------------------------------------------- */

static int bleprph_gap_event(struct ble_gap_event *event, void *arg);

static uint8_t bleprph_own_addr_type;

static void bleprph_advertise(void)
{
	struct ble_gap_adv_params params;
	struct ble_hs_adv_fields adv;
	struct ble_hs_adv_fields rsp;
	int rc;

	/* The advertising PDU carries flags and Tx power; the name and the
	 * NUS UUID live in the scan response, so only an active scanner
	 * (one that answers with SCAN_REQ) gets to see them. */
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
	rsp.uuids128 = (ble_uuid128_t *)bleprph_gatt_nus_uuid();
	rsp.num_uuids128 = 1;
	rsp.uuids128_is_complete = 1;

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

/* ---- connection ------------------------------------------------------ */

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

	bleprph_gatt_on_connect(conn_handle);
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
			bleprph_gatt_on_disconnect(event->disconnect.conn.conn_handle);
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

		case BLE_GAP_EVENT_SUBSCRIBE:
			bleprph_gatt_on_subscribe(event);
			return 0;

		case BLE_GAP_EVENT_NOTIFY_TX:
			bleprph_gatt_on_notify_tx(event);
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

/* ---- heartbeat ------------------------------------------------------- */

/* Periodic server-side activity: the heartbeat notification and, every
 * SAMPLE_BT_BLEPRPH_IND_EVERY beats, an indication. */
static void bleprph_hb_entry(void *arg)
{
	(void)arg;

	for (;;) {
		eas_thread_sleep(CONFIG_SAMPLE_BT_BLEPRPH_HB_PERIOD_MS);
		bleprph_demo_heartbeat();
	}
}

/* ---- init ------------------------------------------------------------ */

static int bleprph_start(void)
{
	if (bt_initialized)
		return 0;

	ble_hs_cfg.sync_cb = bleprph_on_sync;
	ble_hs_cfg.reset_cb = bleprph_on_reset;

	if (eas_bt_init() != 0)
		return -1;
	/* Services must be registered between nimble_port_init() and the
	 * host thread starting (the host builds its attribute table from
	 * them when it comes up). */
	ble_svc_gap_init();
	if (bleprph_gatt_init() != 0)
		return -1;
	if (eas_bt_run() != 0)
		return -1;
	if (eas_thread_create(&g_hb_thread, "bleprph_hb", CONFIG_SAMPLE_BT_BLEPRPH_HB_PRIORITY,
			      g_hb_stack, sizeof(g_hb_stack), bleprph_hb_entry, NULL) == NULL)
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

/* ---- shell ----------------------------------------------------------- */

#define BT_USAGE                                                                          \
	"bt init | adv on|off | info | nus <text> | demo get | demo set <0-1000> | demo " \
	"indicate\n"

static void bt_print_info(void)
{
	const struct bleprph_gatt_stats *s = bleprph_gatt_stats();
	const struct bleprph_gatt_peer *p = bleprph_gatt_peer();
	uint16_t conn = bleprph_gatt_conn_handle();

	printk("[bt] initialized=%d synced=%d advertising=%d name='%s'\n", bt_initialized,
	       ble_hs_synced(), bt_advertising, ble_svc_gap_device_name());
	printk("[bt] nus rx: %u bytes in %u writes; demo value=%u heartbeat=%u indications=%u "
	       "sink=%lu bytes\n",
	       (unsigned long)s->nus_rx_bytes, (unsigned long)s->nus_rx_writes,
	       (unsigned long)s->value, (unsigned long)s->heartbeat, (unsigned long)s->indications,
	       (unsigned long)s->sink_bytes);
	if (conn == BLE_HS_CONN_HANDLE_NONE) {
		printk("[bt] not connected\n");
		return;
	}
	printk("[bt] conn=%u mtu=%u subscriptions: nus_tx=%d value=%d heartbeat=%d indicate=%d\n",
	       conn, ble_att_mtu(conn), p->nus_tx_notify, p->value_notify, p->heartbeat_notify,
	       p->indicate_indicate);
}

/* 'bt nus word ...' -> one NUS TX notification of the words joined by
 * spaces, newline-terminated. */
static void bt_cmd_nus(uint32_t argc, char *argv[])
{
	char line[NUS_TX_MAX - 1];
	uint32_t i;
	size_t len = 0;
	int rc;

	if (argc < 3) {
		printk("bt nus <text>\n");
		return;
	}
	if (!bleprph_gatt_connected()) {
		printk("[bt] not connected\n");
		return;
	}
	if (!bleprph_gatt_peer()->nus_tx_notify) {
		printk("[bt] client has not subscribed to NUS TX\n");
		return;
	}
	for (i = 2; i < argc; i++) {
		size_t word = strlen(argv[i]);
		size_t room = sizeof(line) - 2 - len; /* keep space for '\n' */

		if (word > room)
			word = room;
		if (i > 2 && word > 0)
			line[len++] = ' ';
		memcpy(line + len, argv[i], word);
		len += word;
	}
	line[len++] = '\n';

	rc = bleprph_nus_send(line, len);
	if (rc != 0)
		printk("[bt] nus send failed: %d\n", rc);
	else
		printk("[bt] nus sent %u bytes\n", (unsigned)len);
}

static void bt_cmd_demo(uint32_t argc, char *argv[])
{
	const struct bleprph_gatt_stats *s = bleprph_gatt_stats();
	unsigned long value;
	int rc;

	if (argc < 3) {
		printk("bt demo get | set <0-%d> | indicate\n", BLEPRPH_VALUE_MAX);
		return;
	}

	if (strcmp(argv[2], "get") == 0) {
		printk("[bt] demo value=%lu\n", (unsigned long)s->value);
	} else if (strcmp(argv[2], "set") == 0 && argc >= 4) {
		value = strtoul(argv[3], NULL, 0);
		if (value > BLEPRPH_VALUE_MAX) {
			printk("[bt] value must be 0..%d\n", BLEPRPH_VALUE_MAX);
			return;
		}
		rc = bleprph_demo_set(value);
		printk("[bt] demo value=%lu, notify %s\n", (unsigned long)s->value,
		       rc == 0 ? "sent" : "not sent");
	} else if (strcmp(argv[2], "indicate") == 0) {
		rc = bleprph_demo_indicate();
		if (rc != 0)
			printk("[bt] indicate failed: %d (client subscribed to indications?)\n",
			       rc);
		else
			printk("[bt] indication %u sent, waiting for the client's "
			       "acknowledgement\n",
			       (unsigned long)s->indications);
	} else {
		printk("bt demo get | set <0-%d> | indicate\n", BLEPRPH_VALUE_MAX);
	}
}

static void bt_cmd(struct eas_shell_cmd *cmd, uint32_t argc, char *argv[])
{
	(void)cmd;

	if (argc < 2) {
		printk(BT_USAGE);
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
		bt_print_info();
	} else if (strcmp(argv[1], "nus") == 0) {
		bt_cmd_nus(argc, argv);
	} else if (strcmp(argv[1], "demo") == 0) {
		bt_cmd_demo(argc, argv);
	} else {
		printk(BT_USAGE);
	}
}

EAS_SHELL_CMD_ADD(bt, bt_cmd, BT_USAGE);

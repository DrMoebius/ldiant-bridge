/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * ldi_link: Bosch Smart System Live Data Interface (LDI) BLE link.
 *
 * Spec-compliant roles (Bosch LDI spec, bundled with BEStie at
 * proto/20260501_LiveDataInterface_V1_28042026.pdf):
 *
 *   - GAP peripheral (spec 2.1.3.4): we advertise connectable with the LDI
 *     service UUID 0xEB20 in the Service Solicitation AD type
 *     (spec 2.1.5.3.1). The eBike is the GAP central, scans for accessories
 *     soliciting LDI and connects to us. The bike never advertises 0xEB20,
 *     so a scanning central could never find it.
 *   - GATT client: on the link we discover the LDI service and the Live
 *     Data characteristic 0xEB21 (Read+Notify), exchange ATT MTU >= 247
 *     (spec 2.1.5.7.1), initiate the Data Length Update (spec 2.1.5.7.2;
 *     the eBike never initiates DLE itself - known issue LDI-001), read the
 *     characteristic once for initial state, subscribe to notifications
 *     (the stack auto-discovers the CCC descriptor, see dual.conf) and
 *     decode every notification with the Phase 1 decoder into ldi_state.
 *     The eBike is the GATT server.
 *   - Security (spec 2.1.7): the eBike initiates and requests encryption
 *     (mode 1 level 2, Just Works with LE Secure Connections, mandatory
 *     bonding); the accessory only accepts. Bonds persist via settings/FCB.
 *   - Reconnect (spec 2.1.6.1.3): on link loss the accessory re-enters the
 *     GAP connectable mode, i.e. re-advertises and waits for the eBike,
 *     with a bounded backoff on repeatedly short-lived links.
 *
 * GATT flow and connection parameters follow BEStie (GPL-3.0,
 * src/ble/ble_ldi_c, src/ble/advertising.c, src/config/app_config.h):
 * discovery, initial read, notify enable; 100-250 ms interval, slave
 * latency 0, 3000 ms supervision timeout; 250 ms advertising interval
 * (BEStie: longer intervals cause pairing failures).
 *
 * Threading: BT callbacks run on the RX thread; decoded messages are
 * handed to the system workqueue through ldi_msgq, so ldi_state_merge()
 * (and with it the ANT+ publisher chain) always runs on the same thread
 * as the dummy feed. ANT+ masters keep broadcasting regardless of link
 * state - the link layer never touches them.
 */

#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>
#include <zephyr/settings/settings.h>

#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/byteorder.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/bluetooth/hci_types.h>
#include <zephyr/bluetooth/uuid.h>

#include "ldi_link.h"
#include "ldi_live_data.h"
#include "ldi_state.h"

/* LDI UUIDs, canonical form per spec 2.2.2: all service UUIDs share the
 * base 0000xxxx-eaa2-11e9-81b4-2a2ae2dbcce4; the service is
 * ebike_uuid(eb20), the Live Data characteristic ebike_uuid(eb21). */
static const struct bt_uuid_128 ldi_svc_uuid = BT_UUID_INIT_128(
	BT_UUID_128_ENCODE(0x0000EB20, 0xEAA2, 0x11E9, 0x81B4, 0x2A2AE2DBCCE4));
static const struct bt_uuid_128 ldi_chrc_uuid = BT_UUID_INIT_128(
	BT_UUID_128_ENCODE(0x0000EB21, 0xEAA2, 0x11E9, 0x81B4, 0x2A2AE2DBCCE4));

/* Connection parameters, BEStie app_config.h: 100-250 ms interval,
 * slave latency 0 (we must be awake to RECEIVE notifications),
 * 3000 ms supervision timeout. Units: 1.25 ms / 10 ms. */
#define LDI_CONN_INT_MIN_UNITS   80u   /* 100 ms */
#define LDI_CONN_INT_MAX_UNITS   200u  /* 250 ms */
#define LDI_CONN_LATENCY         0u
#define LDI_CONN_TIMEOUT_UNITS   300u  /* 3000 ms */

/* Advertising interval: 250 ms (400 * 0.625 ms). BEStie: intervals longer
 * than 250 ms result in pairing failure with the eBike. */
#define LDI_ADV_INTERVAL_UNITS   400u

/* Reconnect backoff (spec 2.1.6.1.3 re-advertise): a link that survived
 * LDI_LINK_STABLE_MS resets the streak; every shorter drop doubles the
 * re-advertising delay, capped at LDI_ADV_RESTART_MAX_MS. */
#define LDI_ADV_RESTART_BASE_MS  250u
#define LDI_ADV_RESTART_MAX_MS   5000u
#define LDI_LINK_STABLE_MS       30000u
#define LDI_DROP_STREAK_MAX      4u

/* Spec 2.1.5.7: ATT MTU >= 247 and LE data length >= 251. tx_max_time for
 * 251 octets at 1M PHY: (251 + 14) * 8 us. */
#define LDI_ATT_MTU              247u
#define LDI_DATA_LEN_OCTETS      251u
#define LDI_DATA_LEN_TIME_US     2120u

/* ---- advertising data ---------------------------------------------------
 * Main PDU (31 bytes legacy): flags (3) + solicited 128-bit UUID (18).
 * The device name and the GAP appearance ride in the scan response; the
 * eBike connects based on the solicitation UUID. BEStie (advertising.c):
 * the Bosch Flow app shows the device icon on the 'add component' screen
 * only when BOTH appearance and name are present in the scan response,
 * and the eBike UI matches the icon on the appearance category (spec
 * 2.2) - hence Cycling Computer, same value as BEStie. */
static const uint8_t adv_solicit_data[] = {
	BT_UUID_128_ENCODE(0x0000EB20, 0xEAA2, 0x11E9, 0x81B4, 0x2A2AE2DBCCE4),
};
static const struct bt_data ldi_ad[] = {
	BT_DATA_BYTES(BT_DATA_FLAGS, BT_LE_AD_GENERAL | BT_LE_AD_NO_BREDR),
	BT_DATA(BT_DATA_SOLICIT128, adv_solicit_data, sizeof(adv_solicit_data)),
};
static const struct bt_data ldi_sd[] = {
	BT_DATA(BT_DATA_NAME_COMPLETE, CONFIG_BT_DEVICE_NAME,
		sizeof(CONFIG_BT_DEVICE_NAME) - 1),
	BT_DATA_BYTES(BT_DATA_GAP_APPEARANCE,
		      BT_BYTES_LIST_LE16(BT_APPEARANCE_CYCLING_COMPUTER)),
};

static const struct bt_le_adv_param ldi_adv_param = {
	.id = BT_ID_DEFAULT,
	.options = BT_LE_ADV_OPT_CONN,
	.interval_min = LDI_ADV_INTERVAL_UNITS,
	.interval_max = LDI_ADV_INTERVAL_UNITS,
};

/* ---- link state --------------------------------------------------------- */

static struct bt_conn *bike_conn;
static struct k_work_delayable adv_work;
static int64_t connected_at;
static unsigned int drop_streak;

/* Latch: set on the first decoded live LDI notification. main.c's dummy
 * feed reads it so a mid-ride link dropout cannot re-enable the
 * synthetic bench ride. Written on the RX thread, read on the system
 * workqueue; a single byte store/load is atomic on the nRF52. */
static bool live_data_seen;

/* GATT client flow state for the current connection. */
static uint16_t svc_end_handle;
static uint16_t chrc_value_handle;
static bool mtu_done;
static bool secured;
static bool read_done;
static bool subscribe_pending;
static bool subscribed;

/* Discovery params the stack fills when auto-discovering the CCC on
 * subscribe (CONFIG_BT_GATT_AUTO_DISCOVER_CCC). */
static struct bt_gatt_discover_params ccc_disc_params;

static void kick_flow(void);
static int start_advertising(void);

/* Re-advertising delay for the current drop streak: base delay doubled
 * per consecutive short-lived link, capped. */
static uint32_t adv_restart_delay_ms(void)
{
	uint32_t delay = LDI_ADV_RESTART_BASE_MS << MIN(drop_streak, LDI_DROP_STREAK_MAX);

	return MIN(delay, LDI_ADV_RESTART_MAX_MS);
}

/* GATT callbacks, defined below kick_flow(). */
static uint8_t on_read(struct bt_conn *conn, uint8_t err,
		       struct bt_gatt_read_params *params,
		       const void *data, uint16_t length);
static uint8_t on_notify(struct bt_conn *conn,
			 struct bt_gatt_subscribe_params *params,
			 const void *data, uint16_t length);
static void on_subscribed(struct bt_conn *conn, uint8_t err,
			  struct bt_gatt_subscribe_params *params);

/* Decoded LDI messages travel from the RX thread to the system workqueue
 * through this queue; ldi_state_merge() only ever runs there (same thread
 * as the dummy feed). */
K_MSGQ_DEFINE(ldi_msgq, sizeof(struct ldi_live_data), 4, 4);

static void ldi_merge_work_handler(struct k_work *work)
{
	struct ldi_live_data msg;

	ARG_UNUSED(work);
	while (k_msgq_get(&ldi_msgq, &msg, K_NO_WAIT) == 0) {
		ldi_state_merge(&msg);
	}
}
static K_WORK_DEFINE(ldi_merge_work, ldi_merge_work_handler);

/* Hand one decoded message to the merge thread. Runs on the RX thread. */
static void queue_ldi_message(const void *data, uint16_t length)
{
	struct ldi_live_data msg;
	static unsigned int notif_count;

	memset(&msg, 0, sizeof(msg));
	if (!ldi_live_data_decode(&msg, data, length)) {
		printk("ldi_link: undecodable LDI payload (%u bytes)\n", length);
		return;
	}
	live_data_seen = true;
	if (k_msgq_put(&ldi_msgq, &msg, K_NO_WAIT) != 0) {
		printk("ldi_link: LDI queue full, dropping update\n");
		return;
	}
	k_work_submit(&ldi_merge_work);

	notif_count++;
	if (notif_count == 1u || notif_count % 100u == 0u) {
		printk("ldi_link: %u LDI updates decoded\n", notif_count);
	}
}

bool ldi_link_live_data_seen(void)
{
	return live_data_seen;
}

/* ---- GATT client flow --------------------------------------------------- */

static void on_mtu_exchanged(struct bt_conn *conn, uint8_t err,
			     struct bt_gatt_exchange_params *params)
{
	ARG_UNUSED(params);
	if (err) {
		printk("ldi_link: MTU exchange failed (ATT 0x%02x)\n", err);
	} else {
		printk("ldi_link: MTU %u\n", bt_gatt_get_mtu(conn));
	}
	mtu_done = true;
	kick_flow();
}
static struct bt_gatt_exchange_params mtu_params = { .func = on_mtu_exchanged };

static uint8_t on_discover_svc(struct bt_conn *conn,
				const struct bt_gatt_attr *attr,
				struct bt_gatt_discover_params *params)
{
	ARG_UNUSED(params);
	if (attr == NULL) {
		/* Discovery complete. */
		if (svc_end_handle == 0u) {
			printk("ldi_link: no LDI service on this peer, disconnecting\n");
			bt_conn_disconnect(conn, BT_HCI_ERR_REMOTE_USER_TERM_CONN);
			return BT_GATT_ITER_STOP;
		}
		printk("ldi_link: LDI service found (ends at handle %u)\n",
		       svc_end_handle);
		kick_flow();
		return BT_GATT_ITER_STOP;
	}
	/* Primary service discovered by UUID: record its end handle. */
	{
		const struct bt_gatt_service_val *val = attr->user_data;

		svc_end_handle = val->end_handle;
	}
	return BT_GATT_ITER_CONTINUE;
}

static uint8_t on_discover_chrc(struct bt_conn *conn,
				const struct bt_gatt_attr *attr,
				struct bt_gatt_discover_params *params)
{
	ARG_UNUSED(params);
	if (attr == NULL) {
		if (chrc_value_handle == 0u) {
			printk("ldi_link: no Live Data characteristic, disconnecting\n");
			bt_conn_disconnect(conn, BT_HCI_ERR_REMOTE_USER_TERM_CONN);
			return BT_GATT_ITER_STOP;
		}
		printk("ldi_link: Live Data characteristic value handle %u\n",
		       chrc_value_handle);
		kick_flow();
		return BT_GATT_ITER_STOP;
	}
	{
		const struct bt_gatt_chrc *chrc = attr->user_data;

		if (bt_uuid_cmp(chrc->uuid, &ldi_chrc_uuid.uuid) == 0) {
			chrc_value_handle = chrc->value_handle;
		}
	}
	return BT_GATT_ITER_CONTINUE;
}

static struct bt_gatt_discover_params discover_params;

/* Run the next step of the GATT client flow whose preconditions hold.
 * Called from callback context (RX thread) and from ldi_link_start's
 * advertising path; every step is a single ATT procedure at a time. */
static void kick_flow(void)
{
	struct bt_conn *conn = bike_conn;
	int rc;

	if (conn == NULL) {
		return;
	}

	/* Everything GATT waits for an encrypted link: the LDI characteristics
	 * require security mode 1 level 2 (spec 2.1.7), and the eBike's GATT
	 * server refuses operations on an unencrypted link (discovery would
	 * complete empty and look like "no LDI service"). The eBike initiates
	 * pairing right after connecting; security_changed kicks the flow. */
	if (!secured) {
		return;
	}

	if (!mtu_done) {
		rc = bt_gatt_exchange_mtu(conn, &mtu_params);
		if (rc == 0) {
			printk("ldi_link: MTU exchange started\n");
		} else {
			printk("ldi_link: MTU exchange failed to start (%d)\n", rc);
			mtu_done = true; /* do not stall the flow */
		}
		return;
	}

	if (svc_end_handle == 0u) {
		memset(&discover_params, 0, sizeof(discover_params));
		discover_params.uuid = &ldi_svc_uuid.uuid;
		discover_params.func = on_discover_svc;
		discover_params.start_handle = BT_ATT_FIRST_ATTRIBUTE_HANDLE;
		discover_params.end_handle = BT_ATT_LAST_ATTRIBUTE_HANDLE;
		discover_params.type = BT_GATT_DISCOVER_PRIMARY;
		rc = bt_gatt_discover(conn, &discover_params);
		if (rc != 0) {
			printk("ldi_link: service discovery failed to start (%d)\n", rc);
		}
		return;
	}

	if (chrc_value_handle == 0u) {
		memset(&discover_params, 0, sizeof(discover_params));
		discover_params.uuid = &ldi_chrc_uuid.uuid;
		discover_params.func = on_discover_chrc;
		discover_params.start_handle = BT_ATT_FIRST_ATTRIBUTE_HANDLE;
		discover_params.end_handle = svc_end_handle;
		discover_params.type = BT_GATT_DISCOVER_CHARACTERISTIC;
		rc = bt_gatt_discover(conn, &discover_params);
		if (rc != 0) {
			printk("ldi_link: characteristic discovery failed (%d)\n", rc);
		}
		return;
	}

	if (!read_done) {
		static struct bt_gatt_read_params read_params;

		read_params.func = on_read;
		read_params.handle_count = 1u;
		read_params.single.handle = chrc_value_handle;
		read_params.single.offset = 0u;
		rc = bt_gatt_read(conn, &read_params);
		if (rc == 0) {
			printk("ldi_link: initial read started\n");
		} else {
			printk("ldi_link: initial read failed to start (%d)\n", rc);
			read_done = true; /* still try to subscribe */
			kick_flow();
		}
		return;
	}

	if (!subscribed && !subscribe_pending) {
		static struct bt_gatt_subscribe_params sub_params;

		/* CCC discovery is left to the stack
		 * (CONFIG_BT_GATT_AUTO_DISCOVER_CCC): it searches from
		 * value_handle inclusive to end_handle, the pattern RadiANT
		 * uses against real sensors. An explicit Find Information on
		 * [value_handle+1, svc_end_handle] came back empty from the
		 * eBike's GATT server. */
		memset(&sub_params, 0, sizeof(sub_params));
		sub_params.notify = on_notify;
		sub_params.subscribe = on_subscribed;
		sub_params.value_handle = chrc_value_handle;
		sub_params.ccc_handle = BT_GATT_AUTO_DISCOVER_CCC_HANDLE;
		sub_params.end_handle = BT_ATT_LAST_ATTRIBUTE_HANDLE;
		sub_params.disc_params = &ccc_disc_params;
		sub_params.value = BT_GATT_CCC_NOTIFY;
		subscribe_pending = true;
		rc = bt_gatt_subscribe(conn, &sub_params);
		if (rc == 0 || rc == -EALREADY) {
			printk("ldi_link: subscribe requested (CCC auto-discovery)\n");
		} else {
			printk("ldi_link: subscribe failed (%d)\n", rc);
			subscribe_pending = false;
		}
		return;
	}
}

static uint8_t on_read(struct bt_conn *conn, uint8_t err,
		       struct bt_gatt_read_params *params,
		       const void *data, uint16_t length)
{
	ARG_UNUSED(params);
	if (err) {
		printk("ldi_link: initial read failed (ATT 0x%02x)\n", err);
	} else if (data != NULL) {
		printk("ldi_link: initial read %u bytes\n", length);
		queue_ldi_message(data, length);
	}
	read_done = true;
	kick_flow();
	return BT_GATT_ITER_STOP;
}

static uint8_t on_notify(struct bt_conn *conn,
			 struct bt_gatt_subscribe_params *params,
			 const void *data, uint16_t length)
{
	ARG_UNUSED(params);
	if (data == NULL) {
		if (subscribe_pending) {
			/* The stack reports a failed auto CCC discovery through
			 * the notify callback (gatt_ccc_discover_cb). Retry on a
			 * fresh link via the reconnect backoff. */
			subscribe_pending = false;
			printk("ldi_link: no CCC descriptor found, reconnecting\n");
			bt_conn_disconnect(conn, BT_HCI_ERR_REMOTE_USER_TERM_CONN);
			return BT_GATT_ITER_STOP;
		}
		/* Subscription dropped (unbonded disconnect). */
		subscribed = false;
		return BT_GATT_ITER_STOP;
	}
	queue_ldi_message(data, length);
	return BT_GATT_ITER_CONTINUE;
}

static void on_subscribed(struct bt_conn *conn, uint8_t err,
			  struct bt_gatt_subscribe_params *params)
{
	ARG_UNUSED(params);
	subscribe_pending = false;
	if (err) {
		printk("ldi_link: subscribe failed (ATT 0x%02x), reconnecting\n",
		       err);
		bt_conn_disconnect(conn, BT_HCI_ERR_REMOTE_USER_TERM_CONN);
		return;
	}
	subscribed = true;
	printk("ldi_link: notifications subscribed\n");
}

/* ---- connection callbacks ----------------------------------------------- */

static void on_connected(struct bt_conn *conn, uint8_t err)
{
	struct bt_conn_info info;
	struct bt_conn_le_data_len_param dle = BT_CONN_LE_DATA_LEN_PARAM_INIT(
		LDI_DATA_LEN_OCTETS, LDI_DATA_LEN_TIME_US);
	int rc;

	if (err) {
		printk("ldi_link: connect failed (0x%02x), re-advertising\n", err);
		k_work_reschedule(&adv_work, K_MSEC(LDI_ADV_RESTART_BASE_MS));
		return;
	}
	if (bt_conn_get_info(conn, &info) != 0 ||
	    info.role != BT_CONN_ROLE_PERIPHERAL) {
		return;
	}

	printk("ldi_link: eBike connected\n");
	bike_conn = bt_conn_ref(conn);
	connected_at = k_uptime_get();
	/* A pending re-advertising restart must not fire while connected. */
	k_work_cancel_delayable(&adv_work);
	mtu_done = false;
	/* A bonded reconnect may already be encrypted at this point. */
	secured = bt_conn_get_security(conn) >= BT_SECURITY_L2;
	read_done = false;
	subscribe_pending = false;
	subscribed = false;
	svc_end_handle = 0u;
	chrc_value_handle = 0u;

	/* Fresh ride: clear the merged state; the initial read restores it. */
	ldi_state_on_connected();

	/* Spec 2.1.5.7.2 + known issue LDI-001: the eBike never initiates the
	 * Data Length Update, so the accessory does. Fire and forget; the
	 * flow does not wait for it. */
	rc = bt_conn_le_data_len_update(conn, &dle);
	printk("ldi_link: DLE update requested (%d)\n", rc);

	kick_flow();
}

static void on_disconnected(struct bt_conn *conn, uint8_t reason)
{
	uint32_t delay;
	int64_t up_ms;

	if (conn != bike_conn) {
		return;
	}

	/* Backoff: a link that survived LDI_LINK_STABLE_MS was stable and
	 * resets the streak; every shorter drop doubles the re-advertising
	 * delay (bounded). */
	up_ms = k_uptime_get() - connected_at;
	if (up_ms >= LDI_LINK_STABLE_MS) {
		drop_streak = 0u;
	} else if (drop_streak < LDI_DROP_STREAK_MAX) {
		drop_streak++;
	}
	delay = adv_restart_delay_ms();

	printk("ldi_link: disconnected (reason 0x%02x, up %d ms), "
	       "re-advertising in %u ms (drop streak %u)\n",
	       reason, (int)up_ms, delay, drop_streak);
	bt_conn_unref(bike_conn);
	bike_conn = NULL;
	ldi_state_on_disconnected();

	/* Spec 2.1.6.1.3: reconnect by re-entering the GAP connectable mode. */
	k_work_reschedule(&adv_work, K_MSEC(delay));
}

static void on_security_changed(struct bt_conn *conn, bt_security_t level,
				enum bt_security_err err)
{
	if (conn != bike_conn) {
		return;
	}
	printk("ldi_link: security level %u (err %d)\n", level, err);
	if (!err && level >= BT_SECURITY_L2) {
		int rc;

		secured = true;
		/* BEStie's bike-link parameters; the eBike is the central and
		 * dictates, we request (spec: zero slave latency so we stay
		 * awake to receive notifications). */
		rc = bt_conn_le_param_update(conn,
			BT_LE_CONN_PARAM(LDI_CONN_INT_MIN_UNITS,
					 LDI_CONN_INT_MAX_UNITS,
					 LDI_CONN_LATENCY,
					 LDI_CONN_TIMEOUT_UNITS));
		printk("ldi_link: conn param update requested (%d)\n", rc);
		kick_flow();
	}
}

static void on_le_param_updated(struct bt_conn *conn, uint16_t interval,
				uint16_t latency, uint16_t timeout)
{
	ARG_UNUSED(conn);
	printk("ldi_link: conn params now %u units interval, latency %u, "
	       "timeout %u units\n", interval, latency, timeout);
}

static void on_le_data_len_updated(struct bt_conn *conn,
				   struct bt_conn_le_data_len_info *info)
{
	ARG_UNUSED(conn);
	printk("ldi_link: DLE now tx %u octets / %u us, rx %u octets / %u us\n",
	       info->tx_max_len, info->tx_max_time,
	       info->rx_max_len, info->rx_max_time);
}

static struct bt_conn_cb conn_cbs = {
	.connected = on_connected,
	.disconnected = on_disconnected,
	.security_changed = on_security_changed,
	.le_param_updated = on_le_param_updated,
	.le_data_len_updated = on_le_data_len_updated,
};

/* ---- security: passive accept (spec 2.1.7) -------------------------------
 * The eBike initiates pairing and requests encryption; we only accept.
 * No passkey callbacks are registered, so the IO capability is
 * NoInputNoOutput and pairing is Just Works with LE Secure Connections. */

static void on_pairing_confirm(struct bt_conn *conn)
{
	printk("ldi_link: pairing request, accepting (Just Works)\n");
	bt_conn_auth_pairing_confirm(conn);
}

static void on_pairing_complete(struct bt_conn *conn, bool bonded)
{
	ARG_UNUSED(conn);
	printk("ldi_link: pairing complete, bonded=%d\n", bonded);
}

static void on_pairing_failed(struct bt_conn *conn, enum bt_security_err reason)
{
	ARG_UNUSED(conn);
	printk("ldi_link: pairing failed (reason %d)\n", reason);
}

static struct bt_conn_auth_cb auth_cbs = {
	.pairing_confirm = on_pairing_confirm,
};

/* Pairing progress notifications live in a separate info-cb struct. */
static struct bt_conn_auth_info_cb auth_info_cbs = {
	.pairing_complete = on_pairing_complete,
	.pairing_failed = on_pairing_failed,
};

/* ---- advertising ---------------------------------------------------------- */

static int start_advertising(void)
{
	int rc = bt_le_adv_start(&ldi_adv_param, ldi_ad, ARRAY_SIZE(ldi_ad),
				 ldi_sd, ARRAY_SIZE(ldi_sd));

	if (rc) {
		printk("ldi_link: advertising failed to start (%d)\n", rc);
	} else {
		printk("ldi_link: advertising LDI solicit as \"%s\" (250 ms)\n",
		       CONFIG_BT_DEVICE_NAME);
	}
	return rc;
}

static void adv_restart_work_handler(struct k_work *work)
{
	ARG_UNUSED(work);
	if (bike_conn == NULL) {
		start_advertising();
	}
}

int ldi_link_start(void)
{
	int rc;

	rc = bt_enable(NULL);
	if (rc) {
		printk("ldi_link: bt_enable failed (%d)\n", rc);
		return rc;
	}

	/* Load persisted bonds (settings/FCB in the storage partition)
	 * before the first connection. */
	rc = settings_load();
	if (rc) {
		printk("ldi_link: settings_load failed (%d)\n", rc);
	}

	bt_conn_auth_cb_register(&auth_cbs);
	bt_conn_auth_info_cb_register(&auth_info_cbs);
	bt_conn_cb_register(&conn_cbs);
	k_work_init_delayable(&adv_work, adv_restart_work_handler);

	return start_advertising();
}

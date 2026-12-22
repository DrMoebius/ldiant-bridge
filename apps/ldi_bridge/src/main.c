/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * ldi_bridge: two ANT+ masters (Bicycle Power 0x0B and Bike Speed/Cadence
 * 0x79) fed through the Phase 1 pipeline (ldi_state -> csc_converter).
 *
 * Data sources:
 *   - Phase 2 bench feed: synthetic LDI updates (CONFIG_LDI_BRIDGE_DUMMY_FEED,
 *     default y) so the fenix can pair on the workbench without a bike.
 *   - Phase 3 BLE link (CONFIG_BT, dual.conf): ldi_link.c, spec-compliant
 *     Bosch LDI roles - GAP peripheral advertising the LDI solicitation
 *     UUID, GATT client reading/subscribing characteristic 0xEB21.
 *     Decoded notifications merge into ldi_state exactly like the dummy
 *     feed does; the handler chain below is shared by both.
 *
 *   channel 0: Bicycle Power (device type 0x0B), power-only page 0x10
 *              rotation, 200 W / 90 rpm dummy, common page 82 with the
 *              bridge board's own battery.
 *   channel 1: Bike Speed/Cadence combined (0x79), 25 km/h dummy wheel and
 *              90 rpm dummy crank.
 *
 * The dummy feed runs through the Phase 1 pipeline exactly like real LDI
 * notifications will in Phase 3: a periodic work item merges a synthetic
 * com.bosch.ebike.LiveData message into ldi_state, and the registered handler
 * feeds csc_converter and the RadiANT publishers from the merged state.
 * Replacing the synthetic message with decoded BLE notifications in Phase 3
 * needs no change here. The feed is compile-time optional
 * (CONFIG_LDI_BRIDGE_DUMMY_FEED, app Kconfig, default y) so the bench ride
 * stays available next to the BLE link.
 *
 * Threading: the feed runs on the system workqueue; radiant_ant_on_message()
 * runs on RadiANT's event thread. Both touch the masters and publishers, so
 * every access happens under io_lock (the same pattern apps/power_meter
 * uses with its pw_lock).
 */

#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>

#include <radiant/radiant_ant.h>
#include <radiant/radiant_battery.h>
#include <radiant/radiant_profile_bsc_tx.h>
#include <radiant/radiant_profile_energy.h>
#include <radiant/radiant_profile_power.h>
#include <radiant/radiant_sensor_csc.h>
#include <radiant/radiant_sensor_power.h>

#include "csc_converter.h"
#include "ldi_live_data.h"
#include "ldi_state.h"
#include "ldi_link.h"

#define CH_POWER        0u
#define CH_BSC          1u
#define ANT_NETWORK     0u
#define ANT_RF_FREQ     57u  /* 2457 MHz, the ANT+ default */
#define ANT_TRANS_TYPE  5u

/* Pick your own, 1..65535; two sensors must not share a number. */
#define POWER_DEVNUM    12345u
#define BSC_DEVNUM      12346u

/* Dummy ride: 200 W, 90 rpm, 25.00 km/h, one synthetic LDI update a second.
 * Compile-time optional: CONFIG_LDI_BRIDGE_DUMMY_FEED (app Kconfig, default y)
 * keeps the bench feed available next to the Phase 3 BLE link. */
#ifdef CONFIG_LDI_BRIDGE_DUMMY_FEED
#define DUMMY_POWER_W   200u
#define DUMMY_CADENCE   90
#define DUMMY_SPEED_100 2500u  /* 1/100 km/h */
#define FEED_PERIOD_MS  1000u
#endif

/* Page 82 (battery) every this many data slots on the power channel. */
#define POWER_82_EVERY  32u

/* The ANT+ network key. Without it nothing can hear these channels. */
static const uint8_t ant_plus_key[8] = {
	0xB9, 0xA5, 0x21, 0xFB, 0xBD, 0x72, 0xC3, 0x45
};

static struct radiant_profile_power   pw;
static struct radiant_profile_energy  energy;
static struct radiant_sensor_power    sp;
static struct radiant_profile_bsc_tx  bsc;
static struct radiant_sensor_csc      sc;

/* Guards every master/publisher access between the workqueue feed and the
 * event thread's page loads. */
static K_MUTEX_DEFINE(io_lock);

#ifdef CONFIG_LDI_BRIDGE_DUMMY_FEED
static struct k_work_delayable feed_work;
#endif

/* Last values handed to the publishers, for deltas. */
static uint64_t last_report_counts;
static uint16_t last_wheel_revs;
static uint16_t last_crank_revs;

/* The device clock in counts of 1/32768 s (RADIANT_PROFILE_ENERGY_HZ), the
 * clock the energy accumulator and the power publisher run on. */
static uint64_t clock_counts(void)
{
	return (uint64_t)k_uptime_get() * RADIANT_PROFILE_ENERGY_HZ / 1000u;
}

/* ---- page loads, paced by EVENT_TX on RadiANT's event thread ---------- */

static void load_power_page(void)
{
	uint8_t body[8];
	enum radiant_profile_slot_kind kind;

	k_mutex_lock(&io_lock, K_FOREVER);
	kind = radiant_profile_power_next(&pw, 0u, body);
	if (kind != RADIANT_PROFILE_SLOT_IDLE) {
		(void)radiant_ant_broadcast_message_tx(CH_POWER, sizeof(body), body);
#ifdef CONFIG_LDI_BRIDGE_DIAG_LOG
		printk("diag: pw page %02x %02x %02x %02x %02x %02x %02x %02x\n",
		       body[0], body[1], body[2], body[3],
		       body[4], body[5], body[6], body[7]);
#endif
	}
	k_mutex_unlock(&io_lock);
}

static void load_bsc_page(void)
{
	uint8_t body[8];
	enum radiant_profile_slot_kind kind;

	k_mutex_lock(&io_lock, K_FOREVER);
	kind = radiant_profile_bsc_tx_next(&bsc, body);
	if (kind != RADIANT_PROFILE_SLOT_IDLE) {
		(void)radiant_ant_broadcast_message_tx(CH_BSC, sizeof(body), body);
#ifdef CONFIG_LDI_BRIDGE_DIAG_LOG
		printk("diag: bsc page %02x %02x %02x %02x %02x %02x %02x %02x\n",
		       body[0], body[1], body[2], body[3],
		       body[4], body[5], body[6], body[7]);
#endif
	}
	k_mutex_unlock(&io_lock);
}

/* Called by RadiANT for every message, on its event thread. EVENT_TX means a
 * page has just gone out: supply the next one. */
void radiant_ant_on_message(const struct radiant_ant_msg *msg)
{
	if (msg->id != RADIANT_WIRE_MESG_RESPONSE_EVENT_ID ||
	    msg->len < RADIANT_WIRE_MESG_RESPONSE_EVENT_SIZE) {
		return;
	}
	if (msg->data[2] != RADIANT_WIRE_EVENT_TX) {
		return; /* channel-closed and friends: nothing to do in Phase 2 */
	}
	switch (msg->data[0]) {
	case CH_POWER:
		load_power_page();
		break;
	case CH_BSC:
		load_bsc_page();
		break;
	default:
		break;
	}
}

/* ---- the Phase 1 pipeline consumer, on the system workqueue ----------- */

static void on_ldi_update(const struct ldi_live_data *merged)
{
	uint64_t now_ms = k_uptime_get();
	uint64_t now = clock_counts();
	struct ldi_csc_data csc;
	struct radiant_profile_bsc_event ev;
	struct radiant_profile_common_battery b;
	uint16_t d_wheel, d_crank;
	int16_t cadence;

	k_mutex_lock(&io_lock, K_FOREVER);

	/* Instantaneous LDI values into the converter's cumulative counters. */
	if (merged->has_speed) {
		ldi_csc_process_speed((float)merged->speed / 100.0f, now_ms);
	}
	if (merged->has_cadence) {
		ldi_csc_process_cadence(merged->cadence, now_ms);
	}

	/* Power publisher: one periodic report per LDI update. */
	if (merged->has_rider_power) {
		struct radiant_sensor_power_sample s;

		cadence = merged->has_cadence ? merged->cadence : 0;
		if (cadence < 0) {
			cadence = 0;
		}
		s.end = now;
		s.dt = (uint32_t)(now - last_report_counts);
		/* Phase 4 item 3: when the bike reports idle - zero rider
		 * power or zero cadence - broadcast 0 W promptly instead of
		 * holding the last retained value through a coast. While
		 * pedaling (cadence > 0) the measured power passes through
		 * unchanged, so the ride-accurate power path is untouched.
		 * stale_ms = 2500 keeps governing only total feed silence
		 * (link loss), which is the intended last-resort hold. */
		if (merged->rider_power == 0u ||
		    (merged->has_cadence && merged->cadence <= 0)) {
			s.power_w = 0u;
		} else {
			s.power_w = merged->rider_power;
		}
		s.cadence_rpm = merged->has_cadence ? (uint8_t)cadence
			: RADIANT_PROFILE_POWER_INVALID_CADENCE;
		last_report_counts = now;
		(void)radiant_sensor_power_update(&sp, &s);
	}
	(void)radiant_sensor_power_tick(&sp, now);

	/* Speed/cadence publisher: deltas of the converter's cumulative
	 * counters (both wrap u16, so the subtraction is the delta). */
	ldi_csc_get(&csc);
	d_wheel = (uint16_t)(csc.wheel_revolutions - last_wheel_revs);
	d_crank = (uint16_t)(csc.crank_revolutions - last_crank_revs);
	if (d_wheel != 0u) {
		last_wheel_revs = csc.wheel_revolutions;
		(void)radiant_sensor_csc_wheel(&sc, d_wheel, csc.wheel_event_time_csc);
	}
	if (d_crank != 0u) {
		last_crank_revs = csc.crank_revolutions;
		(void)radiant_sensor_csc_crank(&sc, d_crank, csc.crank_event_time);
	}
	radiant_sensor_csc_bsc_wheel(&sc, &ev);
	radiant_profile_bsc_tx_set_wheel(&bsc, &ev);
	radiant_sensor_csc_bsc_crank(&sc, &ev);
	radiant_profile_bsc_tx_set_crank(&bsc, &ev);

#ifdef CONFIG_LDI_BRIDGE_DIAG_LOG
	/* Phase 4 event-time audit: one line per feed with everything the
	 * receiver-derived speed/cadence math sees. */
	printk("diag: feed t=%llu spd=%u cad=%d pwr=%u wrev=%u wtim=%u crev=%u ctim=%u\n",
	       (unsigned long long)now_ms,
	       merged->has_speed ? merged->speed : 0u,
	       merged->has_cadence ? (int)merged->cadence : -1,
	       merged->has_rider_power ? (unsigned)merged->rider_power : 0u,
	       (unsigned)csc.wheel_revolutions, (unsigned)csc.wheel_event_time_csc,
	       (unsigned)csc.crank_revolutions, (unsigned)csc.crank_event_time);
#endif

	/* Common page 82: the bridge board's own battery, not the bike's. */
	radiant_battery_get_ant82(1u, 0u, &b);
	radiant_profile_power_set_battery(&pw, &b);

	k_mutex_unlock(&io_lock);
}

/* ---- the dummy feed (CONFIG_LDI_BRIDGE_DUMMY_FEED) ---------------------- */

#ifdef CONFIG_LDI_BRIDGE_DUMMY_FEED
static void feed_tick(struct k_work *work)
{
	struct ldi_live_data msg;

	ARG_UNUSED(work);

#ifdef CONFIG_BT
	/* A live bike link owns the state; never overwrite real LDI data
	 * with the synthetic bench ride. Once live data has been seen the
	 * dummy stays off even across link dropouts, so a brief mid-ride
	 * disconnect cannot leak dummy 200 W / 25 km/h into the watch
	 * (ride-4 evidence). Power-cycle the board to get the dummy back
	 * for a bench session. */
	if (ldi_state_is_connected() || ldi_link_live_data_seen()) {
		k_work_reschedule(&feed_work, K_MSEC(FEED_PERIOD_MS));
		return;
	}
#endif

	/* A synthetic LDI notification, shaped exactly like a decoded one. */
	memset(&msg, 0, sizeof(msg));
	msg.has_speed = true;
	msg.speed = DUMMY_SPEED_100;
	msg.has_cadence = true;
	msg.cadence = DUMMY_CADENCE;
	msg.has_rider_power = true;
	msg.rider_power = DUMMY_POWER_W;
	ldi_state_merge(&msg); /* runs on_ldi_update() on this thread */

	k_work_reschedule(&feed_work, K_MSEC(FEED_PERIOD_MS));
}
#endif

/* ---- bring-up ---------------------------------------------------------- */

static int channel_setup(uint8_t ch, uint16_t devnum, uint8_t dev_type,
			 uint16_t period)
{
	radiant_ant_err_t rc;

	rc = radiant_ant_channel_assign(ch, RADIANT_WIRE_CHANNEL_TYPE_MASTER,
					ANT_NETWORK, 0u);
	if (rc == RADIANT_WIRE_RESPONSE_NO_ERROR) {
		rc = radiant_ant_channel_id_set(ch, devnum, dev_type, ANT_TRANS_TYPE);
	}
	if (rc == RADIANT_WIRE_RESPONSE_NO_ERROR) {
		rc = radiant_ant_channel_period_set(ch, period);
	}
	if (rc == RADIANT_WIRE_RESPONSE_NO_ERROR) {
		rc = radiant_ant_channel_radio_freq_set(ch, ANT_RF_FREQ);
	}
	if (rc != RADIANT_WIRE_RESPONSE_NO_ERROR) {
		printk("channel %u setup failed: 0x%02x\n", ch, rc);
		return -EIO;
	}
	return 0;
}

#define TRY(call)                                                         \
	do {                                                              \
		radiant_ant_err_t rc = (call);                                 \
		if (rc != RADIANT_WIRE_RESPONSE_NO_ERROR) {                     \
			printk("%s failed: 0x%02x\n", #call, rc);               \
			return 0;                                           \
		}                                                         \
	} while (0)

int main(void)
{
	struct radiant_battery_state bat;
	struct radiant_profile_power_cfg pcfg;
	struct radiant_sensor_power_cfg scfg;
	struct radiant_profile_bsc_tx_cfg bcfg;
	uint64_t now;
	uint16_t bsc_period;
	int rc;

	/* The bridge board's own battery. Page 82 on the power channel
	 * reports this, never the bike's battery_soc. With the polled
	 * voltage-divider input (Phase 4 item 4) the RadiANT glue owns
	 * soc/mv - state_init's present=true with everything else unknown
	 * is exactly what its first poll fills in; wired/charge stay
	 * unknown because USB power vs battery cannot be told apart from
	 * VDDH alone. With the manual input (no divider in the devicetree)
	 * the bench dummy full cell stays. */
	radiant_battery_state_init(&bat);
#if defined(CONFIG_RADIANT_BATTERY_INPUT_MANUAL)
	bat.soc_pct = 100u;
	bat.mv = 4200u;
	bat.present = true;
	bat.charge = RADIANT_BATTERY_CHARGE_IDLE;
	bat.wired = RADIANT_BATTERY_WIRED_YES;
#endif
	rc = radiant_battery_set(&bat);
	if (rc != 0) {
		printk("radiant_battery_set failed: %d\n", rc);
		return 0;
	}

	/* The device clock and the one energy accumulator. */
	radiant_profile_energy_init(&energy);
	now = clock_counts();
	(void)radiant_profile_energy_start(&energy, now);
	last_report_counts = now;

	/* Bicycle Power master: power-only page 0x10 rotation, page 82 every
	 * POWER_82_EVERY data slots. */
	memset(&pcfg, 0, sizeof(pcfg));
	pcfg.id.hw_revision = 1u;
	pcfg.id.manufacturer_id = 255u; /* development id */
	pcfg.id.model_number = 1u;
	pcfg.id.sw_revision_main = 1u;
	pcfg.id.sw_revision_supplemental = RADIANT_PROFILE_COMMON_INVALID_U8;
	pcfg.id.serial_number = POWER_DEVNUM;
	pcfg.pages[0] = RADIANT_PROFILE_POWER_PAGE_STANDARD;
	pcfg.n_pages = 1u;
	pcfg.common_82_every = POWER_82_EVERY;
	rc = radiant_profile_power_init(&pw, &pcfg);
	if (rc != 0) {
		printk("radiant_profile_power_init failed: %d\n", rc);
		return 0;
	}

	/* Power publisher, PERIODIC mode: power and cadence per interval. No
	 * calibration hook yet (Phase 2 dummy). */
	memset(&scfg, 0, sizeof(scfg));
	scfg.pw = &pw;
	scfg.energy = &energy;
	scfg.mode = RADIANT_SENSOR_POWER_PERIODIC;
	scfg.stale_ms = 2500u;
	scfg.cal_timeout_ms = 5000u;
	rc = radiant_sensor_power_init(&sp, &scfg);
	if (rc != 0) {
		printk("radiant_sensor_power_init failed: %d\n", rc);
		return 0;
	}

	/* Bike Speed/Cadence master, combined 0x79: every message is the
	 * combined page, so there are no background slots for a battery page
	 * on this channel (page 82 rides on the power channel only). */
	memset(&bcfg, 0, sizeof(bcfg));
	bcfg.device_type = RADIANT_PROFILE_BSC_DEVICE_TYPE_COMBINED;
	bcfg.manufacturer_id_8 = 255u;
	bcfg.serial_upper16 = 0u;
	bcfg.hw_version = 1u;
	bcfg.sw_version = 1u;
	bcfg.model_number_8 = 1u;
	bcfg.battery_page = false;
	rc = radiant_profile_bsc_tx_init(&bsc, &bcfg);
	if (rc != 0) {
		printk("radiant_profile_bsc_tx_init failed: %d\n", rc);
		return 0;
	}
	radiant_sensor_csc_init(&sc, true, true);

	/* Phase 1 pipeline: fresh ride, and the consumer that feeds the
	 * converter and both publishers from every merged update. */
#ifndef CONFIG_BT
	/* No BLE link layer in this build: the bench ride starts here.
	 * With CONFIG_BT, ldi_link calls ldi_state_on_connected() on
	 * link-up and ldi_state_on_disconnected() on link-down instead. */
	ldi_state_on_connected();
#endif
	ldi_csc_reset();
	last_wheel_revs = 0u;
	last_crank_revs = 0u;
	if (!ldi_state_register_handler(on_ldi_update)) {
		printk("ldi_state_register_handler failed\n");
		return 0;
	}

	/* ANT+ runtime and the two master channels. */
	TRY(radiant_ant_init());
	TRY(radiant_ant_network_address_set(ANT_NETWORK, ant_plus_key));
	if (channel_setup(CH_POWER, POWER_DEVNUM, RADIANT_PROFILE_POWER_DEVICE_TYPE,
			  RADIANT_PROFILE_POWER_PERIOD) != 0) {
		return 0;
	}
	bsc_period = radiant_profile_bsc_tx_period(RADIANT_PROFILE_BSC_DEVICE_TYPE_COMBINED);
	if (bsc_period == 0u) {
		printk("no BSC period for device type 0x79\n");
		return 0;
	}
	if (channel_setup(CH_BSC, BSC_DEVNUM, RADIANT_PROFILE_BSC_DEVICE_TYPE_COMBINED,
			  bsc_period) != 0) {
		return 0;
	}
	TRY(radiant_ant_channel_open(CH_POWER));
	TRY(radiant_ant_channel_open(CH_BSC));

#ifdef CONFIG_BT
	/* Phase 3: BLE link layer (GAP peripheral + GATT client, see
	 * ldi_link.c). Starts connectable advertising with the LDI
	 * solicitation UUID; the eBike connects to us. ANT+ keeps
	 * broadcasting regardless of link state. */
	rc = ldi_link_start();
	if (rc != 0) {
		printk("ldi_link_start failed: %d\n", rc);
	}
#endif

#ifdef CONFIG_LDI_BRIDGE_DUMMY_FEED
	/* The dummy feed: one synthetic LDI update per second. */
	k_work_init_delayable(&feed_work, feed_tick);
	k_work_reschedule(&feed_work, K_MSEC(FEED_PERIOD_MS));

	printk("ldi_bridge: power dev %u on ch %u, bsc dev %u on ch %u, "
	       "dummy %u W / %d rpm / 25 km/h\n",
	       POWER_DEVNUM, CH_POWER, BSC_DEVNUM, CH_BSC,
	       DUMMY_POWER_W, DUMMY_CADENCE);
#else
	printk("ldi_bridge: power dev %u on ch %u, bsc dev %u on ch %u, "
	       "dummy feed off (CONFIG_LDI_BRIDGE_DUMMY_FEED=n)\n",
	       POWER_DEVNUM, CH_POWER, BSC_DEVNUM, CH_BSC);
#endif
	return 0;
}

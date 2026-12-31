/* End-to-end: drive the control state machine against the simulated grill with a fake clock.
 * Startup -> Hold 225F -> Shutdown, cold ambient, lid open, flame-out, over-temp, cold-start. */
#include "core/cmdq.h"
#include "core/control.h"
#include "core/db.h"
#include "core/env.h"
#include "core/history.h"
#include "core/log.h"
#include "core/outputs.h"
#include "core/settings.h"
#include "core/status.h"
#include "controllers/registry.h"
#include "platform/sim.h"
#include "probes/probes.h"
#include "probes/registry.h"
#include "features/learning.h"
#include "unity.h"
#include <sqlite3.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "core/util.h"

static char cfg_path[256], db_path[256];
static pf_control ctrl;
static double now;

static void tick(double dt)
{
	/* 100 ms control ticks; sensor poll every tick (sim probe polls at 250 ms internally) */
	int steps = (int)(dt / 0.1 + 0.5);
	for (int i = 0; i < steps; i++) {
		now += 0.1;
		pf_sim_step(0.1);
		pf_probes_poll(now);
		pf_control_step(&ctrl, now);
	}
}

/* tick until the grill is in `m`, or `max_s` has passed; the seconds it took */
static double until_mode(pf_mode m, double max_s)
{
	double t = 0;
	while (ctrl.mode != m && t < max_s) { tick(1); t += 1; }
	return t;
}

/* Ryan's grill as fitted from his cook files: a time constant near 1470 s and a dead time near 90 s.
 * The default plant cools four or five times faster than any real barrel can with the fire out, so
 * fast that the lid recognition reads it as the lid; a flame-out is judged on the real one. */
static void real_plant(void) { pf_sim_set_plant(1471, 89); }

/* keep the fire out and the pot empty for `dt` seconds */
static void dead_pot(double dt)
{
	for (double t = 0; t < dt; t += 1) { pf_sim_model()->fire_lit = false; pf_sim_model()->pot_pellets_g = 0; tick(1); }
}

void setUp(void)
{
	snprintf(cfg_path, sizeof cfg_path, "/tmp/pf_simcook_%d.json", (int)getpid());
	snprintf(db_path, sizeof db_path, "/tmp/pf_simcook_%d.db", (int)getpid());
	unlink(cfg_path); unlink(db_path);
	TEST_ASSERT_EQUAL_INT(0, pf_settings_init(cfg_path));
	pf_settings_force_sim();
	pf_settings_patch("startup", "{\"start_to_mode\":{\"after_startup_mode\":\"Smoke\",\"primary_setpoint\":165}}", NULL, 0);
	TEST_ASSERT_EQUAL_INT(0, pf_db_open(db_path));
	pf_learning_init();
	pf_controllers_init(NULL);
	pf_probe_drivers_init(NULL);
	pf_env env; pf_env_init(&env, "platform");
	void *inst = pf_platform_sim()->create("{}", &env);
	pf_outputs_init(pf_platform_sim(), inst);
	pf_cmdq_init();
	pf_history_init();
	pf_probes_init();
	pf_control_init(&ctrl, true);
	now = 1000;
	pf_sim_reset(18.0);
	tick(3);
}

void tearDown(void)
{
	pf_sim_set_plant(240.0, 45.0);   /* the default plant for the next test */
	pf_control_shutdown(&ctrl);
	pf_probes_shutdown();
	pf_outputs_shutdown();
	pf_db_close();
	pf_settings_shutdown();
	unlink(cfg_path); unlink(db_path);
	char wal[300]; snprintf(wal, sizeof wal, "%s-wal", db_path); unlink(wal);
	snprintf(wal, sizeof wal, "%s-shm", db_path); unlink(wal);
}

static void test_full_cook(void)
{
	TEST_ASSERT_EQUAL(PF_MODE_STOP, ctrl.mode);
	pf_cmd_mode(PF_MODE_HOLD, 225); /* from Stop: startup first, then hold */
	tick(1);
	TEST_ASSERT_EQUAL(PF_MODE_STARTUP, ctrl.mode);
	TEST_ASSERT_TRUE(pf_outputs_get(PF_OUT_IGNITER));
	TEST_ASSERT_TRUE(pf_outputs_get(PF_OUT_FAN));
	TEST_ASSERT_TRUE(pf_outputs_get(PF_OUT_POWER));

	tick(245);
	TEST_ASSERT_EQUAL(PF_MODE_HOLD, ctrl.mode);
	TEST_ASSERT_FALSE(pf_outputs_get(PF_OUT_IGNITER));
	TEST_ASSERT_TRUE(pf_sim_model()->fire_lit);

	/* settle: 40 min */
	tick(40 * 60);
	double sp = pf_f_to_c(225);
	printf("hold: pit %.1f C setpoint %.1f C u=%.2f\n", ctrl.pit_c, sp, ctrl.u_applied);
	TEST_ASSERT_DOUBLE_WITHIN(8.0, sp, ctrl.pit_c);
	TEST_ASSERT_TRUE(ctrl.target_reached);
	TEST_ASSERT_EQUAL_STRING("", ctrl.safety.error_code);

	/* step up to 275 F */
	pf_cmd c = { .type = PF_CMD_SETPOINT, .num = 275 };
	pf_cmdq_push(&c);
	tick(30 * 60);
	printf("hold2: pit %.1f C setpoint %.1f C u=%.2f\n", ctrl.pit_c, pf_f_to_c(275), ctrl.u_applied);
	TEST_ASSERT_DOUBLE_WITHIN(8.0, pf_f_to_c(275), ctrl.pit_c);

	pf_cmd_mode(PF_MODE_SHUTDOWN, 0);
	tick(1);
	TEST_ASSERT_EQUAL(PF_MODE_SHUTDOWN, ctrl.mode);
	TEST_ASSERT_FALSE(pf_outputs_get(PF_OUT_AUGER));
	TEST_ASSERT_TRUE(pf_outputs_get(PF_OUT_FAN));
	/* the cool-down runs its four minutes, then until the pit is under the hot mark (at most 12) */
	tick(245);
	TEST_ASSERT_TRUE_MESSAGE(ctrl.mode == PF_MODE_STOP || ctrl.pit_c > ctrl.cfg.restart_hot_c, "a cool pit stops on time");
	for (int i = 0; i < 480 && ctrl.mode != PF_MODE_STOP; i++) tick(1);
	TEST_ASSERT_EQUAL(PF_MODE_STOP, ctrl.mode);
	TEST_ASSERT_EQUAL_UINT(0, pf_outputs_mask());
}

/* An open lid in Hold: the controller is not asked (the pit reading is the garden's), the fan runs,
 * and the auger feeds at the rate the grill has learned holds this set point -- the fire stays where
 * it was. The pause ends when the lid is back on, which the pit shows by climbing ten degrees off
 * its low, long before the timer that backs it up. */
static void test_an_open_lid_holds_the_learned_feed_and_the_rise_closes_it(void)
{
	pf_settings_patch("cycle_data", "{\"LidOpenDetectEnabled\":true,\"LidOpenThreshold\":15,\"LidOpenPauseTime\":900,\"LidOpenResumeRise\":10}", NULL, 0);
	pf_control_reload_settings(&ctrl);
	pf_cmd_mode(PF_MODE_HOLD, 225);
	tick(250 + 40 * 60);
	printf("lid test: mode %d pit %.1f C target_reached %d lid_open %d tuning [%s]\n", ctrl.mode, ctrl.pit_c, ctrl.target_reached, ctrl.lid_open, ctrl.dbg.note);
	TEST_ASSERT_EQUAL(PF_MODE_HOLD, ctrl.mode);
	TEST_ASSERT_TRUE(ctrl.target_reached);
	/* Open the lid and wait for the drop to be noticed. How long that takes depends on how fast
	 * the barrel sheds heat, so poll for it rather than assume a fixed delay. */
	pf_sim_model()->lid_open = true;
	int waited = 0;
	while (!ctrl.lid_open && waited < 300) { tick(5); waited += 5; }
	printf("lid detected after %d s at pit %.1f C\n", waited, ctrl.pit_c);
	TEST_ASSERT_TRUE(ctrl.lid_open);
	/* through the open lid: the fan every second, the auger at the learned rate -- not off, not flat out */
	int fan_off = 0, auger_on = 0;
	for (int i = 0; i < 90; i++) { if (!pf_outputs_get(PF_OUT_FAN)) fan_off++; if (pf_outputs_get(PF_OUT_AUGER)) auger_on++; tick(1); }
	TEST_ASSERT_TRUE_MESSAGE(ctrl.lid_open, "a lid still open keeps the pause");
	TEST_ASSERT_EQUAL_INT_MESSAGE(0, fan_off, "the fan must run while the lid is open");
	TEST_ASSERT_TRUE_MESSAGE(auger_on > 0 && auger_on < 90, "the auger feeds at the learned rate, neither nothing nor flat out");
	TEST_ASSERT_DOUBLE_WITHIN_MESSAGE(0.02, ctrl.learn.u_ff, ctrl.u_raw, "the feed through the pause is the learned feed-forward");
	/* the lid goes back on: the pit bottoms out and climbs, and ten degrees off the low ends the pause */
	pf_sim_model()->lid_open = false;
	int t = 0;
	while (ctrl.lid_open && t < 800) { tick(1); t++; }
	printf("lid: pause ended %d s after the lid closed, pit %.1f C off its low of %.1f C\n", t, ctrl.pit_c - ctrl.lid_low_c, ctrl.lid_low_c);
	TEST_ASSERT_FALSE_MESSAGE(ctrl.lid_open, "control resumed");
	TEST_ASSERT_TRUE_MESSAGE(t < 700, "on the rise, not on the timer");
	TEST_ASSERT_TRUE_MESSAGE(ctrl.pit_c >= ctrl.lid_low_c + pf_delta_to_c(10, PF_UNITS_F) - 0.01, "and the rise was the ten degrees asked for");
	TEST_ASSERT_TRUE(pf_outputs_get(PF_OUT_FAN));
}

/* The lid pause from the app or the panel, rather than detected: the same rule, feed off, fan on --
 * including when it starts with the fan off, as it is in a Smoke+ off phase. */
static void test_a_lid_toggle_keeps_the_fan(void)
{
	pf_cmd_mode(PF_MODE_HOLD, 225);
	tick(250 + 40 * 60);
	TEST_ASSERT_EQUAL(PF_MODE_HOLD, ctrl.mode);
	pf_outputs_set(PF_OUT_FAN, false);
	pf_cmd c = { .type = PF_CMD_LID_TOGGLE };
	pf_cmdq_push(&c);
	tick(1);
	TEST_ASSERT_TRUE(ctrl.lid_open);
	/* the auger is not asserted off: in Hold the pause feeds at the learned rate (see above) */
	TEST_ASSERT_TRUE_MESSAGE(pf_outputs_get(PF_OUT_FAN), "a paused feed must not take the fan with it");
	tick(10);
	TEST_ASSERT_TRUE(pf_outputs_get(PF_OUT_FAN));
	pf_cmdq_push(&c);   /* and closing it ends the pause */
	tick(1);
	TEST_ASSERT_FALSE(ctrl.lid_open);
	TEST_ASSERT_TRUE(pf_outputs_get(PF_OUT_FAN));
}

/* Opening the lid, with the feed pause left off (the default). The pit falls much faster than the
 * grill can cool by itself; the controller recognises that as the lid, and the "is it getting
 * there" clock starts again, so the stall notifications wait for a recovery rather than calling a
 * cook checking the meat a grill that cannot hold. A real lid takes the pit down 20-40 C a minute;
 * the simulator's barrel is gentler, so the drop is applied directly. */
static void test_a_lid_drop_is_recognised_and_restarts_the_clock(void)
{
	pf_cmd_mode(PF_MODE_HOLD, 225);
	tick(250 + 40 * 60);
	TEST_ASSERT_TRUE(ctrl.target_reached);
	TEST_ASSERT_FALSE(ctrl.lid_event);
	double aim_before = ctrl.aim_since;
	/* 30 seconds of a lid: 0.6 C a second off the pit */
	pf_sim_model()->lid_open = true;
	for (int k = 0; k < 30; k++) {
		pf_sim_model()->pit_c -= 0.6;
		for (int i = 0; i < 8; i++) pf_sim_model()->delay[i] = pf_sim_model()->pit_c;
		tick(1);
	}
	printf("lid event %d at pit %.1f C (set point %.1f)\n", ctrl.lid_event, ctrl.pit_c, ctrl.setpoint_c);
	TEST_ASSERT_TRUE_MESSAGE(ctrl.lid_event, "a fall that fast is the lid");
	TEST_ASSERT_FALSE_MESSAGE(ctrl.lid_open, "the feed pause is a separate switch, and it is off");
	TEST_ASSERT_TRUE_MESSAGE(ctrl.aim_since > aim_before, "the clock the stall notifications read starts again");
	pf_status st; pf_status_get(&st);
	TEST_ASSERT_TRUE(st.lid_event);
	pf_sim_model()->lid_open = false;
	int t = 0;
	while (ctrl.lid_event && t < 1200) { tick(10); t += 10; }
	printf("lid event over after %d s at pit %.1f C\n", t, ctrl.pit_c);
	TEST_ASSERT_FALSE_MESSAGE(ctrl.lid_event, "and ends when the pit has recovered");
}

/* The grill's own slow drift is not a lid: a set point lowered by 20 C lets the pit fall as fast
 * as it can by itself, and that is nowhere near the lid's rate. */
static void test_a_grill_cooling_by_itself_is_not_a_lid(void)
{
	pf_cmd_mode(PF_MODE_HOLD, 275);
	tick(250 + 40 * 60);
	pf_cmd c = { .type = PF_CMD_SETPOINT, .num = 225 };
	pf_cmdq_push(&c);
	bool seen = false;
	for (int i = 0; i < 20 * 60; i++) { tick(1); if (ctrl.lid_event) seen = true; }
	TEST_ASSERT_FALSE(seen);
}

/* Lid-open detection must only trigger when pit is within [min_target, max_target) and drops
 * at least 12 F in 15 s; recovery resumes on +10 F rise or reaching setpoint, and gently caps
 * post-lid auger duty so the fire doesn't flare and burn meat. */
static void test_lid_open_range_gate_12f_15s_and_gentle_recovery(void)
{
	pf_settings_patch("cycle_data", "{\"LidOpenDetectEnabled\":true,\"LidOpenPauseTime\":600,\"LidOpenResumeRise\":10}", NULL, 0);
	pf_control_reload_settings(&ctrl);
	pf_cmd_mode(PF_MODE_HOLD, 225);
	tick(250 + 40 * 60);
	TEST_ASSERT_EQUAL(PF_MODE_HOLD, ctrl.mode);

	/* 1. Below controller min_target (160 F): a 15 F drop in 15 s must NOT trigger lid open */
	pf_sim_model()->pit_c = pf_f_to_c(145);
	for (int i = 0; i < 8; i++) pf_sim_model()->delay[i] = pf_sim_model()->pit_c;
	tick(25);
	ctrl.lid_hist_n = 0; ctrl.lid_open = false; ctrl.lid_event = false;
	for (int k = 0; k < 15; k++) {
		pf_sim_model()->pit_c -= pf_delta_to_c(1.1, PF_UNITS_F);
		for (int i = 0; i < 8; i++) pf_sim_model()->delay[i] = pf_sim_model()->pit_c;
		tick(1);
	}
	TEST_ASSERT_FALSE_MESSAGE(ctrl.lid_open, "below min_target must not trigger lid_open");
	TEST_ASSERT_FALSE_MESSAGE(ctrl.lid_event, "below min_target must not trigger lid_event");

	/* 2. Above controller max_target (550 F): a 15 F drop in 15 s must NOT trigger lid open */
	pf_sim_model()->pit_c = pf_f_to_c(570);
	for (int i = 0; i < 8; i++) pf_sim_model()->delay[i] = pf_sim_model()->pit_c;
	tick(25);
	ctrl.lid_hist_n = 0; ctrl.lid_open = false; ctrl.lid_event = false;
	for (int k = 0; k < 15; k++) {
		pf_sim_model()->pit_c -= pf_delta_to_c(1.1, PF_UNITS_F);
		for (int i = 0; i < 8; i++) pf_sim_model()->delay[i] = pf_sim_model()->pit_c;
		tick(1);
	}
	TEST_ASSERT_FALSE_MESSAGE(ctrl.lid_open, "at/above max_target must not trigger lid_open");
	TEST_ASSERT_FALSE_MESSAGE(ctrl.lid_event, "at/above max_target must not trigger lid_event");

	/* 3. Inside [min_target, max_target) at 225 F: a 12+ F drop in 15 s DOES trigger */
	pf_sim_model()->pit_c = pf_f_to_c(225);
	for (int i = 0; i < 8; i++) pf_sim_model()->delay[i] = pf_sim_model()->pit_c;
	tick(25);
	ctrl.lid_hist_n = 0; ctrl.lid_open = false; ctrl.lid_event = false;
	for (int k = 0; k < 15; k++) {
		pf_sim_model()->pit_c -= pf_delta_to_c(1.0, PF_UNITS_F);
		for (int i = 0; i < 8; i++) pf_sim_model()->delay[i] = pf_sim_model()->pit_c;
		tick(1);
	}
	TEST_ASSERT_TRUE_MESSAGE(ctrl.lid_open, "15 F drop in 15 s at 225 F must trigger lid_open");
	TEST_ASSERT_TRUE_MESSAGE(ctrl.lid_event, "15 F drop in 15 s at 225 F must trigger lid_event");

	/* 4. Pit stops dropping and rises 10 F -> exits lid_open into gentle lid_recovering */
	double low_c = ctrl.lid_low_c;
	pf_sim_model()->pit_c = low_c + pf_delta_to_c(11.0, PF_UNITS_F);
	for (int i = 0; i < 8; i++) pf_sim_model()->delay[i] = pf_sim_model()->pit_c;
	for (int k = 0; k < 20 && ctrl.lid_open; k++) {
		pf_sim_model()->pit_c = low_c + pf_delta_to_c(11.0, PF_UNITS_F);
		for (int i = 0; i < 8; i++) pf_sim_model()->delay[i] = pf_sim_model()->pit_c;
		tick(1);
	}
	TEST_ASSERT_FALSE_MESSAGE(ctrl.lid_open, "+10 F rise off low must end lid_open");
	TEST_ASSERT_TRUE_MESSAGE(ctrl.lid_recovering, "must enter gentle lid_recovering when still below setpoint");
	/* Run a couple of cycles and confirm duty is gently capped well below u_max */
	tick(30);
	TEST_ASSERT_TRUE_MESSAGE(ctrl.u_applied < ctrl.cfg.u_max - 0.1, "gentle recovery must not slam auger to u_max");

	/* 5. Reaching setpoint while lid_open also immediately resumes control (even before +10 F rise) */
	pf_sim_model()->pit_c = pf_f_to_c(225);
	for (int i = 0; i < 8; i++) pf_sim_model()->delay[i] = pf_sim_model()->pit_c;
	tick(25);
	ctrl.lid_hist_n = 0; ctrl.lid_open = false; ctrl.lid_event = false;
	for (int k = 0; k < 15; k++) {
		pf_sim_model()->pit_c -= pf_delta_to_c(1.0, PF_UNITS_F);
		for (int i = 0; i < 8; i++) pf_sim_model()->delay[i] = pf_sim_model()->pit_c;
		tick(1);
	}
	TEST_ASSERT_TRUE(ctrl.lid_open);
	/* Lower setpoint to 217 F while lid is open at ~210 F; rising to 218 F (+8 F < 10 F) hits setpoint */
	pf_cmd sp_cmd = { .type = PF_CMD_SETPOINT, .num = 217 };
	pf_cmdq_push(&sp_cmd);
	for (int k = 0; k < 20 && ctrl.lid_open; k++) {
		pf_sim_model()->pit_c = pf_f_to_c(218);
		for (int i = 0; i < 8; i++) pf_sim_model()->delay[i] = pf_sim_model()->pit_c;
		tick(1);
	}
	TEST_ASSERT_FALSE_MESSAGE(ctrl.lid_open, "reaching setpoint must end lid_open immediately");
	TEST_ASSERT_FALSE_MESSAGE(ctrl.lid_recovering, "already at setpoint, no recovery ramp needed");
}

/* An overtemperature on a pit that then falls keeps its cool-down fan. */
static void test_overtemp_with_a_falling_pit_keeps_the_fan(void)
{
	pf_cmd_mode(PF_MODE_HOLD, 225);
	tick(250 + 10 * 60);
	pf_sim_model()->pit_c = pf_f_to_c(660);
	for (int i = 0; i < 8; i++) pf_sim_model()->delay[i] = pf_sim_model()->pit_c;
	for (int i = 0; i < 30 && ctrl.mode != PF_MODE_ERROR; i++) tick(1);
	TEST_ASSERT_EQUAL(PF_MODE_ERROR, ctrl.mode);
	pf_sim_model()->pit_c = pf_f_to_c(600);
	for (int i = 0; i < 8; i++) pf_sim_model()->delay[i] = pf_sim_model()->pit_c;
	tick(20);
	TEST_ASSERT_TRUE_MESSAGE(pf_outputs_get(PF_OUT_FAN), "falling pit: cool-down fan runs");
	TEST_ASSERT_FALSE(pf_outputs_get(PF_OUT_AUGER));
}

/* ---- the safety audit's findings, each proven ---- */

/* The fire goes out mid-Hold and stays out. Twenty degrees under the set point is a flame-out and
 * is relit; the relight that does not catch is a failed start, and the grill stops. */
static void test_a_dead_pot_is_not_fed_for_long(void)
{
	real_plant();
	pf_cmd_mode(PF_MODE_HOLD, 225);
	until_mode(PF_MODE_HOLD, 900);
	tick(30 * 60);
	TEST_ASSERT_EQUAL(PF_MODE_HOLD, ctrl.mode);
	TEST_ASSERT_TRUE(ctrl.target_reached);
	double sp = ctrl.setpoint_c;
	/* the fire goes out for good: the twenty-degree drop is a flame-out, and it is relit */
	int t = 0;
	while (ctrl.mode == PF_MODE_HOLD && t < 30 * 60) { dead_pot(5); t += 5; }
	double fell_f = pf_delta_from_c(sp - ctrl.pit_c, PF_UNITS_F);
	printf("dead pot: Relight after %d s, %.1f F below the set point\n", t, fell_f);
	TEST_ASSERT_EQUAL_MESSAGE(PF_MODE_REIGNITE, ctrl.mode, "a twenty-degree drop is relit");
	TEST_ASSERT_TRUE_MESSAGE(fell_f >= 19 && fell_f < 36, "the drop, plus the minute it has to stand and the half-minute filter");
	TEST_ASSERT_TRUE(pf_outputs_get(PF_OUT_IGNITER));
	/* the relight does not catch: no rise in its time is a failed start, and the grill stops */
	double fed0 = ctrl.auger_total_on_s;
	int r = 0;
	while (ctrl.mode == PF_MODE_REIGNITE && r < 15 * 60) { dead_pot(5); r += 5; }
	double on = ctrl.cfg.ss_prof[ctrl.ss_profile].augerontime, off = ctrl.cfg.smoke_off_s + ctrl.cfg.ss_prof[ctrl.ss_profile].p_mode * 10;
	double duty = (ctrl.auger_total_on_s - fed0) / (double)r;
	double hold = pf_learning_uff(sp, ctrl.ambient_c, ctrl.cfg.u_min, ctrl.cfg.u_max, NULL);   /* the most it can be: fed for below the set point */
	printf("dead pot: %s after %d s of Relight, auger duty %.2f against the startup feed's %.2f and the holding rate's %.2f\n",
	       ctrl.safety.error_code, r, duty, on / (on + off), hold);
	TEST_ASSERT_EQUAL(PF_MODE_ERROR, ctrl.mode);
	TEST_ASSERT_EQUAL_STRING("E04_STARTUP_FAILED", ctrl.safety.error_code);
	TEST_ASSERT_TRUE_MESSAGE(r <= ctrl.cfg.ss_prove_s + 5, "within the Smart Start time");
	TEST_ASSERT_TRUE_MESSAGE(duty <= fmax(on / (on + off), hold) + 0.05, "fed no faster than the holding rate");
	TEST_ASSERT_FALSE(pf_outputs_get(PF_OUT_AUGER));
	TEST_ASSERT_FALSE(pf_outputs_get(PF_OUT_IGNITER));
}

/* A fire that dies before the pit has reached its set point is caught by the same rule, measured
 * from the highest the pit had climbed, rather than at the floor with the controller at full feed. */
static void test_a_fire_lost_on_the_way_up_is_caught_at_the_drop(void)
{
	pf_cmd_mode(PF_MODE_HOLD, 450);
	until_mode(PF_MODE_HOLD, 900);
	tick(4 * 60);
	TEST_ASSERT_EQUAL(PF_MODE_HOLD, ctrl.mode);
	TEST_ASSERT_FALSE_MESSAGE(ctrl.target_reached, "still climbing");
	double peak = ctrl.safety.peak_c;
	int t = 0;
	while (ctrl.mode == PF_MODE_HOLD && t < 30 * 60) { dead_pot(5); t += 5; if (ctrl.safety.peak_c > peak) peak = ctrl.safety.peak_c; }
	double fell_f = pf_delta_from_c(peak - ctrl.pit_c, PF_UNITS_F);
	printf("on the way up: Relight after %d s, %.1f F below a peak of %.0f F\n", t, fell_f, pf_from_c(peak, PF_UNITS_F));
	TEST_ASSERT_EQUAL_MESSAGE(PF_MODE_REIGNITE, ctrl.mode, "a climbing pit falling back from its peak is a flame-out");
	TEST_ASSERT_TRUE_MESSAGE(fell_f >= 19, "not before the drop; the default plant cools unrealistically fast, so the minute it must stand takes it well past");
}

/* A fresh fire flares. A minute into a 400 F hold on this grill the raw pit read 183, 202, 227, 178 F
 * in ten seconds, and 128 down to 107 in nine, and the rule took each flare for the peak and the
 * next sample for the fire going out: three 400 F holds in a row were relit or stopped with the fire
 * burning. A flaring fire is not a lost one. */
static void test_a_flaring_fire_is_not_a_flame_out(void)
{
	real_plant();
	pf_cmd_mode(PF_MODE_HOLD, 400);
	until_mode(PF_MODE_HOLD, 900);
	tick(60);
	TEST_ASSERT_EQUAL(PF_MODE_HOLD, ctrl.mode);
	int left = ctrl.safety.reignite_retries_left;
	/* eight flares a minute apart: up 27 F for three seconds, then 45 F under that for five */
	for (int k = 0; k < 8; k++) {
		double p0 = pf_sim_model()->pit_c;
		pf_sim_model()->pit_c = p0 + 15; tick(3);
		pf_sim_model()->pit_c = p0 - 12; tick(5);
		pf_sim_model()->pit_c = p0; tick(52);
		TEST_ASSERT_EQUAL_MESSAGE(PF_MODE_HOLD, ctrl.mode, "a flare is not a flame-out");
	}
	TEST_ASSERT_EQUAL_INT_MESSAGE(left, ctrl.safety.reignite_retries_left, "no relight was spent");
	TEST_ASSERT_EQUAL_STRING("", ctrl.safety.error_code);
	/* and the same fire, really out, is still caught */
	int t = 0;
	while (ctrl.mode == PF_MODE_HOLD && t < 30 * 60) { dead_pot(5); t += 5; }
	printf("flares ignored; the dead pot was relit after %d s\n", t);
	TEST_ASSERT_EQUAL(PF_MODE_REIGNITE, ctrl.mode);
}

/* Hold from Manual goes through Startup: straight to Hold fed a cold pot with no igniter. */
static void test_hold_from_manual_lights_first(void)
{
	pf_cmd_mode(PF_MODE_MANUAL, 0);
	tick(2);
	TEST_ASSERT_EQUAL(PF_MODE_MANUAL, ctrl.mode);
	pf_cmd_mode(PF_MODE_HOLD, 225);
	tick(2);
	TEST_ASSERT_EQUAL(PF_MODE_STARTUP, ctrl.mode);
	TEST_ASSERT_TRUE(pf_outputs_get(PF_OUT_IGNITER));
}

/* A kilogram prime is one auger run at most, not an hour-long wait before lighting. */
static void test_a_huge_prime_is_clamped(void)
{
	pf_cmd c = { .type = PF_CMD_PRIME, .num = 1000 };
	strcpy(c.str, "Startup");
	pf_cmdq_push(&c);
	tick(2);
	TEST_ASSERT_EQUAL(PF_MODE_PRIME, ctrl.mode);
	TEST_ASSERT_TRUE(ctrl.prime_duration_s <= ctrl.cfg.auger_max_on_s);
	tick(ctrl.prime_duration_s + 3);
	TEST_ASSERT_TRUE_MESSAGE(ctrl.mode != PF_MODE_PRIME, "prime over when the feed is");
}

/* Reignite and Prime are not requests anyone may make of a burning grill. */
static void test_reignite_and_prime_cannot_be_requested_mid_cook(void)
{
	pf_cmd_mode(PF_MODE_HOLD, 225);
	tick(250 + 5 * 60);
	pf_cmd_mode(PF_MODE_REIGNITE, 0); tick(2);
	TEST_ASSERT_EQUAL(PF_MODE_HOLD, ctrl.mode);
	pf_cmd_mode(PF_MODE_PRIME, 0); tick(2);
	TEST_ASSERT_EQUAL(PF_MODE_HOLD, ctrl.mode);
}

/* The peak the flame-out rule measures a fall from is the highest the pit has been, the arrival's
 * overshoot included. A set point raised from a settled hold put the reference back on that peak
 * until the new set point was reached, and a pit sitting on 225 F under a 248 F peak was a
 * "flame-out" a minute later: a relight over a burning fire, and the cook's one retry spent. */
static void test_raising_the_set_point_is_not_a_flame_out(void)
{
	real_plant();
	pf_cmd_mode(PF_MODE_HOLD, 225);
	until_mode(PF_MODE_HOLD, 900);
	tick(40 * 60);
	TEST_ASSERT_EQUAL(PF_MODE_HOLD, ctrl.mode);
	int left = ctrl.safety.reignite_retries_left;
	ctrl.safety.peak_c = ctrl.pit_c + 13.0;        /* the arrival went 23 F over, as it did on the grill */
	pf_cmd_mode(PF_MODE_HOLD, 300);
	for (int k = 0; k < 20; k++) {
		tick(60);
		TEST_ASSERT_EQUAL_MESSAGE(PF_MODE_HOLD, ctrl.mode, "a raised set point is a climb, not a lost fire");
	}
	TEST_ASSERT_EQUAL_INT_MESSAGE(left, ctrl.safety.reignite_retries_left, "no relight was spent");
	TEST_ASSERT_EQUAL_STRING("", ctrl.safety.error_code);
	/* and a fire that really goes out on the way up is still caught */
	int t = 0;
	while (ctrl.mode == PF_MODE_HOLD && t < 30 * 60) { dead_pot(5); t += 5; }
	TEST_ASSERT_EQUAL(PF_MODE_REIGNITE, ctrl.mode);
}

/* Start asked for again while the grill is lit is refused: it used to begin the light afresh, with
 * the igniter's on-time, its lock-out and the relight count all back to zero. */
static void test_start_requested_again_while_lit_is_refused(void)
{
	pf_cmd_mode(PF_MODE_HOLD, 225);
	tick(250 + 5 * 60);
	TEST_ASSERT_EQUAL(PF_MODE_HOLD, ctrl.mode);
	double since = ctrl.mode_start;
	pf_cmd_mode(PF_MODE_STARTUP, 0); tick(2);
	TEST_ASSERT_EQUAL(PF_MODE_HOLD, ctrl.mode);
	TEST_ASSERT_EQUAL_DOUBLE(since, ctrl.mode_start);
}

/* A set point above the overtemperature limit is held below it. */
static void test_a_set_point_cannot_reach_the_limit(void)
{
	pf_cmd_mode(PF_MODE_HOLD, 900);
	tick(3);
	TEST_ASSERT_DOUBLE_WITHIN(0.1, pf_f_to_c(550), ctrl.setpoint_c);
	pf_cmd c = { .type = PF_CMD_SETPOINT, .num = 120 };
	pf_cmdq_push(&c);
	tick(1);
	TEST_ASSERT_DOUBLE_WITHIN(0.1, pf_f_to_c(160), ctrl.setpoint_c);
}

/* Recovery is once per cook, and never for a light that was not confirmed. */
static void test_recovery_is_refused_when_it_is_not_safe(void)
{
	pf_settings_patch("safety", "{\"power_loss\":{\"recovery\":true,\"max_s\":300}}", NULL, 0);
	pf_control_shutdown(&ctrl);
	pf_control_init(&ctrl, true);
	tick(2);
	char once[512];
	snprintf(once, sizeof once, "{\"mode\":\"Hold\",\"saved_wall\":%.0f,\"setpoint_c\":107,\"recoveries\":1,\"boot_id\":\"x\"}", pf_wall() - 30);
	TEST_ASSERT_TRUE(pf_control_recover(&ctrl, once, now));
	TEST_ASSERT_EQUAL_MESSAGE(PF_MODE_ERROR, ctrl.mode, "a second recovery in one cook");
	TEST_ASSERT_EQUAL_STRING("E08_POWER_LOSS", ctrl.safety.error_code);

	pf_control_shutdown(&ctrl);
	pf_control_init(&ctrl, true);
	tick(2);
	char unlit[512];
	snprintf(unlit, sizeof unlit, "{\"mode\":\"Startup\",\"saved_wall\":%.0f,\"coldstart_active\":true,\"coldstart_reached\":false}", pf_wall() - 30);
	TEST_ASSERT_TRUE(pf_control_recover(&ctrl, unlit, now));
	TEST_ASSERT_EQUAL_MESSAGE(PF_MODE_ERROR, ctrl.mode, "a light never confirmed is not lit again");
	TEST_ASSERT_FALSE(pf_outputs_get(PF_OUT_IGNITER));
}

/* Stop, however it arrives, ends a recipe: it used to read the Stop as its step ending and relight. */
static void test_a_stop_request_ends_a_recipe(void)
{
	ctrl.recipe.active = true;
	pf_cmd_mode(PF_MODE_STOP, 0);
	tick(2);
	TEST_ASSERT_FALSE(ctrl.recipe.active);
}

/* Smoke has no relight assist: it feeds at the startup rate already, and the floor stops a dead pot. */
static void test_a_dead_pot_in_smoke_is_caught(void)
{
	real_plant();
	pf_cmd_mode(PF_MODE_SMOKE, 0);
	until_mode(PF_MODE_SMOKE, 900);
	tick(20 * 60);
	TEST_ASSERT_EQUAL(PF_MODE_SMOKE, ctrl.mode);
	int t = 0;
	while (ctrl.mode == PF_MODE_SMOKE && t < 90 * 60) { dead_pot(5); t += 5; }
	printf("dead pot in smoke: %s after %d s at pit %.0f F\n", pf_mode_name(ctrl.mode), t, pf_from_c(ctrl.pit_c, PF_UNITS_F));
	TEST_ASSERT_EQUAL(PF_MODE_REIGNITE, ctrl.mode);
	int r = 0;
	while (ctrl.mode == PF_MODE_REIGNITE && r < 15 * 60) { dead_pot(5); r += 5; }
	TEST_ASSERT_EQUAL(PF_MODE_ERROR, ctrl.mode);
	TEST_ASSERT_EQUAL_STRING("E04_STARTUP_FAILED", ctrl.safety.error_code);
}

static void test_overtemp_errors(void)
{
	pf_cmd_mode(PF_MODE_HOLD, 225);
	tick(250 + 10 * 60);
	pf_sim_model()->pit_c = pf_f_to_c(660);
	for (int i = 0; i < 8; i++) pf_sim_model()->delay[i] = pf_sim_model()->pit_c;
	tick(15);
	TEST_ASSERT_EQUAL(PF_MODE_ERROR, ctrl.mode);
	TEST_ASSERT_EQUAL_STRING("E01_OVERTEMP", ctrl.safety.error_code);
	TEST_ASSERT_EQUAL_STRING("Overheat: pit 660°F, limit 650°F", ctrl.safety.error_msg);
	TEST_ASSERT_FALSE(pf_outputs_get(PF_OUT_AUGER));
	TEST_ASSERT_FALSE(pf_outputs_get(PF_OUT_IGNITER));
	TEST_ASSERT_TRUE_MESSAGE(pf_outputs_get(PF_OUT_FAN), "the cool-down fan runs");
	/* the pit goes on climbing after the error: a fan now would be feeding a fire, so it stops */
	pf_sim_model()->pit_c = pf_f_to_c(690);
	for (int i = 0; i < 8; i++) pf_sim_model()->delay[i] = pf_sim_model()->pit_c;
	tick(15);
	TEST_ASSERT_FALSE(pf_outputs_get(PF_OUT_FAN));
	/* only Stop is accepted */
	pf_cmd_mode(PF_MODE_HOLD, 225);
	tick(1);
	TEST_ASSERT_EQUAL(PF_MODE_ERROR, ctrl.mode);
	pf_cmd_simple(PF_CMD_STOP);
	tick(1);
	TEST_ASSERT_EQUAL(PF_MODE_STOP, ctrl.mode);
}

/* Stop is off with the power still on: nothing is cooking, nothing is being controlled, and the
   app shows the pit as zero. Logging a row every few seconds through the days between cooks is SD
   card wear spent recording room temperature, and it fills the history with a flat line that means
   nothing. Monitor is the mode for watching without running, and it still logs. */
static int history_rows(void)
{
	pf_history_flush();
	sqlite3_stmt *st;
	int n = 0;
	if (sqlite3_prepare_v2(pf_db_handle(), "SELECT COUNT(*) FROM history_probe", -1, &st, NULL) == SQLITE_OK) {
		if (sqlite3_step(st) == SQLITE_ROW) n = sqlite3_column_int(st, 0);
		sqlite3_finalize(st);
	}
	return n;
}

static void test_stop_records_nothing(void)
{
	pf_cmd_simple(PF_CMD_STOP);
	tick(30);
	TEST_ASSERT_EQUAL(PF_MODE_STOP, ctrl.mode);

	int before = history_rows();
	tick(10 * 60);
	int after = history_rows();
	printf("stopped: %d history rows before, %d after ten minutes\n", before, after);
	TEST_ASSERT_EQUAL_INT_MESSAGE(before, after, "a stopped grill should not be writing rows");

	/* Monitor is the watch-without-running mode, and it does log */
	pf_cmd_mode(PF_MODE_MONITOR, 0);
	tick(5 * 60);
	int monitored = history_rows();
	printf("monitoring: %d rows\n", monitored);
	TEST_ASSERT_TRUE_MESSAGE(monitored > after, "Monitor is for watching, so it should record");
	pf_cmd_simple(PF_CMD_STOP);
	tick(10);
}

/* A flame-out in Hold -- the pit twenty degrees under its set point -- is relit through the Smart
   Start sequence, once per cook by default; the next one stops the grill. */
static void test_flameout_protection_lights_the_igniter_and_recovers(void)
{
	real_plant();
	pf_cmd_mode(PF_MODE_HOLD, 225);
	until_mode(PF_MODE_HOLD, 900);
	tick(20 * 60);
	TEST_ASSERT_TRUE(ctrl.target_reached);
	TEST_ASSERT_FALSE(pf_outputs_get(PF_OUT_IGNITER));
	/* the fire goes out with the grill on its target; the pot empties */
	pf_sim_model()->fire_lit = false;
	pf_sim_model()->pot_pellets_g = 0;
	double t = until_mode(PF_MODE_REIGNITE, 30 * 60);
	printf("relight after %.0f s at pit %.1f F\n", t, pf_from_c(ctrl.pit_c, PF_UNITS_F));
	TEST_ASSERT_EQUAL(PF_MODE_REIGNITE, ctrl.mode);
	TEST_ASSERT_TRUE(pf_outputs_get(PF_OUT_IGNITER));
	TEST_ASSERT_TRUE(ctrl.safety.ss_active);
	/* the Relight runs Smart Start: the pellets it feeds catch, the rise proves it, and the grill
	 * goes back to Hold at the same set point, heating */
	t = until_mode(PF_MODE_HOLD, 15 * 60);
	printf("back in Hold after %.0f s of Relight\n", t);
	TEST_ASSERT_EQUAL(PF_MODE_HOLD, ctrl.mode);
	TEST_ASSERT_DOUBLE_WITHIN(0.1, pf_f_to_c(225), ctrl.setpoint_c);
	TEST_ASSERT_TRUE(ctrl.safety.heating);
	TEST_ASSERT_EQUAL_INT(0, ctrl.safety.reignite_retries_left);
	/* a second flame-out in the cook has no relight left: the grill stops */
	tick(20 * 60);
	pf_sim_model()->fire_lit = false;
	pf_sim_model()->pot_pellets_g = 0;
	int k = 0;
	while (ctrl.mode == PF_MODE_HOLD && k < 40 * 60) { dead_pot(5); k += 5; }
	TEST_ASSERT_EQUAL(PF_MODE_ERROR, ctrl.mode);
	TEST_ASSERT_EQUAL_STRING("E02_FLAMEOUT", ctrl.safety.error_code);
}

/* Lowering the set point makes the grill starve the fire and coast, and a starved fire and a dead
   one cool alike, so the fire is proven where it can be: when the pit reaches the new set point the
   igniter runs for the proving time while the controller brings the feed back. */
static void test_a_big_step_down_lights_the_igniter_at_the_crossing(void)
{
	pf_cmd_mode(PF_MODE_HOLD, 300);
	until_mode(PF_MODE_HOLD, 900);
	tick(25 * 60);
	TEST_ASSERT_TRUE(ctrl.target_reached);
	TEST_ASSERT_FALSE(pf_outputs_get(PF_OUT_IGNITER));
	{ pf_cmd sp = { .type = PF_CMD_SETPOINT, .num = 225 }; pf_cmdq_push(&sp); }
	tick(5);
	TEST_ASSERT_TRUE_MESSAGE(ctrl.safety.stepdown_armed, "a lower set point with the pit above it arms the proof");
	TEST_ASSERT_FALSE_MESSAGE(pf_outputs_get(PF_OUT_IGNITER), "nothing while the pit coasts down");
	double t = 0;
	while (!ctrl.safety.proving && t < 90 * 60) { tick(1); t += 1; }
	double below_f = pf_from_c(ctrl.setpoint_c, PF_UNITS_F) - pf_from_c(ctrl.pit_c, PF_UNITS_F);
	printf("step-down: igniter on after %.0f s, %.1f F below the new set point\n", t, below_f);
	TEST_ASSERT_TRUE_MESSAGE(ctrl.safety.proving, "reaching the lowered set point starts the proof");
	TEST_ASSERT_TRUE(pf_outputs_get(PF_OUT_IGNITER));
	TEST_ASSERT_TRUE_MESSAGE(below_f < 2, "at the set point, not after an undershoot");
	/* the igniter runs its proving time and goes off; the grill holds the new set point */
	tick(ctrl.cfg.relight_prove_s - 5);
	TEST_ASSERT_TRUE(pf_outputs_get(PF_OUT_IGNITER));
	tick(10);
	TEST_ASSERT_FALSE(pf_outputs_get(PF_OUT_IGNITER));
	TEST_ASSERT_FALSE(ctrl.safety.proving);
	tick(30 * 60);
	TEST_ASSERT_EQUAL(PF_MODE_HOLD, ctrl.mode);
	TEST_ASSERT_DOUBLE_WITHIN(8.0, pf_f_to_c(225), ctrl.pit_c);
}

/* With relighting switched off, a flame-out stops the grill instead. */
static void test_flameout_reignites_then_errors(void)
{
	real_plant();
	pf_settings_patch("safety", "{\"relight_enabled\":false}", NULL, 0);
	pf_control_reload_settings(&ctrl);
	pf_cmd_mode(PF_MODE_HOLD, 225);
	until_mode(PF_MODE_HOLD, 900);
	tick(20 * 60);
	int t = 0;
	while (ctrl.mode == PF_MODE_HOLD && t < 40 * 60) { dead_pot(5); t += 5; }
	TEST_ASSERT_EQUAL(PF_MODE_ERROR, ctrl.mode);
	TEST_ASSERT_EQUAL_STRING("E02_FLAMEOUT", ctrl.safety.error_code);
	TEST_ASSERT_FALSE(pf_outputs_get(PF_OUT_IGNITER));
	TEST_ASSERT_FALSE(pf_outputs_get(PF_OUT_AUGER));
}

static void test_coldstart_winter(void)
{
	pf_sim_reset(-5.0); /* 23 F */
	tick(15);
	pf_cmd_mode(PF_MODE_HOLD, 225);
	tick(1);
	TEST_ASSERT_EQUAL(PF_MODE_STARTUP, ctrl.mode);
	TEST_ASSERT_TRUE(ctrl.safety.ss_active);
	double t = 0;
	while (!ctrl.safety.ss_proven && t < 400) { tick(1); t += 1; }
	double low = ctrl.safety.ss_baseline_c;
	printf("winter: proven after %.0f s from a low of %.1f F\n", t, pf_from_c(low, PF_UNITS_F));
	TEST_ASSERT_TRUE(ctrl.safety.ss_proven);
	TEST_ASSERT_TRUE(t <= ctrl.cfg.ss_prove_s);
	TEST_ASSERT_DOUBLE_WITHIN(1.5, -5.0, low);
	/* startup ends at the exit rise, not on a timer */
	t += until_mode(PF_MODE_HOLD, 400);
	double rise_f = pf_delta_from_c(ctrl.safety.filt_c - low, PF_UNITS_F);
	printf("winter: Hold after %.0f s, %.1f F over the low\n", t, rise_f);
	TEST_ASSERT_EQUAL(PF_MODE_HOLD, ctrl.mode);
	TEST_ASSERT_TRUE(rise_f >= 12);
	TEST_ASSERT_TRUE(ctrl.safety.heating);
	/* Heating, then at temperature */
	{
		tick(2);
		pf_status st; pf_status_get(&st);
		cJSON *j = pf_status_to_json(&st, PF_UNITS_F);
		TEST_ASSERT_TRUE(pf_json_bool(j, "heating.active", false));
		TEST_ASSERT_EQUAL_STRING("Heating to 225°F", pf_json_str(j, "heating.text", ""));
		cJSON_Delete(j);
	}
	tick(40 * 60);
	TEST_ASSERT_EQUAL(PF_MODE_HOLD, ctrl.mode);
	TEST_ASSERT_FALSE(ctrl.safety.heating);
	TEST_ASSERT_EQUAL_STRING("", ctrl.safety.error_code);
	TEST_ASSERT_DOUBLE_WITHIN(10.0, pf_f_to_c(225), ctrl.pit_c);
	TEST_ASSERT_DOUBLE_WITHIN(3.0, -5.0, ctrl.ambient_c);
}

static void test_coldstart_failure(void)
{
	/* the igniter's heat does not reach the probe, as on Ryan's grill: no rise at all */
	pf_sim_reset(-34.0);   /* -30 F */
	pf_sim_model()->igniter_heat_c = 0;
	tick(3);
	pf_cmd_mode(PF_MODE_HOLD, 225);
	dead_pot(200);
	TEST_ASSERT_EQUAL(PF_MODE_STARTUP, ctrl.mode);
	/* a rise too small proves nothing */
	pf_sim_model()->pit_c += pf_delta_to_c(2, PF_UNITS_F);
	for (int i = 0; i < 8; i++) pf_sim_model()->delay[i] = pf_sim_model()->pit_c;
	dead_pot(40);
	TEST_ASSERT_FALSE(ctrl.safety.ss_proven);
	/* At -30 F, dynamic cold-weather startup budget extends past 5 min up to 10 min */
	dead_pot(70);
	TEST_ASSERT_EQUAL(PF_MODE_STARTUP, ctrl.mode);
	dead_pot(310);
	TEST_ASSERT_EQUAL(PF_MODE_ERROR, ctrl.mode);
	TEST_ASSERT_EQUAL_STRING("E04_STARTUP_FAILED", ctrl.safety.error_code);
	TEST_ASSERT_FALSE(pf_outputs_get(PF_OUT_AUGER));
}

/* The worst case for the small rise: the igniter alone lifts the pit past it with nothing alight.
 * The exit rise is what the igniter cannot fake, so a fire that never came is still a failed start,
 * inside two Smart Start windows, and never handed to Hold. */
static void test_the_igniter_alone_cannot_pass_smart_start(void)
{
	pf_sim_reset(10.0);
	pf_sim_model()->igniter_heat_c = 6.0;
	tick(3);
	pf_cmd_mode(PF_MODE_HOLD, 225);
	tick(1);
	int t = 0;
	while (ctrl.mode == PF_MODE_STARTUP && t < 15 * 60) { dead_pot(5); t += 5; }
	printf("igniter only: %s after %d s (small rise %s)\n", pf_mode_name(ctrl.mode), t, ctrl.safety.ss_proven ? "seen" : "not seen");
	TEST_ASSERT_EQUAL(PF_MODE_ERROR, ctrl.mode);
	TEST_ASSERT_EQUAL_STRING("E04_STARTUP_FAILED", ctrl.safety.error_code);
	TEST_ASSERT_TRUE(t <= 2 * ctrl.cfg.ss_prove_s + 10);
}

/* Smart Start with what ships: on, five minutes. A fire that never lights is still lighting at
 * four and a half minutes and in error by just after five -- and it is not lit a second time. */
static void test_smart_start_defaults_error_after_five_minutes(void)
{
	pf_sim_reset(10.0);
	pf_sim_model()->igniter_heat_c = 0;
	tick(3);
	pf_cmd_mode(PF_MODE_HOLD, 225);
	int t = 0;
	for (; t < 270; t += 5) { tick(5); pf_sim_model()->pot_pellets_g = 0; pf_sim_model()->fire_lit = false; }
	TEST_ASSERT_TRUE_MESSAGE(ctrl.mode == PF_MODE_STARTUP, "still lighting at 4.5 min");
	for (; t < 330; t += 5) { tick(5); pf_sim_model()->pot_pellets_g = 0; pf_sim_model()->fire_lit = false; }
	TEST_ASSERT_EQUAL_MESSAGE(PF_MODE_ERROR, ctrl.mode, "no rise by 5 min: error");
	TEST_ASSERT_EQUAL_STRING("E04_STARTUP_FAILED", ctrl.safety.error_code);
	TEST_ASSERT_FALSE_MESSAGE(pf_outputs_get(PF_OUT_IGNITER), "and nothing is lit again");
}

/* Startup ended by hand on a pot that never lit: the pit never climbs, so nothing falls either. The
 * heating watch is what catches it -- no gain in the Smart Start time below the minimum target is a
 * failed start, not a relight of a pot full of pellets. */
static void test_a_stalled_heat_up_is_a_failed_start(void)
{
	pf_sim_reset(10.0);
	tick(3);
	pf_cmd_mode(PF_MODE_HOLD, 225);
	dead_pot(30);
	pf_cmd skip = { .type = PF_CMD_MODE, .mode = PF_MODE_HOLD, .num = 225, .flag = true };
	pf_cmdq_push(&skip);
	dead_pot(2);
	TEST_ASSERT_EQUAL(PF_MODE_HOLD, ctrl.mode);
	TEST_ASSERT_TRUE(ctrl.safety.heating);
	int t = 0;
	while (ctrl.mode == PF_MODE_HOLD && t < 20 * 60) { dead_pot(5); t += 5; }
	printf("stalled heat-up: %s after %d s\n", ctrl.safety.error_code, t);
	TEST_ASSERT_EQUAL(PF_MODE_ERROR, ctrl.mode);
	TEST_ASSERT_EQUAL_STRING("E04_STARTUP_FAILED", ctrl.safety.error_code);
	TEST_ASSERT_TRUE(t <= ctrl.cfg.ss_prove_s + 10);
}

/* -30 F outside, on Ryan's grill's own plant. Every Smart Start threshold is a rise over the grill's
 * lowest reading, so the cold moves where it starts and nothing else: proven, handed over, heating,
 * and never a failed start while the fire burns -- even where Smoke settles far under the minimum. */
static void test_a_start_at_minus_thirty(void)
{
	real_plant();
	pf_sim_reset(-34.4);   /* -30 F */
	pf_sim_model()->igniter_heat_c = 0;
	tick(15);
	pf_cmd_mode(PF_MODE_HOLD, 225);
	tick(1);
	double t = 0;
	while (!ctrl.safety.ss_proven && t < 400) { tick(1); t += 1; }
	printf("-30 F: proven after %.0f s from %.1f F\n", t, pf_from_c(ctrl.safety.ss_baseline_c, PF_UNITS_F));
	TEST_ASSERT_TRUE(ctrl.safety.ss_proven);
	t += until_mode(PF_MODE_HOLD, 400);
	printf("-30 F: Hold after %.0f s at %.1f F\n", t, pf_from_c(ctrl.pit_c, PF_UNITS_F));
	TEST_ASSERT_EQUAL(PF_MODE_HOLD, ctrl.mode);
	tick(60 * 60);
	printf("-30 F: an hour on, %s at %.0f F, error '%s'\n", pf_mode_name(ctrl.mode), pf_from_c(ctrl.pit_c, PF_UNITS_F), ctrl.safety.error_code);
	TEST_ASSERT_EQUAL(PF_MODE_HOLD, ctrl.mode);
	TEST_ASSERT_EQUAL_STRING("", ctrl.safety.error_code);
	TEST_ASSERT_TRUE(ctrl.safety.established);
	/* Smoke at -30 F on the P-mode that suits a mild day cannot hold 180 F: that is a feed too low,
	 * and the grill says so. Ryan's answer is the P-mode, turned down until Smoke sits above 180 F. */
	pf_settings_patch("cycle_data", "{\"PMode\":0,\"SmokeOnCycleTime\":25}", NULL, 0);
	pf_control_reload_settings(&ctrl);
	pf_cmd_mode(PF_MODE_SMOKE, 0);
	tick(60 * 60);
	printf("-30 F: Smoke on P0 an hour on at %.0f F, %s %s\n", pf_from_c(ctrl.pit_c, PF_UNITS_F), pf_mode_name(ctrl.mode), ctrl.safety.error_msg);
	TEST_ASSERT_EQUAL(PF_MODE_SMOKE, ctrl.mode);
	TEST_ASSERT_TRUE(pf_from_c(ctrl.pit_c, PF_UNITS_F) >= 175);
}

/* Started again straight after a cook, with the barrel at 300 F: the pellets catch from the heat
 * and hold the pit, which cannot show a rise on cue. The stopped fall proves it. */
static void test_a_hot_restart_is_proven_by_the_stopped_fall(void)
{
	real_plant();
	pf_cmd_mode(PF_MODE_HOLD, 300);
	until_mode(PF_MODE_HOLD, 900);
	tick(60 * 60);
	pf_cmd_simple(PF_CMD_STOP);
	tick(20);
	double from = ctrl.pit_c;
	pf_cmd_mode(PF_MODE_HOLD, 300);
	tick(1);
	TEST_ASSERT_EQUAL(PF_MODE_STARTUP, ctrl.mode);
	double t = until_mode(PF_MODE_HOLD, 700);
	printf("hot restart from %.0f F: Hold after %.0f s (%s)\n", pf_from_c(from, PF_UNITS_F), t, ctrl.safety.ss_held ? "held" : "rose");
	TEST_ASSERT_EQUAL(PF_MODE_HOLD, ctrl.mode);
}

/* The same hot barrel with a dead pot and the igniter's heat reaching the probe: it keeps falling,
 * so neither proof passes, and it is a failed start. */
static void test_a_hot_dead_pot_is_not_proven(void)
{
	real_plant();
	pf_cmd_mode(PF_MODE_HOLD, 300);
	until_mode(PF_MODE_HOLD, 900);
	tick(60 * 60);
	pf_cmd_simple(PF_CMD_STOP);
	tick(20);
	pf_sim_model()->igniter_heat_c = 6.0;
	pf_cmd_mode(PF_MODE_HOLD, 300);
	tick(1);
	int t = 0;
	while (ctrl.mode == PF_MODE_STARTUP && t < 15 * 60) { dead_pot(5); t += 5; }
	printf("hot dead pot: %s after %d s\n", pf_mode_name(ctrl.mode), t);
	TEST_ASSERT_EQUAL(PF_MODE_ERROR, ctrl.mode);
	TEST_ASSERT_EQUAL_STRING("E04_STARTUP_FAILED", ctrl.safety.error_code);
}

/* Smoke whose P-mode cannot hold 180 F: the pit comes down past it, and that is a flame-out or a
 * feed too low. It is relit once, and when the relit fire still cannot climb the grill stops and
 * says to lower the P-mode. */
static void test_smoke_that_cannot_hold_180_is_stopped(void)
{
	real_plant();
	pf_sim_reset(-34.4);
	pf_settings_patch("cycle_data", "{\"PMode\":9}", NULL, 0);
	pf_control_reload_settings(&ctrl);
	pf_cmd_mode(PF_MODE_HOLD, 250);
	until_mode(PF_MODE_HOLD, 900);
	tick(60 * 60);
	pf_cmd_mode(PF_MODE_SMOKE, 0);
	int t = 0;
	while (ctrl.mode != PF_MODE_ERROR && t < 4 * 3600) { tick(10); t += 10; }
	printf("smoke on P9 at -30 F: %s after %d s: %s\n", pf_mode_name(ctrl.mode), t, ctrl.safety.error_msg);
	TEST_ASSERT_EQUAL(PF_MODE_ERROR, ctrl.mode);
	TEST_ASSERT_NOT_NULL(strstr(ctrl.safety.error_msg, "P-mode"));
}

static void test_manual_refused_and_override_expires(void)
{
	pf_cmd m = { .type = PF_CMD_MANUAL_OUTPUT, .flag = true };
	strcpy(m.str, "auger");
	pf_cmdq_push(&m);
	tick(1);
	TEST_ASSERT_FALSE(pf_outputs_get(PF_OUT_AUGER)); /* not in Manual mode, allow_manual false */
	pf_cmd_mode(PF_MODE_MANUAL, 0);
	tick(1);
	pf_cmdq_push(&m);
	tick(1);
	TEST_ASSERT_TRUE(pf_outputs_get(PF_OUT_AUGER));
	tick(70); /* absolute auger cap (60 s) applies even in Manual */
	TEST_ASSERT_FALSE(pf_outputs_get(PF_OUT_AUGER));
}

/* software update mid-cook: the outgoing process snapshots the cook, the new one resumes it */
static void test_warm_restart_resumes_hold(void)
{
	pf_cmd_mode(PF_MODE_HOLD, 225);
	tick(1);
	TEST_ASSERT_EQUAL(PF_MODE_STARTUP, ctrl.mode);
	/* restart during Startup: the countdown continues from where it was */
	tick(100);
	char *snap = pf_control_resume_json(&ctrl, now);
	TEST_ASSERT_NOT_NULL(snap);
	double cook_start = ctrl.cook_start_wall;
	pf_control_shutdown(&ctrl);
	pf_control_init(&ctrl, true);
	tick(2);
	TEST_ASSERT_EQUAL(PF_MODE_STOP, ctrl.mode);
	TEST_ASSERT_TRUE(pf_control_resume(&ctrl, snap, now));
	free(snap);
	TEST_ASSERT_EQUAL(PF_MODE_STARTUP, ctrl.mode);
	TEST_ASSERT_EQUAL(PF_MODE_HOLD, ctrl.next_mode);
	TEST_ASSERT_DOUBLE_WITHIN(5, 100, now - ctrl.mode_start);
	TEST_ASSERT_EQUAL_DOUBLE(cook_start, ctrl.cook_start_wall);
	TEST_ASSERT_TRUE(pf_outputs_get(PF_OUT_IGNITER));
	tick(150);
	TEST_ASSERT_EQUAL(PF_MODE_HOLD, ctrl.mode);

	/* restart during Hold with a probe target and a timer set */
	tick(10 * 60);
	pf_notify_set_target(&ctrl.notify, "Probe1", pf_f_to_c(203), PF_AFTER_NONE);
	pf_notify_timer_start(&ctrl.notify, 1800, PF_AFTER_NONE, now);
	tick(1);
	snap = pf_control_resume_json(&ctrl, now);
	TEST_ASSERT_NOT_NULL(snap);
	double u_before = ctrl.u_applied;
	pf_control_shutdown(&ctrl);
	pf_control_init(&ctrl, true);
	tick(2);
	TEST_ASSERT_TRUE(pf_control_resume(&ctrl, snap, now));
	free(snap);
	TEST_ASSERT_EQUAL(PF_MODE_HOLD, ctrl.mode);
	TEST_ASSERT_DOUBLE_WITHIN(0.01, pf_f_to_c(225), ctrl.setpoint_c);
	TEST_ASSERT_DOUBLE_WITHIN(0.01, u_before, ctrl.u_applied);
	TEST_ASSERT_TRUE(pf_outputs_get(PF_OUT_FAN));
	TEST_ASSERT_TRUE(pf_outputs_get(PF_OUT_POWER));
	const pf_notify_probe *np = pf_notify_find(&ctrl.notify, "Probe1");
	TEST_ASSERT_NOT_NULL(np);
	TEST_ASSERT_DOUBLE_WITHIN(0.01, pf_f_to_c(203), np->target_c);
	TEST_ASSERT_TRUE(ctrl.notify.timer.running);
	TEST_ASSERT_DOUBLE_WITHIN(5, 1800, ctrl.notify.timer.end_t - now);
	tick(5 * 60);
	TEST_ASSERT_EQUAL(PF_MODE_HOLD, ctrl.mode);
	TEST_ASSERT_EQUAL_STRING("", ctrl.safety.error_code);

	/* a stale snapshot (or one taken while stopped) is refused */
	pf_cmd_mode(PF_MODE_STOP, 0);
	tick(1);
	TEST_ASSERT_NULL(pf_control_resume_json(&ctrl, now));
	TEST_ASSERT_FALSE(pf_control_resume(&ctrl, "{\"mode\":\"Hold\",\"saved_wall\":1}", now));
	TEST_ASSERT_EQUAL(PF_MODE_STOP, ctrl.mode);
}

/* Power loss. The cook writes a checkpoint every ten seconds; a daemon starting unclean within
 * safety.power_loss.max_s of it relights for safety.power_loss.igniter_s and goes back to the mode
 * it was in; beyond that it goes to Error and stays there, because a pot that has been out for
 * that long has to be looked at before it is lit again. */
static void test_power_loss_recovery(void)
{
	/* setUp has already built the controller; it reads the safety settings on init, so re-init
	 * after patching them -- shutting the first one down, or the sanitiser calls it a leak */
	pf_settings_patch("safety", "{\"power_loss\":{\"recovery\":true,\"max_s\":300}}", NULL, 0);
	pf_control_shutdown(&ctrl);
	pf_control_init(&ctrl, true);
	pf_control_set_checkpoint_path(&ctrl, "/tmp/pf_test_checkpoint.json");
	unlink("/tmp/pf_test_checkpoint.json");
	pf_cmd_mode(PF_MODE_HOLD, 225);
	tick(400);
	TEST_ASSERT_EQUAL(PF_MODE_HOLD, ctrl.mode);
	TEST_ASSERT_TRUE_MESSAGE(pf_file_exists("/tmp/pf_test_checkpoint.json"), "a cook leaves a checkpoint behind");
	char *snap = pf_read_file("/tmp/pf_test_checkpoint.json", NULL);
	TEST_ASSERT_NOT_NULL(snap);

	/* the power comes back within the limit: relight, then Hold at the same set point */
	cJSON *o = cJSON_Parse(snap);
	cJSON_ReplaceItemInObject(o, "saved_wall", cJSON_CreateNumber(pf_wall() - 90));
	char *soon = cJSON_PrintUnformatted(o);
	pf_control_shutdown(&ctrl);
	pf_control_init(&ctrl, true);
	tick(2);
	/* this one the grill chose itself, to recover its Wi-Fi: it says so, and says the cook resumes */
	pf_control_note_restart(&ctrl, "Wi-Fi radio not responding");
	TEST_ASSERT_TRUE(pf_control_recover(&ctrl, soon, now));
	TEST_ASSERT_EQUAL(PF_MODE_REIGNITE, ctrl.mode);
	{
		tick(1);
		pf_status st; pf_status_get(&st);
		cJSON *j = pf_status_to_json(&st, PF_UNITS_F);
		TEST_ASSERT_TRUE(pf_json_bool(j, "restarted.active", false));
		TEST_ASSERT_EQUAL_STRING("Wi-Fi radio not responding", pf_json_str(j, "restarted.reason", ""));
		TEST_ASSERT_EQUAL_STRING(" · Cook resumed", pf_json_str(j, "restarted.resuming", ""));
		cJSON_Delete(j);
	}
	TEST_ASSERT_TRUE_MESSAGE(ctrl.safety.ss_active, "the relight runs Smart Start");
	TEST_ASSERT_EQUAL(PF_MODE_HOLD, ctrl.safety.reignite_last);
	TEST_ASSERT_TRUE(pf_outputs_get(PF_OUT_IGNITER));
	until_mode(PF_MODE_HOLD, 600);
	TEST_ASSERT_EQUAL(PF_MODE_HOLD, ctrl.mode);
	TEST_ASSERT_DOUBLE_WITHIN(0.5, pf_f_to_c(225), ctrl.setpoint_c);
	free(soon);

	/* the power was out too long: Error, and no attempt to light */
	cJSON_ReplaceItemInObject(o, "saved_wall", cJSON_CreateNumber(pf_wall() - 900));
	char *late = cJSON_PrintUnformatted(o);
	cJSON_Delete(o);
	pf_control_shutdown(&ctrl);
	pf_control_init(&ctrl, true);
	tick(2);
	TEST_ASSERT_TRUE(pf_control_recover(&ctrl, late, now));
	TEST_ASSERT_EQUAL(PF_MODE_ERROR, ctrl.mode);
	TEST_ASSERT_EQUAL_STRING("E08_POWER_LOSS", ctrl.safety.error_code);
	TEST_ASSERT_FALSE(pf_outputs_get(PF_OUT_IGNITER));
	free(late);
	free(snap);

	/* stopping the cook takes the checkpoint away */
	pf_control_shutdown(&ctrl);
	pf_control_init(&ctrl, true);
	pf_control_set_checkpoint_path(&ctrl, "/tmp/pf_test_checkpoint.json");
	pf_cmd_mode(PF_MODE_HOLD, 225);
	tick(30);
	TEST_ASSERT_TRUE(pf_file_exists("/tmp/pf_test_checkpoint.json"));
	pf_cmd_simple(PF_CMD_STOP);
	tick(2);
	TEST_ASSERT_FALSE_MESSAGE(pf_file_exists("/tmp/pf_test_checkpoint.json"), "a stopped grill has nothing to recover");
}

/* A hold temperature chosen during startup must not end startup: the fire is not lit. It is
 * where startup goes when it finishes. Ryan changed the hold temperature while the grill was
 * lighting and it went straight to Hold with a cold pot. */
static void test_a_hold_request_during_startup_waits_for_ignition(void)
{
	pf_cmd_mode(PF_MODE_STARTUP, 0);
	tick(30);
	TEST_ASSERT_EQUAL(PF_MODE_STARTUP, ctrl.mode);
	pf_cmd_mode(PF_MODE_HOLD, 250);            /* a Hold request, unforced */
	tick(5);
	TEST_ASSERT_EQUAL_MESSAGE(PF_MODE_STARTUP, ctrl.mode, "startup goes on until the fire is lit");
	TEST_ASSERT_EQUAL(PF_MODE_HOLD, ctrl.next_mode);
	TEST_ASSERT_DOUBLE_WITHIN(0.5, pf_f_to_c(250), ctrl.setpoint_c);
	pf_cmd c = { .type = PF_CMD_SETPOINT, .num = 275 };   /* and a plain set-point change likewise */
	pf_cmdq_push(&c);
	tick(5);
	TEST_ASSERT_EQUAL(PF_MODE_STARTUP, ctrl.mode);
	TEST_ASSERT_DOUBLE_WITHIN(0.5, pf_f_to_c(275), ctrl.setpoint_c);
	tick(300);
	TEST_ASSERT_EQUAL_MESSAGE(PF_MODE_HOLD, ctrl.mode, "and it finishes into Hold at that temperature");
	TEST_ASSERT_DOUBLE_WITHIN(0.5, pf_f_to_c(275), ctrl.setpoint_c);
}

/* A rest-to target moves the take-off with the climb: aimed 2 F over the rest asked for, less the
 * carry-over the rate predicts. A fast climb comes off earlier than a slow one for the same rest. */
static void test_a_rest_target_comes_off_early_by_the_climb(void)
{
	double rest = pf_f_to_c(145);
	double still = pf_notify_rest_pull_c(rest, 0, NAN, NAN, ""), slow = pf_notify_rest_pull_c(rest, 0.002, NAN, NAN, ""), fast = pf_notify_rest_pull_c(rest, 0.01, NAN, NAN, "");
	printf("rest to 145 F: take off at %.1f F still, %.1f F slow climb, %.1f F fast climb\n", pf_c_to_f(still), pf_c_to_f(slow), pf_c_to_f(fast));
	TEST_ASSERT_DOUBLE_WITHIN_MESSAGE(0.05, 145.0, pf_c_to_f(still), "with no climb it aims at the rest target, never above it");
	TEST_ASSERT_TRUE_MESSAGE(slow < still && fast < slow, "the faster it climbs, the earlier it comes off");
	TEST_ASSERT_TRUE_MESSAGE(pf_c_to_f(fast) >= 145.0 - 9.0 - 0.01, "and never by more than the carry-over cap");
	/* through the command: the status reports the rest and a take-off at or under the aim */
	pf_cmd c = { .type = PF_CMD_NOTIFY_TARGET, .num = 145, .flag = true };
	pf_strlcpy(c.str, "Probe1", sizeof c.str);
	pf_cmdq_push(&c);
	tick(2);
	const pf_notify_probe *np = pf_notify_find(&ctrl.notify, "Probe1");
	TEST_ASSERT_NOT_NULL(np);
	TEST_ASSERT_DOUBLE_WITHIN(0.05, rest, np->rest_c);
	TEST_ASSERT_TRUE(np->target_c <= rest + 1e-6);
}

/* Carry-over learns from rests: a meat whose rests keep carrying further than predicted comes off
 * earlier next time, and past the base cap once it has shown it needs to. */
static void test_carryover_learns_from_rests(void)
{
	double rate = 0.008;                                   /* C per second at the pull, no cooking temperature known */
	double base = pf_carryover_learned_c(rate, NAN, NAN, "Roast");
	TEST_ASSERT_DOUBLE_WITHIN(0.01, 3.36, base);           /* 0.008 x 420 s */
	for (int i = 0; i < 5; i++) pf_carryover_learn("Roast", base, base * 2.0);   /* it rested twice as far, every time */
	double learned = pf_carryover_learned_c(rate, NAN, NAN, "Roast");
	printf("carry-over at 0.008 C/s: base %.2f C, after five rests of twice that %.2f C (x%.2f)\n", base, learned, pf_carryover_k("Roast"));
	TEST_ASSERT_TRUE_MESSAGE(learned > base * 1.7, "five rests of twice the prediction move the estimate most of the way");
	TEST_ASSERT_DOUBLE_WITHIN_MESSAGE(0.001, 1.0, pf_carryover_k("Fish"), "another meat is untouched");
	TEST_ASSERT_TRUE(pf_notify_rest_pull_c(pf_f_to_c(135), rate, NAN, NAN, "Roast") < pf_notify_rest_pull_c(pf_f_to_c(135), rate, NAN, NAN, "Fish"));
}

/* The model tells a flank steak from a thick one and a hot cook from a low one, from the cook
 * itself: the thin cut climbs fast for its gap, the thick one slowly. Each pair is the same meat
 * at the same pull temperature; only the cut or the heat differs. */
static void test_carryover_follows_the_cut_and_the_heat(void)
{
	double c130 = pf_f_to_c(130), grill = pf_f_to_c(450);
	double flank = pf_carryover_model_c(10.0 * 5 / 9 / 60, c130, grill);                        /* 10 F a minute */
	double one = pf_carryover_model_c(3.0 * 5 / 9 / 60, c130, grill);                          /* 3 F a minute  */
	double two = pf_carryover_model_c(2.0 * 5 / 9 / 60, c130, grill);                          /* 2 F a minute  */
	double low = pf_carryover_model_c(0.5 * 5 / 9 / 60, pf_f_to_c(125), pf_f_to_c(225));      /* roast, low and slow */
	double hot = pf_carryover_model_c(1.0 * 5 / 9 / 60, pf_f_to_c(125), pf_f_to_c(350));      /* roast, hot */
	double brisket = pf_carryover_model_c(0.3 * 5 / 9 / 60, pf_f_to_c(200), pf_f_to_c(250));
	printf("carry-over, F: flank %.1f, 1in steak %.1f, 2in steak %.1f, roast at 225 %.1f, roast at 350 %.1f, brisket %.1f\n",
	       flank * 9 / 5, one * 9 / 5, two * 9 / 5, low * 9 / 5, hot * 9 / 5, brisket * 9 / 5);
	TEST_ASSERT_TRUE_MESSAGE(flank < one && one < two, "on the same grill, the thicker cut carries further");
	TEST_ASSERT_TRUE_MESSAGE(low < hot, "the same roast carries further off a hotter grill");
	TEST_ASSERT_TRUE_MESSAGE(flank * 9 / 5 < 15 && two * 9 / 5 > 15, "a flank steak off a hot grill a dozen degrees, a 2 inch steak twenty-odd");
	TEST_ASSERT_TRUE_MESSAGE(brisket * 9 / 5 < 4, "a brisket near 200 barely moves");
	TEST_ASSERT_DOUBLE_WITHIN_MESSAGE(1e-9, 0, pf_carryover_model_c(0.01, pf_f_to_c(150), pf_f_to_c(140)), "nothing carries when the meat is hotter than its surroundings");
}

/* The take-off is settled, not twitchy. It is read from the climb of the cook (the last five
 * minutes, not the last thirty seconds) and follows that over five minutes, and once the meat is
 * within five degrees of it, it may only come forward. A steak's take-off that climbed from 115
 * to 121 F in its last minutes, because the rate of the moment dipped at a flip, asked for the
 * steak four degrees under its rest and overcooked it. */
static void test_the_take_off_settles_and_only_comes_forward_near_the_end(void)
{
	pf_notify nt; memset(&nt, 0, sizeof nt);
	pf_sensors s; memset(&s, 0, sizeof s);
	s.n = 2; s.primary = -1;
	pf_strlcpy(s.p[0].label, "BTX", sizeof s.p[0].label); pf_strlcpy(s.p[0].name, "BTX", sizeof s.p[0].name);
	s.p[0].role = PF_PROBE_FOOD; s.p[0].enabled = true; s.p[0].valid = true; s.p[0].companion = 1;
	pf_strlcpy(s.p[1].label, "BTXAmb", sizeof s.p[1].label); s.p[1].role = PF_PROBE_AUX; s.p[1].enabled = true; s.p[1].valid = true;
	s.p[1].companion = -1; s.p[1].is_companion = true;
	pf_notify_sync(&nt, &s);
	TEST_ASSERT_EQUAL(0, pf_notify_set_rest(&nt, "BTX", pf_f_to_c(125), 0));
	pf_notify_set_target_note(&nt, "BTX", "Steakmeat", "Medium Rare", pf_f_to_c(125));
	const pf_notify_probe *np = pf_notify_find(&nt, "BTX");
	double t = 1000, centre = pf_f_to_c(60), grill = pf_f_to_c(450), step = 2.0 * 5 / 9 / 20;   /* 2 F a minute, thick */
	for (int k = 0; k < 300; k++) { t += 3; centre += step; s.p[0].temp_c = centre; s.p[1].temp_c = grill; pf_notify_tick(&nt, &s, PF_MODE_HOLD, t, PF_UNITS_F); }
	double off0 = np->target_c;
	printf("thick steak at 2 F/min over 450 F, resting to 125: comes off at %.1f F\n", pf_c_to_f(off0));
	TEST_ASSERT_TRUE_MESSAGE(pf_c_to_f(off0) < 125 - 10, "a thick cut off a hot grill comes off well under its rest");
	/* the reading stands still for a minute -- a flip, the lid -- and the take-off barely moves */
	for (int k = 0; k < 20; k++) { t += 3; pf_notify_tick(&nt, &s, PF_MODE_HOLD, t, PF_UNITS_F); }
	TEST_ASSERT_DOUBLE_WITHIN_MESSAGE(0.6, off0, np->target_c, "a minute's pause does not move the take-off a degree");
	/* on up to within five degrees of the take-off */
	while (centre < np->target_c - 2.5 && t < 20000) { t += 3; centre += step; s.p[0].temp_c = centre; pf_notify_tick(&nt, &s, PF_MODE_HOLD, t, PF_UNITS_F); }
	TEST_ASSERT_FALSE(np->reached);
	double off1 = np->target_c;
	/* then a ten-minute stall: the estimate of the moment would raise the take-off, and it does not */
	for (int k = 0; k < 200; k++) { t += 3; pf_notify_tick(&nt, &s, PF_MODE_HOLD, t, PF_UNITS_F); }
	printf("  within five degrees it was %.1f F; after a ten-minute stall %.1f F\n", pf_c_to_f(off1), pf_c_to_f(np->target_c));
	TEST_ASSERT_TRUE_MESSAGE(np->target_c <= off1 + 1e-9, "within five degrees the take-off never climbs");
	TEST_ASSERT_FALSE_MESSAGE(np->reached, "and the stall did not fire the alert");
}

/* A Bluetooth probe's ambient sensor says when the meat came off: the rest is timed from there,
 * and the carry-over it shows is what the next estimate learns from. */
static void test_the_ambient_sensor_sees_the_meat_come_off(void)
{
	pf_notify nt; memset(&nt, 0, sizeof nt);
	pf_sensors s; memset(&s, 0, sizeof s);
	s.n = 2; s.primary = -1;
	pf_strlcpy(s.p[0].label, "BTX", sizeof s.p[0].label); pf_strlcpy(s.p[0].name, "BTX", sizeof s.p[0].name);
	s.p[0].role = PF_PROBE_FOOD; s.p[0].enabled = true; s.p[0].valid = true; s.p[0].companion = 1;
	pf_strlcpy(s.p[1].label, "BTXAmb", sizeof s.p[1].label); s.p[1].role = PF_PROBE_AUX; s.p[1].enabled = true; s.p[1].valid = true;
	s.p[1].companion = -1; s.p[1].is_companion = true;
	pf_notify_sync(&nt, &s);
	TEST_ASSERT_EQUAL(0, pf_notify_set_rest(&nt, "BTX", pf_f_to_c(140), 0));
	pf_notify_set_target_note(&nt, "BTX", "Testmeat", "Medium", pf_f_to_c(140));
	double t = 1000, centre = pf_f_to_c(100);
	/* on a 400 F grill, climbing 2 F a minute */
	for (int k = 0; k < 400; k++) { t += 3; centre += 2.0 * 5 / 9 / 20; s.p[0].temp_c = centre; s.p[1].temp_c = pf_f_to_c(400); pf_notify_tick(&nt, &s, PF_MODE_HOLD, t, PF_UNITS_F); }
	const pf_notify_probe *np = pf_notify_find(&nt, "BTX");
	TEST_ASSERT_FALSE(np->removed);
	/* off the grill: the ambient falls to the room */
	for (int k = 0; k < 3; k++) { t += 3; s.p[1].temp_c = pf_f_to_c(75); pf_notify_tick(&nt, &s, PF_MODE_HOLD, t, PF_UNITS_F); }
	TEST_ASSERT_TRUE_MESSAGE(np->removed, "the fall in ambient is a removal");
	TEST_ASSERT_TRUE_MESSAGE(np->rest_watch, "and the rest is watched from that moment");
	double pulled = np->pull_c;
	/* the ambient sensor cools from the grill's heat to the room's and passes through the meat's own
	 * temperature on the way: for a moment the two read the same, and the probe is still in the meat */
	for (int k = 0; k < 20; k++) { t += 3; s.p[1].temp_c = pf_f_to_c(400) - (pf_f_to_c(400) - pf_f_to_c(75)) * (k + 1) / 20.0; s.p[0].temp_c = pulled + 0.02 * k; pf_notify_tick(&nt, &s, PF_MODE_HOLD, t, PF_UNITS_F); }
	TEST_ASSERT_TRUE_MESSAGE(np->rest_watch, "the ambient crossing the meat's temperature on its way down is not a probe out of the meat");
	/* the rest: up 6 F over ten minutes, then away */
	for (int k = 0; k < 200; k++) { t += 3; s.p[0].temp_c = pulled + (6.0 * 5 / 9) * k / 200.0; pf_notify_tick(&nt, &s, PF_MODE_HOLD, t, PF_UNITS_F); }
	/* then down a degree a minute, which is how a resting roast gives its heat back */
	for (int k = 0; k < 30; k++) { t += 3; s.p[0].temp_c -= 0.05; pf_notify_tick(&nt, &s, PF_MODE_HOLD, t, PF_UNITS_F); }
	TEST_ASSERT_FALSE_MESSAGE(np->rest_watch, "the rest peaked and fell, so it has been learned from");
	printf("rest seen by the ambient sensor: predicted %.1f F, rested %.1f F, correction x%.2f\n", np->pull_predicted_c * 9 / 5, 6.0, pf_carryover_k("Testmeat"));
	TEST_ASSERT_TRUE(pf_carryover_k("Testmeat") != 1.0);
}

/* A probe pulled out of the meat reads the air within seconds. That fall is not a rest, and the
 * carry-over it would teach -- none -- is not the meat's. A thin flank steak cooling fast on a
 * board is still a rest, and still teaches. */
static void rest_watch_case(const char *meat, double fall_per_sample)
{
	pf_notify nt; memset(&nt, 0, sizeof nt);
	pf_sensors s; memset(&s, 0, sizeof s);
	s.n = 2; s.primary = -1;
	pf_strlcpy(s.p[0].label, "BTY", sizeof s.p[0].label); pf_strlcpy(s.p[0].name, "BTY", sizeof s.p[0].name);
	s.p[0].role = PF_PROBE_FOOD; s.p[0].enabled = true; s.p[0].valid = true; s.p[0].companion = 1;
	pf_strlcpy(s.p[1].label, "BTYAmb", sizeof s.p[1].label); s.p[1].role = PF_PROBE_AUX; s.p[1].enabled = true; s.p[1].valid = true;
	s.p[1].companion = -1; s.p[1].is_companion = true;
	pf_notify_sync(&nt, &s);
	TEST_ASSERT_EQUAL(0, pf_notify_set_rest(&nt, "BTY", pf_f_to_c(140), 0));
	pf_notify_set_target_note(&nt, "BTY", meat, "Medium", pf_f_to_c(140));
	double t = 1000, centre = pf_f_to_c(100);
	for (int k = 0; k < 400; k++) { t += 3; centre += 2.0 * 5 / 9 / 20; s.p[0].temp_c = centre; s.p[1].temp_c = pf_f_to_c(400); pf_notify_tick(&nt, &s, PF_MODE_HOLD, t, PF_UNITS_F); }
	for (int k = 0; k < 3; k++) { t += 3; s.p[1].temp_c = pf_f_to_c(75); pf_notify_tick(&nt, &s, PF_MODE_HOLD, t, PF_UNITS_F); }
	const pf_notify_probe *np = pf_notify_find(&nt, "BTY");
	TEST_ASSERT_TRUE(np->removed && np->rest_watch);
	/* a short climb, then the fall under test */
	for (int k = 0; k < 10; k++) { t += 3; s.p[0].temp_c += 0.1; pf_notify_tick(&nt, &s, PF_MODE_HOLD, t, PF_UNITS_F); }
	for (int k = 0; k < 40 && np->rest_watch; k++) { t += 3; s.p[0].temp_c = fmax(s.p[0].temp_c - fall_per_sample, s.p[1].temp_c); pf_notify_tick(&nt, &s, PF_MODE_HOLD, t, PF_UNITS_F); }
	TEST_ASSERT_FALSE_MESSAGE(np->rest_watch, "the watch is over");
}
static void test_a_probe_pulled_out_of_the_meat_teaches_nothing(void)
{
	rest_watch_case("Pulledmeat", 1.0);   /* a degree C every three seconds: the air */
	TEST_ASSERT_DOUBLE_WITHIN_MESSAGE(1e-9, 1.0, pf_carryover_k("Pulledmeat"), "nothing was learned from a probe in the air");
	rest_watch_case("Flankmeat", 0.15);   /* five F a minute: a thin steak on a cold board, and still the meat */
	TEST_ASSERT_TRUE_MESSAGE(pf_carryover_k("Flankmeat") != 1.0, "a thin cut's quick rest still teaches");
	rest_watch_case("Yankedmeat", 100);   /* the reading settles at the room air the ambient sensor reads: the probe is out */
	TEST_ASSERT_DOUBLE_WITHIN_MESSAGE(1e-9, 1.0, pf_carryover_k("Yankedmeat"), "a probe reading its own ambient is out of the meat");
}

/* Time to a target: the centre makes an exponential approach to the temperature it cooks in, and
 * the line through the last minute lands early by everything the climb will still slow. Given the
 * cooking temperature the estimate follows the approach; without it, the line stands in. */
static void test_time_to_target_follows_the_approach_not_the_line(void)
{
	double cook = pf_f_to_c(225), t0 = pf_f_to_c(100), tau = 4000, target = pf_f_to_c(195), end = 2400;
	double temps[PF_ETA_SAMPLES];
	for (int i = 0; i < PF_ETA_SAMPLES; i++) { double t = end - (PF_ETA_SAMPLES - 1 - i) * 3.0; temps[i] = cook - (cook - t0) * exp(-t / tau); }
	double now_c = temps[PF_ETA_SAMPLES - 1];
	double truth = tau * log((cook - now_c) / (cook - target));
	double line = pf_notify_estimate_eta(temps, PF_ETA_SAMPLES, target, 3.0);
	double curve = pf_notify_estimate_eta_to(temps, PF_ETA_SAMPLES, target, 3.0, cook);
	printf("time to 195 F from %.0f F in a 225 F pit: truly %.0f min; the line says %.0f, the approach %.0f\n", pf_c_to_f(now_c), truth / 60, line / 60, curve / 60);
	TEST_ASSERT_TRUE_MESSAGE(line > 0 && curve > 0, "both have an answer");
	TEST_ASSERT_TRUE_MESSAGE(line < truth * 0.8, "the line is early by a long way");
	TEST_ASSERT_DOUBLE_WITHIN_MESSAGE(truth * 0.05, truth, curve, "the approach lands within five percent");
	TEST_ASSERT_DOUBLE_WITHIN_MESSAGE(1e-6, line, pf_notify_estimate_eta_to(temps, PF_ETA_SAMPLES, target, 3.0, NAN), "with no cooking temperature it is the line");
	TEST_ASSERT_DOUBLE_WITHIN_MESSAGE(1e-6, pf_notify_estimate_eta(temps, PF_ETA_SAMPLES, cook + 2, 3.0), pf_notify_estimate_eta_to(temps, PF_ETA_SAMPLES, cook + 2, 3.0, cook), "a target the approach could never reach falls back to the line");
}

/* The carry-over estimate fades out as the climb dies rather than cutting off: there used to be a
 * cliff between "not climbing" and "barely climbing" that the take-off jumped across. */
static void test_carryover_fades_with_a_dying_climb_rather_than_cutting_off(void)
{
	double centre = pf_f_to_c(150), cook = pf_f_to_c(225);
	double over = pf_carryover_model_c(0.0022, centre, cook), under = pf_carryover_model_c(0.0018, centre, cook), stall = pf_carryover_model_c(0.00002, centre, cook);
	printf("carry-over, F: at 0.0022 C/s %.1f, at 0.0018 %.1f, in a stall %.2f\n", over * 9 / 5, under * 9 / 5, stall * 9 / 5);
	TEST_ASSERT_TRUE_MESSAGE(under < over && under > over * 0.75, "a climb just under the fade is a little less, not a cliff");
	TEST_ASSERT_TRUE_MESSAGE(stall < 0.1, "a stall carries nothing");
}

/* Adversarial startup & lid-open scenarios:
 *  - Cold start at -10 F into Hold 225 F
 *  - Warm start at 100 F on a 65 F day (must not select starvation P5 profile)
 *  - Hot start at 350 F into lower Hold 225 F (coasts down cleanly, proves at crossing, holds 225 F)
 *  - Hot start at 500 F into Smoke (coasts down cleanly without over-fueling or E04 error)
 *  - Hot start at 350 F into higher Hold 450 F on an unlearned grill
 *  - Lid open mid-climb in Hold (at 280 F climbing to 350 F) and lid open in Smoke mode */
static void test_cold_start_minus_ten(void)
{
	real_plant();
	pf_sim_reset(pf_f_to_c(-10));
	pf_sim_model()->igniter_heat_c = 0;
	tick(10);
	pf_cmd_mode(PF_MODE_HOLD, 225);
	double t = until_mode(PF_MODE_HOLD, 700);
	printf("-10 F start: Hold after %.0f s at %.0f F\n", t, pf_from_c(ctrl.pit_c, PF_UNITS_F));
	TEST_ASSERT_EQUAL(PF_MODE_HOLD, ctrl.mode);
	tick(45 * 60);
	TEST_ASSERT_EQUAL(PF_MODE_HOLD, ctrl.mode);
	TEST_ASSERT_EQUAL_STRING("", ctrl.safety.error_code);
	TEST_ASSERT_DOUBLE_WITHIN(10.0, pf_f_to_c(225), ctrl.pit_c);
}

static void test_warm_start_100f(void)
{
	real_plant();
	pf_sim_reset(pf_f_to_c(65));
	pf_sim_model()->pit_c = pf_f_to_c(100);
	for (int i = 0; i < 8; i++) pf_sim_model()->delay[i] = pf_sim_model()->pit_c;
	tick(3);
	pf_cmd_mode(PF_MODE_HOLD, 225);
	tick(1);
	TEST_ASSERT_EQUAL(PF_MODE_STARTUP, ctrl.mode);
	/* Must not pick P5 starvation profile just because pit_c >= 90 F */
	TEST_ASSERT_TRUE_MESSAGE(ctrl.ss_profile < ctrl.cfg.ss_n, "warm pit uses ambient-based SmartStart profile, not P5 starvation");
	double t = until_mode(PF_MODE_HOLD, 700);
	printf("100 F warm start: Hold after %.0f s at %.0f F\n", t, pf_from_c(ctrl.pit_c, PF_UNITS_F));
	TEST_ASSERT_EQUAL(PF_MODE_HOLD, ctrl.mode);
	TEST_ASSERT_EQUAL_STRING("", ctrl.safety.error_code);
}

static void test_hot_start_350f_to_lower_225f(void)
{
	real_plant();
	pf_sim_reset(pf_f_to_c(65));
	pf_sim_model()->pit_c = pf_f_to_c(350);
	for (int i = 0; i < 8; i++) pf_sim_model()->delay[i] = pf_sim_model()->pit_c;
	tick(15);
	TEST_ASSERT_DOUBLE_WITHIN(5.0, pf_f_to_c(350), ctrl.pit_c);
	pf_cmd_mode(PF_MODE_HOLD, 225);
	tick(1);
	/* Should coast directly into Hold 225 F with stepdown_armed rather than over-fueling above 350 F */
	TEST_ASSERT_EQUAL(PF_MODE_HOLD, ctrl.mode);
	TEST_ASSERT_TRUE(ctrl.safety.stepdown_armed);
	TEST_ASSERT_FALSE_MESSAGE(ctrl.target_reached, "target_reached must not latch while coasting 125 F above setpoint");
	/* Watch it coast down, cross 225 F, prove with igniter, and hold cleanly */
	bool saw_proving = false;
	for (int i = 0; i < 60 * 60; i += 5) {
		tick(5);
		if (ctrl.safety.proving) saw_proving = true;
	}
	printf("350->225 hot start: mode=%s pit=%.0f F proving=%d err='%s'\n", pf_mode_name(ctrl.mode), pf_from_c(ctrl.pit_c, PF_UNITS_F), saw_proving, ctrl.safety.error_code);
	TEST_ASSERT_TRUE_MESSAGE(saw_proving, "igniter proved fire when crossing down to 225 F");
	TEST_ASSERT_EQUAL(PF_MODE_HOLD, ctrl.mode);
	TEST_ASSERT_EQUAL_STRING("", ctrl.safety.error_code);
	TEST_ASSERT_DOUBLE_WITHIN(10.0, pf_f_to_c(225), ctrl.pit_c);
}

static void test_hot_start_500f_to_smoke(void)
{
	real_plant();
	pf_sim_reset(pf_f_to_c(65));
	pf_sim_model()->pit_c = pf_f_to_c(500);
	for (int i = 0; i < 8; i++) pf_sim_model()->delay[i] = pf_sim_model()->pit_c;
	tick(25);
	TEST_ASSERT_DOUBLE_WITHIN(5.0, pf_f_to_c(500), ctrl.pit_c);
	pf_cmd_mode(PF_MODE_SMOKE, 0);
	tick(1);
	TEST_ASSERT_EQUAL(PF_MODE_SMOKE, ctrl.mode);
	TEST_ASSERT_TRUE(ctrl.safety.stepdown_armed);
	tick(30 * 60);
	printf("500->Smoke hot start: mode=%s pit=%.0f F err='%s'\n", pf_mode_name(ctrl.mode), pf_from_c(ctrl.pit_c, PF_UNITS_F), ctrl.safety.error_code);
	TEST_ASSERT_EQUAL(PF_MODE_SMOKE, ctrl.mode);
	TEST_ASSERT_EQUAL_STRING("", ctrl.safety.error_code);
}

static void test_hot_start_350f_to_higher_450f_unlearned(void)
{
	real_plant();
	pf_sim_reset(pf_f_to_c(65));
	pf_sim_model()->pit_c = pf_f_to_c(350);
	for (int i = 0; i < 8; i++) pf_sim_model()->delay[i] = pf_sim_model()->pit_c;
	tick(15);
	TEST_ASSERT_DOUBLE_WITHIN(5.0, pf_f_to_c(350), ctrl.pit_c);
	pf_cmd_mode(PF_MODE_HOLD, 450);
	tick(1);
	TEST_ASSERT_EQUAL(PF_MODE_STARTUP, ctrl.mode);
	double t = until_mode(PF_MODE_HOLD, 700);
	printf("350->450 unlearned hot start: mode=%s after %.0f s at %.0f F\n", pf_mode_name(ctrl.mode), t, pf_from_c(ctrl.pit_c, PF_UNITS_F));
	TEST_ASSERT_EQUAL(PF_MODE_HOLD, ctrl.mode);
	TEST_ASSERT_EQUAL_STRING("", ctrl.safety.error_code);
}

static void test_lid_open_mid_climb_and_in_smoke(void)
{
	pf_settings_patch("cycle_data", "{\"LidOpenDetectEnabled\":true,\"LidOpenThreshold\":15,\"LidOpenPauseTime\":300,\"LidOpenResumeRise\":10}", NULL, 0);
	pf_control_reload_settings(&ctrl);
	/* 1. Climbing to 350 F: at ~260 F (not yet target_reached), open lid rapidly -> lid_event triggers, no false flameout */
	pf_cmd_mode(PF_MODE_HOLD, 350);
	until_mode(PF_MODE_HOLD, 600);
	while (ctrl.pit_c < pf_f_to_c(260) && ctrl.mode == PF_MODE_HOLD) tick(5);
	TEST_ASSERT_EQUAL(PF_MODE_HOLD, ctrl.mode);
	TEST_ASSERT_FALSE(ctrl.target_reached);
	for (int k = 0; k < 25; k++) {
		pf_sim_model()->pit_c -= 0.6;
		for (int i = 0; i < 8; i++) pf_sim_model()->delay[i] = pf_sim_model()->pit_c;
		tick(1);
	}
	TEST_ASSERT_TRUE_MESSAGE(ctrl.lid_event, "rapid lid drop while climbing in Hold must be recognized as lid_event");
	TEST_ASSERT_EQUAL(PF_MODE_HOLD, ctrl.mode);

	/* 2. Smoke mode with LidOpenDetectEnabled: once Smoke has settled above smoke_min, rapid drop triggers lid_open */
	pf_cmd_mode(PF_MODE_SMOKE, 0);
	tick(15 * 60);
	ctrl.lid_event = false;
	ctrl.lid_open = false;
	for (int k = 0; k < 25; k++) {
		pf_sim_model()->pit_c -= 0.7;
		for (int i = 0; i < 8; i++) pf_sim_model()->delay[i] = pf_sim_model()->pit_c;
		tick(1);
	}
	TEST_ASSERT_TRUE_MESSAGE(ctrl.lid_open, "lid open detection must work in Smoke mode too");
	TEST_ASSERT_TRUE_MESSAGE(pf_outputs_get(PF_OUT_FAN), "fan stays on during Smoke lid pause");
}

/* Replays a real flank steak cook (8 min on the counter at 70 F, then onto a 370 F grill climbing
 * at +12 F/min toward 125 F Rare) and verifies empirical carryover ranges across Beef, Pork, Lamb,
 * Chicken, Turkey, and Brisket. */
static void test_empirical_carryover_across_meats_and_counter_ignore(void)
{
	pf_notify nt; memset(&nt, 0, sizeof nt);
	pf_sensors s; memset(&s, 0, sizeof s);
	s.n = 2; s.primary = -1;
	strcpy(s.p[0].label, "BT1"); strcpy(s.p[0].name, "BT1"); s.p[0].valid = true; s.p[0].companion = 1;
	strcpy(s.p[1].label, "BT1_amb"); s.p[1].valid = true; s.p[1].companion = -1;
	pf_notify_sync(&nt, &s);
	pf_notify_set_rest(&nt, "BT1", pf_f_to_c(125), PF_AFTER_NONE);
	pf_notify_set_target_note(&nt, "BT1", "Beef", "Rare", pf_f_to_c(125));

	/* 8 minutes sitting on the kitchen counter (70 F ambient) while grill is heating */
	double t = 1000;
	s.p[0].temp_c = pf_f_to_c(69.5);
	s.p[1].temp_c = pf_f_to_c(70.0);
	for (int i = 0; i < 160; i++) { t += 3; pf_notify_tick(&nt, &s, PF_MODE_HOLD, t, PF_UNITS_F); }
	const pf_notify_probe *np = pf_notify_find(&nt, "BT1");
	TEST_ASSERT_EQUAL_INT_MESSAGE(0, np->hist_len, "counter-sitting readings must not enter probe history");

	/* Now steak hits the 370 F grill and climbs +12 F/min from 70 F to 112 F (3.5 min) */
	s.p[1].temp_c = pf_f_to_c(370.0);
	for (int i = 0; i < 70; i++) {
		t += 3;
		s.p[0].temp_c = pf_f_to_c(70.0 + 12.0 * (i * 3.0 / 60.0));
		pf_notify_tick(&nt, &s, PF_MODE_HOLD, t, PF_UNITS_F);
	}
	double pull_f = pf_c_to_f(np->target_c);
	printf("flank steak on 370 F grill for 125 F Rare: pull at %.1f F\n", pull_f);
	TEST_ASSERT_TRUE_MESSAGE(pull_f >= 112.0 && pull_f <= 117.5, "flank steak for 125 F Rare should pull around 115 F, not 124-127 F");

	/* Empirical cross-meat carryover checks (ThermoWorks / Serious Eats ranges) */
	double pork_350 = pf_carryover_model_c(3.0 * 5.0 / 9.0 / 60.0, pf_f_to_c(145), pf_f_to_c(350)) * 9.0 / 5.0;
	double lamb_375 = pf_carryover_model_c(4.0 * 5.0 / 9.0 / 60.0, pf_f_to_c(135), pf_f_to_c(375)) * 9.0 / 5.0;
	double turkey_325 = pf_carryover_model_c(0.7 * 5.0 / 9.0 / 60.0, pf_f_to_c(165), pf_f_to_c(325)) * 9.0 / 5.0;
	double brisket_250 = pf_carryover_model_c(0.3 * 5.0 / 9.0 / 60.0, pf_f_to_c(200), pf_f_to_c(250)) * 9.0 / 5.0;
	TEST_ASSERT_TRUE(pork_350 >= 5.0 && pork_350 <= 11.0);
	TEST_ASSERT_TRUE(lamb_375 >= 6.0 && lamb_375 <= 12.0);
	TEST_ASSERT_TRUE(turkey_325 >= 9.0 && turkey_325 <= 16.0);
	TEST_ASSERT_TRUE(brisket_250 < 4.0);
}

/* Validates the 1D radial finite-volume + wet-bulb model across explicit cut thicknesses, sear
 * vs low-and-slow heat regimes, open-board vs foil/cooler resting, steam boundary-layer sensor
 * fusion, USDA FSIS Appendix A pasteurization floors, and BBQ evaporative stall ETA continuity. */
static void test_1d_radial_carryover_across_thickness_sear_foil_and_usda_floors(void)
{
	/* 1. Thickness & heat regime monotonicity from 1D radial PDE */
	double thin_sear = pf_carryover_physics_c(pf_f_to_c(122), pf_f_to_c(425), pf_f_to_c(425), 0, "Beef", "Rare", 12.7, false) * 9.0 / 5.0;
	double flank_sear = pf_carryover_physics_c(pf_f_to_c(115), pf_f_to_c(380), pf_f_to_c(380), 0, "Beef", "Rare", 21.6, false) * 9.0 / 5.0;
	double flank_foil = pf_carryover_physics_c(pf_f_to_c(115), pf_f_to_c(380), pf_f_to_c(380), 0, "Beef", "Rare", 21.6, true) * 9.0 / 5.0;
	double ribeye_sear = pf_carryover_physics_c(pf_f_to_c(122), pf_f_to_c(425), pf_f_to_c(425), 0, "Beef", "Medium rare", 38.1, false) * 9.0 / 5.0;
	double strip_500 = pf_carryover_physics_c(pf_f_to_c(115), pf_f_to_c(500), pf_f_to_c(500), 0, "Beef", "Rare", 25.4, false) * 9.0 / 5.0;
	double ribeye_smoke = pf_carryover_physics_c(pf_f_to_c(132), pf_f_to_c(225), pf_f_to_c(225), 0, "Beef", "Medium rare", 38.1, false) * 9.0 / 5.0;
	double roast_325 = pf_carryover_physics_c(pf_f_to_c(120), pf_f_to_c(325), pf_f_to_c(325), 0, "Beef", "Medium rare", 101.6, false) * 9.0 / 5.0;
	double brisket_225 = pf_carryover_physics_c(pf_f_to_c(203), pf_f_to_c(225), pf_f_to_c(225), 0, "Brisket", "Probe tender", 82.0, false) * 9.0 / 5.0;

	printf("1D physics carryover (F): 0.5in=%.1f, 0.85in=%.1f (foil=%.1f), 1in@500=%.1f, 1.5in@425=%.1f, 1.5in@225=%.1f, 4in_roast@325=%.1f, brisket@225=%.1f\n",
	       thin_sear, flank_sear, flank_foil, strip_500, ribeye_sear, ribeye_smoke, roast_325, brisket_225);

	TEST_ASSERT_TRUE_MESSAGE(thin_sear < flank_sear && flank_sear < ribeye_sear, "thicker steak carries more heat inward than thin steak");
	TEST_ASSERT_TRUE_MESSAGE(strip_500 >= 18.0 && strip_500 <= 28.0, "1in NY strip seared at 500 F carries ~20-25 F on rest");
	TEST_ASSERT_TRUE_MESSAGE(ribeye_smoke < 5.0 && ribeye_sear > 10.0, "hot sear (>350 F) carries far more than 225 F reverse sear");
	TEST_ASSERT_TRUE_MESSAGE(flank_foil > flank_sear + 3.0, "foil/cooler rest traps heat and increases carryover vs open board");
	TEST_ASSERT_TRUE_MESSAGE(roast_325 >= 11.0 && roast_325 <= 20.0, "4in prime rib at 325 F carries ~12-16 F");
	TEST_ASSERT_TRUE_MESSAGE(brisket_225 < 2.0, "203 F brisket in 225 F smoker barely moves on rest");

	/* 2. With KNOWN cut thickness (0.85"), faster measured climb rate (intense sear flux) must INCREASE carryover, not decrease it */
	double flank_gentle = pf_carryover_physics_c(pf_f_to_c(115), pf_f_to_c(380), pf_f_to_c(380), 6.0 * 5.0 / 9.0 / 60.0, "Beef", "Rare", 21.6, false);
	double flank_intense = pf_carryover_physics_c(pf_f_to_c(115), pf_f_to_c(380), pf_f_to_c(380), 16.0 * 5.0 / 9.0 / 60.0, "Beef", "Rare", 21.6, false);
	TEST_ASSERT_TRUE_MESSAGE(flank_intense > flank_gentle, "with cut thickness known, faster climb rate means higher surface heat flux -> greater carryover");

	/* 3. Poultry and ground/sausage meats must always use remove-at temperature (never pull early for carryover) */
	TEST_ASSERT_DOUBLE_WITHIN(0.1, 155.0, pf_c_to_f(pf_notify_safe_pull_floor_c("Chicken", "Juicy breast", pf_f_to_c(155))));
	TEST_ASSERT_DOUBLE_WITHIN(0.1, 165.0, pf_c_to_f(pf_notify_safe_pull_floor_c("Chicken", "Classic breast", pf_f_to_c(165))));
	TEST_ASSERT_DOUBLE_WITHIN(0.1, 165.0, pf_c_to_f(pf_notify_safe_pull_floor_c("Turkey", "Whole bird", pf_f_to_c(165))));
	TEST_ASSERT_DOUBLE_WITHIN(0.1, 160.0, pf_c_to_f(pf_notify_safe_pull_floor_c("Sausage", "Cooked through", pf_f_to_c(160))));
	TEST_ASSERT_DOUBLE_WITHIN(0.1, 135.0, pf_c_to_f(pf_notify_safe_pull_floor_c("Pork", "Chops and loin", pf_f_to_c(145))));

	/* 4. Wireless companion ambient depressed by evaporative steam (230 F) while pit RTD is 385 F:
	 * sensor fusion must still predict ~113-116 F pull for a 0.85" Rare flank steak, never 124 F! */
	pf_notify nt; pf_notify_init(&nt);
	nt.pit_temp_c = pf_f_to_c(385.0);
	nt.cook_temp_c = pf_f_to_c(385.0);
	pf_sensors s; memset(&s, 0, sizeof s);
	s.n = 2; s.primary = -1;
	strcpy(s.p[0].label, "BT1"); strcpy(s.p[0].name, "BT1"); s.p[0].valid = true; s.p[0].companion = 1;
	strcpy(s.p[1].label, "BT1_amb"); s.p[1].valid = true; s.p[1].companion = -1;
	pf_notify_sync(&nt, &s);
	pf_notify_set_rest(&nt, "BT1", pf_f_to_c(125), PF_AFTER_NONE);
	pf_notify_set_target_note(&nt, "BT1", "Beef", "Rare", pf_f_to_c(125));
	pf_notify_set_target_opts(&nt, "BT1", 21.6, false);   /* 0.85 in flank steak */

	double t = 2000;
	s.p[1].temp_c = pf_f_to_c(230.0);   /* steam-cooled wireless ambient tip */
	for (int i = 0; i < 60; i++) {
		t += 3;
		s.p[0].temp_c = pf_f_to_c(65.0 + 11.5 * (i * 3.0 / 60.0));
		pf_notify_tick(&nt, &s, PF_MODE_HOLD, t, PF_UNITS_F);
	}
	const pf_notify_probe *np = pf_notify_find(&nt, "BT1");
	double pull_steam_f = pf_c_to_f(np->target_c);
	printf("0.85in flank steak with 385 F pit & 230 F steam-depressed BT_amb: pull at %.1f F\n", pull_steam_f);
	TEST_ASSERT_TRUE_MESSAGE(pull_steam_f >= 111.5 && pull_steam_f <= 117.5, "pit+ambient fusion prevents steam boundary layer from ruining pull prediction");

	/* 5. BBQ evaporative stall ETA continuity: brisket flatlined at 163 F in a 225 F smoker still reports a positive wet-bulb ETA */
	pf_notify_set_target(&nt, "BT1", pf_f_to_c(203), PF_AFTER_NONE);
	pf_notify_set_target_note(&nt, "BT1", "Brisket", "Probe tender", 0);
	pf_notify_set_target_opts(&nt, "BT1", 82.0, false);
	nt.pit_temp_c = pf_f_to_c(225.0);
	nt.cook_temp_c = pf_f_to_c(225.0);
	s.p[1].temp_c = pf_f_to_c(225.0);
	for (int i = 0; i < 30; i++) {
		t += 3;
		s.p[0].temp_c = pf_f_to_c(163.0);   /* zero slope inside the BBQ stall */
		pf_notify_tick(&nt, &s, PF_MODE_HOLD, t, PF_UNITS_F);
	}
	printf("brisket stalled at 163 F heading to 203 F in 225 F pit: ETA %.0f min\n", np->eta_s / 60.0);
	TEST_ASSERT_TRUE_MESSAGE(np->eta_s > 1800.0, "wet-bulb PDE keeps a realistic multi-hour ETA alive during the 163 F BBQ stall");

	/* 6. Initial thermal penetration lag: 1" NY strip placed at 50 F on a 500 F setpoint grill
	 * (pit momentarily dipped to 420 F from opening lid) with flat 0-slope probe for 4 minutes.
	 * Prediction must start from the 500 F setpoint and keep a valid ETA & carryover throughout the lag. */
	pf_notify nt2; pf_notify_init(&nt2);
	nt2.pit_temp_c = pf_f_to_c(420.0);
	nt2.cook_temp_c = pf_f_to_c(500.0);
	pf_sensors s2; memset(&s2, 0, sizeof s2);
	s2.n = 1; s2.primary = -1;
	strcpy(s2.p[0].label, "P1"); strcpy(s2.p[0].name, "Probe 1"); s2.p[0].valid = true; s2.p[0].companion = -1;
	pf_notify_sync(&nt2, &s2);
	pf_notify_set_rest(&nt2, "P1", pf_f_to_c(125.0), PF_AFTER_NONE);
	pf_notify_set_target_note(&nt2, "P1", "Beef", "Rare", pf_f_to_c(125.0));
	pf_notify_set_target_opts(&nt2, "P1", 25.4, false);
	double t2 = 1000;
	for (int i = 0; i < 80; i++) {   /* 4 minutes of flat 50 F center probe during thermal lag */
		t2 += 3;
		s2.p[0].temp_c = pf_f_to_c(50.0);
		pf_notify_tick(&nt2, &s2, PF_MODE_HOLD, t2, PF_UNITS_F);
	}
	const pf_notify_probe *np2 = pf_notify_find(&nt2, "P1");
	double pull_lag_f = pf_c_to_f(np2->target_c);
	printf("1in NY strip @ 500 F setpoint during 4 min flat penetration lag: pull=%.1f F, ETA=%.1f min\n", pull_lag_f, np2->eta_s / 60.0);
	TEST_ASSERT_TRUE_MESSAGE(np2->eta_s > 60.0 && np2->eta_s < 3600.0, "ETA remains valid during initial thermal penetration lag");
	TEST_ASSERT_TRUE_MESSAGE(pull_lag_f >= 96.0 && pull_lag_f <= 108.0, "500 F setpoint anchors pull temp around ~101 F for 125 F target");
}

static void test_auto_removal_requires_50f_drop_in_45s_and_recovers_on_grill(void)
{
	pf_notify nt; pf_notify_init(&nt);
	nt.pit_temp_c = pf_f_to_c(400.0);
	nt.cook_temp_c = pf_f_to_c(400.0);
	pf_sensors s; memset(&s, 0, sizeof s);
	s.n = 2; s.primary = -1;
	pf_strlcpy(s.p[0].label, "BT2", sizeof s.p[0].label); pf_strlcpy(s.p[0].name, "BT2", sizeof s.p[0].name);
	s.p[0].role = PF_PROBE_FOOD; s.p[0].enabled = true; s.p[0].valid = true; s.p[0].companion = 1;
	pf_strlcpy(s.p[1].label, "BT2Amb", sizeof s.p[1].label); s.p[1].role = PF_PROBE_AUX; s.p[1].enabled = true; s.p[1].valid = true;
	s.p[1].companion = -1; s.p[1].is_companion = true;
	pf_notify_sync(&nt, &s);
	TEST_ASSERT_EQUAL(0, pf_notify_set_rest(&nt, "BT2", pf_f_to_c(135.0), 0));
	pf_notify_set_target_note(&nt, "BT2", "Beef", "Medium rare", pf_f_to_c(135.0));
	pf_notify_set_target_opts(&nt, "BT2", 31.75, false);
	pf_notify_set_rest_min(&nt, "BT2", 5);

	double t = 1000.0;
	s.p[0].temp_c = pf_f_to_c(85.0);
	s.p[1].temp_c = pf_f_to_c(400.0);
	for (int k = 0; k < 30; k++) { t += 2.0; pf_notify_tick(&nt, &s, PF_MODE_HOLD, t, PF_UNITS_F); }
	const pf_notify_probe *np = pf_notify_find(&nt, "BT2");
	TEST_ASSERT_FALSE(np->removed);
	TEST_ASSERT_FALSE(np->resting);

	/* 1. A 42 F dip (e.g. grill cycle) must NOT trigger removal or rest */
	s.p[1].temp_c = pf_f_to_c(358.0);
	for (int k = 0; k < 10; k++) { t += 2.0; pf_notify_tick(&nt, &s, PF_MODE_HOLD, t, PF_UNITS_F); }
	TEST_ASSERT_FALSE_MESSAGE(np->removed, "42 F ambient dip must not trigger removal");
	TEST_ASSERT_FALSE_MESSAGE(np->resting, "42 F ambient dip must not trigger rest");

	/* 2. Lid open: ambient drops 80 F in 20 s, but pit also drops to 340 F (only 20 F above amb) -> must NOT trigger */
	s.p[1].temp_c = pf_f_to_c(400.0);
	nt.pit_temp_c = pf_f_to_c(400.0);
	for (int k = 0; k < 25; k++) { t += 2.0; pf_notify_tick(&nt, &s, PF_MODE_HOLD, t, PF_UNITS_F); }
	for (int k = 1; k <= 10; k++) {
		t += 2.0;
		nt.pit_temp_c = pf_f_to_c(400.0 - 6.0 * k);     /* 400 -> 340 F */
		s.p[1].temp_c = pf_f_to_c(400.0 - 8.0 * k);     /* 400 -> 320 F (only 20 F below pit) */
		pf_notify_tick(&nt, &s, PF_MODE_HOLD, t, PF_UNITS_F);
	}
	TEST_ASSERT_FALSE_MESSAGE(np->removed, "lid open where pit drops with ambient must not trigger removal");
	TEST_ASSERT_FALSE_MESSAGE(np->resting, "lid open where pit drops with ambient must not trigger rest");

	/* 3. Cooler upper rack (330 F steady from start while pit is 400 F) -> 70 F below pit, but NO ambient drop -> must NOT trigger */
	{
		pf_notify nt_rack; pf_notify_init(&nt_rack);
		nt_rack.pit_temp_c = pf_f_to_c(400.0);
		nt_rack.cook_temp_c = pf_f_to_c(400.0);
		pf_notify_sync(&nt_rack, &s);
		TEST_ASSERT_EQUAL(0, pf_notify_set_rest(&nt_rack, "BT2", pf_f_to_c(135.0), 0));
		double tr = 1000.0;
		s.p[0].temp_c = pf_f_to_c(85.0);
		s.p[1].temp_c = pf_f_to_c(330.0);
		for (int k = 0; k < 30; k++) { tr += 2.0; pf_notify_tick(&nt_rack, &s, PF_MODE_HOLD, tr, PF_UNITS_F); }
		const pf_notify_probe *npr = pf_notify_find(&nt_rack, "BT2");
		TEST_ASSERT_FALSE_MESSAGE(npr->removed, "steady cooler rack zone must not trigger removal without an ambient drop");
	}

	/* 4. Hot zone (460 F ambient vs 400 F pit) -> ambient > pit, never triggers */
	s.p[1].temp_c = pf_f_to_c(460.0);
	for (int k = 0; k < 10; k++) { t += 2.0; pf_notify_tick(&nt, &s, PF_MODE_HOLD, t, PF_UNITS_F); }
	TEST_ASSERT_FALSE_MESSAGE(np->removed, "ambient hotter than pit must not trigger removal");

	/* 5. Slow 60 F drift over 90 s (0.67 F/s -> <=30 F in any 45 s window) must NOT trigger removal */
	s.p[1].temp_c = pf_f_to_c(400.0);
	for (int k = 0; k < 30; k++) { t += 2.0; pf_notify_tick(&nt, &s, PF_MODE_HOLD, t, PF_UNITS_F); }
	for (int k = 1; k <= 45; k++) {
		t += 2.0;
		s.p[1].temp_c = pf_f_to_c(400.0 - 60.0 * (k / 45.0));
		pf_notify_tick(&nt, &s, PF_MODE_HOLD, t, PF_UNITS_F);
	}
	TEST_ASSERT_FALSE_MESSAGE(np->removed, "slow 60 F drift over 90 s must not trigger removal");
	TEST_ASSERT_FALSE_MESSAGE(np->resting, "slow 60 F drift over 90 s must not trigger rest");

	/* 6. True removal: ambient drops >=50 F within 45 s AND is >=50 F below pit -> DOES trigger */
	nt.pit_temp_c = pf_f_to_c(400.0);
	s.p[1].temp_c = pf_f_to_c(400.0);
	s.p[0].temp_c = pf_f_to_c(110.5);
	for (int k = 0; k < 25; k++) { t += 2.0; pf_notify_tick(&nt, &s, PF_MODE_HOLD, t, PF_UNITS_F); }
	for (int k = 1; k <= 10; k++) {
		t += 2.0;
		s.p[1].temp_c = pf_f_to_c(400.0 - 5.5 * k);
		pf_notify_tick(&nt, &s, PF_MODE_HOLD, t, PF_UNITS_F);
	}
	t += 2.0;
	pf_notify_tick(&nt, &s, PF_MODE_HOLD, t, PF_UNITS_F);
	TEST_ASSERT_TRUE_MESSAGE(np->removed && np->resting, "55 F drop in 20 s (>=50 F below pit) triggers automatic removal and rest");
	TEST_ASSERT_DOUBLE_WITHIN_MESSAGE(0.2, 110.5, pf_c_to_f(np->pull_c), "pull_c records probe temp at removal");

	/* 7. Crossing target_c while already resting off the grill must NOT fire target reached */
	s.p[0].temp_c = np->target_c + 1.0;
	t += 2.0;
	pf_notify_tick(&nt, &s, PF_MODE_HOLD, t, PF_UNITS_F);
	TEST_ASSERT_FALSE_MESSAGE(np->reached, "resting probe must not fire Remove from Heat alert");

	/* 8. If ambient recovers back onto the grill, auto-rest is cancelled cleanly */
	s.p[1].temp_c = pf_f_to_c(395.0);
	t += 2.0;
	pf_notify_tick(&nt, &s, PF_MODE_HOLD, t, PF_UNITS_F);
	TEST_ASSERT_FALSE_MESSAGE(np->removed, "ambient recovery clears removed");
	TEST_ASSERT_FALSE_MESSAGE(np->resting, "ambient recovery cancels auto-entered rest");
	TEST_ASSERT_FALSE_MESSAGE(np->rest_watch, "ambient recovery cancels rest_watch");
}

static void test_cook51_steak_carryover_predicts_110f_pull_for_125f_peak(void)
{
	/* Replays Cook 51 BT1: 1.25" Beef Rare on 400 F setpoint / 425 F ambient, climbing
	 * from 45 F to 110.5 F over 17 min (actual pull 110.5 F -> peak 125.7 F, carry 15.2 F).
	 * With rest_margin removed, should predict pull ~109-111.5 F for exact 125 F peak. */
	pf_notify nt; pf_notify_init(&nt);
	nt.pit_temp_c = pf_f_to_c(385.0);
	nt.cook_temp_c = pf_f_to_c(400.0);
	pf_sensors s; memset(&s, 0, sizeof s);
	s.n = 2; s.primary = -1;
	pf_strlcpy(s.p[0].label, "BT1", sizeof s.p[0].label); pf_strlcpy(s.p[0].name, "BT1", sizeof s.p[0].name);
	s.p[0].role = PF_PROBE_FOOD; s.p[0].enabled = true; s.p[0].valid = true; s.p[0].companion = 1;
	pf_strlcpy(s.p[1].label, "BT1Amb", sizeof s.p[1].label); s.p[1].role = PF_PROBE_AUX; s.p[1].enabled = true; s.p[1].valid = true;
	s.p[1].companion = -1; s.p[1].is_companion = true;
	pf_notify_sync(&nt, &s);
	pf_notify_set_rest(&nt, "BT1", pf_f_to_c(125.0), PF_AFTER_NONE);
	pf_notify_set_target_note(&nt, "BT1", "Beef", "Rare", pf_f_to_c(125.0));
	pf_notify_set_target_opts(&nt, "BT1", 31.75, false);

	double t = 2000.0;
	s.p[1].temp_c = pf_f_to_c(425.0);
	for (int i = 0; i < 60; i++) {
		t += 3.0;
		s.p[0].temp_c = pf_f_to_c(45.0);
		pf_notify_tick(&nt, &s, PF_MODE_HOLD, t, PF_UNITS_F);
	}
	for (int i = 1; i <= 280; i++) {
		t += 3.0;
		double cur_f = 45.0 + 65.5 * (i / 280.0);
		s.p[0].temp_c = pf_f_to_c(cur_f);
		pf_notify_tick(&nt, &s, PF_MODE_HOLD, t, PF_UNITS_F);
	}
	const pf_notify_probe *np = pf_notify_find(&nt, "BT1");
	double pull_f = pf_c_to_f(np->target_c);
	printf("Cook 51 BT1 replay (1.25in Beef Rare @ 400F SP / 425F amb): pull=%.1f F for 125 F peak\n", pull_f);
	TEST_ASSERT_TRUE_MESSAGE(pull_f >= 108.0 && pull_f <= 111.5, "Cook 51 BT1 should predict pull around ~109-111 F for exact 125 F peak");

	/* Learning on a Beef Rare steak must influence ALL Beef cuts/donenesses (not just Rare) */
	pf_carryover_learn_ex("BeefCrossTest", 31.75, pf_f_to_c(400.0), 8.0, 10.0);
	double k_med_sear = pf_carryover_k_ex("BeefCrossTest", 31.75, pf_f_to_c(400.0));
	double k_roast_smoke = pf_carryover_k_ex("BeefCrossTest", 95.0, pf_f_to_c(250.0));
	TEST_ASSERT_TRUE_MESSAGE(k_med_sear > 1.05 && k_roast_smoke > 1.05, "learned Beef cook influences all Beef sizes and heat regimes");
}

int main(void)
{
	pf_log_init(PF_LOG_WARN);
	UNITY_BEGIN();
	RUN_TEST(test_full_cook);
	RUN_TEST(test_an_open_lid_holds_the_learned_feed_and_the_rise_closes_it);
	RUN_TEST(test_a_lid_toggle_keeps_the_fan);
	RUN_TEST(test_a_lid_drop_is_recognised_and_restarts_the_clock);
	RUN_TEST(test_a_grill_cooling_by_itself_is_not_a_lid);
	RUN_TEST(test_lid_open_range_gate_12f_15s_and_gentle_recovery);
	RUN_TEST(test_overtemp_errors);
	RUN_TEST(test_a_dead_pot_is_not_fed_for_long);
	RUN_TEST(test_a_fire_lost_on_the_way_up_is_caught_at_the_drop);
	RUN_TEST(test_a_dead_pot_in_smoke_is_caught);
	RUN_TEST(test_hold_from_manual_lights_first);
	RUN_TEST(test_a_huge_prime_is_clamped);
	RUN_TEST(test_reignite_and_prime_cannot_be_requested_mid_cook);
	RUN_TEST(test_a_set_point_cannot_reach_the_limit);
	RUN_TEST(test_recovery_is_refused_when_it_is_not_safe);
	RUN_TEST(test_a_stop_request_ends_a_recipe);
	RUN_TEST(test_overtemp_with_a_falling_pit_keeps_the_fan);
	RUN_TEST(test_stop_records_nothing);
	RUN_TEST(test_flameout_protection_lights_the_igniter_and_recovers);
	RUN_TEST(test_a_big_step_down_lights_the_igniter_at_the_crossing);
	RUN_TEST(test_a_flaring_fire_is_not_a_flame_out);
	RUN_TEST(test_raising_the_set_point_is_not_a_flame_out);
	RUN_TEST(test_start_requested_again_while_lit_is_refused);
	RUN_TEST(test_flameout_reignites_then_errors);
	RUN_TEST(test_coldstart_winter);
	RUN_TEST(test_coldstart_failure);
	RUN_TEST(test_the_igniter_alone_cannot_pass_smart_start);
	RUN_TEST(test_a_stalled_heat_up_is_a_failed_start);
	RUN_TEST(test_a_start_at_minus_thirty);
	RUN_TEST(test_a_hot_restart_is_proven_by_the_stopped_fall);
	RUN_TEST(test_a_hot_dead_pot_is_not_proven);
	RUN_TEST(test_smoke_that_cannot_hold_180_is_stopped);
	RUN_TEST(test_smart_start_defaults_error_after_five_minutes);
	RUN_TEST(test_manual_refused_and_override_expires);
	RUN_TEST(test_warm_restart_resumes_hold);
	RUN_TEST(test_power_loss_recovery);
	RUN_TEST(test_a_hold_request_during_startup_waits_for_ignition);
	RUN_TEST(test_a_rest_target_comes_off_early_by_the_climb);
	RUN_TEST(test_carryover_learns_from_rests);
	RUN_TEST(test_carryover_follows_the_cut_and_the_heat);
	RUN_TEST(test_the_take_off_settles_and_only_comes_forward_near_the_end);
	RUN_TEST(test_the_ambient_sensor_sees_the_meat_come_off);
	RUN_TEST(test_a_probe_pulled_out_of_the_meat_teaches_nothing);
	RUN_TEST(test_time_to_target_follows_the_approach_not_the_line);
	RUN_TEST(test_carryover_fades_with_a_dying_climb_rather_than_cutting_off);
	RUN_TEST(test_cold_start_minus_ten);
	RUN_TEST(test_warm_start_100f);
	RUN_TEST(test_hot_start_350f_to_lower_225f);
	RUN_TEST(test_hot_start_500f_to_smoke);
	RUN_TEST(test_hot_start_350f_to_higher_450f_unlearned);
	RUN_TEST(test_lid_open_mid_climb_and_in_smoke);
	RUN_TEST(test_empirical_carryover_across_meats_and_counter_ignore);
	RUN_TEST(test_1d_radial_carryover_across_thickness_sear_foil_and_usda_floors);
	RUN_TEST(test_auto_removal_requires_50f_drop_in_45s_and_recovers_on_grill);
	RUN_TEST(test_cook51_steak_carryover_predicts_110f_pull_for_125f_peak);
	return UNITY_END();
}

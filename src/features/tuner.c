#define _GNU_SOURCE
/* Autotune runs: a full profile across the grill's range, or one temperature on its own.
 *
 * A pellet grill loses more heat the hotter it runs, so the loop it presents at 180 F is not the
 * loop it presents at 450 F. One proportional band cannot suit both. This walks a list of anchor
 * set points, measures the loop at each with the relay test the daemon already has, and stores the
 * result as a gain schedule the controller interpolates across. The run is hands off: it starts the
 * grill, waits for each set point to settle, runs the test, moves on, and shuts down at the end.
 *
 * It drives the grill through the ordinary command queue and watches the ordinary status, so it can
 * do nothing a person could not do from the web app, and a user Stop ends it at any point. */
#include "features/tuner.h"
#include "core/cmdq.h"
#include "core/db.h"
#include "core/events.h"
#include "core/log.h"
#include "core/settings.h"
#include "core/util.h"
#include "features/learning.h"
#include "pifire/controller.h"
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>

#define TAG "tuner"
#define MAX_POINTS 6

/* How long each stage may take before the run gives up on it. Settling from cold at a high set
 * point is the slow one; the relay test bounds itself at seven crossings. */
#define T_START_S   1800.0
#define T_SETTLE_S  3600.0
#define T_TEST_S    9000.0   /* seven crossings on a slow grill, plus the cycles spent conditioning the relay */
/* After a measurement is applied the grill holds the same set point under the new tune, and the
 * hold is judged: a tune that cannot hold the temperature it was measured at is not kept. The
 * first part is left out, because the relay leaves the pit swinging and the new tune needs a
 * few minutes to bring it in. */
#define VERIFY_S      1500.0
#define VERIFY_SKIP_S  480.0
#define VERIFY_MAX_C     4.4   /* 8 F: past this the hold is not a hold */
#define VERIFY_RMS_C     1.7   /* 3 F rms over the judged part */
#define STABLE_S     300.0   /* inside the band this long before the test begins: the controller's
                                 arrival transient lasts minutes, and a relay centred on it starts wrong */

typedef enum { PH_IDLE = 0, PH_STARTING, PH_SETTLING, PH_TESTING, PH_VERIFYING, PH_NEXT, PH_FINISHING, PH_DONE, PH_FAILED } phase;

/* One name per phase, in the enum's order. "verifying" was missing, so the verification hold
 * reported itself as "next" -- "Moving to the next set point" for twenty-five minutes -- and every
 * phase after it wore the name of the one before. */
static const char *PHASE_NAME[] = { "idle", "starting", "settling", "testing", "verifying", "next", "finishing", "done", "failed" };

static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static struct {
	bool running;
	phase ph;
	double points_c[MAX_POINTS];
	int n, step;
	double phase_start, run_start, last_now;
	double stable_since;
	unsigned at_gen;           /* stored-result counter, to tell a fresh measurement from the last */
	int measured;
	int tries;                 /* attempts at the current set point */
	bool full;                 /* a full profile, which replaces the library, or a single set point */
	double amb_c, wind_kmh;    /* conditions this run is being measured in */
	double run_start_wall;     /* wall clock, to tell this run's anchors from older ones */
	double settle_from_c;      /* where the pit was when this set point's settle began */
	char skipped[64];          /* set points that gave nothing usable, for the finishing message */
	char reverted[64];         /* set points whose new tune held worse than the old and was taken back */
	/* what was in force before this set point's measurement, so a failed verification can put
	 * it back exactly */
	pf_autotune_result prev_result;
	pf_tune_anchor prev_anchor;
	bool had_anchor;
	double v_max_c, v_sq_c, v_sum_c; int v_n;
	char message[120];
	/* what the run is waiting for right now and how long it thinks that will take: "reach" the set
	 * point (from the pit's climb), "settle" (the stable-hold clock), "measure" (no estimate; the
	 * relay's crossings are counted instead), "verify" (the verification clock), "cool" */
	char eta_what[12]; double eta_s; int crossings;
	bool skip_verify[MAX_POINTS];   /* the cook chose to skip this set point's verification */
} g;

/* The tuning each set point produced. A run takes hours and nobody is standing over it, so the
 * message that says it finished should carry the numbers it found, both because they are the point
 * of the exercise and because they can be typed back in by hand if a later run goes wrong. */
static int fmt_results(char *out, size_t n, double since_wall)
{
	pf_units u = pf_settings_units();
	const char *deg = u == PF_UNITS_C ? "\xC2\xB0" "C" : "\xC2\xB0" "F";
	pf_tune_anchor a[PF_TUNE_ANCHORS];
	int na = pf_learning_anchor_list(a, PF_TUNE_ANCHORS), written = 0;
	size_t o = 0;
	for (int i = 0; i < na && o + 1 < n; i++) {
		if (!a[i].valid || a[i].ts < since_wall - 1) continue;
		int k = snprintf(out + o, n - o, "%s%.0f%s PB %.0f Ti %.0f Td %.0f", written ? " \xC2\xB7 " : "",
		                 pf_from_c(a[i].setpoint_c, u), deg, pf_delta_from_c(a[i].PB_c, u), a[i].Ti, a[i].Td);
		if (k < 0 || (size_t)k >= n - o) break;
		o += (size_t)k;
		written++;
	}
	out[o < n ? o : n - 1] = 0;
	return written;
}

static void eta(const char *what, double secs) { pf_strlcpy(g.eta_what, what, sizeof g.eta_what); g.eta_s = secs; }

static void set_phase(phase p, double now, const char *msg)
{
	g.ph = p;
	g.phase_start = now;
	g.stable_since = 0;
	g.settle_from_c = NAN;
	if (msg) pf_strlcpy(g.message, msg, sizeof g.message);
}

/* A run lasts hours, so a restart in the middle of one must not pass unnoticed. The flag is
 * written when a run begins and cleared when it ends; finding it set at boot means the daemon went
 * down mid-run. Nothing is resumed: the grill's state after a restart is not the run's to assume. */
static void mark_inflight(bool yes)
{
	if (pf_db_handle()) pf_db_kv_put("tuner", "inflight", yes ? "true" : "false");
}

static void finish(bool ok, const char *why, double now)
{
	bool was = g.running;
	g.running = false;
	set_phase(ok ? PH_DONE : PH_FAILED, now, why);
	if (was) mark_inflight(false);
	if (!was) return;
	char vals[200];
	int nv = fmt_results(vals, sizeof vals, g.run_start_wall);
	/* A baseline is a new description of the grill. Everything the controller was carrying from
	 * before it goes -- what it had been given as well as what it had refined -- so the run that
	 * just finished is what governs, rather than competing with a model fitted to an earlier cook.
	 * The library itself is kept, since this run is part of it. The control thread does the
	 * clearing, because the controller's own copy has to go with the stored one. */
	if (ok && g.full && g.measured > 0) {
		pf_cmd fl = { .type = PF_CMD_FORGET_LEARNING, .aux = PF_CLEAR_FOR_BASELINE };
		pf_strlcpy(fl.str, "a new baseline was measured", sizeof fl.str);
		pf_cmdq_push(&fl);
	}
	if (ok && g.full)
		pf_events_emit("Tune_Done", "Baseline Tune Complete",
		               "%d of %d set point%s measured%s%s%s%s.%s%s",
		               g.measured, g.n, g.n == 1 ? "" : "s",
		               g.skipped[0] ? ", no result at " : "", g.skipped[0] ? g.skipped : "",
		               g.reverted[0] ? "; previous tune kept at " : "", g.reverted[0] ? g.reverted : "",
		               nv ? " " : "", nv ? vals : "");
	else if (ok)
		pf_events_emit("Tune_Done", "Tune Complete", "Added to tuning library. %s",
		               nv ? vals : "No usable measurement.");
	else
		pf_events_emit("Tune_Failed", "Tune Stopped", "%s%s%s", why,
		               nv ? " Measured: " : " Nothing measured.", nv ? vals : "");
}

bool pf_tuner_was_interrupted(void)
{
	char buf[16] = "";
	return pf_db_handle() && pf_db_kv_get("tuner", "inflight", buf, sizeof buf) == 0 && !strcmp(buf, "true");
}

void pf_tuner_init(void)
{
	pthread_mutex_lock(&g_mu);
	memset(&g, 0, sizeof g);
	pf_strlcpy(g.message, "Not running", sizeof g.message);
	pthread_mutex_unlock(&g_mu);

	char buf[16] = "";
	if (pf_db_kv_get("tuner", "inflight", buf, sizeof buf) == 0 && !strcmp(buf, "true")) {
		mark_inflight(false);
		pthread_mutex_lock(&g_mu);
		g.ph = PH_FAILED;
		pf_strlcpy(g.message, "Interrupted by a restart.", sizeof g.message);
		pthread_mutex_unlock(&g_mu);
		pf_events_emit("Tune_Failed", "Tune Interrupted",
		               "Restart during tuning. Completed set points kept.");
		LOGW(TAG, "a tuning run was interrupted by a restart");
	}
}

int pf_tuner_start(const cJSON *setpoints_json, bool full_profile, bool from_scratch, char *err, size_t n)
{
	pthread_mutex_lock(&g_mu);
	if (g.running) { snprintf(err, n, "a tuning run is already going"); pthread_mutex_unlock(&g_mu); return -1; }

	/* the set points to visit: what was asked for, else what settings say, else a sensible spread */
	double pts[MAX_POINTS];
	int np = 0;
	const cJSON *arr = setpoints_json;
	cJSON *owned = NULL;
	if (!cJSON_IsArray(arr)) { owned = pf_set_dup("learning.tune_setpoints"); arr = owned; }
	const cJSON *it;
	cJSON_ArrayForEach(it, arr) {
		if (np >= MAX_POINTS || !cJSON_IsNumber(it)) continue;
		pts[np++] = pf_to_c(it->valuedouble, pf_settings_units());
	}
	cJSON_Delete(owned);
	if (np == 0) {
		static const double def_f[] = { 250, 180, 350, 450 };
		for (int i = 0; i < 4; i++) pts[np++] = pf_to_c(def_f[i], PF_UNITS_F);
	}
	/* Ascending, so the run climbs and never waits for the grill to cool -- except for the first
	 * point, which is the baseline and is measured before the rest.
	 *
	 * The bottom of the range is the worst place to start. A grill holds 180 F on very little
	 * fuel, so close to the minimum feed that the relay has almost no room to swing below its
	 * centre: the swing gets clamped on one side, and the describing function behind the result
	 * assumes a symmetric square wave, so a lopsided one reports an ultimate gain that is too
	 * high. Around 250 F there is real room either side, which makes it the most trustworthy
	 * measurement of the four and the right one to set the grill's baseline from. Measuring it
	 * first also means the rest of the run, and a run that is interrupted, already has honest
	 * tuning to work with rather than the untuned defaults someone typed in. */
	for (int i = 1; i < np; i++)
		for (int j = i; j > 0 && pts[j - 1] > pts[j]; j--) { double t = pts[j - 1]; pts[j - 1] = pts[j]; pts[j] = t; }
	if (full_profile && np > 1) {
		double want = pf_to_c(pf_set_num("learning.tune_baseline", 250), pf_settings_units());
		int base = 0;
		for (int i = 1; i < np; i++)
			if (fabs(pts[i] - want) < fabs(pts[base] - want)) base = i;
		if (base > 0) {   /* move it to the front, leaving the others in order */
			double b = pts[base];
			for (int i = base; i > 0; i--) pts[i] = pts[i - 1];
			pts[0] = b;
		}
	}

	memset(&g, 0, sizeof g);
	memcpy(g.points_c, pts, sizeof pts);
	g.n = np;
	g.step = 0;
	g.full = full_profile;
	g.amb_c = NAN;              /* until the first status says otherwise */
	g.running = true;
	g.at_gen = pf_learning_autotune_gen();
	/* Phase timing runs on the control clock, which arrives with the first tick. Taking it from
	 * this thread instead would make the first phase look hours old before it began. */
	set_phase(PH_STARTING, 0, "Starting the grill");
	mark_inflight(true);
	pthread_mutex_unlock(&g_mu);

	/* Only an explicit request erases anything. A baseline run otherwise refines what is already
	 * there: one relay test is one afternoon's evidence, and a second run should make the answer
	 * better rather than throw the first away. Starting from scratch is for a grill that has
	 * genuinely changed, and is asked for by name. */
	if (from_scratch) {
		pf_learning_clear_anchors();
		LOGW(TAG, "starting from scratch: the previous tuning library has been cleared");
	}

	pf_cmd c = { .type = PF_CMD_MODE, .mode = PF_MODE_HOLD, .num = pf_from_c(pts[0], pf_settings_units()) };
	pf_cmdq_push(&c);
	if (full_profile)
		pf_events_emit("Tune_Started", from_scratch ? "Baseline Tune Started (From Scratch)" : "Baseline Tune Started",
		               "%d set point%s, then shutdown. %s No food.",
		               np, np == 1 ? "" : "s",
		               from_scratch ? "Tuning library cleared." : "Refines the tuning library.");
	else
		pf_events_emit("Tune_Started", "Tune Started",
		               "Oscillating around %.0f, then shutdown. No food.",
		               pf_from_c(pts[0], pf_settings_units()));
	LOGW(TAG, "%s tuning started over %d set point%s", full_profile ? "full profile" : "single", np, np == 1 ? "" : "s");
	return 0;
}

void pf_tuner_stop(const char *why)
{
	pthread_mutex_lock(&g_mu);
	bool was = g.running;
	if (was) finish(false, why && *why ? why : "Stopped.", pf_now());
	pthread_mutex_unlock(&g_mu);
	if (was) {
		pf_cmd a = { .type = PF_CMD_AUTOTUNE_STOP };
		pf_cmdq_push(&a);
		pf_cmd c = { .type = PF_CMD_MODE, .mode = PF_MODE_SHUTDOWN };
		pf_cmdq_push(&c);
	}
}

/* ---------------- the run ---------------- */

void pf_tuner_tick(const cJSON *status, double now)
{
	pthread_mutex_lock(&g_mu);
	if (!g.running) { pthread_mutex_unlock(&g_mu); return; }

	/* The first tick sets both clocks: the run is timed on the control loop's clock, not on the
	 * wall clock of whichever thread pressed the button. */
	if (g.phase_start == 0) g.phase_start = now;
	if (g.run_start == 0) { g.run_start = now; g.run_start_wall = pf_wall(); }
	g.last_now = now;

	/* the conditions this measurement is being taken in, kept with the anchor */
	const cJSON *amb = cJSON_GetObjectItem((cJSON *)status, "ambient");
	if (cJSON_IsNumber(amb)) g.amb_c = pf_to_c(amb->valuedouble, pf_settings_units());
	if (pf_json_bool((cJSON *)status, "weather.valid", false)) g.wind_kmh = pf_json_num((cJSON *)status, "weather.wind_kmh", 0);

	const char *mode = pf_json_str((cJSON *)status, "mode", "Stop");
	bool at_active = pf_json_bool((cJSON *)status, "autotune.active", false);
	double sp = pf_json_num((cJSON *)status, "setpoint", 0);
	double elapsed = now - g.phase_start;

	/* the grill going to Error, or anyone pressing Stop, ends the run wherever it is */
	pf_units tu = pf_settings_units();
	double at_sp = g.n > 0 ? pf_from_c(g.points_c[g.step < g.n ? g.step : g.n - 1], tu) : 0;
	const char *tdeg = tu == PF_UNITS_C ? "\xC2\xB0" "C" : "\xC2\xB0" "F";
	char why[180];
	if (!strcmp(mode, "Error")) {
		snprintf(why, sizeof why, "The grill went into Error (%s) while working on %.0f%s.",
		         pf_json_str((cJSON *)status, "safety.error_code", "no code"), at_sp, tdeg);
		finish(false, why, now);
		pthread_mutex_unlock(&g_mu);
		return;
	}
	/* Anyone pressing Stop ends the run. The exceptions are the first seconds, before the start
	 * command has been picked up, and the shutdown at the end, which is the run's own doing. */
	if (!strcmp(mode, "Stop") || !strcmp(mode, "Monitor")) {
		bool starting_up = g.ph == PH_STARTING && elapsed < 30.0;
		if (g.ph != PH_FINISHING && !starting_up) {
			snprintf(why, sizeof why, "The grill was stopped while working on %.0f%s.", at_sp, tdeg);
			finish(false, why, now);
			pthread_mutex_unlock(&g_mu);
			return;
		}
	}

	switch (g.ph) {
	case PH_STARTING:
		eta("light", -1);
		/* the mode request routes through Startup on its own; wait for it to land in Hold */
		if (!strcmp(mode, "Hold")) { set_phase(PH_SETTLING, now, "Waiting for the grill to settle"); break; }
		if (elapsed > T_START_S) {
			snprintf(why, sizeof why, "The grill never reached Hold; it was still in %s %.0f minutes after the run asked it to start.",
			         mode, T_START_S / 60);
			finish(false, why, now);
		}
		break;

	case PH_SETTLING: {
		const cJSON *probes = cJSON_GetObjectItem((cJSON *)status, "probes"), *p;
		double pit = NAN;
		cJSON_ArrayForEach(p, probes)
			if (!strcmp(pf_json_str((cJSON *)p, "role", ""), "Primary")) {
				const cJSON *t = cJSON_GetObjectItem((cJSON *)p, "temp");
				if (cJSON_IsNumber(t)) pit = t->valuedouble;
				break;
			}
		/* Near the set point and no longer climbing towards it. The band is deliberately wide: an
		 * untuned grill swings about its target, and waiting for tight holding here would mean
		 * waiting for the very thing this run exists to produce. The pit must also have actually
		 * touched the set point, which is the same condition the relay test itself insists on. */
		/* Close enough and no longer going anywhere. It used to also insist the pit had actually
		 * touched the set point, which turned a bad tune into a trap it could not get out of: a
		 * controller left with too wide a band sits a few degrees short indefinitely, so the pit
		 * never touches the target, so the measurement that would fix the band never starts. The
		 * relay does not need good tuning -- it is bang-bang about a centre and drives the pit
		 * across the set point itself -- it only needs to begin somewhere near. */
		double band = pf_settings_units() == PF_UNITS_C ? 8.0 : 15.0;
		bool proving = pf_json_bool((cJSON *)status, "safety.proving", false);
		bool close = !proving && !isnan(pit) && sp > 0 && fabs(pit - sp) <= band;
		if (!close) g.stable_since = 0;
		else if (g.stable_since == 0) g.stable_since = now;
		/* what is being waited for, said plainly: the climb to the set point, then the settle */
		if (!close) eta("reach", pf_json_num((cJSON *)status, "setpoint_eta_s", -1));
		else eta("settle", fmax(0, STABLE_S - (now - g.stable_since)));
		if (g.stable_since > 0 && now - g.stable_since >= STABLE_S) {
			set_phase(PH_TESTING, now, "Measuring the loop");
			g.at_gen = pf_learning_autotune_gen();
			g.prev_result = pf_learning_autotune();
			pthread_mutex_unlock(&g_mu);
			pf_cmd c = { .type = PF_CMD_AUTOTUNE_START };
			pf_cmdq_push(&c);
			return;
		}
		/* How long this step is allowed depends on how far the grill has to travel and which way.
		 * A flat hour suited a run that climbed in even steps; measuring the baseline first means
		 * one step down and then the longest climb of the run, and neither fits the same figure.
		 * Cooling is passive -- the grill can only stop feeding and wait -- so it is reckoned far
		 * slower than a climb. The allowance is the travel plus the old hour to settle once there. */
		if (isnan(g.settle_from_c) && !isnan(pit)) g.settle_from_c = pit;
		double allow = T_SETTLE_S;
		if (!isnan(g.settle_from_c) && sp > 0) {
			/* both are the status's temperatures, in the user's unit already: converting a Fahrenheit
			 * difference to Fahrenheit again gave a climb nearly twice the time it was meant to have */
			double gap_f = fabs(g.settle_from_c - sp) * (tu == PF_UNITS_C ? 9.0 / 5.0 : 1.0);
			double per_min = g.settle_from_c > sp ? 1.5 : 5.0;   /* degrees F a minute */
			allow += gap_f / per_min * 60.0;
		}
		if (elapsed > allow) {
			if (!isnan(pit) && sp > 0)
				snprintf(why, sizeof why, "The grill never settled at %.0f%s: after %.0f minutes it was %.0f%s away and still moving.",
				         at_sp, tdeg, allow / 60, fabs(pit - sp), tdeg);
			else
				snprintf(why, sizeof why, "The grill never settled at %.0f%s and the pit probe was not reading.", at_sp, tdeg);
			finish(false, why, now);
		}
		break;
	}

	case PH_TESTING: {
		eta("measure", -1);
		g.crossings = (int)pf_json_num((cJSON *)status, "autotune.crossings", 0);
		if (at_active) {
			if (elapsed > T_TEST_S) {
				snprintf(why, sizeof why, "The measurement at %.0f%s ran past %.0f minutes without completing its swings.",
				         at_sp, tdeg, T_TEST_S / 60);
				finish(false, why, now);
			}
			break;
		}
		/* the test is over: a fresh result means it succeeded */
		pf_autotune_result r = pf_learning_autotune();
		if (elapsed < 5) break;                 /* give the command a moment to be picked up */
		unsigned gen = pf_learning_autotune_gen();
		if (gen != g.at_gen && r.PB_c > 0) {
			/* what this set point had before, in case the new tune has to be taken back */
			g.had_anchor = false;
			{
				pf_tune_anchor all[PF_TUNE_ANCHORS];
				int na = pf_learning_anchor_list(all, PF_TUNE_ANCHORS);
				for (int i = 0; i < na; i++)
					if (fabs(all[i].setpoint_c - g.points_c[g.step]) < 5) { g.prev_anchor = all[i]; g.had_anchor = true; break; }
			}
			pf_learning_store_anchor(g.points_c[g.step], &r, g.amb_c, g.wind_kmh);
			g.measured++;
			g.at_gen = gen;
			LOGI(TAG, "set point %.0f C measured: PB %.1f C, Ti %.0f s, Td %.0f s", g.points_c[g.step], r.PB_c, r.Ti, r.Td);
			/* Storing the anchor is what adopts it: the daemon interpolates the library for
			 * whichever set point is being held and hands the result to the controller, which
			 * prefers it over the untuned numbers in its own configuration. So from the moment the
			 * baseline is measured the rest of the run, and any cook after an interrupted run, is
			 * governed by a real measurement of this grill rather than by a typed-in guess --
			 * without writing a single measurement into the saved settings, where a bad one would
			 * outlive the run that produced it. The finishing message reports the numbers instead,
			 * so adopting them permanently stays a decision rather than a side effect. */
			g.v_max_c = 0; g.v_sq_c = 0; g.v_sum_c = 0; g.v_n = 0;
			set_phase(PH_VERIFYING, now, "Holding under the new tuning to check it");
		} else if (elapsed < 60 && g.tries < 2) {
			/* The test never got going, which means the grill had drifted off the set point by
			 * the time the command was picked up. Settle again and have one more go. */
			g.tries++;
			LOGW(TAG, "relay test at %.0f C did not start; settling again", g.points_c[g.step]);
			set_phase(PH_SETTLING, now, "Waiting for the grill to settle");
		} else {
			/* one set point failing should not waste the rest of the run */
			LOGW(TAG, "set point %.0f C produced no usable measurement, moving on", g.points_c[g.step]);
			/* Named in the finishing message: a run that quietly measured two of four and called
			 * itself done would leave the gap to be discovered during a cook. */
			snprintf(g.skipped + strlen(g.skipped), sizeof g.skipped - strlen(g.skipped), "%s%.0f%s",
			         g.skipped[0] ? ", " : "", at_sp, tdeg);
			set_phase(PH_NEXT, now, "That set point gave nothing usable; moving on");
		}
		break;
	}

	case PH_VERIFYING: {
		/* The tune it just applied, judged on the one thing it was measured for: holding this set
		 * point. Passing means it is kept. Failing means it was worse than what the grill had,
		 * and what the grill had goes back -- a run that ends with the grill holding worse than
		 * it started is the one outcome a tuning run must not have. */
		double pit = pf_json_num((cJSON *)status, "probes.0.temp", NAN);
		{
			const cJSON *pr = cJSON_GetObjectItem((cJSON *)status, "probes"), *pp;
			cJSON_ArrayForEach(pp, pr) if (!strcmp(pf_json_str((cJSON *)pp, "role", ""), "Primary")) { pit = pf_json_num((cJSON *)pp, "temp", NAN); break; }
		}
		if (elapsed >= VERIFY_SKIP_S && !isnan(pit) && sp > 0) {
			double e = fabs(pf_to_c(pit, pf_settings_units()) - pf_to_c(sp, pf_settings_units()));
			if (e > g.v_max_c) g.v_max_c = e;
			g.v_sq_c += e * e; g.v_n++;
			g.v_sum_c += pf_to_c(pit, pf_settings_units()) - pf_to_c(sp, pf_settings_units());
		}
		eta("verify", fmax(0, VERIFY_S - elapsed));
		/* the cook may skip the check: the tune measured here is kept as it stands */
		if (g.step < MAX_POINTS && g.skip_verify[g.step]) {
			LOGI(TAG, "verification at %.0f C skipped as asked; the measurement stands", g.points_c[g.step]);
			set_phase(PH_NEXT, now, "Verification skipped");
			break;
		}
		if (elapsed < VERIFY_S) break;
		double rms = g.v_n ? sqrt(g.v_sq_c / g.v_n) : 0;
		bool ok = g.v_n >= 30 && g.v_max_c <= VERIFY_MAX_C && rms <= VERIFY_RMS_C;
		LOGI(TAG, "verification at %.0f C: max %.1f C, rms %.1f C, mean %+.1f C over %d samples -> %s",
		     g.points_c[g.step], g.v_max_c, rms, g.v_n ? g.v_sum_c / g.v_n : 0, g.v_n, ok ? "kept" : "reverted");
		if (!ok) {
			if (g.had_anchor) pf_learning_put_anchor(&g.prev_anchor);
			else pf_learning_remove_anchor(g.points_c[g.step]);
			if (g.prev_result.valid) pf_learning_store_autotune(&g.prev_result);
			snprintf(g.reverted + strlen(g.reverted), sizeof g.reverted - strlen(g.reverted), "%s%.0f%s",
			         g.reverted[0] ? ", " : "", at_sp, tdeg);
			pthread_mutex_unlock(&g_mu);
			pf_cmd c = { .type = PF_CMD_TUNING_APPLY };
			pf_cmdq_push(&c);
			pthread_mutex_lock(&g_mu);
		}
		set_phase(PH_NEXT, now, "Moving to the next set point");
		break;
	}

	case PH_NEXT:
		g.step++;
		if (g.step >= g.n) {
			set_phase(PH_FINISHING, now, "Shutting the grill down");
			pthread_mutex_unlock(&g_mu);
			pf_cmd c = { .type = PF_CMD_MODE, .mode = PF_MODE_SHUTDOWN };
			pf_cmdq_push(&c);
			return;
		}
		g.tries = 0;
		set_phase(PH_SETTLING, now, "Waiting for the grill to settle");
		pthread_mutex_unlock(&g_mu);
		{
			pf_cmd c = { .type = PF_CMD_SETPOINT, .num = pf_from_c(g.points_c[g.step], pf_settings_units()) };
			pf_cmdq_push(&c);
		}
		return;

	case PH_FINISHING:
		eta("cool", -1);
		if (!strcmp(mode, "Stop") || elapsed > 900) finish(g.measured > 0, g.measured > 0 ? "" : "No set point produced a measurement.", now);
		break;

	default:
		break;
	}
	pthread_mutex_unlock(&g_mu);
}

bool pf_tuner_active(double *setpoint_user, int *step, int *steps)
{
	pthread_mutex_lock(&g_mu);
	bool on = g.running;
	if (on) {
		int i = g.step < g.n ? g.step : (g.n > 0 ? g.n - 1 : 0);
		if (setpoint_user) *setpoint_user = pf_from_c(g.points_c[i], pf_settings_units());
		if (step) *step = g.step + 1;
		if (steps) *steps = g.n;
	}
	pthread_mutex_unlock(&g_mu);
	return on;
}

bool pf_tuner_live(char *what, size_t n, double *eta_s, int *crossings)
{
	pthread_mutex_lock(&g_mu);
	bool on = g.running;
	if (on) {
		pf_strlcpy(what, g.eta_what, n);
		if (eta_s) *eta_s = g.eta_s;
		if (crossings) *crossings = g.crossings;
	}
	pthread_mutex_unlock(&g_mu);
	return on;
}

cJSON *pf_tuner_json(void)
{
	cJSON *o = cJSON_CreateObject();
	pf_units u = pf_settings_units();
	pthread_mutex_lock(&g_mu);
	cJSON_AddBoolToObject(o, "running", g.running);
	cJSON_AddStringToObject(o, "phase", PHASE_NAME[g.ph]);
	cJSON_AddStringToObject(o, "message", g.message);
	cJSON_AddNumberToObject(o, "step", g.running ? g.step + 1 : g.step);
	cJSON_AddNumberToObject(o, "steps", g.n);
	cJSON_AddNumberToObject(o, "measured", g.measured);
	cJSON_AddBoolToObject(o, "full_profile", g.full);
	/* the configured full profile, so the app can name the temperatures a full run would visit */
	{
		cJSON *prof = cJSON_AddArrayToObject(o, "profile");
		cJSON *cfg = pf_set_dup("learning.tune_setpoints"), *it;
		cJSON_ArrayForEach(it, cfg)
			if (cJSON_IsNumber(it)) cJSON_AddItemToArray(prof, cJSON_CreateNumber(round(it->valuedouble)));
		cJSON_Delete(cfg);
		if (cJSON_GetArraySize(prof) == 0) {
			static const double def_f[] = { 180, 225, 350, 450 };
			for (int i = 0; i < 4; i++) cJSON_AddItemToArray(prof, cJSON_CreateNumber(round(pf_from_c(pf_to_c(def_f[i], PF_UNITS_F), u))));
		}
	}
	if (g.running) {
		int at = g.n > 0 ? (g.step < g.n ? g.step : g.n - 1) : 0;   /* never index behind the array */
		cJSON_AddNumberToObject(o, "setpoint", round(pf_from_c(g.points_c[at], u)));
		cJSON_AddNumberToObject(o, "elapsed_s", round(g.run_start > 0 ? g.last_now - g.run_start : 0));
		cJSON *pts = cJSON_AddArrayToObject(o, "setpoints");
		for (int i = 0; i < g.n; i++) cJSON_AddItemToArray(pts, cJSON_CreateNumber(round(pf_from_c(g.points_c[i], u))));
		cJSON *e = cJSON_AddObjectToObject(o, "eta");
		cJSON_AddStringToObject(e, "what", g.eta_what);
		cJSON_AddNumberToObject(e, "s", g.eta_s >= 0 ? round(g.eta_s) : -1);
		cJSON_AddNumberToObject(o, "crossings", g.crossings);
		cJSON *sk = cJSON_AddArrayToObject(o, "skip_verify");
		for (int i = 0; i < g.n && i < MAX_POINTS; i++) cJSON_AddItemToArray(sk, cJSON_CreateBool(g.skip_verify[i]));
	}
	pthread_mutex_unlock(&g_mu);

	/* the model the measurements built, so the numbers behind the tuning are visible too */
	pf_fopdt m = pf_learning_fopdt();
	if (m.valid) {
		cJSON *pl = cJSON_AddObjectToObject(o, "plant");
		cJSON_AddNumberToObject(pl, "K", round(pf_delta_from_c(m.K, u)));
		cJSON_AddNumberToObject(pl, "tau", round(m.tau));
		cJSON_AddNumberToObject(pl, "theta", round(m.theta));
		cJSON_AddNumberToObject(pl, "ts", m.ts);
	}

	/* the schedule as it stands, which is what the run is building */
	pf_tune_anchor a[PF_TUNE_ANCHORS];
	int n = pf_learning_anchor_list(a, PF_TUNE_ANCHORS);
	cJSON *arr = cJSON_AddArrayToObject(o, "anchors");
	for (int i = 0; i < n; i++) {
		cJSON *e = cJSON_CreateObject();
		cJSON_AddNumberToObject(e, "setpoint", round(pf_from_c(a[i].setpoint_c, u)));
		cJSON_AddNumberToObject(e, "PB", round(pf_delta_from_c(a[i].PB_c, u)));
		cJSON_AddNumberToObject(e, "Ti", round(a[i].Ti));
		cJSON_AddNumberToObject(e, "Td", round(a[i].Td));
		cJSON_AddNumberToObject(e, "ts", a[i].ts);
		/* What the relay measured, which the app shows behind the entry. It was asking for these
		 * already and being given nothing, so every anchor's measurement read as unknown. */
		if (a[i].Ku > 0) cJSON_AddNumberToObject(e, "Ku", a[i].Ku);
		if (a[i].Pu > 0) cJSON_AddNumberToObject(e, "Pu", round(a[i].Pu));
		/* and the grill the step into this set point fitted, which is what the prediction runs on */
		if (a[i].K > 0) {
			cJSON_AddNumberToObject(e, "K", round(pf_delta_from_c(a[i].K, u)));
			cJSON_AddNumberToObject(e, "tau", round(a[i].tau));
			cJSON_AddNumberToObject(e, "theta", round(a[i].theta));
		}
		/* How many measurements are behind this entry. The app says how deep the library is, and
		 * without it the refinement is invisible -- there is no way to tell a number that has been
		 * measured once from one that three runs agree on. */
		cJSON_AddNumberToObject(e, "runs", a[i].runs > 0 ? a[i].runs : 1);
		if (!isnan(a[i].ambient_c)) cJSON_AddNumberToObject(e, "ambient", round(pf_from_c(a[i].ambient_c, u)));
		if (a[i].wind > 0) cJSON_AddNumberToObject(e, "wind_kmh", round(a[i].wind));
		cJSON_AddItemToArray(arr, e);
	}
	return o;
}

/* The cook's choice to skip a set point's verification: set ahead of time on the rail, or on
 * the verification that is running now, which then ends at the next tick with its measurement
 * kept. Index is the run's own (0-based). */
int pf_tuner_skip_verify(int step, bool skip)
{
	pthread_mutex_lock(&g_mu);
	if (!g.running || step < 0 || step >= g.n || step >= MAX_POINTS) { pthread_mutex_unlock(&g_mu); return -1; }
	g.skip_verify[step] = skip;
	LOGI(TAG, "set point %.0f C: verification %s", g.points_c[step], skip ? "will be skipped" : "will run");
	pthread_mutex_unlock(&g_mu);
	return 0;
}


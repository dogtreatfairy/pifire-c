#pragma once
/* Probe targets, limit alarms, the cook timer and ETA estimation. Runs inside the control thread
 * (pf_notify_tick from pf_control_step). Temperatures in Celsius. */
#include "pifire/common.h"
#include "probes/probes.h"
#include <cJSON.h>

#define PF_ETA_SAMPLES 400   /* 20 min at 3 s */
#define PF_AMB_HIST    50    /* ~50 s at 1 Hz for 45 s ambient-drop removal window */

enum { PF_AFTER_NONE = 0, PF_AFTER_KEEPWARM = 1, PF_AFTER_SHUTDOWN = 2 };

/* A step in a cook: a temperature on the way to the target with a name on it -- "Flip" at 120,
 * "Wrap" at 165 -- which says something once, when it is crossed going up. It is what every probe
 * app worth using has: the target is where the meat comes off, and the steps are what you have to
 * be at the grill for before then. Held in settings so they survive a restart mid-cook. */
#define PF_MAX_STEPS 6
typedef struct {
	char name[24];
	double temp_c;
	int duration_s;
	int for_s;          /* optional hold duration before step fires */
	bool match_all;
	double started_t;
	double held_since;  /* monotonic time condition first became true */
	bool fired;
	char rule_id[48];   /* optional linked notification/automation rule to trigger with active probe context */
	char actions[512];  /* optional inline actions JSON array (notify templates, run_rule, etc.) */
} pf_notify_step;

typedef struct {
	char label[PF_LABEL_LEN];
	double target_c;        /* 0 = none */
	char meat[24], done[24]; /* what the target was chosen for -- Beef, Medium rare -- so the card can say so */
	double finish_c;         /* what it rests up to once off the heat, 0 = not said */
	/* A rest-to target: the temperature wanted after resting. The take-off point (target_c) is
	 * then worked out as the probe climbs -- the rest temperature plus a small margin, less the
	 * carry-over its rate of climb predicts -- rather than fixed. 0 = target_c is a take-off. */
	double rest_c;
	/* the temperature the meat is cooking in (its ambient sensor, else the set point, else the
	 * pit), averaged over a few minutes: what the take-off and the time to target are worked from */
	double cook_sm_c, last_tick_t;
	/* the carry-over the model predicts for this probe, before the per-meat correction, averaged
	 * over five minutes: the take-off is worked from this, not from the estimate of the moment */
	double carry_sm_c;
	/* After a rest-to alert, the rest itself is watched: the temperature and climb at the alert,
	 * then the peak, so the carry-over that actually happened can correct the next estimate. */
	bool rest_watch; double pull_c, pull_rate, pull_predicted_c, rest_peak_c, rest_peak_t, rest_watch_t;
	/* A Bluetooth probe's own ambient sensor says when the meat leaves the heat: it falls from the
	 * grill's air towards the room's. Automatic removal triggers only when ambient drops >=50 F
	 * (27.8 C) within 45 s AND is >=50 F below the current measured pit temp (when pit is valid),
	 * and clears (along with auto-entered rest) if ambient climbs back onto the grill. */
	double amb_on; bool removed; bool auto_removed; int removed_n;
	double amb_hist_t[PF_AMB_HIST], amb_hist_c[PF_AMB_HIST];
	int amb_hist_head, amb_hist_len;
	double amb_hist_last_t;
	double thickness_mm;     /* full cut thickness in mm (0 = smart preset default) */
	bool rest_insulated;     /* true = foil/cooler insulated rest, false = open board */
	int rest_min;            /* configured rest duration in minutes (0 = none) */
	bool resting;            /* true once removed from heat (auto ambient drop or manual) */
	bool rest_done;          /* true once rest timer completes */
	double rest_end_t;       /* monotonic timestamp when rest completes (0 = untimed rest) */
	/* 8-node 1D radial finite-volume transient heat + wet-bulb moisture observer */
	double pde_T[8];
	double pde_w;
	double flux_gain;
	double pde_last_t;
	bool pde_init;
	double pull_cook_c;
	double pull_thick_mm;
	double pull_amb_c;
	double pull_setpoint_c;
	double last_regime_cook_c;   /* setpoint/cook temp of current heating regime; purge stale slope on big jump */
	double cook_start_t;
	double max_rate_c_s;
	pf_notify_step steps[PF_MAX_STEPS];
	int nsteps;
	int after;              /* PF_AFTER_* */
	double limit_high_c, limit_low_c;   /* 0 = disabled */
	bool high_tripped, low_tripped;
	double eta_s;           /* -1 unknown */
	/* The same estimate, aimed at the next step rather than at the target, so the grill can say
	 * "flip it in a minute" as well as "it is nearly done". -1 when there is no step left to reach
	 * or the probe is not climbing. */
	double eta_step_s;
	char next_step[24];
	double next_step_temp_c;
	bool reached;           /* the target has been met: latched so a rule sees target and temp together */
	bool eta_warned;        /* the "about N minutes to target" notice went out for this target */
	int eta_hits;           /* consecutive estimates under the warning threshold */
	double hist[PF_ETA_SAMPLES];
	int hist_len, hist_head;
	double last_sample_t;
} pf_notify_probe;

typedef struct {
	bool running, paused, expired;
	double end_t;           /* monotonic */
	double expired_until;   /* monotonic pulse window so rules fire cleanly and re-arm */
	double remaining;       /* when paused */
	double duration;
	int after;
} pf_timer;

typedef struct {
	pf_notify_probe probes[PF_MAX_PROBES];
	int n;
	pf_timer timer;
	double last_eta_t;
	int pending_action;     /* PF_AFTER_* requested by a fired trigger; consumed by control */
	double cook_temp_c;     /* the grill's set point, when it has one, for sear-intent & fallback */
	double pit_temp_c;      /* live primary chamber reading (C), NAN when unavailable */
} pf_notify;

/* Persist & restore per-probe ETA slope history, cook step progress, and PDE thermal observer across software restarts. */
void pf_notify_probe_save_state(const pf_notify_probe *p, cJSON *po, double now);
void pf_notify_probe_restore_state(pf_notify *n, const char *label, const cJSON *po, double now);
void pf_notify_init(pf_notify *n);
/* Keep probe entries aligned with the current sensor snapshot (by label). */
void pf_notify_sync(pf_notify *n, const pf_sensors *s);
/* Evaluate triggers. Sets n->pending_action when a fired trigger asks for keep-warm/shutdown. */
void pf_notify_tick(pf_notify *n, const pf_sensors *s, pf_mode mode, double now, pf_units units);
int  pf_notify_set_target(pf_notify *n, const char *label, double target_c, int after);
/* the words behind the target; either may be empty. Cleared when the target is. */
void pf_notify_set_target_note(pf_notify *n, const char *label, const char *meat, const char *done, double finish_c);
/* Optional cut thickness in mm (0 = smart preset default) and resting style (true = foil/cooler). */
void pf_notify_set_target_opts(pf_notify *n, const char *label, double thickness_mm, bool rest_insulated);
void pf_notify_set_rest_min(pf_notify *n, const char *label, int rest_min);
int  pf_notify_set_resting(pf_notify *n, const char *label, bool start, double now);
double pf_notify_default_thickness_mm(const char *meat, const char *done);
/* USDA FSIS Appendix A minimum safe pull temperature (C) for poultry, ground/comminuted meats & pork. */
double pf_notify_safe_pull_floor_c(const char *meat, const char *done, double rest_c);
/* Aim at a rested temperature instead of a take-off one (see rest_c). Sets the target too. */
int  pf_notify_set_rest(pf_notify *n, const char *label, double rest_c, int after);
/* the take-off point for a rest-to target at this rate of climb */
double pf_notify_rest_pull_c(double rest_c, double rate_c_s, double centre_c, double cook_c, const char *meat);
int  pf_notify_set_limits(pf_notify *n, const char *label, double high_c, double low_c);
void pf_notify_timer_start(pf_notify *n, double seconds, int after, double now);
void pf_notify_timer_pause(pf_notify *n, double now);
void pf_notify_timer_resume(pf_notify *n, double now);
void pf_notify_timer_cancel(pf_notify *n);
const pf_notify_probe *pf_notify_find(const pf_notify *n, const char *label);
/* Time to a target from the recent climb (smoothed, exponentially weighted linear fit), -1 when it
 * is not climbing. With the cooking temperature known the climb is taken as the exponential
 * approach it is, which lands later than the line does and is where the meat actually arrives;
 * without it (NAN) the line stands in. */
double pf_notify_estimate_eta_to(const double *temps, int n, double target, double interval_s, double cook_c);
double pf_notify_estimate_eta(const double *temps, int n, double target, double interval_s);
/* How fast a probe is climbing, C per second, 0 when it is not climbing or has too little history. */
double pf_notify_probe_rate(const pf_notify *n, const char *label);
/* The same over the last five minutes, weighted evenly, 0 until there are two and a half:
 * the climb of the cook rather than of the moment, for the thickness the carry-over is read from. */
double pf_notify_probe_rate_long(const pf_notify *n, const char *label);
/* How much further the centre will climb after it comes off the heat, in C, from that rate.
 *
 * The meat keeps cooking on the heat already in it, and the rate of climb at the moment it comes
 * off is the measure of how much there is. The rate decays roughly exponentially once the heat is
 * away, so the total is the rate times a time constant -- about seven minutes for a piece you
 * would put on a grill, which is the figure the usual carryover tables come to when you work
 * backwards from them. Capped, because an estimate built on a slope should not be trusted to
 * predict a big number. */
#define PF_CARRYOVER_TAU_S 420.0
#define PF_CARRYOVER_MAX_C 5.0
static inline double pf_carryover_c(double rate_c_s)
{
	double c = rate_c_s * PF_CARRYOVER_TAU_S;
	return c < 0 ? 0 : c > PF_CARRYOVER_MAX_C ? PF_CARRYOVER_MAX_C : c;
}
/* Carry-over from the cook itself: the centre temperature, its rate of climb, and the temperature
 * the meat is cooking in (the probe's own ambient sensor, or the grill's set point).
 *
 * The centre climbs towards the cooking temperature with a time constant that grows with the
 * square of the cut's thickness, and the ratio of the gap to the climb, (T_cook - T_centre) / rate,
 * is that time constant, measured: a flank steak on a hot grill shows about half an hour, a 2"
 * steak about three hours, a roast or a brisket three to four. The heat stored in the outer layers
 * at the pull goes with the gap, and how much of it reaches the centre rather than the air goes
 * with the time constant -- a thin cut loses its surface heat to the room faster than it can move
 * inward -- so the rise is
 *
 *     carry = g x (T_cook - T_centre),   g = tau / 100000 s, kept between 0.04 and 0.08
 *
 * g is fitted to this grill's own rests first and to the published figures second. Two steaks
 * resting from a 400 F grill carried 15 F (pulled at 130 F, climbing 6 F a minute) and about 20 F
 * (pulled at 124, climbing 5 F a minute): a fast climb at a high heat is a steep gradient with a
 * lot of heat behind it, not a thin cut with none, which is what the old scale (tau / 300000,
 * floor 0.004, capped at 8 C) took it for when it predicted 2 to 9 F. So g is nearly flat: 0.04
 * for a cut that climbs fast for its gap, rising to 0.08 for one that climbs slowly (a thick roast
 * holds its heat), and the gap -- how far the cooking temperature is above the centre -- does the
 * rest. That gives a 1" steak off 450 F 10 to 13 F, a 2" steak 20-odd, a standing rib roast off
 * 350 F about 18, a chicken breast off 350 F about 8, a pork butt or a brisket at 200 F 3 to 4.
 * Capped at 14 C. The per-meat correction below applies on top: the model says why two cooks
 * differ, the grill's own rests say by how much on this grill. Falls back to the rate-only
 * estimate when there is no cooking temperature to go on.
 *
 * The rate this is read with is the climb over the last five minutes, not the last thirty seconds:
 * the time constant is a property of the cut, and the rate of the moment -- a flip, a lid, a
 * spritz, the probe knocked -- is not. Nor longer than five: a steak's centre sits for minutes
 * and then climbs 40 F in two once the heat reaches it, and the rate only ever moves g between
 * its floor and its ceiling, a factor of two, where the gap moves the whole figure. */
double pf_carryover_model_c(double rate_c_s, double centre_c, double cook_c);
/* Physics-aware ETA (recent-regime slope + 1D PDE wet-bulb model) to any target temperature (C). */
double pf_notify_probe_eta_to(const pf_notify *n, const char *label, double target_c);

/* The same estimate corrected by what this grill's rests of this meat have actually done.
 *
 * Carry-over is heat already inside the meat moving inward after it comes off: how much there
 * is depends on how steep the gradient is between the surface and the centre, and how long it
 * takes to even out goes with the thickness squared. The centre's rate of climb at the pull
 * carries both of those, which is why it is the base; what it cannot carry is the thickness on
 * its own -- a thick roast climbs slowly and still coasts a long way -- and nobody should have to
 * measure a steak to cook it. So each rest-to target that ends in a real rest (the probe peaks
 * and falls away within the half hour) is compared with what was predicted, and the ratio is
 * kept per meat, recency-weighted. The cap widens to 8 C (about 15 F) once a meat has shown it
 * carries more than the base allows, which is where thick roasts off a hot grill land. */
double pf_carryover_learned_c(double rate_c_s, double centre_c, double cook_c, const char *meat);
/* 1D radial finite-volume transient heat + wet-bulb carryover prediction with cut geometry & rest mode. */
double pf_carryover_physics_c(double centre_c, double cook_c, double setpoint_c, double rate_c_s,
                              const char *meat, const char *done, double thickness_mm, bool rest_insulated);
/* the learned correction for a meat (and hierarchical cut/heat regime), 1 when nothing has been learned */
double pf_carryover_k(const char *meat);
double pf_carryover_k_ex(const char *meat, double thickness_mm, double cook_c);
/* Food library learning history: list, delete individual cook, clear & recompute carryover calibration. */
cJSON *pf_food_learning_list_json(pf_units units, const char *meat, const char *done);
cJSON *pf_food_learning_export_json(void);
int pf_food_learning_import_json(const cJSON *doc);
int pf_food_learning_delete(int id);
int pf_food_learning_clear(const char *meat, const char *done);
void   pf_carryover_learn(const char *meat, double predicted_c, double actual_c);
void   pf_carryover_learn_ex(const char *meat, double thickness_mm, double cook_c, double predicted_c, double actual_c);
void   pf_carryover_forget(void);
cJSON *pf_carryover_learned_json(void);

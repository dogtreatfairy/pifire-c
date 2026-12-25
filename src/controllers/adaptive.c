	/* The coast look-ahead that used to live here -- cut back to the feed-forward once the pit,
	 * rising at its current rate, would reach the target within one dead time -- is gone. It was
	 * the same idea done from the slope instead of from the model, and it could only ever cut back
	 * TO the steady-state feed, never below it, which is why it left ten degrees of overshoot on
	 * the table. The prediction above does the whole job, and two mechanisms aiming at one thing
	 * would fight. */
/* Adaptive controller: learned feed-forward plus a self-tuning PID on the error.
 *   u = ff_gain * u_ff(setpoint, ambient)  +  Kp*e + Ki*∫e + Kd*de/dt
 * u_ff comes from the daemon (features/learning.c) via pf_ctrl_in.u_ff; the PID only has to
 * correct what the feed-forward gets wrong, so it can be gentle (large PB, long Ti).
 *
 * Learning, all automatic while the Learning switch is on:
 *  - apply_tuning() receives the plant model the daemon identifies from every startup rise
 *    (K, tau, theta) and derives SIMC gains from it; a relay autotune result (Ku, Pu) is used the
 *    same way. Learned gains are blended with the previous ones and persisted (env kv "learned").
 *  - a performance monitor watches every 10 minutes of Hold: sustained oscillation lowers the gain
 *    the band itself: a sluggish loop that sits off target narrows it, big overshoot after a
 *    set-point change widens it, always staying near the tuning it is refining. The refined band is
 *    persisted, so the grill keeps getting better across cooks and the number on display is the
 *    number in force.
 * Integration is conditional (paused while saturated) and the integrator is seeded for bumpless
 * transfer. */
#include "controllers/pid_common.h"
#include "pifire/common.h"
#include "pifire/controller.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define WINDOW_S      600.0   /* performance window */
#define DEADBAND_C    1.5     /* error must cross +/- this to count as an oscillation half-cycle */
/* How far learning may move the band away from the tuning it is refining. A measurement is
 * evidence; learning is a correction to it, not a licence to replace it. */
#define LEARN_MIN     0.7
#define LEARN_MAX     1.6
/* ...and the integral time: shortened as far as 0.4 of the tune when the grill keeps settling off
 * target, lengthened as far as 1.25 when it hunts */
#define TI_LEARN_MIN  0.4
#define TI_LEARN_MAX  1.25
/* a window whose average error stays on one side by more than this, with no crossing, is a grill
 * holding off its set point rather than holding it (1.8 F) */
#define OFFSET_C      1.0
/* An approach floor -- never feed less than what holds the pit where it is while climbing to a
 * set point not yet reached -- was tried against the sag this grill showed at 250 F. On the
 * simulator, whose fire dies back no faster than it grows, it turned the sag into three degrees
 * more overshoot and cost the tuner its settled hold, so it is off; the filtered derivative
 * below is what addresses the sag. Kept, because the real grill's asymmetry may yet want it. */
/* A feed floor on the way up -- never below what holds the pit where it is -- was tried twice
 * against the sag the brake causes short of the set point. Both times the simulator's capture
 * overshot (+18.6 F at 250 F with the plant's own hold feed as the floor, against the 8 F the
 * test allows): a pit fed at its hold feed until it arrives carries a dead time's worth of rise
 * past the target, which is exactly what the brake is there to stop. The brake stays; what the
 * intercept needed was the band it was tuned with, which learning was narrowing on every cook. */
#define APPROACH_FLOOR 0
#define BAND_RULES_GEN 2   /* bumped when the rules that learn the band change; older lessons are dropped */
#define IBAND_C       8.5     /* +/- 15 F: entering this band trims the integrator (approach wind-up) */
#define THETA_MIN     40.0
#define THETA_MAX     240.0
#define THETA_DEFAULT 90.0
/* the plant, until a run measures this grill's own */
#define K_DEFAULT     330.0     /* C per unit duty */
#define TAU_DEFAULT   1000.0    /* s */
#define K_MIN 60.0
#define K_MAX 900.0
#define TAU_MIN 120.0
#define TAU_MAX 3000.0
/* theta / cycle_time entries at most; 64 covers a 20 minute dead time at a 20 s cycle */
#define PF_MDL_RING 64
/* Generation of this controller's own stored record. Bumped when something in it can no longer be
 * trusted from an older build: generation 2 is the first whose plant came from the least-squares
 * fit rather than the two-point one, whose model understated the gain and roughly halved the time
 * constant. An older record's tuning is still read; only its model is dropped. */
#define LEARNED_REC_GEN 2
#define SURPLUS_MAX 100.0   /* C; only a guard against a nonsense model, not a working limit */
#define PF_SCALE_BANDS 4      /* temperature bands the loop-gain correction is learned in */

typedef struct {
	const pf_env *env;
	pf_units units;
	bool auto_tune;
	/* configured (user) gains */
	double cfg_PB_c, cfg_Ti, cfg_Td, ff_gain;
	/* learned gains, used when valid and auto_tune */
	double l_PB_c, l_Ti, l_Td; bool l_valid; double l_ts; char l_src[8];
	/* The loop gain correction the monitor learns, kept per temperature band. A grill that hunts
	 * at 180 F is not necessarily hunting at 450 F, and one number across the whole range would
	 * average away exactly the difference this controller is trying to learn. */
	/* the band learning settled on for each temperature range, in degrees -- not a factor */
	double band_learned[PF_SCALE_BANDS];
	/* The band each lesson was learned against, so a later tune can inherit the lesson instead of
	 * discarding it: what learning actually discovered is that this grill wants a band some
	 * fraction of whatever was measured, and that fraction still holds when the measurement moves. */
	double band_anchor[PF_SCALE_BANDS];
	double band_PB_c;   /* the lesson for the band being held right now, re-anchored; 0 when there is none */
	/* The integral time learned per range, the same way: seconds, with the Ti it was learned
	 * against, so a later tune inherits the proportion. A grill that settles a few degrees off its
	 * set point and stays there has an integrator too slow to finish the job; that is the lesson. */
	double ti_learned[PF_SCALE_BANDS], ti_anchor[PF_SCALE_BANDS];
	double band_Ti;     /* the Ti lesson for the band being held, re-anchored; 0 when there is none */
	bool arrived;       /* the pit has reached the set point since the last step */
	/* tuning autotune measured at this set point, handed over fresh each cycle */
	double sch_PB_c, sch_Ti, sch_Td; bool sch_valid;
	/* effective */
	double PB_c, Ti, Td, kp, ki, kd;
	double inter, last_err, last_t, last_pit;
	double derv_f;            /* the pit's rate, filtered: what the derivative term acts on */
	double p, i, d, ff, u;
	bool have_last;
	double setpoint_c;
	/* performance monitor */
	double win_start, win_abs_sum, win_sum, win_sum1, win_sum2, win_peak; int win_n, win_n1, win_n2, win_changes, win_sat, last_sign;
	double step_t, step_size, step_peak; bool step_open;
	int settled_n;
	/* The grill as a first-order lag with a dead time, which is what a pellet grill is: fuel goes
	 * in, the pot takes a while to notice, and the pit then follows with a long time constant. */
	double K, tau, theta;   /* C per unit duty, time constant (s), dead time (s) */
	/* The Smith predictor's model state and its delay line. `mdl` is the normalised lag state, the
	 * fraction of the current feed's effect the pot has taken up; the ring holds what it was over
	 * the last theta seconds, so K times the difference between the two is the heat that is
	 * committed and has not yet been felt. */
	double mdl;
	double ring_t[PF_MDL_RING], ring_y[PF_MDL_RING];
	int ring_n, ring_head;
	double surplus;         /* C of committed rise the pit has not shown yet */
	bool in_band;
	double stall_s;         /* seconds pit has been stalled below IBAND_C during climb */
	double offset_s;        /* seconds pit has sat > 2.5 C off target without closing the gap */
	int offset_sign;        /* sign of persistent offset (-1 below, +1 above) */
	bool prev_lid;          /* lid state on previous tick, for gentle post-lid nudge */
	double lid_recov_until; /* monotonic time until soft post-lid recovery nudge expires */
} ad_t;

/* No learning switch here. Whether the grill learns is one decision, made once, in the Learning
 * section; the daemon passes the answer down as `auto_tune`. Offering it again as a controller
 * option meant two switches for one question, sitting on the same page, able to disagree. */
static const char schema[] =
"[{\"option_name\":\"PB\",\"option_friendly_name\":\"Proportional Band (PB)\",\"option_description\":\"Correction band around the set point; starting point until the grill has learned its own. [Default 80]\",\"option_type\":\"float\",\"option_default\":80.0,\"option_step\":1,\"units\":\"temp_delta\"},"
 "{\"option_name\":\"Ti\",\"option_friendly_name\":\"Integral Time (Ti)\",\"option_description\":\"Seconds to correct residual error. [Default 400]\",\"option_type\":\"float\",\"option_default\":400.0,\"option_step\":1},"
 "{\"option_name\":\"Td\",\"option_friendly_name\":\"Derivative Time (Td)\",\"option_description\":\"Damping against fast swings (lid, wind). [Default 30]\",\"option_type\":\"float\",\"option_default\":30.0,\"option_step\":1},"
 "{\"option_name\":\"ff_gain\",\"option_friendly_name\":\"Feed-forward gain\",\"option_description\":\"Scale on the learned steady-state feed (1.0 = trust the model fully). [Default 1.0]\",\"option_type\":\"float\",\"option_default\":1.0,\"option_step\":0.05}]";

static double clampd(double v, double lo, double hi) { return v < lo ? lo : v > hi ? hi : v; }

/* Band edges in C: below 93 (200 F), to 135 (275 F), to 204 (400 F), above. Four is enough to
 * separate low smoking from searing without splitting the data too thin to learn from. */
static const double BAND_EDGE_C[PF_SCALE_BANDS - 1] = { 93.3, 135.0, 204.4 };

static void use_band(ad_t *s, double setpoint_c);
static double anchor_PB(const ad_t *s);
static double anchor_Ti(const ad_t *s);

static int band_of(double setpoint_c)
{
	for (int i = 0; i < PF_SCALE_BANDS - 1; i++) if (setpoint_c < BAND_EDGE_C[i]) return i;
	return PF_SCALE_BANDS - 1;
}

static void recompute(ad_t *s)
{
	/* One answer, in degrees, and it is the one on display. The tune is the authority: the library
	 * entry measured at this very set point if there is one, else the fit from the last cook, else
	 * the numbers that were typed in. Learning then refines that answer per temperature range, and
	 * because its lesson is carried as a proportion of whatever it was learned against, a later
	 * tune replaces the measurement without throwing the lesson away.
	 *
	 * There is no gain factor anywhere in here any more. Learning used to multiply whichever tuning
	 * won by a number nobody could see, so the band actually in force was never the band on
	 * display: a measured 123 running at 1.15 is a 107 that appears nowhere. Written down and typed
	 * into another identical grill, the number carried none of what made this one work. */
	/* The schedule arrives only when the tuning library is switched on -- the daemon decides that,
	 * and simply passes nothing when it is off -- so its presence is the whole test here. */
	bool use_sched = s->sch_valid;
	bool use_learned = s->auto_tune && s->l_valid;
	double anchor = anchor_PB(s);
	s->PB_c = s->auto_tune && s->band_PB_c > 0 ? s->band_PB_c : anchor;
	s->Ti = use_sched ? s->sch_Ti : use_learned ? s->l_Ti : s->cfg_Ti;
	if (s->auto_tune && s->band_Ti > 0) s->Ti = s->band_Ti;
	s->Td = use_sched ? s->sch_Td : use_learned ? s->l_Td : s->cfg_Td;
	double ki_was = s->ki;
	s->kp = s->PB_c > 0 ? -1.0 / s->PB_c : 0;
	s->ki = s->Ti > 0 ? s->kp / s->Ti : 0;
	s->kd = s->kp * s->Td;
	/* The integrator holds an accumulated error, and its contribution to the output is ki times
	 * that. When the gains move under it -- a new set point picking a different entry from the
	 * tuning library, a band correction, a fresh tune -- the accumulated error has to be rescaled
	 * or the contribution jumps by the ratio of the gains, which at the extremes is enough to send
	 * the output off scale and get the controller swapped out for the fallback PID. */
	if (ki_was != 0 && s->ki != 0) s->inter *= ki_was / s->ki;
}

static void save_learned(ad_t *s)
{
	if (!s->env || !s->env->kv_put) return;
	char buf[768];
	snprintf(buf, sizeof buf, "{\"PB_c\":%.2f,\"Ti\":%.1f,\"Td\":%.1f,\"band_learned\":[%.2f,%.2f,%.2f,%.2f],"
	         "\"band_anchor\":[%.2f,%.2f,%.2f,%.2f],\"ti_learned\":[%.1f,%.1f,%.1f,%.1f],\"ti_anchor\":[%.1f,%.1f,%.1f,%.1f],"
	         "\"valid\":%s,\"ts\":%.0f,\"src\":\"%s\","
	         "\"theta\":%.0f,\"K\":%.1f,\"tau\":%.0f,\"m\":%d}",
	         s->l_PB_c, s->l_Ti, s->l_Td,
	         s->band_learned[0], s->band_learned[1], s->band_learned[2], s->band_learned[3],
	         s->band_anchor[0], s->band_anchor[1], s->band_anchor[2], s->band_anchor[3],
	         s->ti_learned[0], s->ti_learned[1], s->ti_learned[2], s->ti_learned[3],
	         s->ti_anchor[0], s->ti_anchor[1], s->ti_anchor[2], s->ti_anchor[3],
	         s->l_valid ? "true" : "false", s->l_ts, s->l_src, s->theta, s->K, s->tau, LEARNED_REC_GEN);
	/* bg: the generation of the band rules. Bands learned under older rules are not carried. */
	size_t L = strlen(buf);
	if (L > 1) snprintf(buf + L - 1, sizeof buf - (L - 1), ",\"bg\":%d}", BAND_RULES_GEN);
	s->env->kv_put(s->env, "learned", buf);
}

static void load_learned(ad_t *s)
{
	for (int i = 0; i < PF_SCALE_BANDS; i++) { s->band_learned[i] = 0; s->band_anchor[i] = 0; s->ti_learned[i] = 0; s->ti_anchor[i] = 0; }
	if (!s->env || !s->env->kv_get) return;
	char buf[768];
	if (s->env->kv_get(s->env, "learned", buf, sizeof buf) != 0) return;
	cJSON *j = cJSON_Parse(buf);
	if (!j) return;
	s->l_PB_c = pf_pid_cfg_num(j, "PB_c", 0); s->l_Ti = pf_pid_cfg_num(j, "Ti", 0); s->l_Td = pf_pid_cfg_num(j, "Td", 0);

	/* Per-band corrections, or the old single value spread across every band when upgrading from
	 * a release that only had one. */
	cJSON *bs = cJSON_GetObjectItem(j, "band_learned"), *ba = cJSON_GetObjectItem(j, "band_anchor");
	/* Bands learned under the rules that judged the approach as slowness were narrowed on every
	 * cook; they are not a lesson about the grill and are not carried forward. */
	if ((int)pf_pid_cfg_num(j, "bg", 1) < BAND_RULES_GEN) { bs = NULL; ba = NULL; if (s->env && s->env->log) s->env->log(PF_LVL_INFO, "adaptive", "band corrections from older learning rules dropped; the tune stands"); }
	for (int i = 0; i < PF_SCALE_BANDS; i++) {
		cJSON *it = cJSON_IsArray(bs) ? cJSON_GetArrayItem(bs, i) : NULL;
		cJSON *an = cJSON_IsArray(ba) ? cJSON_GetArrayItem(ba, i) : NULL;
		s->band_learned[i] = cJSON_IsNumber(it) && it->valuedouble > 0 ? it->valuedouble : 0;
		s->band_anchor[i] = cJSON_IsNumber(an) && an->valuedouble > 0 ? an->valuedouble : 0;
		cJSON *tl = cJSON_GetArrayItem(cJSON_GetObjectItem(j, "ti_learned"), i), *ta = cJSON_GetArrayItem(cJSON_GetObjectItem(j, "ti_anchor"), i);
		s->ti_learned[i] = cJSON_IsNumber(tl) && tl->valuedouble > 0 ? tl->valuedouble : 0;
		s->ti_anchor[i] = cJSON_IsNumber(ta) && ta->valuedouble > 0 ? ta->valuedouble : 0;
	}
	s->l_ts = pf_pid_cfg_num(j, "ts", 0);
	/* The plant is only restored when it was fitted by a method still in use. What the two-point
	 * fit left behind understates the gain and roughly halves the time constant, and the prediction
	 * is built on it, so an unstamped record's model is dropped in favour of the defaults until a
	 * proper capture replaces it. The tuning beside it is a different measurement and is kept. */
	if (pf_pid_cfg_num(j, "m", 0) >= LEARNED_REC_GEN) {
		s->theta = clampd(pf_pid_cfg_num(j, "theta", THETA_DEFAULT), THETA_MIN, THETA_MAX);
		s->K = clampd(pf_pid_cfg_num(j, "K", K_DEFAULT), K_MIN, K_MAX);
		s->tau = clampd(pf_pid_cfg_num(j, "tau", TAU_DEFAULT), TAU_MIN, TAU_MAX);
	} else {
		s->theta = THETA_DEFAULT; s->K = K_DEFAULT; s->tau = TAU_DEFAULT;
	}
	cJSON *v = cJSON_GetObjectItem(j, "valid"), *src = cJSON_GetObjectItem(j, "src");
	s->l_valid = cJSON_IsTrue(v) && s->l_PB_c > 0 && s->l_Ti > 0;
	snprintf(s->l_src, sizeof s->l_src, "%.7s", cJSON_IsString(src) ? src->valuestring : "");
	cJSON_Delete(j);
}

static void apply_config(ad_t *s, const char *json)
{
	cJSON *c = json ? cJSON_Parse(json) : NULL;
	s->units = pf_pid_cfg_units(c);
	s->cfg_PB_c = pf_delta_to_c(pf_pid_cfg_num(c, "PB", 80.0), s->units);
	s->cfg_Ti = pf_pid_cfg_num(c, "Ti", 400.0);
	s->cfg_Td = pf_pid_cfg_num(c, "Td", 30.0);
	s->ff_gain = pf_pid_cfg_num(c, "ff_gain", 1.0);
	cJSON *at = c ? cJSON_GetObjectItem(c, "auto_tune") : NULL;
	s->auto_tune = at ? cJSON_IsTrue(at) : true;
	cJSON_Delete(c);
	recompute(s);
}

static void *create(const char *json, const pf_env *env)
{
	ad_t *s = calloc(1, sizeof *s);
	if (!s) return NULL;
	s->env = env;
	s->theta = THETA_DEFAULT; s->K = K_DEFAULT; s->tau = TAU_DEFAULT;
	load_learned(s);
	apply_config(s, json);
	if (env && env->log && s->l_valid) env->log(PF_LVL_INFO, "adaptive", "learned tuning restored: PB %.1f C, Ti %.0f s, Td %.0f s (%s)", s->l_PB_c, s->l_Ti, s->l_Td, s->l_src);
	return s;
}
static void destroy(void *self) { free(self); }

static void window_reset(ad_t *s, double now)
{
	s->win_start = now; s->win_abs_sum = 0; s->win_sum = 0; s->win_sum1 = s->win_sum2 = 0; s->win_n1 = s->win_n2 = 0; s->win_peak = 0; s->win_n = 0; s->win_changes = 0; s->win_sat = 0; s->last_sign = 0;
}

static void reset(void *self, const pf_ctrl_in *in)
{
	ad_t *s = self;
	/* A set-point change is a step. So is arriving in Hold from startup with the pit far below the
	 * set point: the climb that follows is a step response, and it was being judged as hold
	 * behaviour -- ten minutes of the pit sitting far from target with a free feed read as "slow
	 * to reach target", and the band was narrowed by the most learning allows, on every cook,
	 * before the grill had arrived once. That is what made every intercept overshoot. */
	bool sp_change = s->have_last && s->setpoint_c != in->setpoint_c;
	bool far = fabs(in->pit_c - in->setpoint_c) > IBAND_C;
	if (sp_change || far) { s->step_t = in->now_s; s->step_size = in->setpoint_c - (sp_change ? s->setpoint_c : in->pit_c); s->step_peak = 0; s->step_open = true; s->settled_n = 0; }
	/* a step has somewhere to arrive; a nudge or a restart near the target has already arrived */
	s->arrived = !(far || (sp_change && fabs(in->setpoint_c - s->setpoint_c) > IBAND_C));
	s->setpoint_c = in->setpoint_c;
	use_band(s, in->setpoint_c);      /* the correction learned around this temperature, not the last one */
	s->last_t = in->now_s;
	s->last_pit = in->pit_c; s->derv_f = 0;
	s->last_err = in->pit_c - in->setpoint_c;
	s->have_last = true;
	window_reset(s, in->now_s);
	/* Start the model where the feed already has it, with no history behind it, so it predicts
	 * nothing until the feed moves. Started from zero instead -- which is where a fresh controller
	 * finds it -- it spends a whole time constant climbing to meet the duty, and reads that climb
	 * out as a rise on its way to the pit: the loop starves a fire that is doing nothing of the
	 * kind, and settles the pit ten degrees high. What the prediction says must depend on what the
	 * feed has done, never on when the controller happened to start. */
	s->mdl = clampd(in->u_prev_applied, 0, 1);
	s->ring_n = 0; s->ring_head = 0; s->surplus = 0;
	/* Integrator seed. Near the target (controller swap, software restart, small set-point nudge) it is
	 * bumpless: the integrator absorbs the gap between the last applied duty and ff + P, within the
	 * same +/-0.15 duty the band trim allows. Far from the target the last duty is meaningless (it was
	 * the smoke cycle or the u_min placeholder at Hold entry) and seeding from it would park a large
	 * negative integral that then holds the feed back for many minutes, so it starts at zero. */
	double ff = s->ff_gain * in->u_ff;
	double p = s->kp * s->last_err;
	s->inter = 0;
	if (s->ki != 0 && (fabs(s->last_err) <= IBAND_C || (in->target_reached && in->u_prev_applied > in->u_min))) {
		double seed = clampd(in->u_prev_applied - ff - p, -0.15, 0.15);
		s->inter = seed / s->ki;
	}
	s->in_band = fabs(s->last_err) <= IBAND_C;
	s->stall_s = 0;
	s->offset_s = 0;
	s->offset_sign = 0;
	s->lid_recov_until = 0;
	s->u = clampd(in->u_prev_applied, 0, 1);
}

/* Use the lesson learning settled on for this temperature range, so recompute() and the published
 * note both show the tuning actually in force. A lesson learned against an older tune is carried
 * onto the current one in proportion, not thrown away and not applied literally: "a fifth wider
 * than what was measured here" survives a new measurement, "128 degrees" does not. A range nothing
 * has been learned about runs the tune as measured. */
static void use_band(ad_t *s, double setpoint_c)
{
	int b = band_of(setpoint_c);
	double v = s->band_learned[b], a0 = s->band_anchor[b], a = anchor_PB(s);
	double want = 0;
	if (v > 0) want = a0 > 0 && a > 0 ? clampd(a * (v / a0), a * LEARN_MIN, a * LEARN_MAX) : v;
	s->band_PB_c = want;
	double tv = s->ti_learned[b], ta0 = s->ti_anchor[b], ta = anchor_Ti(s);
	s->band_Ti = tv > 0 && ta0 > 0 && ta > 0 ? clampd(ta * (tv / ta0), ta * TI_LEARN_MIN, ta * TI_LEARN_MAX) : 0;
	recompute(s);
}

/* What the autotune (or, failing that, what was typed) says the band should be. Learning refines
 * that answer; it does not get to invent its own. */
static double anchor_PB(const ad_t *s)
{
	if (s->sch_valid && s->sch_PB_c > 0) return s->sch_PB_c;
	if (s->auto_tune && s->l_valid && s->l_PB_c > 0) return s->l_PB_c;
	return s->cfg_PB_c > 0 ? s->cfg_PB_c : s->l_PB_c;
}

static double anchor_Ti(const ad_t *s)
{
	if (s->sch_valid && s->sch_Ti > 0) return s->sch_Ti;
	if (s->auto_tune && s->l_valid && s->l_Ti > 0) return s->l_Ti;
	return s->cfg_Ti > 0 ? s->cfg_Ti : s->l_Ti;
}

/* `faster` above 1 shortens the integral time: the integrator finishes the job sooner. Kept within
 * a proportion of the tuned Ti, per temperature range, like the band. */
static void adjust_ti(ad_t *s, double faster, const char *why)
{
	double a = anchor_Ti(s);
	double base = s->Ti > 0 ? s->Ti : a;
	if (!(base > 0) || !(a > 0) || !(faster > 0)) return;
	double want = clampd(base / faster, a * TI_LEARN_MIN, a * TI_LEARN_MAX);
	if (fabs(want - s->Ti) < 0.5) return;
	int b = band_of(s->setpoint_c);
	s->ti_learned[b] = want;
	s->ti_anchor[b] = a;
	s->band_Ti = want;
	recompute(s);
	save_learned(s);
	if (s->env && s->env->log)
		s->env->log(PF_LVL_INFO, "adaptive", "Ti %.0f s around %.0f C, refining %.0f s (%s)", want, s->setpoint_c, a, why);
}

/* `tighter` above 1 makes the loop more aggressive, which means a narrower band. The result is
 * kept near the tuning it is refining: learning that may wander to half or double its anchor is
 * not refining a measurement, it is replacing it with a guess. */
static void adjust_band(ad_t *s, double tighter, const char *why)
{
	double base = s->PB_c > 0 ? s->PB_c : anchor_PB(s);
	if (!(base > 0) || !(tighter > 0)) return;
	double a = anchor_PB(s);
	double want = base / tighter;
	if (a > 0) want = clampd(want, a * LEARN_MIN, a * LEARN_MAX);
	if (fabs(want - s->PB_c) < 1e-6) return;
	int b = band_of(s->setpoint_c);
	/* The lesson belongs to the band, alongside the tune it refines; it does not overwrite the
	 * measurement, which is what a later export and a later tune both need to stay honest. */
	s->band_learned[b] = want;
	s->band_anchor[b] = a > 0 ? a : want;
	s->band_PB_c = want;
	recompute(s);
	save_learned(s);
	if (s->env && s->env->log)
		s->env->log(PF_LVL_INFO, "adaptive", "band %.1f C around %.0f C, refining %.1f C (%s)", want, s->setpoint_c, a, why);
}

/* rule-based self-correction from the last window of Hold behaviour */
static void monitor(ad_t *s, const pf_ctrl_in *in, double e)
{
	if (!s->auto_tune) return;
	/* A tuning run drives the loop on purpose. Every window through it would look like hunting,
	 * and the correction learned from it would be a correction for the test rather than for the
	 * grill -- clouding the very measurement it is standing next to. */
	if (in->tuning || in->lid) { window_reset(s, in->now_s); return; }
	double a = fabs(e);
	s->win_abs_sum += a; s->win_sum += e; s->win_n++;
	if (in->now_s - s->win_start < WINDOW_S / 2) { s->win_sum1 += e; s->win_n1++; } else { s->win_sum2 += e; s->win_n2++; }
	if (a > s->win_peak) s->win_peak = a;
	if (in->saturated) s->win_sat++;
	int sign = e > DEADBAND_C ? 1 : e < -DEADBAND_C ? -1 : 0;
	if (sign && s->last_sign && sign != s->last_sign) s->win_changes++;
	if (sign) s->last_sign = sign;
	/* overshoot after a set-point step: peak error in the direction of the step, once settled */
	if (s->step_open) {
		double over = s->step_size > 0 ? e : -e;
		if (over > s->step_peak) s->step_peak = over;
		if (a < 2.0) s->settled_n++; else s->settled_n = 0;
		bool timeout = in->now_s - s->step_t > 3600;
		if (s->settled_n >= 3 || timeout) {
			s->step_open = false;
			if (!timeout && s->step_peak > 5.0 && s->step_peak > 0.15 * fabs(s->step_size)) adjust_band(s, 0.9, "overshoot after a set-point change");
		}
	}
	if (in->now_s - s->win_start < WINDOW_S || s->win_n < 10) return;
	double mean_abs = s->win_abs_sum / s->win_n;
	bool mostly_free = s->win_sat < s->win_n / 4;
	bool step_recent = s->step_open || in->now_s - s->step_t < 1200;
	double mean_signed = s->win_sum / s->win_n;
	if (s->win_changes >= 3 && s->win_peak >= 3.0) {
		adjust_band(s, 0.85, "sustained oscillation");
		/* hunting is also what an integrator taken too far does: give back some of the speed */
		if (s->band_Ti > 0) adjust_ti(s, 1 / 1.15, "sustained oscillation");
	}
	/* "slow to reach target" is a judgement about holding, so it needs the pit to have reached
	 * the target once: until then the window is the approach, which is the step's business */
	else if (mean_abs > 3.0 && s->win_changes <= 1 && mostly_free && !step_recent && in->target_reached) adjust_band(s, mean_abs > 6.0 ? 1.25 : 1.15, "slow to reach target");
	/* Settled, but off to one side for the whole window: the pit has arrived and the loop is not
	 * finishing the correction. The last cook at 225 F sat 2 to 8 F high for eighteen minutes with
	 * the integrator bleeding at 0.00004 duty a second, and nothing noticed, because the rule above
	 * only looks at errors over 3 C. The integral is what removes a steady offset, so it is the
	 * integral time that learns. */
	/* Stuck, not recovering: a pit walking back from an overshoot is off to one side too, but it is
	 * the fire's own time constant at work, and a faster integrator only buys the next overshoot.
	 * So the second half of the window must be no closer to the target than the first. */
	else if (fabs(mean_signed) > OFFSET_C && s->win_changes == 0 && mostly_free && !step_recent && in->target_reached && s->arrived &&
	         s->win_n1 > 0 && s->win_n2 > 0 && fabs(s->win_sum2 / s->win_n2) >= fabs(s->win_sum1 / s->win_n1))
		adjust_ti(s, fabs(mean_signed) > 2.5 ? 1.5 : 1.3, mean_signed > 0 ? "settled above target" : "settled below target");
	window_reset(s, in->now_s);
}


/* A Smith predictor, in the only form a pellet grill needs.
 *
 * The fault it fixes: fuel committed to the pot does not show up in the pit for a dead time, and
 * keeps arriving for a time constant after that. A controller that only ever sees the measurement
 * is therefore always a minute behind the fire, so on the way up it keeps feeding a grill that has
 * already been given enough, and the pit sails past the target. That is the overshoot on capture,
 * and no amount of tuning the three numbers removes it: on this grill it was 12.9 F with a 150 F
 * proportional band and 9.3 F with a 67 F one.
 *
 * Smith's answer (1957) is to run a model of the plant alongside it and feed the controller the
 * model's UNDELAYED output corrected by however wrong the model has turned out to be:
 *
 *     what the controller sees  =  pit  +  [ y_model(t) - y_model(t - theta) ]
 *
 * The bracket is the rise that is already committed and not yet measured. At steady state the two
 * model terms are equal, the bracket is zero, and the loop is exactly as it was -- so this cannot
 * introduce an offset. On a climb the bracket is positive and the controller backs off early, by
 * the amount the fire is about to deliver on its own.
 *
 * The model is deviation-from-ambient, so the ambient never enters: only the difference between two
 * points on the same curve is used, and any constant offset cancels.
 */
/* The grill as a first-order lag with a dead time, run alongside the real one and driven by the
 * same feed.
 *
 * It is kept in NORMALISED form: `mdl` is the lag's response to the duty, between 0 and 1, and the
 * temperature it stands for is K times that. Two things fall out of writing it that way. A new
 * plant model -- a fresh fit, or the library handing over the one measured at this set point --
 * changes K and tau without moving the state, so nothing jolts. And the model carries no absolute
 * temperature, so it cannot disagree with the pit about where the grill IS; it only ever says how
 * much of the feed's effect has yet to arrive, which is the one thing it is asked. */
static void model_step(ad_t *s, const pf_ctrl_in *in, double dt)
{
	if (!(s->tau > 0) || !(s->K > 0) || !(dt > 0)) { s->surplus = 0; return; }
	double drive = clampd(in->u_prev_applied, 0, 1);
	s->mdl += (drive - s->mdl) * (dt / s->tau);

	/* keep the last theta seconds of it */
	s->ring_t[s->ring_head] = in->now_s;
	s->ring_y[s->ring_head] = s->mdl;
	s->ring_head = (s->ring_head + 1) % PF_MDL_RING;
	if (s->ring_n < PF_MDL_RING) s->ring_n++;

	/* what the model said one dead time ago; linear between the two samples that straddle it */
	double want = in->now_s - clampd(s->theta, THETA_MIN, THETA_MAX);
	double then = s->mdl, prev_t = 0, prev_y = 0;
	bool have = false;
	for (int k = 0; k < s->ring_n; k++) {
		int i = (s->ring_head - 1 - k + 2 * PF_MDL_RING) % PF_MDL_RING;
		if (s->ring_t[i] <= want) {
			then = have && prev_t > s->ring_t[i]
			     ? s->ring_y[i] + (prev_y - s->ring_y[i]) * (want - s->ring_t[i]) / (prev_t - s->ring_t[i])
			     : s->ring_y[i];
			break;
		}
		prev_t = s->ring_t[i]; prev_y = s->ring_y[i]; have = true;
		/* ran out of history: the model has not been going for a whole dead time yet, so there is
		   nothing committed that we can vouch for */
		if (k == s->ring_n - 1) { then = s->mdl; }
	}
	s->surplus = clampd(s->K * (s->mdl - then), -SURPLUS_MAX, SURPLUS_MAX);
}

static double update(void *self, const pf_ctrl_in *in, pf_ctrl_dbg *dbg)
{
	ad_t *s = self;
	if (!s->have_last || s->setpoint_c != in->setpoint_c) reset(self, in);
	/* The daemon interpolates the tuning library for whatever set point is being held, so
	 * these change as the set point moves. Take them whenever they differ from what we are using. */
	bool sch = in->sched_PB_c > 0 && in->sched_Ti > 0;
	if (sch != s->sch_valid || (sch && (in->sched_PB_c != s->sch_PB_c || in->sched_Ti != s->sch_Ti || in->sched_Td != s->sch_Td))) {
		s->sch_valid = sch;
		s->sch_PB_c = in->sched_PB_c;
		s->sch_Ti = in->sched_Ti;
		s->sch_Td = in->sched_Td;
		/* A different entry from the tuning library is a different anchor, so the lesson for this
		 * band is re-applied against it rather than left pointing at the old one. */
		use_band(s, in->setpoint_c);
	}
	/* The plant the library measured at this set point, when it has one. It comes from the step
	 * into this temperature rather than from the last light, so the prediction is built on how the
	 * grill answers fuel HERE -- a low smoke set point and a hot sear are not the same plant, and
	 * one model for both over-predicts at one end and under-predicts at the other. */
	if (in->sched_K > 0 && in->sched_tau > 0) {
		s->K = clampd(in->sched_K, K_MIN, K_MAX);
		s->tau = clampd(in->sched_tau, TAU_MIN, TAU_MAX);
		if (in->sched_theta > 0) s->theta = clampd(in->sched_theta, THETA_MIN, THETA_MAX);
	}
	/* The gain the prediction runs on. A capture fit and a relay measure it from how the pit moved
	 * during a climb or a test; the settled holds measure it directly, every cook, at the set points
	 * actually cooked at. On this grill the two disagreed by 1.7 times -- 839 C per unit of feed from
	 * the fit, 485 from the holds -- and the high one had the predictor expecting cooling that never
	 * came: it kept feeding on arrival, the pit went five degrees past 225 and then spent the rest
	 * of the cook creeping back at the pit's own time constant. When there is enough hold evidence
	 * near this set point, it decides. */
	if (in->hold_K > 0 && !in->tuning) s->K = clampd(in->hold_K, K_MIN, K_MAX);
	double dt = in->now_s - s->last_t;
	if (dt <= 0) dt = in->cycle_time_s > 0 ? in->cycle_time_s : 1;
	/* The controller is not called while the lid is open, so the first call afterwards saw the
	 * whole pause as one step and integrated the post-lid error across all of it at once. A step is
	 * a cycle; a gap is not a long step. */
	if (in->cycle_time_s > 0 && dt > 3.0 * in->cycle_time_s) dt = in->cycle_time_s;
	/* What the loop acts on is the pit plus what is already on its way to it. */
	model_step(s, in, dt);
	double e_true = in->pit_c - in->setpoint_c;
	double e = e_true + s->surplus;
	s->ff = s->ff_gain * in->u_ff;
	s->p = s->kp * e;
	/* integrate only near the target (and never while pushing into a clamp): the approach is handled by
	 * P + feed-forward + the coast look-ahead, so the integrator cannot wind up on the way there */
	bool sat_push = (in->saturated > 0 && e < 0) || (in->saturated < 0 && e > 0);
	/* Hysteresis on IBAND_C (3 C / 5.4 F): once the pit enters within IBAND_C of target (e.g.
	 * 285 F heading to 300 F), a small 1-2 F dip to 284 F must NOT wipe the integrator back to 0. */
	bool in_band = s->in_band ? (fabs(e_true) <= IBAND_C + 3.0) : (fabs(e_true) <= IBAND_C);
	if (in_band && !s->in_band && s->ki != 0) {
		/* arriving at the target: whatever the integrator accumulated on the way is approach wind-up, not a
		 * steady-state correction. Keep at most +/-0.15 duty of it so the pit does not sag, drop the rest. */
		double lim = 0.15 / fabs(s->ki);
		if (s->inter > lim) s->inter = lim;
		if (s->inter < -lim) s->inter = -lim;
	}
	s->in_band = in_band;
	/* Arriving. The first time the pit reaches its set point after a climb (or a fall), the
	 * integrator starts over. At that moment the feed-forward is the best estimate there is of the
	 * feed that holds the set point, and whatever the integrator gathered on the way describes the
	 * approach. Kept, it was the +0.029 duty that held the last 225 F cook several degrees high for
	 * as long as the integrator took to unlearn it -- the rest of the cook. */
	if (!s->arrived) {
		bool crossed = (s->step_size >= 0 && e_true >= 0) || (s->step_size < 0 && e_true <= 0);
		if (crossed) { s->arrived = true; s->inter = 0; }
		else if (!s->step_open) s->arrived = true;   /* settled short of it: that is where it holds */
	}
	/* A probe that drops out for a moment hands the controller a reading that is not a number. One
	 * addition of it to the integrator poisons the integrator for ever, because every later
	 * comparison against it is false and nothing clears it, so the loop never recovers even after
	 * the probe comes back. Integrate only real numbers, and throw away an accumulator that has
	 * already gone bad. */
	if (!isfinite(s->inter)) s->inter = 0;
	/* The integrator is fed the PREDICTED error, like the rest of the law. This is the whole point
	 * of the Smith structure: the pit spends half an hour below its set point on the way in, and an
	 * integrator watching the measurement banks every second of that as a deficit to be repaid,
	 * which is precisely the wind-up that throws the pit past the target once it arrives. Fed the
	 * prediction, it stops accumulating as soon as enough fuel is committed to close the gap, which
	 * is the moment the deficit stops being real. The prediction is zero at steady state, so this
	 * costs no accuracy where the integrator actually earns its keep. */
	/* Once arrived, a pit ABOVE its set point is integrated where it really is. The prediction was
	 * for the climb: it stops the integrator banking the deficit of the way in. Held, it hid a real
	 * overtemperature -- a pit resting two degrees high with the feed already cut reads as "on
	 * target" to the prediction, because the prediction is busy expecting the cooling that cut will
	 * bring, and the integrator waited for the pit's own half-hour time constant to finish the job.
	 * A grill cannot cool itself, so an overtemperature is only ever removed by feeding less, and
	 * the integrator has to see it. Below the set point it is the other way round: after arrival a
	 * short sag usually has fire already committed behind it, and integrating the sag is the
	 * wind-up that throws the pit over on the second approach. There the prediction stays. */
	double e_int = s->arrived && e_true > 0 && e_true > e ? e_true : e;
	/* Persistent-offset recovery: when Ti is slow (> 400 s) and the pit sits > 3 C (~5.5 F)
	 * above or below target for >= 180 s without closing the gap (e.g. cold/windy FF deficit
	 * with Ti = 787 s), gently accelerate integration (2x) until it starts moving back. */
	int osign = e_true < -3.0 ? -1 : e_true > 3.0 ? 1 : 0;
	bool not_closing = (osign < 0 && s->derv_f < 0.008) || (osign > 0 && s->derv_f > -0.008);
	if (!in->lid && !in->tuning && s->Ti > 400.0 && osign != 0 && osign == s->offset_sign && not_closing)
		s->offset_s += dt;
	else {
		s->offset_s = 0;
		s->offset_sign = osign;
	}
	double int_mult = (s->offset_s >= 180.0 && ((osign < 0 && e_int < 0) || (osign > 0 && e_int > 0))) ? 2.0 : 1.0;
	if (!sat_push && isfinite(e_int) && isfinite(dt)) s->inter += e_int * dt * int_mult;
	/* Far from the set point (judged on where the pit REALLY is, not on the prediction) the
	 * integrator is not left to gather on the way to a set point: the approach belongs
	 * to P, the feed-forward and the prediction, and what it banks on the climb is the overshoot at
	 * the other end. So the integral that would be helping is cleared, cycle by cycle, for as long
	 * as the pit is still on its way.
	 *
	 * But "still on its way" has to end. This cleared it for ever, and a pit that had stopped short
	 * of the band -- a wide proportional band, a feed-forward that is out -- stayed there: nineteen
	 * degrees low for a whole cook, the integral term reading zero throughout, with nothing in the
	 * loop able to close the gap. Once the step has closed and the pit has settled where it is,
	 * that is no longer an approach but an offset, and the integral is the only thing that removes
	 * one. (The accumulator's sign is the opposite of its term's, since the gain is negative: with
	 * the pit low, a negative accumulator is the feed being raised.) */
	if (!s->in_band) {
		bool helping = (e_true < 0 && s->inter < 0) || (e_true > 0 && s->inter > 0);
		bool settled_short = s->arrived && !s->step_open;
		/* If the pit stalls during climb on a windy/cold day (< 0.015 C/s for >= 60 s while
		 * between IBAND_C and 20 C below target), allow the integrator to close the deficit
		 * instead of crawling for 10+ minutes. Normal brisk climbs keep s->stall_s == 0. */
		if (!s->arrived && !in->lid && !in->tuning && e_true < -IBAND_C && e_true > -20.0 && s->derv_f < 0.015)
			s->stall_s += dt;
		else
			s->stall_s = 0;
		bool climb_stalled = s->stall_s >= 60.0;
		if (helping && !settled_short && !climb_stalled) s->inter = 0;
	} else {
		s->stall_s = 0;
	}
	s->i = s->ki * s->inter;
	double lim = 0.5;
	if (s->i > lim) { s->i = lim; s->inter = s->ki != 0 ? lim / s->ki : 0; }
	if (s->i < -lim) { s->i = -lim; s->inter = s->ki != 0 ? -lim / s->ki : 0; }
	/* The rate, filtered. One cycle's difference is a noisy thing to multiply by Kd: on this
	 * grill's own log the derivative term bounced between -0.10 and -0.14 duty on successive cycles
	 * of a steady climb and then read -0.235 on one sample five degrees short of the set point,
	 * which cut the feed to the floor at the worst possible moment. A first-order filter of a
	 * quarter of Td (never under thirty seconds, two auger cycles) keeps the brake and loses the
	 * spikes. */
	double derv = (in->pit_c - s->last_pit) / dt;
	if (!isfinite(s->derv_f)) s->derv_f = 0;
	{
		double tf = fmax(20.0, s->Td / 4.0);
		if (isfinite(derv)) s->derv_f += (derv - s->derv_f) * dt / (tf + dt);
	}
	s->d = s->kd * s->derv_f;
	/* Once settled near target (within 5 C / 9 F), bound derivative authority so small chamber
	 * ripples don't whip the auger up and down, without adding phase lag to capture braking. */
	if (s->arrived && !in->tuning && fabs(e_true) < 5.0)
		s->d = clampd(s->d, -0.045, 0.045);
	/* Soft, measured post-lid recovery nudge: when the lid closes after a drop > 4 C (~7 F),
	 * add a small proportional nudge (capped at +0.04 duty, max 90 s, shutting off within 3 C
	 * of target) so recovery is steady without overheating the deflector on low-and-slow cooks. */
	if (s->prev_lid && !in->lid && !in->tuning && e_true < -4.0)
		s->lid_recov_until = in->now_s + 90.0;
	s->prev_lid = in->lid;
	if (in->lid || in->tuning || e_true >= -3.0) s->lid_recov_until = 0;
	double lid_boost = (in->now_s < s->lid_recov_until && e_true < -3.0)
	                 ? clampd((-e_true) * 0.003, 0.0, 0.04) : 0.0;
	s->u = clampd(s->ff + s->p + s->i + s->d + lid_boost, -1.0, 2.0);
	/* On the way up to a set point it has not yet reached, the grill is never fed less than what
	 * holds the pit where it is now. Below that the pit can only fall, and a pit that falls before
	 * it has ever arrived is the ten-degree sag this grill showed at 250 F: the derivative braked
	 * the climb to the feed floor five degrees short, the fire died back faster than it had
	 * grown, and the pit went from 244 to 240 and took twelve minutes to get there. The feed that
	 * holds the pit at its present temperature scales the learned load by how far above ambient
	 * it is; the brake may bring the feed down to that and no further, so the climb can only
	 * coast to a stop, never turn round. Once the set point has been reached the rule is off and
	 * the loop may cut as deep as it likes. */
	if (APPROACH_FLOOR && !in->tuning && !in->target_reached && e_true < 0 && isfinite(in->ambient_c) && in->setpoint_c > in->ambient_c + 5) {   /* never under a relay test: the swing must be free */
		/* Two answers to "what holds the pit where it is now": the feed-forward fit scaled by how
		 * far above ambient the pit is, and the anchor's static gain. The larger is the floor.
		 * On the cook this was measured against the brake took the feed to 0.15 at 216 F on the
		 * way to 225, below the 0.24 that holds the pit, and it fell back three degrees and then
		 * overshot on the second approach. */
		double hold_now = s->ff > 0 ? s->ff * (in->pit_c - in->ambient_c) / (in->setpoint_c - in->ambient_c) : 0;
		if (s->K > 0) { double by_plant = (in->pit_c - in->ambient_c) / s->K; if (by_plant > hold_now) hold_now = by_plant; }
		hold_now = clampd(hold_now, 0, fmax(s->ff, in->u_max - 0.15));
		if (s->u < hold_now) s->u = hold_now;
	}
	/* The coast look-ahead that used to sit here -- cut back to the feed-forward once the pit,
	 * rising at its current rate, would reach the target within one dead time -- is gone. It was
	 * this same idea taken from the slope instead of from a model, and it could only ever cut back
	 * TO the steady-state feed, never below it, which is why it still left ten degrees of overshoot
	 * on the table. The prediction above does the whole job, and two mechanisms aiming at one thing
	 * fight each other. */
	s->last_t = in->now_s;
	s->last_pit = in->pit_c;
	s->last_err = e;
	/* The monitor asks how well the GRILL is holding, so it is shown the real error. Judging it on
	 * the predicted one would have it reacting to the model: a pit sitting exactly on the set point
	 * with fuel still on its way looks like an error to the prediction, and the band would be
	 * adjusted for something that has not happened. */
	monitor(s, in, e_true);
	if (dbg) {
		dbg->p = s->p; dbg->i = s->i; dbg->d = s->d; dbg->ff = s->ff; dbg->error = e; dbg->derivative = derv; dbg->integral = s->inter;
		/* PB, Ti and Td here are what the loop is running on, with nothing applied on top. */
		snprintf(dbg->note, sizeof dbg->note, "ff %.2f · PB %.0f Ti %.0f Td %.0f%s%s", s->ff, pf_delta_from_c(s->PB_c, s->units), s->Ti, s->Td, s->sch_valid ? " tuned" : s->auto_tune && s->l_valid ? " learned" : "", s->surplus > 0.5 ? " · holding back" : "");
	}
	return s->u;
}

static void configure(void *self, const char *json) { ad_t *s = self; apply_config(s, json); s->have_last = false; }

/* Throw away one half of what is held, or both, and write that down. Clearing the measurement
 * takes the grill back to the numbers that were typed; clearing the refinement leaves the
 * measurement standing and starts the learning again from it. */
static void forget(void *self, unsigned what)
{
	ad_t *s = self;
	if (what & PF_FORGET_TUNING) {
		s->l_PB_c = s->l_Ti = s->l_Td = 0;
		s->l_valid = false;
		s->l_ts = 0;
		s->l_src[0] = 0;
		s->theta = THETA_DEFAULT; s->K = K_DEFAULT; s->tau = TAU_DEFAULT;
	}
	if (what & PF_FORGET_REFINEMENT) {
		/* the integral-time lessons with the band's: left behind, "clear learning" kept a learned Ti
		 * in force and re-applied its proportion to whatever tuning came next */
		for (int i = 0; i < PF_SCALE_BANDS; i++) { s->band_learned[i] = 0; s->band_anchor[i] = 0; s->ti_learned[i] = 0; s->ti_anchor[i] = 0; }
		s->band_PB_c = 0;
		s->band_Ti = 0;
		window_reset(s, s->last_t);
	}
	recompute(s);
	save_learned(s);
	if (s->env && s->env->log)
		s->env->log(PF_LVL_INFO, "adaptive", "forgot %s; band now %.1f C",
		            (what & PF_FORGET_TUNING) && (what & PF_FORGET_REFINEMENT) ? "everything it had learned and been told"
		            : (what & PF_FORGET_TUNING) ? "the tuning it was given" : "what it had refined for itself", s->PB_c);
}

static int state_json(void *self, char *out, size_t n)
{
	ad_t *s = self;
	return snprintf(out, n, "{\"kp\":%.6g,\"ki\":%.6g,\"kd\":%.6g,\"ff\":%.4f,\"p\":%.4f,\"i\":%.4f,\"d\":%.4f,\"u\":%.4f,"
	                "\"PB_c\":%.2f,\"Ti\":%.1f,\"Td\":%.1f,\"learned\":%s,\"auto_tune\":%s,\"learned_ts\":%.0f,\"src\":\"%s\","
	                "\"surplus\":%.2f,\"mdl\":%.3f,\"K\":%.0f,\"tau\":%.0f,\"theta\":%.0f}",
	                s->kp, s->ki, s->kd, s->ff, s->p, s->i, s->d, s->u, s->PB_c, s->Ti, s->Td,
	                s->l_valid ? "true" : "false", s->auto_tune ? "true" : "false", s->l_ts, s->l_src,
	                s->surplus, s->mdl, s->K, s->tau, s->theta);
}

/* Ku/Pu from a relay autotune (Tyreus-Luyben), or K/tau/theta from the passive plant model (SIMC).
 * Both are softened because the feed-forward carries the load, blended with what was learned before,
 * and bounded to sane grill values. */
static void apply_tuning(void *self, double Ku, double Pu, double K, double tau, double theta)
{
	ad_t *s = self;
	double PB, Ti, Td;
	const char *src;
	/* Each measurement is designed from by the rule written for it. A relay test measured an
	 * ultimate gain and a period, and Tyreus-Luyben turns exactly those two numbers into a tuning.
	 * A startup rise was fitted to a model, and SIMC designs from a model. Routing the relay
	 * through the model as well meant borrowing a static gain it never saw and splitting its phase
	 * lag between a time constant and a dead time -- and the band that came out was proportional to
	 * that dead time, which moved by two thirds between two runs on the same grill. */
	bool relay = Ku > 0 && Pu > 0;
	src = relay ? "relay" : "model";
	if (theta > 0) s->theta = clampd(theta, THETA_MIN, THETA_MAX);
	/* the model the prediction runs on: whatever the grill last measured about itself */
	if (K > 0) s->K = clampd(K, K_MIN, K_MAX);
	if (tau > 0) s->tau = clampd(tau, TAU_MIN, TAU_MAX);
	if (relay) pf_tuning_from_relay_plant(Ku, Pu, s->K, s->tau, s->theta, &PB, &Ti, &Td);
	else if (K > 0 && tau > 0 && theta > 0) pf_tuning_from_plant(K, tau, theta, &PB, &Ti, &Td);
	else return;
	if (!(PB > 0) || !(Ti > 0)) return;
	/* The configured PB, Ti and Td are where the grill starts, not a leash on what it learns. A
	 * relay test drives the plant deliberately and measures it, and the answer can be several
	 * times the starting guess: tying it to a band around that guess would throw away the
	 * measurement and hand back the guess. Only the crude passive fit, which is inferred from
	 * whatever the cook happened to do, is kept near the baseline. Absolute bounds still apply,
	 * because a number outside them is a fault rather than a grill. */
	if (!relay) {
		PB = clampd(PB, s->cfg_PB_c * 0.5, s->cfg_PB_c * 1.5);
		Ti = clampd(Ti, s->cfg_Ti * 0.5, s->cfg_Ti * 2.0);
		Td = clampd(Td, 0, s->cfg_Td * 2.0);
	}
	PB = clampd(PB, 15, 400); Ti = clampd(Ti, 60, 3600); Td = clampd(Td, 0, 240);
	/* Averaging a fresh measurement with the last one halves how much of it actually arrives, and
	 * after a profile run each set point is measured once, so blending would leave every entry
	 * halfway to the one before it. A measurement replaces; only the passive fit is smoothed. */
	if (s->l_valid && !relay) { PB = 0.5 * (PB + s->l_PB_c); Ti = 0.5 * (Ti + s->l_Ti); Td = 0.5 * (Td + s->l_Td); }
	s->l_PB_c = PB; s->l_Ti = Ti; s->l_Td = Td; s->l_valid = true; s->l_ts = (double)time(NULL);
	snprintf(s->l_src, sizeof s->l_src, "%s", src);
	/* A fresh measurement supersedes what the monitor had concluded -- but only where the
	 * measurement was taken.
	 *
	 * A tuning run holds one temperature and measures the grill there. What it says about 350 F
	 * has nothing to do with what the grill does at 250, and the corrections settled on around 250
	 * were hard won over whole cooks. Rescaling every band on every run meant a tune at one end of
	 * the range quietly rewrote the other end, which is how a good tuning gets worse by adding
	 * another one. Only the band this run belongs to is touched, and half of its correction is kept
	 * as a hint rather than carried over whole onto a number it was never measured against. */
	int band = band_of(s->setpoint_c);
	if (band >= 0 && band < PF_SCALE_BANDS) {
		double r = s->band_learned[band] > 0 && s->band_anchor[band] > 0 ? s->band_learned[band] / s->band_anchor[band] : 0;
		if (r > 0) {
			s->band_learned[band] = PB * clampd(1.0 + 0.5 * (r - 1.0), LEARN_MIN, LEARN_MAX);
			s->band_anchor[band] = PB;
		} else {
			s->band_learned[band] = 0;
			s->band_anchor[band] = 0;
		}
	}
	/* the band in force is worked out again from the lesson just re-anchored: recomputing alone kept
	 * the old lesson's number, twice the new anchor on one run, until the next reset */
	use_band(s, s->setpoint_c);
	save_learned(s);
	if (s->env && s->env->log) s->env->log(PF_LVL_INFO, "adaptive", "tuning learned from %s: PB %.1f C, Ti %.0f s, Td %.0f s%s", src, PB, Ti, Td, s->auto_tune ? "" : " (auto-tune off: stored only)");
}

static const pf_controller_ops ops = {
	.abi = PF_CONTROLLER_ABI, .id = "adaptive", .name = "Adaptive (self-learning)",
	.description = "Learns the steady-state feed your grill needs for each set point and ambient temperature across cooks, derives its PID tuning from the plant model measured during every startup, and keeps adjusting the loop gain from how each cook behaves. Improves with every cook.",
	.author = "PiFire", .config_schema_json = schema, .recommend = { 20, 0.08, 0.9 },
	.create = create, .destroy = destroy, .reset = reset, .update = update, .configure = configure, .state_json = state_json, .apply_tuning = apply_tuning, .forget = forget,
};
const pf_controller_ops *pf_controller_adaptive(void) { return &ops; }

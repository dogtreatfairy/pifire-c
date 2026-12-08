#include "core/notify.h"
#include "features/alarms.h"
#include "core/events.h"
#include "core/settings.h"
#include "core/log.h"
#include "core/util.h"
#include "core/db.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

#define ETA_INTERVAL_S 3.0
#define ETA_RECALC_S   20.0

void pf_notify_init(pf_notify *n)
{
	memset(n, 0, sizeof *n);
	for (int i = 0; i < PF_MAX_PROBES; i++) { n->probes[i].eta_s = -1; n->probes[i].eta_step_s = -1; }
}

void pf_notify_sync(pf_notify *n, const pf_sensors *s)
{
	pf_notify_probe fresh[PF_MAX_PROBES];
	int k = 0;
	for (int i = 0; i < s->n && k < PF_MAX_PROBES; i++) {
		const pf_notify_probe *old = pf_notify_find(n, s->p[i].label);
		if (old) fresh[k] = *old;
		else { memset(&fresh[k], 0, sizeof fresh[k]); fresh[k].eta_s = -1; fresh[k].eta_step_s = -1; strcpy(fresh[k].label, s->p[i].label); }
		k++;
	}
	memcpy(n->probes, fresh, sizeof(pf_notify_probe) * (size_t)k);
	n->n = k;
}

const pf_notify_probe *pf_notify_find(const pf_notify *n, const char *label)
{
	for (int i = 0; i < n->n; i++) if (!strcmp(n->probes[i].label, label)) return &n->probes[i];
	return NULL;
}

static pf_notify_probe *find_mut(pf_notify *n, const char *label)
{
	for (int i = 0; i < n->n; i++) if (!strcmp(n->probes[i].label, label)) return &n->probes[i];
	return NULL;
}

int pf_notify_set_target(pf_notify *n, const char *label, double target_c, int after)
{
	pf_notify_probe *p = find_mut(n, label);
	if (!p) return -1;
	p->reached = false;
	p->eta_warned = false;
	p->eta_hits = 0;
	p->target_c = target_c > 0 ? target_c : 0;
	p->rest_c = 0;   /* a plain target is a take-off; pf_notify_set_rest makes it a rest-to */
	p->rest_watch = false; p->removed = false; p->removed_n = 0; p->amb_on = 0;
	if (p->target_c <= 0) { p->meat[0] = p->done[0] = 0; p->finish_c = 0; }
	p->after = after;
	p->eta_s = -1;
	p->eta_step_s = -1;
	return 0;
}

void pf_notify_set_target_note(pf_notify *n, const char *label, const char *meat, const char *done, double finish_c)
{
	pf_notify_probe *p = find_mut(n, label);
	if (!p || p->target_c <= 0) return;
	pf_strlcpy(p->meat, meat ? meat : "", sizeof p->meat);
	pf_strlcpy(p->done, done ? done : "", sizeof p->done);
	p->finish_c = finish_c > 0 ? finish_c : 0;
}

double pf_notify_rest_margin_c(void)
{
	double v = pf_set_num("notify.rest_margin", 0);
	if (!(v >= 0) || v > 20) v = 0;
	return pf_settings_units() == PF_UNITS_C ? v : v * 5.0 / 9.0;
}

#define CARRY_MODEL_MAX_C   14.0   /* 25 F: a thick cut off a very hot grill */
#define CARRY_LEARNED_MAX_C 20.0
#define CARRY_FADE_RATE_C_S 0.004   /* about 0.4 F a minute */
#define CARRY_SMOOTH_S      300.0  /* the take-off follows the estimate over five minutes */
#define CARRY_FREEZE_C      3.0    /* within this of the take-off (about 5 F) it may only come forward */

static void carry_key(char *out, size_t n, const char *meat)
{
	snprintf(out, n, "carry:%.20s", meat && meat[0] ? meat : "any");
}

double pf_carryover_k(const char *meat)
{
	if (!pf_db_handle()) return 1;
	char key[32], buf[96];
	carry_key(key, sizeof key, meat);
	if (pf_db_kv_get("notify", key, buf, sizeof buf) != 0) return 1;
	cJSON *j = cJSON_Parse(buf);
	double k = pf_json_num(j, "k", 1);
	cJSON_Delete(j);
	return k > 0.2 && k < 5 ? k : 1;
}

void pf_carryover_learn(const char *meat, double predicted_c, double actual_c)
{
	if (!pf_db_handle() || !(predicted_c > 0.3) || !(actual_c >= 0)) return;
	char key[32], buf[96];
	carry_key(key, sizeof key, meat);
	double k = 1; int n = 0;
	if (pf_db_kv_get("notify", key, buf, sizeof buf) == 0) {
		cJSON *j = cJSON_Parse(buf);
		k = pf_json_num(j, "k", 1); n = (int)pf_json_num(j, "n", 0);
		cJSON_Delete(j);
	}
	double ratio = actual_c / predicted_c;
	if (ratio < 0.3) ratio = 0.3;
	if (ratio > 3.0) ratio = 3.0;
	/* recency-weighted: each rest counts a fifth once there are five, so the grill follows a
	 * change of cut or habit without one odd rest throwing it */
	int w = n + 1 < 5 ? n + 1 : 5;
	k += (ratio - k) / w;
	snprintf(buf, sizeof buf, "{\"k\":%.3f,\"n\":%d}", k, n + 1);
	pf_db_kv_put("notify", key, buf);
	LOGI("notify", "carry-over for %s: predicted %.1f C, rested %.1f C; correction now x%.2f over %d rest%s",
	     meat && meat[0] ? meat : "custom", predicted_c, actual_c, k, n + 1, n ? "s" : "");
}

double pf_carryover_model_c(double rate_c_s, double centre_c, double cook_c)
{
	if (!isfinite(cook_c) || !isfinite(centre_c) || !(rate_c_s > 1e-5)) return pf_carryover_c(rate_c_s);
	double gap = cook_c - centre_c;
	if (!(gap > 0)) return 0;
	double tau = gap / rate_c_s;
	double g = tau / 100000.0;
	if (g < 0.04) g = 0.04;
	if (g > 0.08) g = 0.08;
	double c = g * gap;
	/* A climb slower than a fifth of a degree F a minute is not a cook storing heat for later; it
	 * is a stall, or the last of the approach, and the time constant it implies is not the
	 * thickness. The estimate fades out with the rate rather than cutting off: the cut-off left a
	 * cliff between "not climbing" (nothing) and "barely climbing" (the full clamped figure) that
	 * the take-off jumped across, firing the alert because the estimate moved, not the meat. */
	if (rate_c_s < CARRY_FADE_RATE_C_S) c *= rate_c_s / CARRY_FADE_RATE_C_S;
	return c > CARRY_MODEL_MAX_C ? CARRY_MODEL_MAX_C : c;
}

double pf_carryover_learned_c(double rate_c_s, double centre_c, double cook_c, const char *meat)
{
	double c = pf_carryover_model_c(rate_c_s, centre_c, cook_c) * pf_carryover_k(meat);
	return c > CARRY_LEARNED_MAX_C ? CARRY_LEARNED_MAX_C : c < 0 ? 0 : c;
}

double pf_notify_rest_pull_c(double rest_c, double rate_c_s, double centre_c, double cook_c, const char *meat)
{
	double aim = rest_c + PF_REST_MARGIN_C;
	double pull = aim - pf_carryover_learned_c(rate_c_s, centre_c, cook_c, meat);
	return pull > rest_c ? rest_c : pull;
}

/* What this probe's meat is cooking in: its own ambient sensor when it has one that is reading,
 * else the grill's set point, else the pit probe. */
static double cook_temp_c(const pf_notify *n, const pf_sensors *s, int si)
{
	int a = s->p[si].companion;
	if (a >= 0 && a < s->n && s->p[a].valid && isfinite(s->p[a].temp_c)) return s->p[a].temp_c;
	if (n->cook_temp_c > 0) return n->cook_temp_c;
	if (s->primary >= 0 && s->primary < s->n && s->p[s->primary].valid) return s->p[s->primary].temp_c;
	return NAN;
}

int pf_notify_set_rest(pf_notify *n, const char *label, double rest_c, int after)
{
	if (!(rest_c > 0)) return pf_notify_set_target(n, label, 0, after);
	double rate = pf_notify_probe_rate(n, label);
	pf_notify_probe *p0 = find_mut(n, label);
	if (pf_notify_set_target(n, label, pf_notify_rest_pull_c(rest_c, rate, NAN, NAN, p0 ? p0->meat : ""), after)) return -1;
	pf_notify_probe *p = find_mut(n, label);
	p->rest_c = rest_c;
	p->carry_sm_c = -1;   /* unset: the first tick seeds it from the climb */
	p->finish_c = rest_c;
	return 0;
}

int pf_notify_set_limits(pf_notify *n, const char *label, double high_c, double low_c)
{
	pf_notify_probe *p = find_mut(n, label);
	if (!p) return -1;
	p->limit_high_c = high_c > 0 ? high_c : 0;
	p->limit_low_c = low_c > 0 ? low_c : 0;
	p->high_tripped = p->low_tripped = false;
	return 0;
}

void pf_notify_timer_start(pf_notify *n, double seconds, int after, double now)
{
	n->timer.running = true;
	n->timer.paused = false;
	n->timer.duration = seconds;
	n->timer.end_t = now + seconds;
	n->timer.after = after;
}
void pf_notify_timer_pause(pf_notify *n, double now)
{
	if (!n->timer.running || n->timer.paused) return;
	n->timer.paused = true;
	n->timer.remaining = n->timer.end_t - now;
}
void pf_notify_timer_resume(pf_notify *n, double now)
{
	if (!n->timer.running || !n->timer.paused) return;
	n->timer.paused = false;
	n->timer.end_t = now + n->timer.remaining;
}
void pf_notify_timer_cancel(pf_notify *n) { memset(&n->timer, 0, sizeof n->timer); }

/* ---- ETA ---- */

/* The recent climb, in degrees per sample: a five-point moving average, then a line through it
 * weighted towards the latest samples (e-folding every ten, so the last minute or two is what
 * counts). `last` gets the smoothed newest reading. Zero when it is not climbing. */
static double weighted_slope(const double *temps, int n, double *last)
{
	double sm[PF_ETA_SAMPLES], w[PF_ETA_SAMPLES], wsum = 0, xbar = 0, ybar = 0;
	if (n < 1 || n > PF_ETA_SAMPLES) { if (last) *last = 0; return 0; }
	for (int i = 0; i < n; i++) {
		if (i < 2 || i >= n - 2) { sm[i] = temps[i]; continue; }
		sm[i] = (temps[i - 2] + temps[i - 1] + temps[i] + temps[i + 1] + temps[i + 2]) / 5.0;
	}
	for (int i = 0; i < n; i++) { w[i] = exp((double)i / 10.0); wsum += w[i]; }
	for (int i = 0; i < n; i++) { w[i] /= wsum; xbar += w[i] * i; ybar += w[i] * sm[i]; }
	double num = 0, den = 0;
	for (int i = 0; i < n; i++) { num += w[i] * (i - xbar) * (sm[i] - ybar); den += w[i] * (i - xbar) * (i - xbar); }
	if (last) *last = sm[n - 1];
	if (den <= 0) return 0;
	double slope = num / den;
	return slope > 0 && !isnan(slope) && !isinf(slope) ? slope : 0;
}

double pf_notify_estimate_eta_to(const double *temps, int n, double target, double interval_s, double cook_c)
{
	if (n < 20) return -1;
	double maxv = temps[0];
	for (int i = 1; i < n; i++) if (temps[i] > maxv) maxv = temps[i];
	if (target <= maxv) return -1;
	double last;
	double slope = weighted_slope(temps, n, &last);
	if (!(slope > 0)) return -1;
	double rate = slope / interval_s;   /* C per second */
	/* A stall is no estimate, not a very long one. Flat readings leave a slope of rounding error --
	 * 6e-30 of a degree a sample -- and that came out as a time to target of 1e31 seconds, shown
	 * and sent as it stood. Under a twentieth of a degree a minute there is nothing to extrapolate. */
	if (rate < 0.05 / 60.0) return -1;
	/* The centre climbs towards the temperature it is cooking in, and more slowly the closer it
	 * gets: an exponential approach, not a line. The line through the last minute lands early by
	 * however much the climb slows between here and the target -- a probe at 140 F in a 225 F pit
	 * heading for 195 says 50 minutes where the approach takes 80, and the figure grows as the
	 * cook goes on, which is the estimate everybody has learned not to trust. With the cooking
	 * temperature known the time constant is the gap over the rate, measured, and the time to the
	 * target follows from the two gaps. The line stands in when the cooking temperature is unknown
	 * or the target sits at or above it, where the approach would never arrive. */
	double gap = cook_c - last, to_go = cook_c - target, eta;
	if (isfinite(cook_c) && gap > 0 && to_go > 2.0 && gap > to_go) eta = gap / rate * log(gap / to_go);
	else eta = (target - last) / rate;
	return (eta < 0 || isinf(eta) || isnan(eta) || eta > 24 * 3600.0) ? -1 : eta;
}

double pf_notify_estimate_eta(const double *temps, int n, double target, double interval_s)
{
	return pf_notify_estimate_eta_to(temps, n, target, interval_s, NAN);
}

/* How fast a probe is climbing, in C per second, from the same recency-weighted fit the ETA uses.
 *
 * This is what carryover is worked out from: meat coasts on the heat already inside it, and the
 * rate it is climbing at when it comes off is the measure of how much of that there is. A probe
 * that is not climbing coasts nowhere, which is why a stall returns zero rather than an error. */
double pf_notify_probe_rate(const pf_notify *n, const char *label)
{
	const pf_notify_probe *p = pf_notify_find(n, label);
	if (!p || p->hist_len < 20) return 0;
	double lin[PF_ETA_SAMPLES];
	int cnt = p->hist_len;
	for (int i = 0; i < cnt; i++) lin[i] = p->hist[(p->hist_head - cnt + i + PF_ETA_SAMPLES) % PF_ETA_SAMPLES];
	return weighted_slope(lin, cnt, NULL) / ETA_INTERVAL_S;
}

double pf_notify_probe_rate_long(const pf_notify *n, const char *label)
{
	const pf_notify_probe *p = pf_notify_find(n, label);
	if (!p || p->hist_len < 50) return 0;   /* two and a half minutes */
	int cnt = p->hist_len < 100 ? p->hist_len : 100;   /* at most five */
	/* a plain least-squares line through the five-point-smoothed readings: every minute counts
	 * the same, so one odd minute moves the answer a fifth, not all of it. Five minutes, not
	 * longer: a steak sits for minutes and then climbs 40 F in two, and a window that remembered
	 * the sitting would still be calling it slow as it came off. */
	double xbar = (cnt - 1) / 2.0, ybar = 0, num = 0, den = 0, sm[PF_ETA_SAMPLES];
	for (int i = 0; i < cnt; i++) {
		double acc = 0; int k = 0;
		for (int j = i - 2; j <= i + 2; j++) if (j >= 0 && j < cnt) { acc += p->hist[(p->hist_head - cnt + j + PF_ETA_SAMPLES) % PF_ETA_SAMPLES]; k++; }
		sm[i] = acc / k; ybar += sm[i];
	}
	ybar /= cnt;
	for (int i = 0; i < cnt; i++) { num += (i - xbar) * (sm[i] - ybar); den += (i - xbar) * (i - xbar); }
	double slope = den > 0 ? num / den / ETA_INTERVAL_S : 0;
	return slope > 0 && isfinite(slope) ? slope : 0;
}

static void push_sample(pf_notify_probe *p, double c)
{
	p->hist[p->hist_head] = c;
	p->hist_head = (p->hist_head + 1) % PF_ETA_SAMPLES;
	if (p->hist_len < PF_ETA_SAMPLES) p->hist_len++;
}

static void recalc_eta(pf_notify_probe *p, double cook_c)
{
	double lin[PF_ETA_SAMPLES];
	int n = p->hist_len;
	for (int i = 0; i < n; i++) lin[i] = p->hist[(p->hist_head - n + i + PF_ETA_SAMPLES) % PF_ETA_SAMPLES];

	/* The next step the meat has not reached yet, and how long until it does. The estimator does
	 * not care what it is aimed at, so a step is the same question as the target asked of a nearer
	 * number -- which is what lets the grill say "get ready to flip" a minute before the flip
	 * rather than at the moment it is already due. */
	p->eta_step_s = -1;
	p->next_step[0] = 0;
	const pf_notify_step *next = NULL;
	for (int k = 0; k < p->nsteps; k++)
		if (!p->steps[k].fired && (!next || p->steps[k].temp_c < next->temp_c)) next = &p->steps[k];
	if (next) {
		double es = pf_notify_estimate_eta_to(lin, n, next->temp_c, ETA_INTERVAL_S, cook_c);
		if (es >= 0) { p->eta_step_s = es; snprintf(p->next_step, sizeof p->next_step, "%s", next->name); }
		else snprintf(p->next_step, sizeof p->next_step, "%s", next->name);
	}

	double e = pf_notify_estimate_eta_to(lin, n, p->target_c, ETA_INTERVAL_S, cook_c);
	/* blend with the previous estimate (minus the time that passed) so the readout counts down
	 * smoothly instead of jumping with every re-fit; a stall (no slope) clears it */
	if (e < 0) { p->eta_s = -1; return; }
	double prev = p->eta_s > 0 ? p->eta_s - ETA_RECALC_S : -1;
	p->eta_s = prev > 0 ? 0.6 * e + 0.4 * prev : e;
}

/* ---- evaluation ---- */

static const char *after_text(int after)
{
	return after == PF_AFTER_SHUTDOWN ? " · Shutting down" : after == PF_AFTER_KEEPWARM ? " · Keep warm" : "";
}

/* Steps live in settings (`notify.probe_steps.<label>`), not in the notify state, so they survive a
 * restart part way through a cook -- which is exactly when losing them would matter. What does not
 * survive is whether one has already spoken: that is a latch here, re-seeded whenever the list
 * changes, so editing a step arms it again and a restart mid-cook does not shout twice about a
 * temperature already passed. The daemon holds Celsius; the settings file holds the user's units,
 * which is how every other temperature in it is stored. */
static void load_steps(pf_notify_probe *p, pf_units units)
{
	char path[128];
	snprintf(path, sizeof path, "notify.probe_steps.%s", p->label);
	cJSON *arr = pf_set_dup(path);
	pf_notify_step keep[PF_MAX_STEPS];
	int nkeep = p->nsteps;
	memcpy(keep, p->steps, sizeof keep);
	p->nsteps = 0;
	cJSON *it;
	cJSON_ArrayForEach(it, arr) {
		if (p->nsteps >= PF_MAX_STEPS) break;
		double t = pf_json_num(it, "temp", 0);
		if (!(t > 0)) continue;
		pf_notify_step *st = &p->steps[p->nsteps++];
		pf_strlcpy(st->name, pf_json_str(it, "name", "Step"), sizeof st->name);
		st->temp_c = pf_to_c(t, units);
		/* an unchanged step keeps whatever it had already said */
		st->fired = false;
		for (int k = 0; k < nkeep; k++)
			if (fabs(keep[k].temp_c - st->temp_c) < 0.01 && !strcmp(keep[k].name, st->name)) { st->fired = keep[k].fired; break; }
	}
	cJSON_Delete(arr);
}

void pf_notify_tick(pf_notify *n, const pf_sensors *s, pf_mode mode, double now, pf_units units)
{
	bool cooking = mode == PF_MODE_STARTUP || mode == PF_MODE_REIGNITE || mode == PF_MODE_SMOKE || mode == PF_MODE_HOLD;
	bool do_eta = now - n->last_eta_t >= ETA_RECALC_S;
	if (do_eta) n->last_eta_t = now;
	const char *u = units == PF_UNITS_C ? "°C" : "°F";

	for (int i = 0; i < n->n; i++) {
		pf_notify_probe *p = &n->probes[i];
		int si = pf_probes_find(s, p->label);
		if (si < 0 || !s->p[si].valid) continue;
		double t = s->p[si].temp_c;
		const char *name = s->p[si].name;
		bool amb_ok = false;
		double amb = NAN;
		{
			int a = s->p[si].companion;
			amb_ok = a >= 0 && a < s->n && s->p[a].valid && isfinite(s->p[a].temp_c);
			amb = amb_ok ? s->p[a].temp_c : NAN;
		}
		/* Ignore time while the meat is still sitting on the counter (grill not cooking yet, or
		 * wireless probe ambient sensor still reading room air < 45 C / 113 F before going on). */
		bool on_counter = !cooking || (amb_ok && amb < 45.0 && !p->removed && !(p->amb_on >= 50.0));
		if (on_counter && !p->rest_watch) {
			p->hist_len = 0; p->hist_head = 0; p->last_sample_t = 0;
			p->eta_s = -1; p->eta_step_s = -1;
			p->carry_sm_c = -1;
			p->cook_sm_c = 0;
			p->last_tick_t = now;
			continue;
		}

		/* The history is one reading every three seconds, and everything fitted to it takes that
		 * spacing on trust. A probe that dropped out for ten minutes came back with the readings
		 * either side of the gap stored next to each other, which is a step, and a step read as a
		 * climb: "Almost There" more than an hour early, and a take-off moved by the same phantom
		 * rate. A gap starts the history again. */
		if (p->last_sample_t > 0 && now - p->last_sample_t > 5 * ETA_INTERVAL_S) { p->hist_len = 0; p->hist_head = 0; }
		if (now - p->last_sample_t >= ETA_INTERVAL_S) { p->last_sample_t = now; push_sample(p, t); }

		/* The target is not cleared once it is met: the notification rules compare temp against
		 * target, so both have to stay visible. A latch keeps this from running twice, and the
		 * after-action (keep warm, shutdown) still fires exactly once. The messages themselves now
		 * come from the rules in features/rules.c. */
		/* A rest-to target moves with the climb: the faster the meat is still rising, the more it
		 * will carry on rising off the heat, so the earlier it has to come off. Until there is a
		 * rate to go on the take-off sits at the aim itself, which errs on the late side. */
		double cook_raw = cook_temp_c(n, s, si), rate_now = p->target_c > 0 ? pf_notify_probe_rate(n, p->label) : 0;
		double tick_dt = p->last_tick_t > 0 ? now - p->last_tick_t : 0;
		/* The air round the meat swings with every lid and every fan cycle, and a take-off or a time
		 * to target that followed each swing would swing with it. Averaged over four minutes: the
		 * cook changes more slowly than that, the gusts do not. */
		if (isfinite(cook_raw)) {
			if (!(p->cook_sm_c > 0)) p->cook_sm_c = cook_raw;
			else {
				/* Fast 30 s rise when meat first hits the hot grate; slow 240 s fall on lid opens. */
				double ctau = cook_raw > p->cook_sm_c ? 30.0 : 240.0;
				p->cook_sm_c += (cook_raw - p->cook_sm_c) * fmin(1.0, tick_dt / ctau);
			}
		}
		p->last_tick_t = now;
		double cook_c = isfinite(cook_raw) ? p->cook_sm_c : NAN;
		/* Off the heat, seen by the probe's own ambient sensor: the air round the meat falls from the
		 * grill's towards the room's. More than 20 C (36 F) under what it read on the heat, twice
		 * running, is a removal. That moment -- not the alert -- is where the rest starts: the
		 * carry-over is measured from it, a rest-to target taken off early or late still teaches,
		 * and the alert has been answered, since the meat is off. */
		{
			if (amb_ok && !p->removed) {
				if (!(p->amb_on > 0) || amb > p->amb_on) p->amb_on = amb;
				else if (amb > p->amb_on - 20.0) p->amb_on += (amb - p->amb_on) * 0.02;   /* follows the grill down slowly */
			}
			if (amb_ok && p->target_c > 0 && p->amb_on > t + 10.0 && amb < p->amb_on - 20.0) {
				if (!p->removed && ++p->removed_n >= 2) {
					p->removed = true;
					p->rest_watch = true; p->pull_c = t; p->pull_rate = rate_now;
					p->pull_predicted_c = p->carry_sm_c;
					p->rest_peak_c = t; p->rest_peak_t = now; p->rest_watch_t = now;
					char key[96];
					snprintf(key, sizeof key, "RULE_probe-target:%.32s", p->label);
					pf_alarms_ack(key);
					LOGI("notify", "%s came off the heat at %.1f C (ambient %.0f C, was %.0f C)", p->label, t, amb, p->amb_on);
				}
			} else if (amb_ok && p->removed && amb > p->amb_on - 10.0) { p->removed = false; p->removed_n = 0; }   /* back on the heat */
			else if (!p->removed) p->removed_n = 0;
		}
		/* The take-off for a rest-to target. The carry-over is read from the climb of the last five
		 * minutes (the cut's thickness, not the moment's), and then the take-off follows that
		 * estimate over five minutes rather than jumping with it: a take-off that climbed six
		 * degrees in the last minutes of a steak, because the rate of the moment had dipped, asked
		 * for the steak four degrees under its rest and had it overcooked. And once the meat is
		 * within five degrees of the take-off, the take-off may only come forward: later is the
		 * direction that cannot be undone. */
		/* Track the smoothed carryover prediction for EVERY targeted probe (not only rest-to targets)
		 * so pulling early at 120 F when told 125 F still has a valid prediction to learn from. */
		if (p->target_c > 0 && !p->reached && !p->rest_watch) {
			double r_short = pf_notify_probe_rate(n, p->label);
			double r_long = p->hist_len >= 50 ? pf_notify_probe_rate_long(n, p->label) : 0;
			/* Use the faster of short and long climb rates so a fast-cooking steak isn't dragged
			 * down by its cold first few minutes, while still ignoring noise when flat. */
			double rate = r_short > r_long ? r_short : r_long;
			double raw = pf_carryover_model_c(rate, t, cook_c);
			/* Before a real climb rate develops (first ~60 s on the grate), seed a conservative
			 * heat-gradient prior from (cook_c - rest_c) so a hot-grill steak shows a realistic
			 * pull temp (~115 F for 125 F Rare on a 370 F grill) from second 1 instead of 125 F. */
			if (p->rest_c > 0 && p->hist_len < 20 && isfinite(cook_c) && cook_c > p->rest_c + 15.0) {
				double prior = 0.04 * (cook_c - p->rest_c);
				if (prior < 1.5) prior = 1.5;
				if (prior > 6.0) prior = 6.0;
				if (prior > raw) raw = prior;
			}
			if (!(p->carry_sm_c >= 0) || (p->carry_sm_c < 0.1 && raw > 0.3)) {
				p->carry_sm_c = raw;
			} else {
				/* Asymmetric smoothing: fast 45 s attack as carryover rises (pull earlier promptly),
				 * slow 300 s decay on brief dips/flips so pull temp doesn't jump later. */
				double tau = raw > p->carry_sm_c ? 45.0 : CARRY_SMOOTH_S;
				p->carry_sm_c += (raw - p->carry_sm_c) * fmin(1.0, tick_dt / tau);
			}
			if (p->rest_c > 0) {
				double carry = p->carry_sm_c * pf_carryover_k(p->meat);
				if (carry > CARRY_LEARNED_MAX_C) carry = CARRY_LEARNED_MAX_C;
				double off = p->rest_c + PF_REST_MARGIN_C - carry;
				if (off > p->rest_c) off = p->rest_c;
				if (p->target_c > 0 && t >= p->target_c - CARRY_FREEZE_C && off > p->target_c) off = p->target_c;
				p->target_c = off;
			}
			/* Wired probes (no ambient sensor): if cooking stops while the meat is close to target
			 * (e.g. user pulled early at 120 F and shut down), start rest_watch so carryover learns. */
			if (!amb_ok && !cooking && p->carry_sm_c > 0.3 && t >= p->target_c - 15.0) {
				p->rest_watch = true; p->pull_c = t; p->pull_rate = rate_now;
				p->pull_predicted_c = p->carry_sm_c;
				p->rest_peak_c = t; p->rest_peak_t = now; p->rest_watch_t = now;
			}
		}
		/* the rest after a rest-to alert: a real rest peaks and falls away; a probe still climbing
		 * after half an hour stayed on the grill, and teaches nothing about resting */
		if (p->rest_watch) {
			if (t > p->rest_peak_c) { p->rest_peak_c = t; p->rest_peak_t = now; }
			/* A probe with an ambient sensor says outright when it is out of the meat: both of its
			 * tips are then in the same room air and read the same. The test is not that the two
			 * agree -- the ambient cools from the grill's heat to the room's once the meat is off,
			 * and passes through the meat's own temperature on the way -- but that the meat tip has
			 * come down to room air with it: the ambient under 40 C and the tip within 3 C of it.
			 * Resting meat is never there while the watch is on (it ends at the first fall from
			 * the peak, minutes in), and a rest in a warm cooler keeps the ambient above that. */
			if (amb_ok && amb < 40.0 && t <= amb + 3.0) {
				LOGI("notify", "%s reads the air its ambient sensor reads: the probe is out of the meat, nothing learned", p->label);
				p->rest_watch = false;
			} else if (p->rest_peak_c - t >= 1.1) {
				/* A probe pulled out of the meat reads the air within seconds, and the fall from its
				 * peak is the probe's, not the meat's. The tell is how fast it fell: a bare tip in
				 * room air gives up a degree in a second or two, where even a thin flank steak on a
				 * cold board gives up a few degrees a minute. Faster than six degrees C a minute
				 * (about eleven F) is air. */
				if ((p->rest_peak_c - t) / fmax(now - p->rest_peak_t, 1.0) < 0.1) {
					double predicted = p->pull_predicted_c, actual = p->rest_peak_c - p->pull_c;
					pf_carryover_learn(p->meat, predicted, actual);
				} else LOGI("notify", "%s fell straight off its peak: the probe came out, nothing learned", p->label);
				p->rest_watch = false;
			} else if (now - p->rest_watch_t > 1800) p->rest_watch = false;
		}
		if (p->target_c > 0 && !p->reached) {
			if (t >= p->target_c) {
				if (p->rest_c > 0 && !p->removed) {
					p->rest_watch = true; p->pull_c = t; p->pull_rate = rate_now;
					p->pull_predicted_c = p->carry_sm_c;   /* before the learned correction: that is what it corrects */
					p->rest_peak_c = t; p->rest_peak_t = now; p->rest_watch_t = now;
				}
				p->reached = true;
				p->eta_s = -1;
				if (p->after != PF_AFTER_NONE) { n->pending_action = p->after; p->after = PF_AFTER_NONE; }
			} else if (do_eta) recalc_eta(p, cook_c);
		}
		/* A step speaks once, going up, and only while there is a cook to speak about. It resets
		 * when the probe falls back below it by a couple of degrees, so a probe pulled out and put
		 * back does not re-announce, but a genuinely new cook does. */
		load_steps(p, units);
		const pf_notify_step *next_st = NULL;
		for (int k = 0; k < p->nsteps; k++) {
			pf_notify_step *st = &p->steps[k];
			if (!st->fired && cooking && t >= st->temp_c) {
				st->fired = true;
				pf_events_emit("Probe_Step", st->name, "%s: %s · %.0f%s", name, st->name, pf_from_c(t, units), u);
				/* the panel flashes the step itself -- Flip, Spritz, Wrap -- over the probe and its reading */
				pf_alarms_flash_probe_code("Probe_Step", p->label, name, st->name);
			} else if (st->fired && t < st->temp_c - pf_delta_to_c(2, units)) st->fired = false;
			if (!st->fired && (!next_st || st->temp_c < next_st->temp_c)) next_st = st;
		}
		if (next_st) pf_strlcpy(p->next_step, next_st->name, sizeof p->next_step);
		else { p->next_step[0] = 0; p->eta_step_s = -1; }
		if (p->limit_high_c > 0) {
			if (t > p->limit_high_c && !p->high_tripped) {
				p->high_tripped = true;
				pf_events_emit("Probe_Temp_Limit_Alarm", "High Temperature Alarm", "%s %.0f%s · Limit %.0f%s", name, pf_from_c(t, units), u, pf_from_c(p->limit_high_c, units), u);
				pf_alarms_flash_probe_code("Probe_Temp_Limit_Alarm", p->label, name, "HIGH");
			} else if (t <= p->limit_high_c - pf_delta_to_c(2, units)) p->high_tripped = false;
		}
		if (p->limit_low_c > 0 && cooking) {
			if (t < p->limit_low_c && !p->low_tripped) {
				p->low_tripped = true;
				pf_events_emit("Probe_Temp_Limit_Alarm", "Low Temperature Alarm", "%s %.0f%s · Limit %.0f%s", name, pf_from_c(t, units), u, pf_from_c(p->limit_low_c, units), u);
				pf_alarms_flash_probe_code("Probe_Temp_Limit_Alarm", p->label, name, "LOW");
			} else if (t >= p->limit_low_c + pf_delta_to_c(2, units)) p->low_tripped = false;
		}
	}

	if (n->timer.running && !n->timer.paused && now >= n->timer.end_t) {
		int after = n->timer.after;
		int mins = (int)(n->timer.duration / 60), secs = (int)n->timer.duration % 60;
		pf_events_emit("Timer_Expired", "Timer Complete", "%d:%02d%s", mins, secs, after_text(after));
		pf_alarms_flash_code("Timer_Expired", "TIMER");   /* the panel flashes it until somebody looks */
		pf_notify_timer_cancel(n);
		if (after != PF_AFTER_NONE) n->pending_action = after;
	}
}

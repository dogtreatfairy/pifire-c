#include "features/learning.h"
#include "features/weather.h"
#include "core/notify.h"
#include "core/db.h"
#include "core/log.h"
#include "core/settings.h"
#include "core/util.h"
#include "pifire/common.h"
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TAG "learning"
#define PRIOR_B 0.004        /* feed ratio per degree C of (setpoint - ambient), roughly 0.35 at 225F/70F */
#define PRIOR_A 0.0
/* Strength of the line's prior, in "virtual observations". It was 5 (ten points at full weight
 * against real ones that recency had already discounted), and on a grill with eleven cooks it still
 * pulled the slope 18% steeper than the cooks themselves said. */
#define RIDGE   1.0
#define MAX_OBS 2000

/* The feed-forward model: the heat the pit loses per degree of difference from the outside air,
 * as a feed ratio -- g = u / (setpoint - ambient) -- learned as a function of the set point.
 *
 * A cook at one outdoor temperature teaches every other, because the ambient is carried by the
 * physics rather than by the data: the grill at 225 F on a 60 F day and on a 20 F day loses heat
 * at the same rate per degree, and needs feed in proportion to the difference. What changes with
 * the set point (radiation grows with temperature) is learned from the set points actually cooked
 * at, each one counting for the ones near it: a kernel-weighted average in set point. Hold
 * observations and the loads measured by tuning runs are both points of that curve; a tune is a
 * designed measurement and counts for three. Far from anything measured, the grill's own average
 * applies; with nothing measured at all, the built-in prior does. */
#define LOSS_BW_C   25.0     /* how far a set point's evidence reaches, degrees C (one sigma) */
#define ANCHOR_W    3.0      /* a tuning run's measured load, in observations */
#define LOSS_PRIOR_W 1.0     /* the grill's overall average, as a pull towards it, in observations */
typedef struct { double sp, g, w; } loss_pt;
static loss_pt g_pts[MAX_OBS + PF_TUNE_ANCHORS];
static int g_npts;
static double g_g0mean;
static double g_gtotw;

/* Setpoint-dependent convective + Stefan-Boltzmann radiative barrel heat-loss shape factor,
 * normalized to 1.0 at 250 F (121.1 C) against 20 C reference air. Allows low-temp 225 F holds
 * to extrapolate high-temp 400-500 F holding fuel accurately before 400 F holds are observed,
 * without altering local kernel-weighted measurements or ambient scaling at any fixed setpoint. */
static double barrel_loss_shape(double setpoint_c)
{
	const double T_ref = 293.15;
	const double T_250 = 121.11 + 273.15;
	const double h_conv = 12.0;
	const double eps_sig = 0.78 * 5.670374e-8;
	double TK = pf_clamp(setpoint_c, 50.0, 320.0) + 273.15;
	double h_rad_0 = eps_sig * (T_250 * T_250 + T_ref * T_ref) * (T_250 + T_ref);
	double h_rad   = eps_sig * (TK * TK + T_ref * T_ref) * (TK + T_ref);
	return (h_conv + h_rad) / (h_conv + h_rad_0);
}

static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static pf_ff_fit g_fit;
static bool g_fit_dirty = true;
static pf_fopdt g_fopdt;
static pf_tune_anchor g_anchors[PF_TUNE_ANCHORS];
static unsigned g_at_gen;
static pf_autotune_result g_at;

static void anchors_save(void);
static bool heal_anchor_plant(pf_tune_anchor *a);
static void climbs_invalidate(void);

static void load_kv(void)
{
	char buf[512];
	climbs_invalidate();
	/* What is in memory afterwards is what is in THIS database, and nothing else. Loading on top of
	 * whatever happened to be here already meant a fresh database left the previous one's plant and
	 * anchors in place, because a missing row simply left the variable alone -- so a grill whose
	 * learning had been wiped went on predicting from the model it was supposed to have forgotten. */
	memset(&g_fopdt, 0, sizeof g_fopdt);
	memset(&g_at, 0, sizeof g_at);
	memset(g_anchors, 0, sizeof g_anchors);
	if (pf_db_kv_get("learning", "fopdt", buf, sizeof buf) == 0) {
		cJSON *j = cJSON_Parse(buf);
		g_fopdt.K = pf_json_num(j, "K", 0); g_fopdt.tau = pf_json_num(j, "tau", 0); g_fopdt.theta = pf_json_num(j, "theta", 0);
		g_fopdt.ts = pf_json_num(j, "ts", 0); g_fopdt.method = pf_json_int(j, "m", 1);
		g_fopdt.valid = g_fopdt.tau > 0;
		cJSON_Delete(j);
	}
	/* The library is read whole. It was read into the 512-byte buffer above, which holds one
	 * anchor with its plant and not two: the second set point of a profile tune pushed it past the
	 * limit, the truncated text parsed as nothing, and the next restart came up with an empty
	 * library while the database still held both -- which read as "the update cleared my tuning". */
	char *anchors_txt = pf_db_handle() ? pf_db_kv_get_dup("learning", "anchors") : NULL;
	if (anchors_txt) {
		cJSON *j = cJSON_Parse(anchors_txt), *it;
		free(anchors_txt);
		int i = 0;
		cJSON_ArrayForEach(it, j) {
			if (i >= PF_TUNE_ANCHORS) break;
			g_anchors[i].setpoint_c = pf_json_num(it, "sp", 0);
			g_anchors[i].Ku = pf_json_num(it, "Ku", 0);
			g_anchors[i].Pu = pf_json_num(it, "Pu", 0);
			g_anchors[i].PB_c = pf_json_num(it, "PB", 0);
			g_anchors[i].Ti = pf_json_num(it, "Ti", 0);
			g_anchors[i].Td = pf_json_num(it, "Td", 0);
			g_anchors[i].load = pf_json_num(it, "load", 0);
			g_anchors[i].K = pf_json_num(it, "K", 0);
			g_anchors[i].tau = pf_json_num(it, "tau", 0);
			g_anchors[i].theta = pf_json_num(it, "theta", 0);
			g_anchors[i].plant_src = pf_json_int(it, "psrc", PF_PLANT_FROM_CAPTURE);
			g_anchors[i].ts = pf_json_num(it, "ts", 0);
			g_anchors[i].ambient_c = pf_json_num(it, "amb", NAN);
			g_anchors[i].wind = pf_json_num(it, "wind", 0);
			g_anchors[i].runs = pf_json_int(it, "runs", 1);
			g_anchors[i].valid = g_anchors[i].PB_c > 0 && g_anchors[i].Ti > 0;
			i++;
		}
		cJSON_Delete(j);
	}
	if (pf_db_kv_get("learning", "autotune", buf, sizeof buf) == 0) {
		cJSON *j = cJSON_Parse(buf);
		g_at.Ku = pf_json_num(j, "Ku", 0); g_at.Pu = pf_json_num(j, "Pu", 0); g_at.PB_c = pf_json_num(j, "PB_c", 0);
		g_at.Ti = pf_json_num(j, "Ti", 0); g_at.Td = pf_json_num(j, "Td", 0); g_at.amplitude_c = pf_json_num(j, "amplitude_c", 0);
		g_at.ts = pf_json_num(j, "ts", 0); g_at.valid = g_at.Pu > 0;
		cJSON_Delete(j);
	}
}

void pf_learning_init(void)
{
	pf_db_exec("CREATE TABLE IF NOT EXISTS observations(id INTEGER PRIMARY KEY, ts REAL, controller TEXT, setpoint_c REAL, ambient_c REAL, u_mean REAL, pit_stdev REAL, pellet TEXT);");
	load_kv();
	/* An entry measured by a build that took its plant from the capture, or blended the two, is put
	 * right here rather than waiting for somebody to be asked for another hour-long run. */
	bool healed = false;
	for (int i = 0; i < PF_TUNE_ANCHORS; i++) healed |= heal_anchor_plant(&g_anchors[i]);
	if (healed) anchors_save();
	g_fit_dirty = true;
}

bool pf_learning_enabled(void) { return pf_set_bool("learning.enabled", true); }

/* Convective wind loss multiplier above a light breeze (8 km/h / 5 mph), capped at +18%.
 * Applied in pf_learning_uff() AND divided out in pf_learning_observe() so stored observations
 * always represent clean still-air heat loss -- zero double-counting on windy days, and a cook
 * on a windy day accurately teaches a calm day (and vice versa). */
static double wind_factor(void)
{
	pf_weather w;
	pf_weather_get(&w);
	if (w.valid && isfinite(w.wind_kmh) && w.wind_kmh > 8.0)
		return 1.0 + pf_clamp((w.wind_kmh - 8.0) * 0.004, 0.0, 0.18);
	return 1.0;
}

void pf_learning_observe(const char *controller, double setpoint_c, double ambient_c, double u_mean, double pit_stdev_c, const char *pellet)
{
	if (!pf_learning_enabled() || !pf_db_handle()) return;
	double wf = wind_factor();
	double u_still = u_mean / wf;
	sqlite3_stmt *st;
	if (sqlite3_prepare_v2(pf_db_handle(), "INSERT INTO observations(ts,controller,setpoint_c,ambient_c,u_mean,pit_stdev,pellet) VALUES(?,?,?,?,?,?,?)", -1, &st, NULL) != SQLITE_OK) return;
	sqlite3_bind_double(st, 1, pf_wall());
	sqlite3_bind_text(st, 2, controller, -1, SQLITE_TRANSIENT);
	sqlite3_bind_double(st, 3, setpoint_c);
	sqlite3_bind_double(st, 4, ambient_c);
	sqlite3_bind_double(st, 5, u_still);
	sqlite3_bind_double(st, 6, pit_stdev_c);
	sqlite3_bind_text(st, 7, pellet ? pellet : "", -1, SQLITE_TRANSIENT);
	sqlite3_step(st);
	sqlite3_finalize(st);
	pthread_mutex_lock(&g_mu);
	g_fit_dirty = true;
	pthread_mutex_unlock(&g_mu);
	LOGI(TAG, "observation: setpoint %.1f C ambient %.1f C u=%.3f (still-air %.3f, wind x%.2f)",
	     setpoint_c, ambient_c, u_mean, u_still, wf);
}

/* weighted ridge regression of u on dT with a prior, newest observations weigh most */
static void refit(void)
{
	/* The recency half-life divides, so a zero or a negative from a hand-edited settings file does
	 * not merely give a poor fit: it makes every weight NaN or makes older observations count for
	 * more than new ones, and the model then silently falls back to its prior for good. */
	double half = pf_set_num("learning.half_life_obs", 60);
	if (!(half >= 1)) half = 60;
	if (half < 5) half = 5;
	double sw = RIDGE, sx = 0, sy = RIDGE * PRIOR_A, sxx = 0, sxy = 0;
	/* prior: RIDGE virtual points at dT = 0 (a) plus RIDGE points expressing slope b */
	double xp = 100.0; /* a virtual point at dT=100 with u = a0 + b0*100 */
	sw += RIDGE; sx += RIDGE * xp; sy += RIDGE * (PRIOR_A + PRIOR_B * xp); sxx += RIDGE * xp * xp; sxy += RIDGE * xp * (PRIOR_A + PRIOR_B * xp);
	int n = 0;
	double ss = 0;
	g_npts = 0;
	sqlite3_stmt *st;
	if (sqlite3_prepare_v2(pf_db_handle(), "SELECT setpoint_c-ambient_c, u_mean, setpoint_c FROM observations ORDER BY id DESC LIMIT ?", -1, &st, NULL) == SQLITE_OK) {
		sqlite3_bind_int(st, 1, MAX_OBS);
		int rank = 0;
		while (sqlite3_step(st) == SQLITE_ROW) {
			double x = sqlite3_column_double(st, 0), y = sqlite3_column_double(st, 1);
			double w = pow(0.5, rank / half);
			sw += w; sx += w * x; sy += w * y; sxx += w * x * x; sxy += w * x * y;
			/* a point of the loss curve, when the difference is big enough to divide by */
			if (x > 15 && y > 0 && y < 1 && g_npts < MAX_OBS)
				g_pts[g_npts++] = (loss_pt){ sqlite3_column_double(st, 2), y / x, w };
			rank++; n++;
		}
		sqlite3_finalize(st);
	}
	for (int i = 0; i < PF_TUNE_ANCHORS; i++) {
		const pf_tune_anchor *a = &g_anchors[i];
		if (!a->valid || !(a->load > 0)) continue;
		double amb = (isnan(a->ambient_c) || a->ambient_c < -30 || a->ambient_c > 60) ? 20 : a->ambient_c;
		double dT = a->setpoint_c - amb;
		if (dT > 15) g_pts[g_npts++] = (loss_pt){ a->setpoint_c, a->load / dT, ANCHOR_W };
	}
	double gw = 0, gs0 = 0;
	for (int i = 0; i < g_npts; i++) {
		gw += g_pts[i].w;
		gs0 += g_pts[i].w * (g_pts[i].g / barrel_loss_shape(g_pts[i].sp));
	}
	g_g0mean = gw > 0 ? gs0 / gw : PRIOR_B;
	g_gtotw = gw;
	/* The determinant of a two-by-two normal-equation system, which is the weighted variance of x
	 * times the total weight. Observations clustered at one set point make it the difference of two
	 * nearly equal large numbers, so testing it against exactly zero is no test at all: it comes
	 * back at 1e-16, the slope divides by it and goes to infinity, and an infinite feed-forward
	 * reaches the cycle engine as a duty. Compare it against the scale of the numbers that made it,
	 * and fall back to the prior when the data cannot support a slope. */
	double det = sw * sxx - sx * sx;
	double scale = sw * sxx;
	double b = (scale > 0 && det > scale * 1e-9) ? (sw * sxy - sx * sy) / det : PRIOR_B;
	double a = sw > 0 ? (sy - b * sx) / sw : 0;
	if (!isfinite(b) || !isfinite(a)) { b = PRIOR_B; a = 0; }
	if (b < 0) { b = 0; a = sw > 0 ? sy / sw : 0; }
	/* residual rms over real observations */
	if (n && sqlite3_prepare_v2(pf_db_handle(), "SELECT setpoint_c-ambient_c, u_mean FROM observations ORDER BY id DESC LIMIT ?", -1, &st, NULL) == SQLITE_OK) {
		sqlite3_bind_int(st, 1, MAX_OBS);
		while (sqlite3_step(st) == SQLITE_ROW) { double e = sqlite3_column_double(st, 1) - (a + b * sqlite3_column_double(st, 0)); ss += e * e; }
		sqlite3_finalize(st);
	}
	g_fit.a = a; g_fit.b = b; g_fit.n = n; g_fit.rms = n ? sqrt(ss / n) : 0;
	g_fit_dirty = false;
}

pf_ff_fit pf_learning_fit(void)
{
	pthread_mutex_lock(&g_mu);
	if (g_fit_dirty && pf_db_handle()) refit();
	pf_ff_fit f = g_fit;
	pthread_mutex_unlock(&g_mu);
	return f;
}

/* The loss coefficient at a set point: the nearby points, each by its weight and its distance, and
 * the grill's own average as a gentle pull. `support` is how much measured evidence was near.
 * Caller holds the lock and has refitted. */
static double loss_at(double setpoint_c, double *support)
{
	double prior_g = (g_npts ? g_g0mean : PRIOR_B) * barrel_loss_shape(setpoint_c);
	double sw = LOSS_PRIOR_W, s = LOSS_PRIOR_W * prior_g, sup = 0;
	for (int i = 0; i < g_npts; i++) {
		double d = (setpoint_c - g_pts[i].sp) / LOSS_BW_C;
		double w = g_pts[i].w * exp(-0.5 * d * d);
		sw += w; s += w * g_pts[i].g; sup += w;
	}
	if (support) *support = sup;
	return s / sw;
}

/* the feed that holds a set point on a day, before any limits: the model's own answer */
static double uff_raw(double setpoint_c, double ambient_c)
{
	double dT = setpoint_c - ambient_c;
	if (dT < 0) dT = 0;
	if (!g_npts) return PRIOR_B * barrel_loss_shape(setpoint_c) * dT * 0.85;
	double sup;
	double g = loss_at(setpoint_c, &sup);
	double eff_sup = fmax(sup, fmin(2.5, 0.5 * g_gtotw));
	double trust = eff_sup / (eff_sup + 0.5);
	return g * dT * (0.85 + 0.15 * trust);
}

double pf_learning_uff(double setpoint_c, double ambient_c, double u_min, double u_max, int *n_out)
{
	pf_ff_fit f = pf_learning_fit();   /* refits the model when anything new has been learned */
	if (n_out) *n_out = f.n;
	if (isnan(ambient_c)) ambient_c = 20;
	pthread_mutex_lock(&g_mu);
	double u = uff_raw(setpoint_c, ambient_c);
	pthread_mutex_unlock(&g_mu);
	u *= wind_factor();
	return pf_clamp(u, u_min, fmax(u_min, u_max - 0.15));
}

double pf_learning_hold_gain(double setpoint_c, double min_support)
{
	pf_learning_fit();
	pthread_mutex_lock(&g_mu);
	double sup = 0, g = g_npts ? loss_at(setpoint_c, &sup) : 0;
	pthread_mutex_unlock(&g_mu);
	return g > 1e-5 && sup >= min_support ? 1.0 / g : 0;
}

void pf_learning_store_fopdt(double K, double tau, double theta)
{
	pthread_mutex_lock(&g_mu);
	/* Blend with the previous estimate so one odd capture does not dominate -- but only when the
	 * previous estimate was measured the same way. The two-point 28/63 fit that came before took
	 * the set point as the step's final value, which it is not, and on a real grill it returned a
	 * time constant of 534 s where that grill's own cooks fit 930 to 1110 s. Averaging a proper
	 * least-squares fit with a number from the broken method halves how much of the measurement
	 * arrives and leaves the stale figure in the model for cooks afterwards. A fit from a newer
	 * method replaces outright; two fits from the same method still average. */
	if (g_fopdt.valid && g_fopdt.method >= PF_FOPDT_METHOD) {
		K = 0.5 * (K + g_fopdt.K); tau = 0.5 * (tau + g_fopdt.tau); theta = 0.5 * (theta + g_fopdt.theta);
	} else if (g_fopdt.valid) {
		LOGI(TAG, "replacing the stored plant (K=%.0f tau=%.0f theta=%.0f) outright: it was fitted by an older method",
		     g_fopdt.K, g_fopdt.tau, g_fopdt.theta);
	}
	g_fopdt.K = K; g_fopdt.tau = tau; g_fopdt.theta = theta; g_fopdt.ts = pf_wall(); g_fopdt.valid = true;
	g_fopdt.method = PF_FOPDT_METHOD;
	char buf[160];
	snprintf(buf, sizeof buf, "{\"K\":%.4f,\"tau\":%.1f,\"theta\":%.1f,\"ts\":%.0f,\"m\":%d}", K, tau, theta, g_fopdt.ts, PF_FOPDT_METHOD);
	if (pf_db_handle()) pf_db_kv_put("learning", "fopdt", buf);
	pthread_mutex_unlock(&g_mu);
	LOGI(TAG, "plant estimate: K=%.3f C per unit feed, tau=%.0f s, theta=%.0f s", K, tau, theta);
}

pf_fopdt pf_learning_fopdt(void) { pthread_mutex_lock(&g_mu); pf_fopdt f = g_fopdt; pthread_mutex_unlock(&g_mu); return f; }

void pf_learning_store_autotune(const pf_autotune_result *r)
{
	pthread_mutex_lock(&g_mu);
	g_at = *r;
	g_at.ts = pf_wall();
	g_at.valid = r->Pu > 0;
	char buf[256];
	snprintf(buf, sizeof buf, "{\"Ku\":%.5f,\"Pu\":%.1f,\"PB_c\":%.2f,\"Ti\":%.1f,\"Td\":%.1f,\"amplitude_c\":%.2f,\"ts\":%.0f}", g_at.Ku, g_at.Pu, g_at.PB_c, g_at.Ti, g_at.Td, g_at.amplitude_c, g_at.ts);
	g_at_gen++;
	if (pf_db_handle()) pf_db_kv_put("learning", "autotune", buf);
	pthread_mutex_unlock(&g_mu);
}


/* ---------------- gain schedule ---------------- */

/* caller holds g_mu */
static void anchors_save(void)
{
	g_fit_dirty = true;   /* a tune's load is a point of the feed-forward model */
	cJSON *arr = cJSON_CreateArray();
	for (int i = 0; i < PF_TUNE_ANCHORS; i++) {
		if (!g_anchors[i].valid) continue;
		cJSON *o = cJSON_CreateObject();
		cJSON_AddNumberToObject(o, "sp", g_anchors[i].setpoint_c);
		cJSON_AddNumberToObject(o, "Ku", g_anchors[i].Ku);
		cJSON_AddNumberToObject(o, "Pu", g_anchors[i].Pu);
		cJSON_AddNumberToObject(o, "PB", g_anchors[i].PB_c);
		cJSON_AddNumberToObject(o, "Ti", g_anchors[i].Ti);
		cJSON_AddNumberToObject(o, "Td", g_anchors[i].Td);
		if (g_anchors[i].load > 0) cJSON_AddNumberToObject(o, "load", g_anchors[i].load);
		if (g_anchors[i].K > 0) {
			cJSON_AddNumberToObject(o, "K", g_anchors[i].K);
			cJSON_AddNumberToObject(o, "tau", g_anchors[i].tau);
			cJSON_AddNumberToObject(o, "theta", g_anchors[i].theta);
			cJSON_AddNumberToObject(o, "psrc", g_anchors[i].plant_src);
		}
		cJSON_AddNumberToObject(o, "ts", g_anchors[i].ts);
		cJSON_AddNumberToObject(o, "runs", g_anchors[i].runs);
		if (!isnan(g_anchors[i].ambient_c)) cJSON_AddNumberToObject(o, "amb", g_anchors[i].ambient_c);
		cJSON_AddNumberToObject(o, "wind", g_anchors[i].wind);
		cJSON_AddItemToArray(arr, o);
	}
	char *txt = cJSON_PrintUnformatted(arr);
	cJSON_Delete(arr);
	if (txt && pf_db_handle()) pf_db_kv_put("learning", "anchors", txt);
	free(txt);
}

/* A plant measured at a set point the library has no entry for yet.
 *
 * During a tuning run the step INTO a set point happens before the relay measures the band there,
 * so the model is always ready before the entry it belongs to exists. Dropping it on the floor for
 * that reason meant a full profile -- the one run whose whole job is to measure the grill at each
 * temperature -- produced no models at all. It waits here instead until the anchor appears. */
static struct { double setpoint_c, K, tau, theta; bool valid; } g_pending_plant;

/* Called with g_mu held. */
/* The plant a relay result implies, given a time constant. The relay fixes the point where the
 * phase reaches -pi; tau is the one thing it cannot see, and the capture measures that. */
static void plant_from_relay(double Ku, double Pu, double tau, double *K, double *theta)
{
	double wu = 2.0 * M_PI / Pu;
	if (theta) *theta = (M_PI - atan(wu * tau)) / wu;
	if (K) *K = sqrt(1.0 + wu * tau * wu * tau) / Ku;
}

/* An anchor that already holds a relay measurement holds everything needed to work its plant out,
 * so one whose plant came from a capture -- or from a build that blended the two -- can be put
 * right where it stands, without waiting for another hour-long run to be asked for. */
static bool heal_anchor_plant(pf_tune_anchor *a)
{
	if (!a->valid || a->plant_src == PF_PLANT_FROM_RELAY) return false;
	if (!(a->Ku > 0) || !(a->Pu > 0) || !(a->tau > 0)) return false;
	double K = 0, theta = 0;
	plant_from_relay(a->Ku, a->Pu, a->tau, &K, &theta);
	if (!(K > 0) || !(theta > 0)) return false;
	LOGI(TAG, "%.0f C: plant recomputed from the relay this entry already holds -- K %.0f (was %.0f), dead time %.0f s (was %.0f)",
	     a->setpoint_c, K, a->K, theta, a->theta);
	a->K = K; a->theta = theta; a->plant_src = PF_PLANT_FROM_RELAY;
	return true;
}

static void anchor_take_plant(pf_tune_anchor *a, double K, double tau, double theta, int src)
{
	/* Two measurements of the same grill average; two measurements of different quality do not.
	 *
	 * A relay is a designed experiment that locates the critical point exactly. A capture is a fit
	 * to whatever the cook happened to do, and it trades dead time against time constant freely --
	 * on this grill it returned 15 s where the relay beside it said 104. Averaging those gave 78,
	 * and since the prediction scales as K*theta/tau it left the loop predicting three quarters of
	 * what the measurement says: the first tune after the relay fix still overshot 11 F where it
	 * should manage five. So a relay result REPLACES a capture's guess outright, a capture never
	 * dilutes a relay result, and only two of a kind are averaged -- which is the same rule the
	 * stored plant already follows for the fit that superseded the two-point method. */
	if (a->K > 0 && src == PF_PLANT_FROM_CAPTURE && a->plant_src == PF_PLANT_FROM_RELAY) return;
	bool replace = a->K <= 0 || (src == PF_PLANT_FROM_RELAY && a->plant_src != PF_PLANT_FROM_RELAY);
	double w = replace ? 1.0 : fmax(1.0 / (a->runs > 0 ? a->runs : 1), 0.25);
	a->plant_src = src;
	a->K += (K - a->K) * w;
	a->tau += (tau - a->tau) * w;
	a->theta += (theta - a->theta) * w;
	LOGI(TAG, "%.0f C: plant %.0f C per unit feed, time constant %.0f s, dead time %.0f s",
	     a->setpoint_c, a->K, a->tau, a->theta);
}

void pf_learning_store_anchor(double setpoint_c, const pf_autotune_result *r, double ambient_c, double wind)
{
	if (!r || r->PB_c <= 0 || r->Ti <= 0) return;
	pthread_mutex_lock(&g_mu);
	/* one entry per set point: a repeat measurement replaces the nearest within 5 C */
	int slot = -1;
	for (int i = 0; i < PF_TUNE_ANCHORS; i++)
		if (g_anchors[i].valid && fabs(g_anchors[i].setpoint_c - setpoint_c) < 5) { slot = i; break; }
	if (slot < 0) for (int i = 0; i < PF_TUNE_ANCHORS; i++) if (!g_anchors[i].valid) { slot = i; break; }
	if (slot < 0) {
		/* Full. Give up the least useful entry, not the furthest one: an anchor sitting close to a
		 * neighbour is nearly free to lose, because the interpolation between the two either side
		 * will land near where it was, while the entry at the end of the range is the only thing
		 * describing the grill out there. Among equally redundant ones, the shallowest goes --
		 * fewest runs behind it. */
		double least = HUGE_VAL;
		slot = 0;
		for (int i = 0; i < PF_TUNE_ANCHORS; i++) {
			double nearest = 1e9;
			for (int j = 0; j < PF_TUNE_ANCHORS; j++) {
				if (j == i || !g_anchors[j].valid) continue;
				double d = fabs(g_anchors[i].setpoint_c - g_anchors[j].setpoint_c);
				if (d < nearest) nearest = d;
			}
			/* worth = how alone it is, weighted by how well measured it is */
			double worth = nearest * (1.0 + 0.25 * (g_anchors[i].runs > 4 ? 4 : g_anchors[i].runs));
			if (worth < least) { least = worth; slot = i; }
		}
		LOGW(TAG, "the tuning library is full; %.0f C makes way for %.0f C",
		     g_anchors[slot].setpoint_c, setpoint_c);
	}
	pf_tune_anchor *a = &g_anchors[slot];
	/* How far a new measurement moves an entry that already exists. The first repeat moves it
	 * half way, the next a third, and from the fourth onwards a quarter -- successive runs average
	 * out the noise of any one afternoon. The floor is deliberate: a grill that has been
	 * re-gasketed, or is burning a different pellet, has genuinely changed, and a library that
	 * kept averaging in years of old evidence could never follow it. */
	double w = a->valid && fabs(a->setpoint_c - setpoint_c) < 5 ? fmax(1.0 / (a->runs + 1), 0.25) : 1.0;
	if (w >= 1.0) {
		a->Ku = r->Ku; a->Pu = r->Pu; a->PB_c = r->PB_c; a->Ti = r->Ti; a->Td = r->Td;
		a->load = r->load;
		a->runs = 1;
	} else {
		a->Ku += (r->Ku - a->Ku) * w;
		a->Pu += (r->Pu - a->Pu) * w;
		a->PB_c += (r->PB_c - a->PB_c) * w;
		a->Ti += (r->Ti - a->Ti) * w;
		a->Td += (r->Td - a->Td) * w;
		if (r->load > 0) a->load = a->load > 0 ? a->load + (r->load - a->load) * w : r->load;
		a->runs++;
		LOGI(TAG, "refined %.0f C with run %d (weight %.2f): PB %.1f C, Ti %.0f s, Td %.0f s",
		     setpoint_c, a->runs, w, a->PB_c, a->Ti, a->Td);
	}
	/* The conditions describe the most recent evidence, not an average of weather. */
	a->setpoint_c = setpoint_c;
	a->ts = pf_wall();
	a->ambient_c = ambient_c;
	a->wind = wind;
	a->valid = true;
	/* The plant for this set point, from the two measurements that are each good at one half of it.
	 *
	 * The relay is a designed experiment and it locates one point of the grill's frequency response
	 * exactly: the frequency where the phase reaches -pi, and the gain there. For a first-order plant
	 * with a dead time that fixes the dead time and the static gain outright, given the time
	 * constant -- which is the one thing a relay cannot see, because it never waits for the pit to
	 * finish arriving anywhere. The step into the set point is what measures that.
	 *
	 *     w = 2*pi/Pu      theta = (pi - atan(w*tau)) / w      K = sqrt(1 + (w*tau)^2) / Ku
	 *
	 * Taking the whole plant from the step fit instead was leaving the prediction far weaker than
	 * the grill needs. On this grill's own baseline run the step fit returned theta = 15 s and
	 * K = 466 C per unit feed where the relay beside it says 97 s and 336 -- and the second pair is
	 * what four of that grill's real cooks fit (70-80 s, 313-348). The Smith prediction scales as
	 * K*theta/tau, so the difference is a prediction about five times too small: the loop would have
	 * gone on feeding through the dead time and sailed past the set point, which is the whole fault
	 * the prediction exists to stop.
	 *
	 * Note theta always lands between Pu/4 and Pu/2, whatever tau is, because atan is bounded. The
	 * relay therefore brackets the dead time on its own, and a bad tau can only move it inside that
	 * bracket -- which is a far better failure than a grid search sliding to the end of its range. */
	double tau_src = g_pending_plant.valid && fabs(g_pending_plant.setpoint_c - setpoint_c) < 5
	               ? g_pending_plant.tau : a->tau > 0 ? a->tau : g_fopdt.valid ? g_fopdt.tau : 0;
	/* The static gain, measured rather than inferred. Two settled holds are a step test of the
	 * one thing a relay cannot see: the pit sat at 121 C on 0.255 duty and at 177 C on 0.36, so
	 * the grill gives (177-121)/(0.36-0.255) degrees per unit of feed, full stop. One hold gives
	 * the same through ambient, less exactly, because the loss curve is not quite a line. With K
	 * known the relay's point on the frequency response fixes the time constant and the dead time
	 * outright, and the step capture's own time constant becomes what it should be -- a check.
	 * Working the other way round, from the capture's tau to a K, made the model's gain depend on
	 * the least certain number in the room. */
	double K_static = 0;
	const char *k_how = "";
	{
		const pf_tune_anchor *best = NULL;
		for (int i = 0; i < PF_TUNE_ANCHORS; i++) {
			const pf_tune_anchor *o = &g_anchors[i];
			if (!o->valid || o == a || o->load <= 0 || fabs(o->setpoint_c - setpoint_c) < 30) continue;
			if (!best || fabs(o->setpoint_c - setpoint_c) < fabs(best->setpoint_c - setpoint_c)) best = o;
		}
		if (best && r->load > 0 && fabs(r->load - best->load) > 0.03) {
			/* the rise above the air each was measured in, not the set points alone: a hold measured
			 * on a 77 F day against one on a 41 F day is a different pair of temperature rises from
			 * the same two set points, and ignoring it put the gain a quarter low */
			double rise = setpoint_c - best->setpoint_c;
			if (isfinite(ambient_c) && isfinite(best->ambient_c)) rise -= ambient_c - best->ambient_c;
			K_static = rise / (r->load - best->load);
			k_how = "the two settled holds";
		} else if (r->load > 0 && !isnan(ambient_c) && setpoint_c - ambient_c > 40) {
			K_static = (setpoint_c - ambient_c) / r->load;
			k_how = "the settled hold through ambient";
		}
		if (!(K_static > 80 && K_static < 3000)) K_static = 0;
	}
	if (r->Ku > 0 && r->Pu > 0 && K_static > 0) {
		double tau = 0, theta = 0;
		if (pf_plant_from_relay(r->Ku, r->Pu, K_static, &tau, &theta) && tau > 30 && tau < 7200) {
			LOGI(TAG, "%.0f C: plant from the holds and the relay -- K %.0f C per unit feed (%s), time constant %.0f s, dead time %.0f s%s",
			     setpoint_c, K_static, k_how, tau, theta,
			     tau_src > 0 ? "" : "");
			if (tau_src > 0) LOGI(TAG, "%.0f C: the step capture's time constant was %.0f s against the relay's %.0f", setpoint_c, tau_src, tau);
			anchor_take_plant(a, K_static, tau, theta, PF_PLANT_FROM_RELAY);
			g_pending_plant.valid = false;
			goto filed;
		}
		LOGW(TAG, "%.0f C: K %.0f and Ku %.4f do not describe a first-order plant (K*Ku %.2f); falling back to the capture's time constant",
		     setpoint_c, K_static, r->Ku, K_static * r->Ku);
	}
	if (r->Ku > 0 && r->Pu > 0 && tau_src > 0) {
		double theta = 0, K = 0;
		plant_from_relay(r->Ku, r->Pu, tau_src, &K, &theta);
		LOGI(TAG, "%.0f C: plant from the relay -- K %.0f C per unit feed, dead time %.0f s (time constant %.0f s from the capture)",
		     setpoint_c, K, theta, tau_src);
		anchor_take_plant(a, K, tau_src, theta, PF_PLANT_FROM_RELAY);
		g_pending_plant.valid = false;
	} else if (g_pending_plant.valid && fabs(g_pending_plant.setpoint_c - setpoint_c) < 5) {
		/* no usable relay result: the step fit is all there is */
		anchor_take_plant(a, g_pending_plant.K, g_pending_plant.tau, g_pending_plant.theta, PF_PLANT_FROM_CAPTURE);
		g_pending_plant.valid = false;
	}
filed:
	anchors_save();
	pthread_mutex_unlock(&g_mu);
}

double pf_learning_anchor_load(double setpoint_c)
{
	double load = 0;
	pthread_mutex_lock(&g_mu);
	for (int i = 0; i < PF_TUNE_ANCHORS; i++)
		if (g_anchors[i].valid && fabs(g_anchors[i].setpoint_c - setpoint_c) < 5) { load = g_anchors[i].load; break; }
	pthread_mutex_unlock(&g_mu);
	return load;
}

int pf_learning_remove_anchor(double setpoint_c)
{
	pthread_mutex_lock(&g_mu);
	int slot = -1;
	for (int i = 0; i < PF_TUNE_ANCHORS; i++)
		if (g_anchors[i].valid && fabs(g_anchors[i].setpoint_c - setpoint_c) < 5) { slot = i; break; }
	if (slot >= 0) { memset(&g_anchors[slot], 0, sizeof g_anchors[slot]); anchors_save(); }
	pthread_mutex_unlock(&g_mu);
	if (slot >= 0) LOGI(TAG, "removed the %.0f C entry from the tuning library", setpoint_c);
	return slot >= 0 ? 0 : -1;
}

void pf_learning_put_anchor(const pf_tune_anchor *in)
{
	if (!in || !in->valid || in->PB_c <= 0 || in->Ti <= 0) return;
	pthread_mutex_lock(&g_mu);
	int slot = -1;
	for (int i = 0; i < PF_TUNE_ANCHORS; i++)
		if (g_anchors[i].valid && fabs(g_anchors[i].setpoint_c - in->setpoint_c) < 5) { slot = i; break; }
	if (slot < 0) for (int i = 0; i < PF_TUNE_ANCHORS; i++) if (!g_anchors[i].valid) { slot = i; break; }
	if (slot >= 0) { g_anchors[slot] = *in; g_anchors[slot].valid = true; anchors_save(); }
	pthread_mutex_unlock(&g_mu);
}

void pf_learning_store_anchor_plant(double setpoint_c, double K, double tau, double theta)
{
	if (!(K > 0) || !(tau > 0)) return;
	pthread_mutex_lock(&g_mu);
	bool filed = false;
	for (int i = 0; i < PF_TUNE_ANCHORS; i++) {
		pf_tune_anchor *a = &g_anchors[i];
		if (!a->valid || fabs(a->setpoint_c - setpoint_c) >= 5) continue;
		anchor_take_plant(a, K, tau, theta, PF_PLANT_FROM_CAPTURE);
		anchors_save();
		filed = true;
		break;
	}
	if (!filed) {
		g_pending_plant.setpoint_c = setpoint_c; g_pending_plant.K = K;
		g_pending_plant.tau = tau; g_pending_plant.theta = theta; g_pending_plant.valid = true;
	}
	pthread_mutex_unlock(&g_mu);
}

bool pf_learning_plant(double setpoint_c, double *K, double *tau, double *theta)
{
	pthread_mutex_lock(&g_mu);
	const pf_tune_anchor *lo = NULL, *hi = NULL;
	for (int i = 0; i < PF_TUNE_ANCHORS; i++) {
		const pf_tune_anchor *a = &g_anchors[i];
		if (!a->valid || !(a->K > 0) || !(a->tau > 0)) continue;
		if (a->setpoint_c <= setpoint_c && (!lo || a->setpoint_c > lo->setpoint_c)) lo = a;
		if (a->setpoint_c >= setpoint_c && (!hi || a->setpoint_c < hi->setpoint_c)) hi = a;
	}
	const pf_tune_anchor *one = lo ? lo : hi;
	bool ok = one != NULL;
	if (ok) {
		double f = lo && hi && hi->setpoint_c > lo->setpoint_c
		         ? (setpoint_c - lo->setpoint_c) / (hi->setpoint_c - lo->setpoint_c) : -1;
		if (f >= 0) {
			if (K) *K = lo->K + f * (hi->K - lo->K);
			if (tau) *tau = lo->tau + f * (hi->tau - lo->tau);
			if (theta) *theta = lo->theta + f * (hi->theta - lo->theta);
		} else {
			if (K) *K = one->K;
			if (tau) *tau = one->tau;
			if (theta) *theta = one->theta;
		}
	}
	pthread_mutex_unlock(&g_mu);
	if (!ok) {
		/* Nothing in the library yet: the last rise from cold is the whole of what is known -- as
		 * long as it was fitted by a method still in use. A model left behind by the two-point fit
		 * has a known, one-directional error in it (gain understated, time constant roughly
		 * halved), and the prediction is built on the model, so the controller's own prior is the
		 * better answer until a proper capture replaces it. A measurement with a known bias is not
		 * evidence. It stays on record and on the learning page; it just does not drive the loop. */
		pf_fopdt p = pf_learning_fopdt();
		if (!p.valid || p.method < PF_FOPDT_METHOD) return false;
		if (K) *K = p.K;
		if (tau) *tau = p.tau;
		if (theta) *theta = p.theta;
		ok = true;
	}
	return ok;
}

/* An estimate of the climb, from the two things the grill teaches itself.
 *
 * The feed-forward fit says what duty holds what temperature -- u = a + b*(setpoint - ambient) --
 * and read backwards it says the opposite: the temperature that a given duty would eventually hold
 * is ambient + (u - a)/b. At full feed that is where the pit is heading, and the plant model says
 * how fast it gets there and how long before it starts.
 *
 *     T_inf = ambient + (u_max - a) / b
 *     t     = theta + tau * ln((T_inf - T0) / (T_inf - T1))
 *
 * Both halves improve with every cook, which is why the answer gets better: the feed-forward fit
 * gains an observation every five minutes of steady holding, and the plant is re-measured on every
 * step between set points. Before either exists there is nothing honest to say, so it says nothing
 * rather than inventing a number. */
double pf_learning_time_to(double from_c, double to_c, double ambient_c, double u_max)
{
	if (!(to_c > from_c)) return -1;                  /* cooling is not a climb the fire controls */
	double K = 0, tau = 0, theta = 0;
	if (!pf_learning_plant(to_c, &K, &tau, &theta) || !(tau > 0)) return -1;
	pf_ff_fit f = pf_learning_fit();
	if (f.n < 3 || !(f.b > 1e-6)) return -1;          /* no idea yet what duty holds what */
	if (!(u_max > 0)) u_max = 0.9;
	double t_inf = ambient_c + (u_max - f.a) / f.b;
	/* The pit has to be heading somewhere past where it is going, or the sum says nothing: a grill
	 * that cannot reach the temperature asked for has no time to give. */
	if (!(t_inf > to_c + 1.0) || !(t_inf > from_c)) return -1;
	double t = theta + tau * log((t_inf - from_c) / (t_inf - to_c));
	return (t > 0 && t < 24 * 3600 && isfinite(t)) ? t : -1;
}

/* Why the old estimate jumped about: it was "the time from a standing start, if we began now",
 * asked again every second. The dead time was added afresh each time, so the number never came
 * down while the fire was catching; the ceiling came from the feed-forward fit, a line through a
 * handful of noisy holds that moved every five minutes; and the pit's own noise went straight
 * into a logarithm whose argument is small near the end. And it ignored the controller entirely,
 * as though the climb were a step at full feed -- when in fact the controller cuts the feed hard
 * as soon as the pit moves (the derivative term, and its prediction of the heat already committed
 * during the dead time) and closes the last band slowly. On the 250 -> 300 F step this was checked
 * against, the feed was at 0.9 for ninety seconds and around 0.4 for the remaining six minutes.
 *
 * This one runs the climb the tuning describes and reads the countdown off it. From the pit at
 * the step, the anchor's plant (gain, time constant, dead time) is driven by the adaptive
 * controller's own law -- feed-forward for the set point, the proportional band, the filtered
 * derivative, and the same model of heat on its way that the controller uses to hold back -- until
 * the modelled pit is within a degree of the set point. That gives one curve for the whole climb.
 * The number shown is the time left on that curve from the point on it the real pit has reached,
 * re-paced by how long the real climb has taken to get there against how long the curve says it
 * should have: a grill running ahead of or behind its model on the day is followed rather than
 * argued with, and because the pace is taken over the whole climb rather than the last minute,
 * a surge in the fire does not swing it. The pit's noise moves the answer by a few seconds. While
 * nothing has happened yet -- the dead time, the fire catching -- the countdown is the elapsed
 * time taken off the modelled dead time, and no further: it does not keep promising an arrival the
 * pit is not moving toward. */
#define PF_CLIMB_HIST_MAX 32
typedef struct {
	double t0_c, to_c, amb_c, dur_s, ts;
	bool from_startup;
} pf_climb_rec;

static pf_climb_rec g_climbs[PF_CLIMB_HIST_MAX];
static int g_nclimbs;
static bool g_climbs_loaded;

typedef struct {
	double t0_c;
	double amb_c;
	double dur_s;
	double ts;
} pf_startup_rec;

static pf_startup_rec g_startups[PF_CLIMB_HIST_MAX];
static int g_nstartups;
static bool g_startups_loaded;

static void climbs_invalidate(void)
{
	g_nclimbs = 0;
	g_climbs_loaded = false;
	g_nstartups = 0;
	g_startups_loaded = false;
}

static void startups_load_locked(void)
{
	if (g_startups_loaded) return;
	g_startups_loaded = true;
	g_nstartups = 0;
	if (!pf_db_handle()) return;
	char buf[4096];
	if (pf_db_kv_get("learning", "startups", buf, sizeof buf) != 0) return;
	cJSON *arr = cJSON_Parse(buf), *it;
	if (!cJSON_IsArray(arr)) { cJSON_Delete(arr); return; }
	cJSON_ArrayForEach(it, arr) {
		if (g_nstartups >= PF_CLIMB_HIST_MAX) break;
		pf_startup_rec r = {
			.t0_c = pf_json_num(it, "t0", NAN),
			.amb_c = pf_json_num(it, "amb", NAN),
			.dur_s = pf_json_num(it, "dur", 0),
			.ts = pf_json_num(it, "ts", 0),
		};
		if (isfinite(r.t0_c) && isfinite(r.amb_c) && r.dur_s >= 30.0 && r.dur_s <= 1200.0)
			g_startups[g_nstartups++] = r;
	}
	cJSON_Delete(arr);
}

static void startups_save_locked(void)
{
	if (!pf_db_handle()) return;
	cJSON *arr = cJSON_CreateArray();
	for (int i = 0; i < g_nstartups; i++) {
		cJSON *o = cJSON_CreateObject();
		cJSON_AddNumberToObject(o, "t0", round(g_startups[i].t0_c * 10.0) / 10.0);
		cJSON_AddNumberToObject(o, "amb", round(g_startups[i].amb_c * 10.0) / 10.0);
		cJSON_AddNumberToObject(o, "dur", round(g_startups[i].dur_s));
		cJSON_AddNumberToObject(o, "ts", round(g_startups[i].ts));
		cJSON_AddItemToArray(arr, o);
	}
	char *txt = cJSON_PrintUnformatted(arr);
	cJSON_Delete(arr);
	if (txt) { pf_db_kv_put("learning", "startups", txt); free(txt); }
}

void pf_learning_record_startup(double t0_c, double ambient_c, double elapsed_s)
{
	if (!isfinite(t0_c) || !isfinite(elapsed_s)) return;
	if (elapsed_s < 30.0 || elapsed_s > 1200.0) return;
	double amb = isfinite(ambient_c) ? ambient_c : 20.0;
	pthread_mutex_lock(&g_mu);
	startups_load_locked();
	if (g_nstartups >= PF_CLIMB_HIST_MAX) {
		memmove(&g_startups[0], &g_startups[1], sizeof g_startups[0] * (PF_CLIMB_HIST_MAX - 1));
		g_nstartups = PF_CLIMB_HIST_MAX - 1;
	}
	g_startups[g_nstartups++] = (pf_startup_rec){
		.t0_c = t0_c, .amb_c = amb, .dur_s = elapsed_s, .ts = pf_wall(),
	};
	startups_save_locked();
	pthread_mutex_unlock(&g_mu);
	LOGI(TAG, "recorded startup from %.0f C at ambient %.0f C: %.0f s (%.1f min)",
	     t0_c, amb, elapsed_s, elapsed_s / 60.0);
}

double pf_learning_startup_eta(double t0_c, double ambient_c, double fallback_s)
{
	double fb = fallback_s > 0 ? fallback_s : 240.0;
	if (!isfinite(t0_c)) return fb;
	double amb = isfinite(ambient_c) ? ambient_c : 20.0;
	pthread_mutex_lock(&g_mu);
	startups_load_locked();
	double wsum = 0, vsum = 0;
	for (int i = 0; i < g_nstartups; i++) {
		const pf_startup_rec *r = &g_startups[i];
		double da = (amb - r->amb_c) / 10.0;      /* 10 C ambient similarity */
		double ds = (t0_c - r->t0_c) / 15.0;      /* 15 C starting pit temp similarity */
		double w = exp(-0.5 * (da * da + ds * ds));
		w *= 0.7 + 0.3 * ((double)(i + 1) / (double)g_nstartups);
		if (w < 0.05) continue;
		wsum += w;
		vsum += w * r->dur_s;
	}
	pthread_mutex_unlock(&g_mu);
	if (wsum < 0.15) return fb;
	return vsum / wsum;
}

int pf_learning_remove_startup(int index)
{
	pthread_mutex_lock(&g_mu);
	startups_load_locked();
	if (index < 0 || index >= g_nstartups) { pthread_mutex_unlock(&g_mu); return -1; }
	if (index < g_nstartups - 1)
		memmove(&g_startups[index], &g_startups[index + 1], sizeof g_startups[0] * (g_nstartups - 1 - index));
	g_nstartups--;
	startups_save_locked();
	pthread_mutex_unlock(&g_mu);
	return 0;
}

static void climbs_load_locked(void)
{
	if (g_climbs_loaded) return;
	g_climbs_loaded = true;
	g_nclimbs = 0;
	if (!pf_db_handle()) return;
	char buf[4096];
	if (pf_db_kv_get("learning", "climbs", buf, sizeof buf) != 0) return;
	cJSON *arr = cJSON_Parse(buf), *it;
	if (!cJSON_IsArray(arr)) { cJSON_Delete(arr); return; }
	cJSON_ArrayForEach(it, arr) {
		if (g_nclimbs >= PF_CLIMB_HIST_MAX) break;
		pf_climb_rec r = {
			.t0_c = pf_json_num(it, "t0", NAN),
			.to_c = pf_json_num(it, "to", NAN),
			.amb_c = pf_json_num(it, "amb", NAN),
			.dur_s = pf_json_num(it, "dur", 0),
			.ts = pf_json_num(it, "ts", 0),
			.from_startup = pf_json_bool(it, "su", false),
		};
		if (isfinite(r.t0_c) && isfinite(r.to_c) && isfinite(r.amb_c) && r.dur_s >= 60.0 && r.to_c > r.t0_c + 5.0)
			g_climbs[g_nclimbs++] = r;
	}
	cJSON_Delete(arr);
}

static void climbs_save_locked(void)
{
	if (!pf_db_handle()) return;
	cJSON *arr = cJSON_CreateArray();
	for (int i = 0; i < g_nclimbs; i++) {
		cJSON *o = cJSON_CreateObject();
		cJSON_AddNumberToObject(o, "t0", round(g_climbs[i].t0_c * 10.0) / 10.0);
		cJSON_AddNumberToObject(o, "to", round(g_climbs[i].to_c * 10.0) / 10.0);
		cJSON_AddNumberToObject(o, "amb", round(g_climbs[i].amb_c * 10.0) / 10.0);
		cJSON_AddNumberToObject(o, "dur", round(g_climbs[i].dur_s));
		cJSON_AddNumberToObject(o, "ts", round(g_climbs[i].ts));
		if (g_climbs[i].from_startup) cJSON_AddBoolToObject(o, "su", true);
		cJSON_AddItemToArray(arr, o);
	}
	char *txt = cJSON_PrintUnformatted(arr);
	cJSON_Delete(arr);
	if (txt) { pf_db_kv_put("learning", "climbs", txt); free(txt); }
}

int pf_learning_remove_climb(int index)
{
	pthread_mutex_lock(&g_mu);
	climbs_load_locked();
	if (index < 0 || index >= g_nclimbs) { pthread_mutex_unlock(&g_mu); return -1; }
	if (index < g_nclimbs - 1)
		memmove(&g_climbs[index], &g_climbs[index + 1], sizeof g_climbs[0] * (g_nclimbs - 1 - index));
	g_nclimbs--;
	climbs_save_locked();
	pthread_mutex_unlock(&g_mu);
	return 0;
}

void pf_learning_record_climb(double t0_c, double to_c, double ambient_c, double elapsed_s, bool from_startup)
{
	if (!isfinite(t0_c) || !isfinite(to_c) || !isfinite(elapsed_s)) return;
	if (to_c - t0_c < 10.0 || elapsed_s < 60.0 || elapsed_s > 7200.0) return;
	double amb = isfinite(ambient_c) ? ambient_c : 20.0;
	pthread_mutex_lock(&g_mu);
	climbs_load_locked();
	if (g_nclimbs >= PF_CLIMB_HIST_MAX) {
		memmove(&g_climbs[0], &g_climbs[1], sizeof g_climbs[0] * (PF_CLIMB_HIST_MAX - 1));
		g_nclimbs = PF_CLIMB_HIST_MAX - 1;
	}
	g_climbs[g_nclimbs++] = (pf_climb_rec){
		.t0_c = t0_c, .to_c = to_c, .amb_c = amb, .dur_s = elapsed_s,
		.ts = pf_wall(), .from_startup = from_startup,
	};
	climbs_save_locked();
	pthread_mutex_unlock(&g_mu);
	LOGI(TAG, "recorded %sclimb %.0f -> %.0f C at ambient %.0f C: %.0f s (%.1f min)",
	     from_startup ? "startup " : "", t0_c, to_c, amb, elapsed_s, elapsed_s / 60.0);
}

static double learned_climb_total(double t0_c, double to_c, double ambient_c, bool from_startup, double *conf_out)
{
	if (conf_out) *conf_out = 0;
	if (!isfinite(t0_c) || !isfinite(to_c) || to_c <= t0_c + 5.0) return -1;
	double amb = isfinite(ambient_c) ? ambient_c : 20.0;
	pthread_mutex_lock(&g_mu);
	climbs_load_locked();
	double wsum = 0, vsum = 0, span = to_c - t0_c;
	for (int i = 0; i < g_nclimbs; i++) {
		const pf_climb_rec *r = &g_climbs[i];
		double rspan = r->to_c - r->t0_c;
		if (rspan < 10.0) continue;
		/* Asymptotic log-ceiling scaling accounts for slower high-temp climbs approaching T_inf */
		double t_inf_cur = fmax(to_c + 25.0, amb + 295.0);
		double t_inf_rec = fmax(r->to_c + 25.0, r->amb_c + 295.0);
		double l_cur = log((t_inf_cur - t0_c) / (t_inf_cur - to_c));
		double l_rec = log((t_inf_rec - r->t0_c) / (t_inf_rec - r->to_c));
		double scale = l_rec > 1e-4 ? pf_clamp(l_cur / l_rec, 0.45, 2.4) : pf_clamp(span / rspan, 0.5, 2.0);
		double da = (amb - r->amb_c) / 10.0;      /* 10 C (~18 F) ambient similarity scale */
		double dt = (to_c - r->to_c) / 25.0;      /* 25 C (~45 F) target similarity scale */
		double ds = (t0_c - r->t0_c) / 25.0;      /* 25 C (~45 F) start similarity scale */
		double w = exp(-0.5 * (da * da + dt * dt + ds * ds));
		/* Pure Hold climbs (from_startup == false) must never be inflated by legacy combined startup+hold records. */
		if (r->from_startup != from_startup) {
			if (!from_startup) continue;
			w *= 0.25;
		}
		/* slight recency boost for newer climbs */
		w *= 0.7 + 0.3 * ((double)(i + 1) / (double)g_nclimbs);
		if (w < 0.05) continue;
		wsum += w;
		vsum += w * (r->dur_s * scale);
	}
	pthread_mutex_unlock(&g_mu);
	if (wsum < 0.15) return -1;
	if (conf_out) *conf_out = pf_clamp(wsum / 2.0, 0.0, 1.0);
	return vsum / wsum;
}

double pf_learning_climb_eta_ex(double t0_c, double elapsed, double now_c, double to_c, double ambient_c, double u_min, double u_max, bool from_startup)
{
	if (!(to_c > now_c + 1.0)) return 0;
	if (!isfinite(t0_c) || t0_c > now_c) t0_c = now_c;
	if (!(elapsed >= 0)) elapsed = 0;

	double conf = 0;
	double learned_total = learned_climb_total(t0_c, to_c, ambient_c, from_startup, &conf);
	double learned_rem = learned_total > 0 ? fmax(0.0, learned_total - elapsed) : -1;

	double K = 0, tau = 0, theta = 0, PB = 0, Td = 0;
	bool has_plant = pf_learning_plant(to_c, &K, &tau, &theta) && tau > 0 && K > 0 && (ambient_c + K * (u_max > 0 ? u_max : 0.9) > to_c + 1);
	if (!has_plant) {
		double total_s = learned_total;
		if (!(total_s > 0)) {
			/* Fallback prior for a fresh grill with no prior climbs or plant fit yet:
			 * ~4 min ignition + ~0.14 C/s (~15 F/min) average heat-up so the user still
			 * gets an immediate countdown that gets replaced by real learned climbs. */
			total_s = (from_startup ? 240.0 : 0.0) + (to_c - t0_c) / 0.14;
		}
		double rem = fmax(0.0, total_s - elapsed);
		if (now_c > t0_c + 8.0 && elapsed > 120.0) {
			double moving = fmax(30.0, elapsed - (from_startup ? 180.0 : 0.0));
			double avg = (now_c - t0_c) / moving;
			double by_rate = avg > 1e-4 ? (to_c - now_c) / avg : rem;
			double w = pf_clamp((now_c - t0_c) / (to_c - t0_c), 0, 1);
			return (1.0 - w) * rem + w * by_rate;
		}
		return rem;
	}
	if (!pf_learning_gains(to_c, &PB, NULL, &Td) || !(PB > 0)) { PB = 0; Td = 0; }
	if (!(u_max > 0)) u_max = 0.9;
	if (!(u_min >= 0) || u_min >= u_max) u_min = 0.1;
	theta = fmin(fmax(0, theta), 900);

	/* the climb the tuning describes, one second at a time, under the controller's own law */
	enum { MAX_S = 6 * 3600, RING = 1024 };
	double ring[RING], mring[RING];          /* feed on its way, and the controller's model of it */
	int th = (int)(theta + 0.5);
	double uff = pf_clamp((to_c - ambient_c) / K, u_min, u_max);
	double u_pre = pf_clamp((t0_c - ambient_c) / K, 0, u_max);   /* what the pipe held before the step */
	for (int i = 0; i < RING; i++) { ring[i] = u_pre; mring[i] = u_pre; }
	double tf = fmax(20.0, Td / 4.0);
	double T = t0_c, mdl = u_pre, derv_f = 0, model_rate = 0;
	int t_star = -1, t_arrive = -1;
	for (int t = 0; t < MAX_S; t++) {
		double u;
		if (PB > 0) {
			double surplus = pf_clamp(K * (mdl - mring[(t + RING - th) % RING]), -100, 100);
			double e = (T - to_c) + surplus;
			u = pf_clamp(uff - e / PB - Td * derv_f / PB, u_min, u_max);
		} else u = T < to_c ? u_max : uff;
		double u_in = ring[(t + RING - th) % RING];
		ring[t % RING] = u;
		double dT = (-(T - ambient_c) + K * u_in) / tau;
		T += dT;
		derv_f += (dT - derv_f) / (tf + 1.0);
		mdl += (u - mdl) / tau;
		mring[t % RING] = mdl;
		/* where the real pit stands on this curve: the first second the model has climbed past it */
		if (t_star < 0 && T >= now_c && T > t0_c + 1.0) { t_star = t; model_rate = dT; }
		if (T >= to_c - 1.0) { t_arrive = t; break; }
	}
	(void)model_rate;
	if (t_arrive < 0) return learned_rem;
	double su_pad = from_startup ? 240.0 : 0.0;
	if (now_c <= t0_c + 1.0 || t_star < 0) {
		/* the pit has not moved yet: include startup allowance when starting from cold,
		 * and blend learned history with modelled arrival so it counts down smoothly */
		double waited = fmin(elapsed, (double)th + su_pad);
		double m = fmax(0.0, (double)t_arrive + su_pad - waited);
		if (learned_rem >= 0 && conf > 0) {
			double b = 0.80 * conf;
			return b * learned_rem + (1.0 - b) * m;
		}
		return m;
	}
	/* Once the pit is moving, keep any remaining startup allowance smoothly decaying to 0 over
	 * the first 15 C of rise so Startup -> Hold handoff never jumps upward or downward. */
	double su_left = from_startup ? fmax(0.0, su_pad - elapsed) * pf_clamp(1.0 - (now_c - t0_c) / 15.0, 0.0, 1.0) : 0.0;
	double t = (double)(t_arrive - t_star) + su_left;
	if (learned_rem >= 0 && conf > 0) {
		double b = 0.80 * conf;
		t = b * learned_rem + (1.0 - b) * t;
	}
	/* Only blend in live climb rate after the pit has climbed substantially (> 20 C / 36 F)
	 * so the flat ignition period of Startup never poisons the Hold climb rate. */
	double min_rise = from_startup ? 20.0 : 8.0;
	double move_offset = from_startup ? fmin(elapsed * 0.5, 240.0) : theta;
	if (now_c > t0_c + min_rise && elapsed > move_offset + 90.0) {
		double moving = fmax(90.0, elapsed - move_offset);
		double avg = (now_c - t0_c) / moving;                 /* C per second since the fire caught */
		double by_rate = avg > 1e-4 ? (to_c - now_c) / avg : t;
		double frac = pf_clamp(((now_c - t0_c) - min_rise) / fmax(10.0, (to_c - t0_c) - min_rise), 0.0, 0.80);
		t = (1.0 - frac) * t + frac * by_rate;
	}
	return t > 0 ? t : 0;
}

double pf_learning_climb_eta(double t0_c, double elapsed, double now_c, double to_c, double ambient_c, double u_min, double u_max)
{
	return pf_learning_climb_eta_ex(t0_c, elapsed, now_c, to_c, ambient_c, u_min, u_max, false);
}

bool pf_learning_gains(double setpoint_c, double *PB_c, double *Ti, double *Td)
{
	pthread_mutex_lock(&g_mu);
	/* the two anchors that bracket this set point, or the single nearest one outside their range */
	const pf_tune_anchor *lo = NULL, *hi = NULL;
	for (int i = 0; i < PF_TUNE_ANCHORS; i++) {
		const pf_tune_anchor *a = &g_anchors[i];
		if (!a->valid) continue;
		if (a->setpoint_c <= setpoint_c && (!lo || a->setpoint_c > lo->setpoint_c)) lo = a;
		if (a->setpoint_c >= setpoint_c && (!hi || a->setpoint_c < hi->setpoint_c)) hi = a;
	}
	const pf_tune_anchor *one = lo ? lo : hi;
	bool ok = one != NULL;
	if (ok) {
		if (lo && hi && hi->setpoint_c > lo->setpoint_c) {
			double f = (setpoint_c - lo->setpoint_c) / (hi->setpoint_c - lo->setpoint_c);
			if (PB_c) *PB_c = lo->PB_c + f * (hi->PB_c - lo->PB_c);
			if (Ti) *Ti = lo->Ti + f * (hi->Ti - lo->Ti);
			if (Td) *Td = lo->Td + f * (hi->Td - lo->Td);
		} else {
			if (PB_c) *PB_c = one->PB_c;
			if (Ti) *Ti = one->Ti;
			if (Td) *Td = one->Td;
		}
	}
	pthread_mutex_unlock(&g_mu);
	return ok;
}

int pf_learning_anchor_list(pf_tune_anchor *out, int max)
{
	pthread_mutex_lock(&g_mu);
	int n = 0;
	for (int i = 0; i < PF_TUNE_ANCHORS && n < max; i++) if (g_anchors[i].valid) out[n++] = g_anchors[i];
	pthread_mutex_unlock(&g_mu);
	/* ascending set point, so the UI and any interpolation read naturally */
	for (int i = 1; i < n; i++)
		for (int j = i; j > 0 && out[j - 1].setpoint_c > out[j].setpoint_c; j--) {
			pf_tune_anchor t = out[j - 1]; out[j - 1] = out[j]; out[j] = t;
		}
	return n;
}

void pf_learning_clear_anchors(void)
{
	pthread_mutex_lock(&g_mu);
	memset(g_anchors, 0, sizeof g_anchors);
	anchors_save();
	pthread_mutex_unlock(&g_mu);
}

unsigned pf_learning_autotune_gen(void) { pthread_mutex_lock(&g_mu); unsigned v = g_at_gen; pthread_mutex_unlock(&g_mu); return v; }

pf_autotune_result pf_learning_autotune(void) { pthread_mutex_lock(&g_mu); pf_autotune_result r = g_at; pthread_mutex_unlock(&g_mu); return r; }

void pf_learning_forget(void)
{
	/* What the grill worked out for itself, and nothing it was told or measured on purpose: the
	 * steady-state observations behind the feed-forward, and (through the controller) the
	 * per-temperature corrections it has settled on. The tuning library is a measurement -- someone
	 * lit the grill and it oscillated the loop deliberately to get it -- so it stays. */
	pf_db_exec("DELETE FROM observations");
	if (pf_db_handle()) {
		pf_db_kv_put("learning", "climbs", "[]");
		pf_db_kv_put("learning", "startups", "[]");
	}
	pf_carryover_forget();
	pthread_mutex_lock(&g_mu);
	g_fit_dirty = true;
	climbs_invalidate();
	pthread_mutex_unlock(&g_mu);
	LOGI(TAG, "learning cleared; the measured tuning kept");
}

void pf_learning_clear_tuning(void)
{
	/* Everything measured, so the grill goes back to the numbers that were typed on the controller
	 * page: the tuning library, the last relay result, and the plant fitted from startup rises,
	 * which is what would otherwise hand the controller a tuning again on the next cook. */
	pf_db_kv_delete("learning", "fopdt");
	pf_db_kv_delete("learning", "autotune");
	pthread_mutex_lock(&g_mu);
	memset(&g_fopdt, 0, sizeof g_fopdt);
	memset(&g_at, 0, sizeof g_at);
	memset(g_anchors, 0, sizeof g_anchors);
	anchors_save();
	pthread_mutex_unlock(&g_mu);
	LOGI(TAG, "measured tuning cleared; the grill is back to the values that were typed");
}

void pf_learning_reset(void)
{
	pf_learning_clear_tuning();
	pf_learning_forget();
}

cJSON *pf_learning_json(void)
{
	pf_units u = pf_settings_units();
	pf_ff_fit f = pf_learning_fit();
	cJSON *o = cJSON_CreateObject();
	cJSON_AddBoolToObject(o, "enabled", pf_learning_enabled());
	cJSON *ff = cJSON_AddObjectToObject(o, "feedforward");
	cJSON_AddNumberToObject(ff, "a", f.a);
	cJSON_AddNumberToObject(ff, "b_per_degC", f.b);
	cJSON_AddNumberToObject(ff, "observations", f.n);
	cJSON_AddNumberToObject(ff, "rms", f.rms);
	/* example: what the model predicts for a few set points at the current ambient */
	cJSON *ex = cJSON_AddArrayToObject(ff, "examples");
	double amb = 20;
	for (double spf = 180; spf <= 350; spf += 45) {
		cJSON *e = cJSON_CreateObject();
		double spc = pf_f_to_c(spf);
		cJSON_AddNumberToObject(e, "setpoint", round(pf_from_c(spc, u)));
		pthread_mutex_lock(&g_mu);
		double sup, g = loss_at(spc, &sup), ue = uff_raw(spc, amb);
		pthread_mutex_unlock(&g_mu);
		cJSON_AddNumberToObject(e, "u", round(ue * 1000) / 1000);
		cJSON_AddNumberToObject(e, "loss", round(g * 1e5) / 1e5);        /* feed per degree C of difference */
		cJSON_AddNumberToObject(e, "support", round(sup * 10) / 10);     /* measured evidence near it */
		cJSON_AddItemToArray(ex, e);
	}
	cJSON_AddNumberToObject(ff, "example_ambient", round(pf_from_c(amb, u)));
	pf_fopdt p = pf_learning_fopdt();
	cJSON *pl = cJSON_AddObjectToObject(o, "plant");
	cJSON_AddBoolToObject(pl, "valid", p.valid);
	cJSON_AddNumberToObject(pl, "K", p.valid ? pf_delta_from_c(p.K, u) : 0);
	cJSON_AddNumberToObject(pl, "tau", p.tau);
	cJSON_AddNumberToObject(pl, "theta", p.theta);
	cJSON_AddNumberToObject(pl, "ts", p.ts);
	pf_autotune_result a = pf_learning_autotune();
	cJSON *at = cJSON_AddObjectToObject(o, "autotune");
	cJSON_AddBoolToObject(at, "valid", a.valid);
	cJSON_AddNumberToObject(at, "Ku", a.Ku);
	cJSON_AddNumberToObject(at, "Pu", a.Pu);
	cJSON_AddNumberToObject(at, "PB", a.valid ? round(pf_delta_from_c(a.PB_c, u) * 10) / 10 : 0);
	cJSON_AddNumberToObject(at, "Ti", round(a.Ti));
	cJSON_AddNumberToObject(at, "Td", round(a.Td));
	cJSON_AddNumberToObject(at, "amplitude", a.valid ? round(pf_delta_from_c(a.amplitude_c, u) * 10) / 10 : 0);
	cJSON_AddNumberToObject(at, "ts", a.ts);
	/* recent observations */
	cJSON *obs = cJSON_AddArrayToObject(o, "recent");
	sqlite3_stmt *st;
	if (pf_db_handle() && sqlite3_prepare_v2(pf_db_handle(), "SELECT ts,controller,setpoint_c,ambient_c,u_mean,pellet FROM observations ORDER BY id DESC LIMIT 20", -1, &st, NULL) == SQLITE_OK) {
		while (sqlite3_step(st) == SQLITE_ROW) {
			cJSON *e = cJSON_CreateObject();
			cJSON_AddNumberToObject(e, "ts", sqlite3_column_double(st, 0));
			cJSON_AddStringToObject(e, "controller", (const char *)sqlite3_column_text(st, 1));
			cJSON_AddNumberToObject(e, "setpoint", round(pf_from_c(sqlite3_column_double(st, 2), u)));
			cJSON_AddNumberToObject(e, "ambient", round(pf_from_c(sqlite3_column_double(st, 3), u)));
			cJSON_AddNumberToObject(e, "u", round(sqlite3_column_double(st, 4) * 1000) / 1000);
			cJSON_AddStringToObject(e, "pellet", sqlite3_column_text(st, 5) ? (const char *)sqlite3_column_text(st, 5) : "");
			cJSON_AddItemToArray(obs, e);
		}
		sqlite3_finalize(st);
	}
	/* learned startups & climbs (newest first, with original index for pruning) */
	pthread_mutex_lock(&g_mu);
	startups_load_locked();
	climbs_load_locked();
	cJSON *su_arr = cJSON_AddArrayToObject(o, "startups");
	for (int i = g_nstartups - 1; i >= 0; i--) {
		cJSON *e = cJSON_CreateObject();
		cJSON_AddNumberToObject(e, "index", i);
		cJSON_AddNumberToObject(e, "from", round(pf_from_c(g_startups[i].t0_c, u)));
		cJSON_AddNumberToObject(e, "ambient", round(pf_from_c(g_startups[i].amb_c, u)));
		cJSON_AddNumberToObject(e, "dur_s", round(g_startups[i].dur_s));
		cJSON_AddNumberToObject(e, "ts", round(g_startups[i].ts));
		cJSON_AddItemToArray(su_arr, e);
	}
	cJSON *cl_arr = cJSON_AddArrayToObject(o, "climbs");
	for (int i = g_nclimbs - 1; i >= 0; i--) {
		cJSON *e = cJSON_CreateObject();
		cJSON_AddNumberToObject(e, "index", i);
		cJSON_AddNumberToObject(e, "from", round(pf_from_c(g_climbs[i].t0_c, u)));
		cJSON_AddNumberToObject(e, "to", round(pf_from_c(g_climbs[i].to_c, u)));
		cJSON_AddNumberToObject(e, "ambient", round(pf_from_c(g_climbs[i].amb_c, u)));
		cJSON_AddNumberToObject(e, "dur_s", round(g_climbs[i].dur_s));
		cJSON_AddNumberToObject(e, "ts", round(g_climbs[i].ts));
		if (g_climbs[i].from_startup) cJSON_AddBoolToObject(e, "legacy_startup", true);
		cJSON_AddItemToArray(cl_arr, e);
	}
	pthread_mutex_unlock(&g_mu);
	cJSON_AddItemToObject(o, "carryover", pf_carryover_learned_json());
	return o;
}

/* ------------------------------------------------------------------ backup */

#define PF_TUNE_EXPORT_KIND "pifire-tuning"
#define PF_TUNE_EXPORT_VER  1

cJSON *pf_learning_export(void)
{
	cJSON *o = cJSON_CreateObject();
	cJSON_AddStringToObject(o, "kind", PF_TUNE_EXPORT_KIND);
	cJSON_AddNumberToObject(o, "version", PF_TUNE_EXPORT_VER);
	cJSON_AddNumberToObject(o, "exported_at", pf_wall());
	cJSON_AddStringToObject(o, "units", "C");   /* canonical: a backup outlives a unit change */
	char name[64];
	pf_set_str("globals.grill_name", name, sizeof name, "PiFire");
	cJSON_AddStringToObject(o, "grill", name);
#ifdef PF_VERSION
	cJSON_AddStringToObject(o, "daemon", PF_VERSION);
#endif

	/* The controller this tuning was measured against, and the numbers it is running on now.
	 * PB/Ti/Td mean nothing without knowing which controller they belong to. */
	char cid[40];
	pf_set_str("controller.selected", cid, sizeof cid, "adaptive");
	cJSON *ctl = cJSON_AddObjectToObject(o, "controller");
	cJSON_AddStringToObject(ctl, "id", cid);
	char path[96];
	snprintf(path, sizeof path, "controller.config.%.40s", cid);
	cJSON *cfg = pf_set_dup(path);
	if (cfg) cJSON_AddItemToObject(ctl, "config", cfg);

	pf_ff_fit f = pf_learning_fit();
	cJSON *ff = cJSON_AddObjectToObject(o, "feedforward");
	cJSON_AddNumberToObject(ff, "a", f.a);
	cJSON_AddNumberToObject(ff, "b", f.b);
	cJSON_AddNumberToObject(ff, "n", f.n);
	cJSON_AddNumberToObject(ff, "rms", f.rms);

	pf_fopdt m = pf_learning_fopdt();
	if (m.valid) {
		cJSON *pl = cJSON_AddObjectToObject(o, "plant");
		cJSON_AddNumberToObject(pl, "K", m.K);
		cJSON_AddNumberToObject(pl, "tau", m.tau);
		cJSON_AddNumberToObject(pl, "theta", m.theta);
		cJSON_AddNumberToObject(pl, "ts", m.ts);
	}

	/* The library itself: one measured anchor per set point, with the conditions it was taken in,
	 * because a tune measured in a 20 F wind is not the same evidence as one taken on a still day. */
	pf_tune_anchor a[PF_TUNE_ANCHORS];
	int na = pf_learning_anchor_list(a, PF_TUNE_ANCHORS);
	cJSON *arr = cJSON_AddArrayToObject(o, "anchors");
	for (int i = 0; i < na; i++) {
		if (!a[i].valid) continue;
		cJSON *e = cJSON_CreateObject();
		cJSON_AddNumberToObject(e, "setpoint_c", a[i].setpoint_c);
		cJSON_AddNumberToObject(e, "Ku", a[i].Ku);
		cJSON_AddNumberToObject(e, "Pu", a[i].Pu);
		cJSON_AddNumberToObject(e, "PB_c", a[i].PB_c);
		cJSON_AddNumberToObject(e, "Ti", a[i].Ti);
		cJSON_AddNumberToObject(e, "Td", a[i].Td);
		if (a[i].K > 0) {
			/* The plant fitted at this set point travels with the tuning: the controller's
			 * prediction is built from it, so a library restored without it is not the library
			 * that was backed up. */
			cJSON_AddNumberToObject(e, "K", a[i].K);
			cJSON_AddNumberToObject(e, "tau", a[i].tau);
			cJSON_AddNumberToObject(e, "theta", a[i].theta);
			cJSON_AddNumberToObject(e, "plant_src", a[i].plant_src);   /* relay or capture: decides whether it is later healed */
		}
		/* the feed the set point took at the settled hold: the feed-forward anchor, and the
		 * static gain -- a library put back without it holds less than the one backed up */
		if (a[i].load > 0) cJSON_AddNumberToObject(e, "load", a[i].load);
		cJSON_AddNumberToObject(e, "ts", a[i].ts);
		cJSON_AddNumberToObject(e, "runs", a[i].runs);
		if (!isnan(a[i].ambient_c)) cJSON_AddNumberToObject(e, "ambient_c", a[i].ambient_c);
		cJSON_AddNumberToObject(e, "wind", a[i].wind);
		cJSON_AddItemToArray(arr, e);
	}
	return o;
}

int pf_learning_import(const cJSON *doc, char *err, size_t n)
{
	if (!cJSON_IsObject(doc) || strcmp(pf_json_str((cJSON *)doc, "kind", ""), PF_TUNE_EXPORT_KIND)) {
		snprintf(err, n, "that is not a PiFire tuning backup");
		return -1;
	}
	if (pf_json_num((cJSON *)doc, "version", 0) > PF_TUNE_EXPORT_VER) {
		snprintf(err, n, "that backup was written by a newer version of PiFire");
		return -1;
	}
	const cJSON *arr = cJSON_GetObjectItemCaseSensitive((cJSON *)doc, "anchors");
	if (!cJSON_IsArray(arr)) { snprintf(err, n, "the backup has no tuning library in it"); return -1; }

	/* All or nothing: a half-restored library would interpolate between one grill's measurements
	 * and another's, which is worse than either. */
	pf_learning_clear_anchors();
	int k = 0;
	const cJSON *e;
	cJSON_ArrayForEach(e, arr) {
		/* A backup is not new evidence about the grill: it is put back exactly as it was, runs
		 * count and all, rather than averaged into anything. */
		pf_tune_anchor a = {
			.setpoint_c = pf_json_num((cJSON *)e, "setpoint_c", 0),
			.Ku = pf_json_num((cJSON *)e, "Ku", 0), .Pu = pf_json_num((cJSON *)e, "Pu", 0),
			.PB_c = pf_json_num((cJSON *)e, "PB_c", 0), .Ti = pf_json_num((cJSON *)e, "Ti", 0),
			.Td = pf_json_num((cJSON *)e, "Td", 0),
			.K = pf_json_num((cJSON *)e, "K", 0), .tau = pf_json_num((cJSON *)e, "tau", 0),
			.theta = pf_json_num((cJSON *)e, "theta", 0), .ts = pf_json_num((cJSON *)e, "ts", pf_wall()),
			.plant_src = pf_json_int((cJSON *)e, "plant_src", PF_PLANT_FROM_CAPTURE),
			.load = pf_json_num((cJSON *)e, "load", 0),
			.ambient_c = pf_json_num((cJSON *)e, "ambient_c", NAN),
			.wind = pf_json_num((cJSON *)e, "wind", 0),
			.runs = pf_json_int((cJSON *)e, "runs", 1),
			.valid = true,
		};
		if (a.setpoint_c <= 0 || a.PB_c <= 0 || a.Ti <= 0) continue;   /* not a measurement */
		pf_learning_put_anchor(&a);
		k++;
	}
	const cJSON *pl = cJSON_GetObjectItemCaseSensitive((cJSON *)doc, "plant");
	if (cJSON_IsObject(pl))
		pf_learning_store_fopdt(pf_json_num((cJSON *)pl, "K", 0), pf_json_num((cJSON *)pl, "tau", 0),
		                        pf_json_num((cJSON *)pl, "theta", 0));
	LOGI(TAG, "restored %d tuning anchor%s from a backup", k, k == 1 ? "" : "s");
	return k;
}

cJSON *pf_learning_export_all(void)
{
	cJSON *root = cJSON_CreateObject();
	cJSON_AddStringToObject(root, "kind", "pifire-learning-backup");
	cJSON_AddNumberToObject(root, "version", 1);
	cJSON_AddNumberToObject(root, "exported_at", floor(pf_wall()));
	cJSON_AddItemToObject(root, "tuning", pf_learning_export());

	cJSON *obs = cJSON_AddArrayToObject(root, "observations");
	if (pf_db_handle()) {
		sqlite3_stmt *st = NULL;
		if (sqlite3_prepare_v2(pf_db_handle(),
				"SELECT ts,controller,setpoint_c,ambient_c,u_mean,pit_stdev,pellet FROM observations ORDER BY ts ASC, id ASC",
				-1, &st, NULL) == SQLITE_OK) {
			while (sqlite3_step(st) == SQLITE_ROW) {
				cJSON *o = cJSON_CreateObject();
				cJSON_AddNumberToObject(o, "ts", sqlite3_column_double(st, 0));
				cJSON_AddStringToObject(o, "controller", sqlite3_column_text(st, 1) ? (const char *)sqlite3_column_text(st, 1) : "");
				cJSON_AddNumberToObject(o, "setpoint_c", sqlite3_column_double(st, 2));
				cJSON_AddNumberToObject(o, "ambient_c", sqlite3_column_double(st, 3));
				cJSON_AddNumberToObject(o, "u_mean", sqlite3_column_double(st, 4));
				cJSON_AddNumberToObject(o, "pit_stdev", sqlite3_column_double(st, 5));
				cJSON_AddStringToObject(o, "pellet", sqlite3_column_text(st, 6) ? (const char *)sqlite3_column_text(st, 6) : "");
				cJSON_AddItemToArray(obs, o);
			}
			sqlite3_finalize(st);
		}
		char *su = pf_db_kv_get_dup("learning", "startups");
		cJSON *su_j = su ? cJSON_Parse(su) : NULL;
		free(su);
		cJSON_AddItemToObject(root, "startups", cJSON_IsArray(su_j) ? su_j : (cJSON_Delete(su_j), cJSON_CreateArray()));

		char *cl = pf_db_kv_get_dup("learning", "climbs");
		cJSON *cl_j = cl ? cJSON_Parse(cl) : NULL;
		free(cl);
		cJSON_AddItemToObject(root, "climbs", cJSON_IsArray(cl_j) ? cl_j : (cJSON_Delete(cl_j), cJSON_CreateArray()));
	}
	return root;
}

int pf_learning_import_all(const cJSON *doc, char *err, size_t n)
{
	if (!cJSON_IsObject(doc)) { snprintf(err, n, "invalid JSON document"); return -1; }
	const char *kind = pf_json_str((cJSON *)doc, "kind", "");
	bool is_all = !strcmp(kind, "pifire-learning-backup");
	bool is_tune = !strcmp(kind, PF_TUNE_EXPORT_KIND);
	if (!is_all && !is_tune) {
		snprintf(err, n, "that is not a PiFire learning backup");
		return -1;
	}
	int restored = 0;
	const cJSON *tuning = is_tune ? doc : cJSON_GetObjectItemCaseSensitive((cJSON *)doc, "tuning");
	if (cJSON_IsObject(tuning)) {
		int k = pf_learning_import(tuning, err, n);
		if (k > 0) restored += k;
	}
	if (!is_all || !pf_db_handle()) return restored;

	const cJSON *obs = cJSON_GetObjectItemCaseSensitive((cJSON *)doc, "observations");
	if (cJSON_IsArray(obs)) {
		sqlite3_stmt *chk = NULL, *ins = NULL;
		if (sqlite3_prepare_v2(pf_db_handle(),
				"SELECT 1 FROM observations WHERE ABS(ts - ?) < 1.0 AND ABS(setpoint_c - ?) < 0.2 LIMIT 1",
				-1, &chk, NULL) == SQLITE_OK &&
			sqlite3_prepare_v2(pf_db_handle(),
				"INSERT INTO observations(ts,controller,setpoint_c,ambient_c,u_mean,pit_stdev,pellet) VALUES(?,?,?,?,?,?,?)",
				-1, &ins, NULL) == SQLITE_OK) {
			const cJSON *it;
			cJSON_ArrayForEach(it, obs) {
				if (!cJSON_IsObject(it)) continue;
				double ts = pf_json_num((cJSON *)it, "ts", 0);
				double sp = pf_json_num((cJSON *)it, "setpoint_c", 0);
				if (ts <= 0 || sp <= 0) continue;
				sqlite3_reset(chk);
				sqlite3_bind_double(chk, 1, ts);
				sqlite3_bind_double(chk, 2, sp);
				if (sqlite3_step(chk) == SQLITE_ROW) continue;
				sqlite3_reset(ins);
				sqlite3_bind_double(ins, 1, ts);
				sqlite3_bind_text(ins, 2, pf_json_str((cJSON *)it, "controller", ""), -1, SQLITE_TRANSIENT);
				sqlite3_bind_double(ins, 3, sp);
				sqlite3_bind_double(ins, 4, pf_json_num((cJSON *)it, "ambient_c", 20));
				sqlite3_bind_double(ins, 5, pf_json_num((cJSON *)it, "u_mean", 0));
				sqlite3_bind_double(ins, 6, pf_json_num((cJSON *)it, "pit_stdev", 0));
				sqlite3_bind_text(ins, 7, pf_json_str((cJSON *)it, "pellet", ""), -1, SQLITE_TRANSIENT);
				if (sqlite3_step(ins) == SQLITE_DONE) restored++;
			}
		}
		if (chk) sqlite3_finalize(chk);
		if (ins) sqlite3_finalize(ins);
	}

	const cJSON *su = cJSON_GetObjectItemCaseSensitive((cJSON *)doc, "startups");
	if (cJSON_IsArray(su)) {
		char *txt = cJSON_PrintUnformatted(su);
		if (txt) { pf_db_kv_put("learning", "startups", txt); free(txt); restored += cJSON_GetArraySize(su); }
	}
	const cJSON *cl = cJSON_GetObjectItemCaseSensitive((cJSON *)doc, "climbs");
	if (cJSON_IsArray(cl)) {
		char *txt = cJSON_PrintUnformatted(cl);
		if (txt) { pf_db_kv_put("learning", "climbs", txt); free(txt); restored += cJSON_GetArraySize(cl); }
	}
	pf_learning_init();
	return restored;
}

#include "core/notify.h"
#include "features/alarms.h"
#include "features/rules.h"
#include "core/events.h"
#include "core/settings.h"
#include "core/log.h"
#include "core/util.h"
#include "core/db.h"
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define ETA_INTERVAL_S 3.0
#define ETA_RECALC_S   20.0

#define CARRY_MODEL_MAX_C   16.0   /* ~29 F: a thick or high-sear cut off a 500 F grill */
#define CARRY_LEARNED_MAX_C 20.0
#define CARRY_FADE_RATE_C_S 0.004  /* about 0.4 F a minute */
#define CARRY_SMOOTH_S      300.0  /* slow decay time constant on brief flip/lid dips */
#define CARRY_FREEZE_C      3.0    /* within ~5 F of take-off, target may only move earlier */
#define REMOVE_DROP_C       (50.0 * 5.0 / 9.0) /* 50 F drop required for automatic removal */
#define REMOVE_WINDOW_S     45.0               /* within 45 s */

#define PDE_NODES 8

typedef struct {
	double k;          /* thermal conductivity, W/(m*K) */
	double alpha;      /* thermal diffusivity, m^2/s */
	double m;          /* radial geometry exponent: 0 = slab, 0.6 = roast/loin, 0.85 = link */
	double evap_mult;  /* surface moisture permeability multiplier (casing < 1, fish > 1) */
	double contact;    /* fraction of surface contacting resting board/plate */
} meat_thermo;

static bool contains_icase(const char *hay, const char *needle)
{
	if (!hay || !needle || !*needle) return false;
	size_t nl = strlen(needle);
	for (const char *p = hay; *p; p++)
		if (!strncasecmp(p, needle, nl)) return true;
	return false;
}

double pf_notify_default_thickness_mm(const char *meat, const char *done)
{
	const char *m = meat ? meat : "";
	const char *d = done ? done : "";
	if (!strcasecmp(m, "Brisket")) return 82.0;                                    /* ~3.25 in */
	if (!strcasecmp(m, "Ribs")) return 32.0;                                       /* ~1.25 in */
	if (!strcasecmp(m, "Pork")) {
		if (contains_icase(d, "pulled") || contains_icase(d, "butt") || contains_icase(d, "shoulder"))
			return 114.0;                                                          /* ~4.5 in */
		if (contains_icase(d, "loin") && !contains_icase(d, "chop")) return 70.0; /* ~2.75 in */
		return 32.0;                                                               /* ~1.25 in chop */
	}
	if (!strcasecmp(m, "Turkey")) {
		if (contains_icase(d, "whole")) return 70.0;                               /* ~2.75 in breast lobe */
		return 60.0;                                                               /* ~2.35 in breast */
	}
	if (!strcasecmp(m, "Chicken")) {
		if (contains_icase(d, "wing")) return 20.0;                                /* ~0.8 in */
		if (contains_icase(d, "thigh")) return 25.4;                               /* ~1.0 in */
		if (contains_icase(d, "whole")) return 64.0;                               /* ~2.5 in */
		return 32.0;                                                               /* ~1.25 in breast */
	}
	if (!strcasecmp(m, "Fish")) return 25.4;                                       /* ~1.0 in fillet */
	if (!strcasecmp(m, "Sausage")) return 32.0;                                    /* ~1.25 in link */
	if (!strcasecmp(m, "Lamb")) {
		if (contains_icase(d, "leg") || contains_icase(d, "roast")) return 76.0;   /* ~3.0 in */
		return 32.0;                                                               /* ~1.25 in chop/rack */
	}
	if (contains_icase(m, "roast") || contains_icase(d, "roast") || contains_icase(d, "prime"))
		return 95.0;                                                               /* ~3.75 in roast */
	return 25.4;                                                                   /* ~1.0 in steak */
}

/* USDA FSIS Revised Appendix A time-temperature pasteurization floors on pull temperature.
 * Ensures dynamic carryover never pulls poultry, ground/comminuted sausage, or pork below
 * temperatures that achieve full 7-log pathogen lethality over the resting dwell curve. */
double pf_notify_safe_pull_floor_c(const char *meat, const char *done, double rest_c)
{
	if (!(rest_c > 0)) return 0;
	const char *m = meat ? meat : "";
	const char *d = done ? done : "";
	double floor_c = 0;
	/* Poultry and ground/sausage meats are inherently unsafe to pull early for carryover:
	 * always treat their target as a remove-at temperature. */
	if (!strcasecmp(m, "Chicken") || !strcasecmp(m, "Turkey") || !strcasecmp(m, "Sausage") ||
	    contains_icase(m, "poultry") || contains_icase(m, "ground") || contains_icase(d, "ground")) {
		return rest_c;
	} else if (!strcasecmp(m, "Pork")) {
		if (rest_c >= pf_f_to_c(142.0) && rest_c < pf_f_to_c(175.0))
			floor_c = pf_f_to_c(135.0);        /* whole-muscle pork chops & loin */
	}
	return floor_c > rest_c ? rest_c : floor_c;
}

static meat_thermo thermo_for(const char *meat, const char *done, double thick_mm)
{
	const char *m = meat ? meat : "";
	const char *d = done ? done : "";
	bool roast_geom = thick_mm >= 55.0 || contains_icase(d, "roast") || contains_icase(d, "whole") ||
	                  contains_icase(d, "loin") || contains_icase(d, "pulled");
	if (!strcasecmp(m, "Brisket"))
		return (meat_thermo){ .k = 0.42, .alpha = 1.15e-7, .m = 0.0, .evap_mult = 1.0, .contact = 0.45 };
	if (!strcasecmp(m, "Ribs"))
		return (meat_thermo){ .k = 0.43, .alpha = 1.18e-7, .m = 0.0, .evap_mult = 1.0, .contact = 0.45 };
	if (!strcasecmp(m, "Pork")) {
		if (contains_icase(d, "pulled"))
			return (meat_thermo){ .k = 0.41, .alpha = 1.15e-7, .m = 0.70, .evap_mult = 1.0, .contact = 0.30 };
		return (meat_thermo){ .k = 0.47, .alpha = 1.28e-7, .m = roast_geom ? 0.60 : 0.0, .evap_mult = 1.0, .contact = roast_geom ? 0.30 : 0.50 };
	}
	if (!strcasecmp(m, "Chicken"))
		return (meat_thermo){ .k = 0.44, .alpha = 1.22e-7, .m = roast_geom ? 0.60 : 0.0, .evap_mult = 1.0, .contact = roast_geom ? 0.30 : 0.50 };
	if (!strcasecmp(m, "Turkey"))
		return (meat_thermo){ .k = 0.50, .alpha = 1.26e-7, .m = 0.60, .evap_mult = 1.0, .contact = 0.30 };
	if (!strcasecmp(m, "Lamb"))
		return (meat_thermo){ .k = 0.47, .alpha = 1.22e-7, .m = roast_geom ? 0.60 : 0.0, .evap_mult = 1.0, .contact = roast_geom ? 0.30 : 0.50 };
	if (!strcasecmp(m, "Fish"))
		return (meat_thermo){ .k = 0.53, .alpha = 1.38e-7, .m = 0.0, .evap_mult = 1.25, .contact = 0.65 };
	if (!strcasecmp(m, "Sausage"))
		return (meat_thermo){ .k = 0.43, .alpha = 1.18e-7, .m = 0.85, .evap_mult = 0.40, .contact = 0.30 };
	/* Beef / Custom */
	return (meat_thermo){ .k = 0.46, .alpha = 1.25e-7, .m = roast_geom ? 0.65 : 0.0, .evap_mult = 1.0, .contact = roast_geom ? 0.30 : 0.50 };
}

/* Pellet smoker sear factor: above 350 F (176.7 C) grates & radiant deflector operate in sear mode.
 * Above 425 F radiant heat (sigma*T^4) and hot grate contact intensify sharply up through 500+ F. */
static double sear_factor_c(double temp_c)
{
	if (!isfinite(temp_c)) return 0.0;
	double f = pf_c_to_f(temp_c);
	if (f <= 340.0) return 0.0;
	if (f < 350.0) return 0.35 * (f - 340.0) / 10.0;
	double base = 0.35 + (f - 350.0) / 80.0;
	if (f > 425.0) base += (f - 425.0) * 0.014;
	return fmin(2.80, base);
}

/* Probe tip thermistor averages across its ~3.5 mm active sensing length near the center. */
static double pde_probe_temp(const double T[PDE_NODES], double L_m)
{
	double span = fmin(0.55, 0.0035 / fmax(L_m, 0.004));
	double idx = span * (PDE_NODES - 1);
	int k = (int)idx;
	double w_sum = 0, t_sum = 0;
	for (int i = 0; i < PDE_NODES && i <= k + 1; i++) {
		double wi = i <= k ? 1.0 : (idx - (double)k);
		w_sum += wi;
		t_sum += wi * T[i];
	}
	return w_sum > 0 ? t_sum / w_sum : T[0];
}

/* Unconditionally stable 8-node implicit backward-Euler finite-volume 1D radial heat + wet-bulb step. */
static void pde_step(double T[PDE_NODES], double *w_surf, double rest_elapsed_s, double dt,
                     double L_m, const meat_thermo *mt, double env_c, double sear_fac,
                     double flux_gain, bool is_rest, bool insulated)
{
	if (!(dt > 0) || !(L_m > 0.002)) return;
	const double dr = L_m / (PDE_NODES - 1);
	const double rho_cp = mt->k / mt->alpha;
	const double m = mt->m;
	double V[PDE_NODES], G[PDE_NODES - 1];
	for (int i = 0; i < PDE_NODES; i++) {
		double r_in = i == 0 ? 0.0 : ((double)i - 0.5) * dr;
		double r_out = i == PDE_NODES - 1 ? L_m : ((double)i + 0.5) * dr;
		V[i] = (pow(r_out, m + 1.0) - pow(r_in, m + 1.0)) / (m + 1.0);
	}
	for (int i = 0; i < PDE_NODES - 1; i++) {
		double r_mid = ((double)i + 0.5) * dr;
		G[i] = mt->k * pow(r_mid, m) / dr;
	}
	double aspect = m < 0.3 ? 1.25 : 1.15;
	double A_surf = pow(L_m, m) * aspect;
	double Ts = T[PDE_NODES - 1];
	double w = *w_surf;
	double T_bc, h_bc, q_evap = 0.0, dq_dT = 0.0;

	if (is_rest) {
		T_bc = insulated ? 44.0 : 22.0;
		double h_plate = insulated ? 10.0 : (165.0 * mt->contact / sqrt(1.0 + fmax(0.0, rest_elapsed_s) / 20.0));
		double h_air = insulated ? 14.0 : 26.0;
		h_bc = h_air + h_plate;
		if (!insulated && Ts > 46.0) {
			double vp = exp(fmin(3.5, (Ts - 58.0) / 14.0));
			q_evap = 390.0 * vp * (0.45 + 0.55 * w);
			dq_dT = q_evap / 14.0;
		} else if (insulated && Ts > 60.0) {
			q_evap = 75.0 * (Ts - 60.0) / 16.0;
			dq_dT = 75.0 / 16.0;
		}
	} else {
		T_bc = env_c;
		double rad = 0.032 * fmax(0.0, env_c - 90.0);
		h_bc = (12.0 + rad + 24.0 * sear_fac) * pf_clamp(flux_gain, 0.55, 2.20);
		double dry_f = fmin(1.0, fmax(0.0, sear_fac - 1.0));
		double dry_sear = fmax(0.0, sear_fac - 1.0) * (1.0 - w);
		double boil_wet = 1.0 - 0.75 * dry_f * (1.0 - w);
		double boil_knee = 83.0 + 3.5 * fmin(1.0, sear_fac) + 32.0 * dry_sear + pf_clamp((T[0] - 72.0) * 0.85, 0.0, 12.5);
		if (Ts > 48.0) {
			double vp_drive = exp(fmin(4.0, (Ts - 65.0) / 12.5));
			double q_wet = 400.0 * mt->evap_mult * w * vp_drive;
			double q_boil = Ts > boil_knee ? 1600.0 * boil_wet * pow((Ts - boil_knee) / 5.0, 1.5) : 0.0;
			q_evap = q_wet + q_boil;
			double max_in = fmax(0.0, h_bc * (T_bc - 63.0));
			if (q_evap > 1.02 * max_in + 260.0) q_evap = 1.02 * max_in + 260.0;
			if (Ts > boil_knee) dq_dT = 420.0 * boil_wet * fmax(0.2, (Ts - boil_knee) / 5.0);
			else dq_dT = q_evap / 12.5;
		}
		double v_over_a = L_m / (m + 1.0);
		double res_J_m2 = 2.26e6 * (0.0006 + 0.22 * v_over_a) * fmax(0.18, 1.0 - 0.55 * fmin(1.45, sear_fac));
		double dw = (fmin(q_evap, 2600.0) * dt) / fmax(1e4, res_J_m2);
		*w_surf = fmax(0.008, w - dw);
	}

	double a[PDE_NODES], b[PDE_NODES], c[PDE_NODES], d[PDE_NODES];
	double thin_ex = fmax(0.0, 0.0085 - L_m) / 0.0085;
	double probe_fin = (is_rest && !insulated && thin_ex > 0)
	                 ? (0.75 / pow(fmax(L_m, 0.004), 1.0 - m)) * pow(thin_ex, 1.5) : 0.0;

	double surf_cap = 99.0 + 75.0 * fmax(0.0, sear_fac - 1.0) * (1.0 - w);
	for (int i = 0; i < PDE_NODES; i++) {
		double Ci_dt = rho_cp * V[i] / dt;
		double gL = i > 0 ? G[i - 1] : 0.0;
		double gR = i < PDE_NODES - 1 ? G[i] : 0.0;
		double node_cap = (i == PDE_NODES - 1) ? surf_cap : 99.0;
		double boil_damp = (!is_rest && T[i] > node_cap) ? 50.0 * Ci_dt : 0.0;
		double fin_i = (is_rest && i <= 2) ? probe_fin * A_surf : 0.0;
		a[i] = -gL;
		b[i] = Ci_dt + gL + gR + boil_damp + fin_i;
		c[i] = -gR;
		d[i] = Ci_dt * T[i] + boil_damp * node_cap + fin_i * 25.0;
	}
	b[PDE_NODES - 1] += A_surf * (h_bc + dq_dT);
	d[PDE_NODES - 1] += A_surf * (h_bc * T_bc - q_evap + dq_dT * Ts);

	/* Thomas tridiagonal solve */
	for (int i = 1; i < PDE_NODES; i++) {
		double f = a[i] / b[i - 1];
		b[i] -= f * c[i - 1];
		d[i] -= f * d[i - 1];
	}
	T[PDE_NODES - 1] = d[PDE_NODES - 1] / b[PDE_NODES - 1];
	for (int i = PDE_NODES - 2; i >= 0; i--)
		T[i] = (d[i] - c[i] * T[i + 1]) / b[i];
}

/* Forward-simulate rest from a given 8-node state and return peak probe rise above current probe reading. */
static double simulate_rest_rise_c(const double T_in[PDE_NODES], double w_in, double L_m,
                                   const meat_thermo *mt, double env_c, double sear_fac,
                                   double flux_gain, bool insulated)
{
	double T[PDE_NODES];
	memcpy(T, T_in, sizeof T);
	double w = w_in;
	double start_c = pde_probe_temp(T, L_m), peak_c = start_c;
	for (double rt = 0; rt < 45.0 * 60.0; rt += 6.0) {
		pde_step(T, &w, rt, 6.0, L_m, mt, env_c, sear_fac, flux_gain, true, insulated);
		double pt = pde_probe_temp(T, L_m);
		if (pt > peak_c) peak_c = pt;
		else if (rt >= 30.0 && pt < peak_c - 0.15) break;
	}
	return fmax(0.0, peak_c - start_c);
}

/* Predict carryover at `pull_c` by cooking the live 8-node profile forward to `pull_c` and resting it. */
static double predict_pde_carryover_at_pull_c(const double T_in[PDE_NODES], double w_in, double L_m,
                                              const meat_thermo *mt, double env_c, double sear_fac,
                                              double flux_gain, double pull_c, bool insulated)
{
	double T[PDE_NODES];
	memcpy(T, T_in, sizeof T);
	double w = w_in;
	double cur = pde_probe_temp(T, L_m);
	if (isfinite(env_c) && env_c > pull_c + 1.0 && cur < pull_c) {
		double dt = L_m < 0.020 ? 6.0 : 15.0;
		for (double ct = 0; ct < 8.0 * 3600.0 && pde_probe_temp(T, L_m) < pull_c; ct += dt)
			pde_step(T, &w, 0.0, dt, L_m, mt, env_c, sear_fac, flux_gain, false, insulated);
	}
	return simulate_rest_rise_c(T, w, L_m, mt, env_c, sear_fac, flux_gain, insulated);
}

/* Forward-simulate time remaining on the heat until probe reaches `goal_c` (includes wet-bulb stall!). */
static double predict_pde_eta_s(const double T_in[PDE_NODES], double w_in, double L_m,
                                const meat_thermo *mt, double env_c, double sear_fac,
                                double flux_gain, double goal_c)
{
	if (!isfinite(env_c) || !isfinite(goal_c) || env_c <= goal_c + 1.5) return -1;
	double T[PDE_NODES];
	memcpy(T, T_in, sizeof T);
	double w = w_in;
	double cur = pde_probe_temp(T, L_m);
	if (goal_c <= cur) return -1;
	double dt = L_m < 0.020 ? 5.0 : 20.0;
	double elapsed = 0;
	while (elapsed < 20.0 * 3600.0) {
		double prev = pde_probe_temp(T, L_m);
		pde_step(T, &w, 0.0, dt, L_m, mt, env_c, sear_fac, flux_gain, false, false);
		double next = pde_probe_temp(T, L_m);
		if (next >= goal_c) {
			double frac = next > prev ? (goal_c - prev) / (next - prev) : 1.0;
			return elapsed + pf_clamp(frac, 0.0, 1.0) * dt;
		}
		elapsed += dt;
	}
	return -1;
}

double pf_carryover_physics_c(double centre_c, double cook_c, double setpoint_c, double rate_c_s,
                              const char *meat, const char *done, double thickness_mm, bool rest_insulated)
{
	if (!isfinite(cook_c) || !isfinite(centre_c) || cook_c <= centre_c) return 0;
	double eff_mm = thickness_mm > 0 ? thickness_mm : pf_notify_default_thickness_mm(meat, done);
	if (thickness_mm <= 0 && rate_c_s > 1e-4) {
		double tau = (cook_c - centre_c) / rate_c_s;
		eff_mm = pf_clamp(2000.0 * sqrt(0.62 * 1.25e-7 * tau), 12.0, 115.0);
	}
	double L_m = pf_clamp(eff_mm, 8.0, 180.0) / 2000.0;
	meat_thermo mt = thermo_for(meat, done, eff_mm);
	double sear_c = isfinite(setpoint_c) && setpoint_c > cook_c ? setpoint_c : cook_c;
	double sear = sear_factor_c(sear_c);
	double T[PDE_NODES];
	double start_c = fmin(centre_c - 8.0, 12.0);
	for (int i = 0; i < PDE_NODES; i++) T[i] = start_c;
	double w = 1.0;
	double dt = L_m < 0.020 ? 5.0 : 15.0;
	double prev = pde_probe_temp(T, L_m);
	for (double ct = 0; ct < 12.0 * 3600.0 && pde_probe_temp(T, L_m) < centre_c; ct += dt) {
		prev = pde_probe_temp(T, L_m);
		pde_step(T, &w, 0.0, dt, L_m, &mt, cook_c, sear, 1.0, false, rest_insulated);
	}
	double r_pde = (pde_probe_temp(T, L_m) - prev) / dt;
	double fg = 1.0;
	if (thickness_mm > 0 && rate_c_s > 0.002 && r_pde > 0.0005) {
		fg = pf_clamp(rate_c_s / r_pde, 0.60, 2.20);
		/* Re-integrate the cooking profile under the observed surface heat-flux multiplier `fg`
		 * so intense direct sear builds its true steeper outer thermal gradient before resting. */
		for (int i = 0; i < PDE_NODES; i++) T[i] = start_c;
		w = 1.0;
		for (double ct = 0; ct < 12.0 * 3600.0 && pde_probe_temp(T, L_m) < centre_c; ct += dt)
			pde_step(T, &w, 0.0, dt, L_m, &mt, cook_c, sear, fg, false, rest_insulated);
	}
	double rise = simulate_rest_rise_c(T, w, L_m, &mt, cook_c, sear, fg, rest_insulated);
	return pf_clamp(rise, 0.0, CARRY_MODEL_MAX_C);
}

static pf_notify_probe *find_mut(pf_notify *n, const char *label);
static void load_steps(pf_notify_probe *p, pf_units units);

void pf_notify_probe_save_state(const pf_notify_probe *p, cJSON *po, double now)
{
	if (!p || !po) return;
	if (p->eta_s >= 0) cJSON_AddNumberToObject(po, "eta_s", p->eta_s);
	if (p->eta_step_s >= 0) cJSON_AddNumberToObject(po, "eta_step_s", p->eta_step_s);
	if (p->cook_sm_c > 0) cJSON_AddNumberToObject(po, "cook_sm_c", p->cook_sm_c);
	if (p->carry_sm_c > 0) cJSON_AddNumberToObject(po, "carry_sm_c", p->carry_sm_c);
	if (p->last_regime_cook_c > 0) cJSON_AddNumberToObject(po, "last_regime_cook_c", p->last_regime_cook_c);
	if (p->pde_init) {
		cJSON_AddBoolToObject(po, "pde_init", true);
		cJSON_AddNumberToObject(po, "pde_w", p->pde_w);
		cJSON_AddNumberToObject(po, "flux_gain", p->flux_gain);
		cJSON *pt = cJSON_AddArrayToObject(po, "pde_T");
		for (int i = 0; i < 8; i++) cJSON_AddItemToArray(pt, cJSON_CreateNumber(p->pde_T[i]));
	}
	if (p->nsteps > 0) {
		cJSON *sa = cJSON_AddArrayToObject(po, "steps_state");
		for (int k = 0; k < p->nsteps && k < PF_MAX_STEPS; k++) {
			cJSON *so = cJSON_CreateObject();
			cJSON_AddBoolToObject(so, "fired", p->steps[k].fired);
			double el = p->steps[k].started_t > 0 ? fmax(0.0, now - p->steps[k].started_t) : 0.0;
			cJSON_AddNumberToObject(so, "elapsed_s", el);
			cJSON_AddItemToArray(sa, so);
		}
	}
	if (p->hist_len > 0) {
		int take = p->hist_len > 80 ? 80 : p->hist_len;
		cJSON *ha = cJSON_AddArrayToObject(po, "hist");
		int start = (p->hist_head - take + PF_ETA_SAMPLES) % PF_ETA_SAMPLES;
		for (int i = 0; i < take; i++) {
			double v = p->hist[(start + i) % PF_ETA_SAMPLES];
			cJSON_AddItemToArray(ha, cJSON_CreateNumber(round(v * 100.0) / 100.0));
		}
	}
}

void pf_notify_probe_restore_state(pf_notify *n, const char *label, const cJSON *po, double now)
{
	if (!n || !label || !*label || !po) return;
	pf_notify_probe *p = find_mut(n, label);
	if (!p) return;
	double eta = pf_json_num((cJSON *)po, "eta_s", -1);
	if (eta >= 0) p->eta_s = eta;
	double estep = pf_json_num((cJSON *)po, "eta_step_s", -1);
	if (estep >= 0) p->eta_step_s = estep;
	double csm = pf_json_num((cJSON *)po, "cook_sm_c", 0);
	if (csm > 0) p->cook_sm_c = csm;
	double crsm = pf_json_num((cJSON *)po, "carry_sm_c", 0);
	if (crsm > 0) p->carry_sm_c = crsm;
	double lrc = pf_json_num((cJSON *)po, "last_regime_cook_c", 0);
	if (lrc > 0) p->last_regime_cook_c = lrc;
	if (pf_json_bool((cJSON *)po, "pde_init", false)) {
		const cJSON *pt = cJSON_GetObjectItem((cJSON *)po, "pde_T");
		if (cJSON_IsArray(pt) && cJSON_GetArraySize((cJSON *)pt) == 8) {
			for (int i = 0; i < 8; i++) p->pde_T[i] = cJSON_GetArrayItem((cJSON *)pt, i)->valuedouble;
			p->pde_w = pf_json_num((cJSON *)po, "pde_w", 1.0);
			p->flux_gain = pf_json_num((cJSON *)po, "flux_gain", 1.0);
			p->pde_init = true;
			p->pde_last_t = now;
		}
	}
	const cJSON *sa = cJSON_GetObjectItem((cJSON *)po, "steps_state");
	if (cJSON_IsArray(sa)) {
		load_steps(p, pf_settings_units());
		int k = 0;
		const cJSON *so;
		cJSON_ArrayForEach(so, sa) {
			if (k >= p->nsteps) break;
			p->steps[k].fired = pf_json_bool((cJSON *)so, "fired", false);
			double el = pf_json_num((cJSON *)so, "elapsed_s", 0);
			p->steps[k].started_t = el > 0 ? now - el : 0;
			k++;
		}
	}
	const cJSON *ha = cJSON_GetObjectItem((cJSON *)po, "hist");
	if (cJSON_IsArray(ha)) {
		p->hist_len = 0;
		p->hist_head = 0;
		const cJSON *it;
		cJSON_ArrayForEach(it, ha) {
			if (!cJSON_IsNumber(it)) continue;
			p->hist[p->hist_head] = it->valuedouble;
			p->hist_head = (p->hist_head + 1) % PF_ETA_SAMPLES;
			if (p->hist_len < PF_ETA_SAMPLES) p->hist_len++;
		}
		p->last_sample_t = now;
	}
}

void pf_notify_init(pf_notify *n)
{
	memset(n, 0, sizeof *n);
	n->pit_temp_c = NAN;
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
	p->rest_watch = false; p->removed = false; p->auto_removed = false; p->removed_n = 0; p->amb_on = 0;
	p->amb_hist_head = 0; p->amb_hist_len = 0; p->amb_hist_last_t = 0;
	p->resting = false; p->rest_done = false; p->rest_end_t = 0;
	p->max_rate_c_s = 0;
	p->pull_thick_mm = 0;
	if (p->target_c <= 0) {
		p->meat[0] = p->done[0] = 0;
		p->finish_c = 0;
		p->thickness_mm = 0;
		p->rest_insulated = false;
		p->rest_min = 0;
		p->pde_init = false;
	}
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

void pf_notify_set_target_opts(pf_notify *n, const char *label, double thickness_mm, bool rest_insulated)
{
	pf_notify_probe *p = find_mut(n, label);
	if (!p || p->target_c <= 0) return;
	double new_mm = thickness_mm > 0 ? pf_clamp(thickness_mm, 6.0, 220.0) : 0;
	if (fabs(p->thickness_mm - new_mm) > 1.0) p->pde_init = false;
	p->thickness_mm = new_mm;
	p->rest_insulated = rest_insulated;
	p->carry_sm_c = -1;   /* recompute immediately with new geometry/rest option */
}

void pf_notify_set_rest_min(pf_notify *n, const char *label, int rest_min)
{
	pf_notify_probe *p = find_mut(n, label);
	if (!p) return;
	p->rest_min = rest_min > 0 ? (rest_min > 480 ? 480 : rest_min) : 0;
}

int pf_notify_set_resting(pf_notify *n, const char *label, bool start, double now)
{
	pf_notify_probe *p = find_mut(n, label);
	if (!p) return -1;
	if (start) {
		p->removed = true;
		p->auto_removed = false;
		p->resting = true;
		p->rest_done = false;
		p->rest_end_t = p->rest_min > 0 ? now + p->rest_min * 60.0 : 0;
		p->eta_s = -1;
		if (!p->rest_watch && p->hist_len > 0) {
			double t = p->hist[(p->hist_head + PF_ETA_SAMPLES - 1) % PF_ETA_SAMPLES];
			p->rest_watch = true;
			p->pull_c = t;
			p->pull_predicted_c = p->carry_sm_c > 0 ? p->carry_sm_c : 0;
			p->pull_amb_c = p->amb_on > 0 ? p->amb_on : p->cook_sm_c;
			p->pull_setpoint_c = n->cook_temp_c;
			p->rest_peak_c = t;
			p->rest_peak_t = now;
			p->rest_watch_t = now;
		}
		char key[96];
		snprintf(key, sizeof key, "RULE_probe-target:%.32s", p->label);
		pf_alarms_ack(key);
		LOGI("notify", "%s entered rest phase (%d min)", p->label, p->rest_min);
	} else {
		p->resting = false;
		p->auto_removed = false;
		p->rest_done = false;
		p->rest_end_t = 0;
		LOGI("notify", "%s rest phase ended", p->label);
	}
	return 0;
}

/* ---- Hierarchical Empirical-Bayes Carryover Learning ---- */

static void carry_key(char *out, size_t n, const char *meat)
{
	snprintf(out, n, "carry:%.20s", meat && meat[0] ? meat : "any");
}

static void carry_bucket_key(char *out, size_t n, const char *meat, double thickness_mm, double cook_c)
{
	const char *sz = thickness_mm < 23.0 ? "thin" : thickness_mm < 52.0 ? "med" : "roast";
	const char *ht = (isfinite(cook_c) && pf_c_to_f(cook_c) >= 349.0) ? "sear" : "smoke";
	snprintf(out, n, "carry:%.20s:%s:%s", meat && meat[0] ? meat : "any", sz, ht);
}

static bool kv_get_kn(const char *key, double *k_out, int *n_out)
{
	if (!pf_db_handle()) return false;
	char buf[128];
	if (pf_db_kv_get("notify", key, buf, sizeof buf) != 0) return false;
	cJSON *j = cJSON_Parse(buf);
	if (!j) return false;
	double k = pf_json_num(j, "k", 1.0);
	int n = (int)pf_json_num(j, "n", 0);
	cJSON_Delete(j);
	if (!(k > 0.2 && k < 5.0) || n <= 0) return false;
	if (k_out) *k_out = k;
	if (n_out) *n_out = n;
	return true;
}

double pf_carryover_k(const char *meat)
{
	char key[64];
	carry_key(key, sizeof key, meat);
	double k = 1.0;
	return kv_get_kn(key, &k, NULL) ? k : 1.0;
}

double pf_carryover_k_ex(const char *meat, double thickness_mm, double cook_c)
{
	double k_sp = pf_carryover_k(meat);
	if (!(thickness_mm > 0) || !isfinite(cook_c)) return k_sp;
	char bkey[64];
	carry_bucket_key(bkey, sizeof bkey, meat, thickness_mm, cook_c);
	double k_b = 1.0;
	int n_b = 0;
	if (!kv_get_kn(bkey, &k_b, &n_b)) return k_sp;
	/* Empirical-Bayes shrinkage toward the species multiplier until the specific cut+heat bucket has multiple rests */
	double eb = ((double)n_b * k_b + 1.5 * k_sp) / ((double)n_b + 1.5);
	return pf_clamp(eb, 0.35, 2.8);
}

static void update_carry_kv(const char *key, double ratio, double prior_k)
{
	double k = prior_k;
	int n = 0;
	kv_get_kn(key, &k, &n);
	/* Prior weight of 0.8 virtual rests prevents a single odd rest from swinging 3x while still
	 * moving ~56% on the first consistent observation and converging over 4-5 rests. */
	double denom = (n < 4 ? (double)n : 4.0) + 1.8;
	k += (ratio - k) / denom;
	k = pf_clamp(k, 0.35, 2.8);
	char buf[128];
	snprintf(buf, sizeof buf, "{\"k\":%.3f,\"n\":%d}", k, n + 1);
	pf_db_kv_put("notify", key, buf);
}

void pf_carryover_learn(const char *meat, double predicted_c, double actual_c)
{
	if (!pf_db_handle() || !(predicted_c > 0.3) || !(actual_c >= 0)) return;
	double ratio = pf_clamp(actual_c / predicted_c, 0.40, 2.40);
	char key[64];
	carry_key(key, sizeof key, meat);
	update_carry_kv(key, ratio, 1.0);
	double k = 1.0; int n = 0;
	kv_get_kn(key, &k, &n);
	LOGI("notify", "carry-over for %s: predicted %.1f C, rested %.1f C; correction now x%.2f over %d rest%s",
	     meat && meat[0] ? meat : "custom", predicted_c, actual_c, k, n, n > 1 ? "s" : "");
}

void pf_carryover_learn_ex(const char *meat, double thickness_mm, double cook_c, double predicted_c, double actual_c)
{
	if (!pf_db_handle() || !(predicted_c > 0.3) || !(actual_c >= 0)) return;
	pf_carryover_learn(meat, predicted_c, actual_c);
	if (thickness_mm > 0 && isfinite(cook_c)) {
		double ratio = pf_clamp(actual_c / predicted_c, 0.40, 2.40);
		double k_sp = pf_carryover_k(meat);
		char bkey[64];
		carry_bucket_key(bkey, sizeof bkey, meat, thickness_mm, cook_c);
		update_carry_kv(bkey, ratio, k_sp);
	}
}

static void ensure_food_learning_table(void)
{
	if (!pf_db_handle()) return;
	pf_db_exec(
		"CREATE TABLE IF NOT EXISTS food_learning ("
		"id INTEGER PRIMARY KEY AUTOINCREMENT,"
		"ts REAL NOT NULL,"
		"meat TEXT NOT NULL,"
		"done TEXT NOT NULL,"
		"probe TEXT,"
		"thickness_mm REAL,"
		"setpoint_c REAL,"
		"ambient_c REAL,"
		"pull_c REAL,"
		"rest_peak_c REAL,"
		"rest_target_c REAL,"
		"predicted_carry_c REAL,"
		"actual_carry_c REAL,"
		"cook_time_s REAL,"
		"rest_time_s REAL,"
		"rest_insulated INTEGER"
		");");
}

static bool food_learning_enabled_for(const char *meat, const char *done)
{
	if (!pf_set_bool("notify.food_learning_enabled", true)) return false;
	cJSON *lib = pf_set_dup("notify.food_library");
	if (!lib) return true;
	bool en = true;
	cJSON *groups = cJSON_GetObjectItemCaseSensitive(lib, "groups");
	cJSON *g;
	cJSON_ArrayForEach(g, groups) {
		const char *gn = pf_json_str(g, "name", "");
		if (meat && meat[0] && strcasecmp(gn, meat) != 0) continue;
		cJSON *items = cJSON_GetObjectItemCaseSensitive(g, "items");
		cJSON *it;
		cJSON_ArrayForEach(it, items) {
			const char *in = pf_json_str(it, "name", "");
			if (done && done[0] && strcasecmp(in, done) != 0) continue;
			if (!pf_json_bool(it, "learn", true)) en = false;
			break;
		}
	}
	cJSON_Delete(lib);
	return en;
}

static void recompute_carryover_for(const char *meat)
{
	if (!pf_db_handle()) return;
	ensure_food_learning_table();
	char key[64];
	carry_key(key, sizeof key, meat);
	sqlite3_stmt *del = NULL;
	if (sqlite3_prepare_v2(pf_db_handle(), "DELETE FROM kv WHERE ns='notify' AND (key=? OR key LIKE ?)", -1, &del, NULL) == SQLITE_OK) {
		char like[72];
		snprintf(like, sizeof like, "%s:%%", key);
		sqlite3_bind_text(del, 1, key, -1, SQLITE_TRANSIENT);
		sqlite3_bind_text(del, 2, like, -1, SQLITE_TRANSIENT);
		sqlite3_step(del);
		sqlite3_finalize(del);
	}
	sqlite3_stmt *st = NULL;
	const char *m = (meat && meat[0]) ? meat : "custom";
	if (sqlite3_prepare_v2(pf_db_handle(),
	                       "SELECT thickness_mm, setpoint_c, ambient_c, predicted_carry_c, actual_carry_c "
	                       "FROM food_learning WHERE LOWER(meat)=LOWER(?) ORDER BY ts ASC, id ASC",
	                       -1, &st, NULL) != SQLITE_OK) return;
	sqlite3_bind_text(st, 1, m, -1, SQLITE_TRANSIENT);
	while (sqlite3_step(st) == SQLITE_ROW) {
		double th = sqlite3_column_double(st, 0);
		double sp = sqlite3_column_double(st, 1);
		double amb = sqlite3_column_double(st, 2);
		double pred = sqlite3_column_double(st, 3);
		double act = sqlite3_column_double(st, 4);
		double cook_c = amb > 0 ? amb : sp;
		pf_carryover_learn_ex(m, th, cook_c > 0 ? cook_c : NAN, pred, act);
	}
	sqlite3_finalize(st);
}

static void record_food_learning(const pf_notify_probe *p, double now, double predicted_c, double actual_c)
{
	if (!pf_db_handle() || !p) return;
	if (!food_learning_enabled_for(p->meat, p->done)) {
		LOGI("notify", "food learning disabled for %s / %s; skipping record", p->meat, p->done);
		return;
	}
	ensure_food_learning_table();
	const char *meat = p->meat[0] ? p->meat : "Custom";
	const char *done = p->done[0] ? p->done : "Custom";
	double cook_time_s = (p->cook_start_t > 0 && p->rest_watch_t >= p->cook_start_t) ? (p->rest_watch_t - p->cook_start_t) : 0;
	double rest_time_s = (p->rest_watch_t > 0 && p->rest_peak_t >= p->rest_watch_t) ? (p->rest_peak_t - p->rest_watch_t) : 0;
	sqlite3_stmt *st = NULL;
	if (sqlite3_prepare_v2(pf_db_handle(),
	                       "INSERT INTO food_learning(ts,meat,done,probe,thickness_mm,setpoint_c,ambient_c,"
	                       "pull_c,rest_peak_c,rest_target_c,predicted_carry_c,actual_carry_c,cook_time_s,rest_time_s,rest_insulated) "
	                       "VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
	                       -1, &st, NULL) == SQLITE_OK) {
		sqlite3_bind_double(st, 1, pf_wall());
		sqlite3_bind_text(st, 2, meat, -1, SQLITE_TRANSIENT);
		sqlite3_bind_text(st, 3, done, -1, SQLITE_TRANSIENT);
		sqlite3_bind_text(st, 4, p->label, -1, SQLITE_TRANSIENT);
		sqlite3_bind_double(st, 5, p->pull_thick_mm > 0 ? p->pull_thick_mm : p->thickness_mm);
		sqlite3_bind_double(st, 6, isfinite(p->pull_setpoint_c) ? p->pull_setpoint_c : 0);
		sqlite3_bind_double(st, 7, isfinite(p->pull_amb_c) ? p->pull_amb_c : (isfinite(p->pull_cook_c) ? p->pull_cook_c : 0));
		sqlite3_bind_double(st, 8, p->pull_c);
		sqlite3_bind_double(st, 9, p->rest_peak_c);
		sqlite3_bind_double(st, 10, p->rest_c > 0 ? p->rest_c : p->target_c);
		sqlite3_bind_double(st, 11, predicted_c);
		sqlite3_bind_double(st, 12, actual_c);
		sqlite3_bind_double(st, 13, cook_time_s);
		sqlite3_bind_double(st, 14, rest_time_s);
		sqlite3_bind_int(st, 15, p->rest_insulated ? 1 : 0);
		sqlite3_step(st);
		sqlite3_finalize(st);
	}
	(void)now;
	pf_carryover_learn_ex(meat, p->pull_thick_mm, p->pull_cook_c, predicted_c, actual_c);
}

cJSON *pf_food_learning_list_json(pf_units units, const char *meat, const char *done)
{
	cJSON *root = cJSON_CreateObject();
	cJSON_AddBoolToObject(root, "enabled", pf_set_bool("notify.food_learning_enabled", true));
	cJSON *arr = cJSON_AddArrayToObject(root, "entries");
	if (!pf_db_handle()) return root;
	ensure_food_learning_table();
	bool has_m = meat && meat[0];
	bool has_d = done && done[0];
	const char *sql = has_m && has_d
		? "SELECT id,ts,meat,done,probe,thickness_mm,setpoint_c,ambient_c,pull_c,rest_peak_c,rest_target_c,predicted_carry_c,actual_carry_c,cook_time_s,rest_time_s,rest_insulated "
		  "FROM food_learning WHERE LOWER(meat)=LOWER(?) AND LOWER(done)=LOWER(?) ORDER BY ts DESC, id DESC LIMIT 200"
		: has_m
			? "SELECT id,ts,meat,done,probe,thickness_mm,setpoint_c,ambient_c,pull_c,rest_peak_c,rest_target_c,predicted_carry_c,actual_carry_c,cook_time_s,rest_time_s,rest_insulated "
			  "FROM food_learning WHERE LOWER(meat)=LOWER(?) ORDER BY ts DESC, id DESC LIMIT 200"
			: "SELECT id,ts,meat,done,probe,thickness_mm,setpoint_c,ambient_c,pull_c,rest_peak_c,rest_target_c,predicted_carry_c,actual_carry_c,cook_time_s,rest_time_s,rest_insulated "
			  "FROM food_learning ORDER BY ts DESC, id DESC LIMIT 200";
	sqlite3_stmt *st = NULL;
	if (sqlite3_prepare_v2(pf_db_handle(), sql, -1, &st, NULL) != SQLITE_OK) return root;
	if (has_m) sqlite3_bind_text(st, 1, meat, -1, SQLITE_TRANSIENT);
	if (has_m && has_d) sqlite3_bind_text(st, 2, done, -1, SQLITE_TRANSIENT);
	while (sqlite3_step(st) == SQLITE_ROW) {
		cJSON *o = cJSON_CreateObject();
		double th_mm = sqlite3_column_double(st, 5);
		double sp_c = sqlite3_column_double(st, 6);
		double amb_c = sqlite3_column_double(st, 7);
		double pull_c = sqlite3_column_double(st, 8);
		double peak_c = sqlite3_column_double(st, 9);
		double targ_c = sqlite3_column_double(st, 10);
		double pred_c = sqlite3_column_double(st, 11);
		double act_c = sqlite3_column_double(st, 12);
		double dc = units == PF_UNITS_C ? 1.0 : 9.0 / 5.0;
		cJSON_AddNumberToObject(o, "id", sqlite3_column_int(st, 0));
		cJSON_AddNumberToObject(o, "ts", sqlite3_column_double(st, 1));
		cJSON_AddStringToObject(o, "meat", (const char *)sqlite3_column_text(st, 2));
		cJSON_AddStringToObject(o, "done", (const char *)sqlite3_column_text(st, 3));
		cJSON_AddStringToObject(o, "probe", sqlite3_column_text(st, 4) ? (const char *)sqlite3_column_text(st, 4) : "");
		cJSON_AddNumberToObject(o, "thickness", th_mm > 0 ? (units == PF_UNITS_C ? round(th_mm) / 10.0 : round((th_mm / 25.4) * 20.0) / 20.0) : 0);
		cJSON_AddNumberToObject(o, "setpoint", sp_c > 0 ? round(pf_from_c(sp_c, units) * 10.0) / 10.0 : 0);
		cJSON_AddNumberToObject(o, "ambient", amb_c > 0 ? round(pf_from_c(amb_c, units) * 10.0) / 10.0 : 0);
		cJSON_AddNumberToObject(o, "pull_temp", round(pf_from_c(pull_c, units) * 10.0) / 10.0);
		cJSON_AddNumberToObject(o, "rest_peak", round(pf_from_c(peak_c, units) * 10.0) / 10.0);
		cJSON_AddNumberToObject(o, "rest_target", targ_c > 0 ? round(pf_from_c(targ_c, units) * 10.0) / 10.0 : 0);
		cJSON_AddNumberToObject(o, "predicted_carry", round(pred_c * dc * 10.0) / 10.0);
		cJSON_AddNumberToObject(o, "actual_carry", round(act_c * dc * 10.0) / 10.0);
		cJSON_AddNumberToObject(o, "cook_time_s", round(sqlite3_column_double(st, 13)));
		cJSON_AddNumberToObject(o, "rest_time_s", round(sqlite3_column_double(st, 14)));
		cJSON_AddBoolToObject(o, "rest_insulated", sqlite3_column_int(st, 15) != 0);
		cJSON_AddItemToArray(arr, o);
	}
	sqlite3_finalize(st);
	cJSON_AddItemToObject(root, "summary", pf_carryover_learned_json());
	return root;
}

cJSON *pf_food_learning_export_json(void)
{
	cJSON *root = cJSON_CreateObject();
	cJSON_AddNumberToObject(root, "pifire_food_learning", 1);
	cJSON_AddNumberToObject(root, "exported_at", floor(pf_wall()));
	cJSON *arr = cJSON_AddArrayToObject(root, "entries");
	if (!pf_db_handle()) return root;
	ensure_food_learning_table();
	sqlite3_stmt *st = NULL;
	const char *sql =
		"SELECT ts,meat,done,probe,thickness_mm,setpoint_c,ambient_c,pull_c,rest_peak_c,"
		"rest_target_c,predicted_carry_c,actual_carry_c,cook_time_s,rest_time_s,rest_insulated "
		"FROM food_learning ORDER BY ts ASC, id ASC";
	if (sqlite3_prepare_v2(pf_db_handle(), sql, -1, &st, NULL) != SQLITE_OK) return root;
	while (sqlite3_step(st) == SQLITE_ROW) {
		cJSON *o = cJSON_CreateObject();
		cJSON_AddNumberToObject(o, "ts", sqlite3_column_double(st, 0));
		cJSON_AddStringToObject(o, "meat", sqlite3_column_text(st, 1) ? (const char *)sqlite3_column_text(st, 1) : "");
		cJSON_AddStringToObject(o, "done", sqlite3_column_text(st, 2) ? (const char *)sqlite3_column_text(st, 2) : "");
		cJSON_AddStringToObject(o, "probe", sqlite3_column_text(st, 3) ? (const char *)sqlite3_column_text(st, 3) : "");
		cJSON_AddNumberToObject(o, "thickness_mm", sqlite3_column_double(st, 4));
		cJSON_AddNumberToObject(o, "setpoint_c", sqlite3_column_double(st, 5));
		cJSON_AddNumberToObject(o, "ambient_c", sqlite3_column_double(st, 6));
		cJSON_AddNumberToObject(o, "pull_c", sqlite3_column_double(st, 7));
		cJSON_AddNumberToObject(o, "rest_peak_c", sqlite3_column_double(st, 8));
		cJSON_AddNumberToObject(o, "rest_target_c", sqlite3_column_double(st, 9));
		cJSON_AddNumberToObject(o, "predicted_carry_c", sqlite3_column_double(st, 10));
		cJSON_AddNumberToObject(o, "actual_carry_c", sqlite3_column_double(st, 11));
		cJSON_AddNumberToObject(o, "cook_time_s", sqlite3_column_double(st, 12));
		cJSON_AddNumberToObject(o, "rest_time_s", sqlite3_column_double(st, 13));
		cJSON_AddBoolToObject(o, "rest_insulated", sqlite3_column_int(st, 14) != 0);
		cJSON_AddItemToArray(arr, o);
	}
	sqlite3_finalize(st);
	return root;
}

int pf_food_learning_import_json(const cJSON *doc)
{
	if (!doc || !pf_db_handle()) return -1;
	const cJSON *arr = cJSON_GetObjectItemCaseSensitive((cJSON *)doc, "entries");
	if (!cJSON_IsArray(arr)) {
		const cJSON *fl = cJSON_GetObjectItemCaseSensitive((cJSON *)doc, "food_learning");
		if (cJSON_IsArray(fl)) arr = fl;
		else if (cJSON_IsObject(fl)) arr = cJSON_GetObjectItemCaseSensitive((cJSON *)fl, "entries");
	}
	if (!cJSON_IsArray(arr)) return -1;
	ensure_food_learning_table();

	sqlite3_stmt *chk = NULL, *ins = NULL;
	const char *chk_sql = "SELECT 1 FROM food_learning WHERE ABS(ts - ?) < 1.0 AND LOWER(meat)=LOWER(?) AND LOWER(done)=LOWER(?) LIMIT 1";
	const char *ins_sql =
		"INSERT INTO food_learning(ts,meat,done,probe,thickness_mm,setpoint_c,ambient_c,pull_c,rest_peak_c,"
		"rest_target_c,predicted_carry_c,actual_carry_c,cook_time_s,rest_time_s,rest_insulated) "
		"VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)";
	if (sqlite3_prepare_v2(pf_db_handle(), chk_sql, -1, &chk, NULL) != SQLITE_OK) return -1;
	if (sqlite3_prepare_v2(pf_db_handle(), ins_sql, -1, &ins, NULL) != SQLITE_OK) { sqlite3_finalize(chk); return -1; }

	char seen_meats[32][64];
	int n_meats = 0;
	int added = 0;
	const cJSON *it = NULL;
	cJSON_ArrayForEach(it, arr) {
		if (!cJSON_IsObject(it)) continue;
		const char *meat = pf_json_str((cJSON *)it, "meat", "");
		const char *done = pf_json_str((cJSON *)it, "done", "");
		double ts = pf_json_num((cJSON *)it, "ts", 0);
		if (!meat[0] || ts <= 0) continue;

		sqlite3_reset(chk);
		sqlite3_bind_double(chk, 1, ts);
		sqlite3_bind_text(chk, 2, meat, -1, SQLITE_TRANSIENT);
		sqlite3_bind_text(chk, 3, done, -1, SQLITE_TRANSIENT);
		bool dup = (sqlite3_step(chk) == SQLITE_ROW);
		if (dup) continue;

		sqlite3_reset(ins);
		sqlite3_bind_double(ins, 1, ts);
		sqlite3_bind_text(ins, 2, meat, -1, SQLITE_TRANSIENT);
		sqlite3_bind_text(ins, 3, done, -1, SQLITE_TRANSIENT);
		sqlite3_bind_text(ins, 4, pf_json_str((cJSON *)it, "probe", ""), -1, SQLITE_TRANSIENT);
		sqlite3_bind_double(ins, 5, pf_json_num((cJSON *)it, "thickness_mm", 0));
		sqlite3_bind_double(ins, 6, pf_json_num((cJSON *)it, "setpoint_c", 0));
		sqlite3_bind_double(ins, 7, pf_json_num((cJSON *)it, "ambient_c", 0));
		sqlite3_bind_double(ins, 8, pf_json_num((cJSON *)it, "pull_c", 0));
		sqlite3_bind_double(ins, 9, pf_json_num((cJSON *)it, "rest_peak_c", 0));
		sqlite3_bind_double(ins, 10, pf_json_num((cJSON *)it, "rest_target_c", 0));
		sqlite3_bind_double(ins, 11, pf_json_num((cJSON *)it, "predicted_carry_c", 0));
		sqlite3_bind_double(ins, 12, pf_json_num((cJSON *)it, "actual_carry_c", 0));
		sqlite3_bind_double(ins, 13, pf_json_num((cJSON *)it, "cook_time_s", 0));
		sqlite3_bind_double(ins, 14, pf_json_num((cJSON *)it, "rest_time_s", 0));
		sqlite3_bind_int(ins, 15, pf_json_bool((cJSON *)it, "rest_insulated", false) ? 1 : 0);
		if (sqlite3_step(ins) == SQLITE_DONE) {
			added++;
			bool have = false;
			for (int m = 0; m < n_meats; m++) if (!strcasecmp(seen_meats[m], meat)) { have = true; break; }
			if (!have && n_meats < 32) pf_strlcpy(seen_meats[n_meats++], meat, sizeof seen_meats[0]);
		}
	}
	sqlite3_finalize(chk);
	sqlite3_finalize(ins);
	for (int m = 0; m < n_meats; m++) recompute_carryover_for(seen_meats[m]);
	return added;
}

int pf_food_learning_delete(int id)
{
	if (!pf_db_handle() || id <= 0) return -1;
	ensure_food_learning_table();
	char meat[64] = "";
	sqlite3_stmt *q = NULL;
	if (sqlite3_prepare_v2(pf_db_handle(), "SELECT meat FROM food_learning WHERE id=?", -1, &q, NULL) == SQLITE_OK) {
		sqlite3_bind_int(q, 1, id);
		if (sqlite3_step(q) == SQLITE_ROW && sqlite3_column_text(q, 0))
			pf_strlcpy(meat, (const char *)sqlite3_column_text(q, 0), sizeof meat);
		sqlite3_finalize(q);
	}
	sqlite3_stmt *d = NULL;
	if (sqlite3_prepare_v2(pf_db_handle(), "DELETE FROM food_learning WHERE id=?", -1, &d, NULL) != SQLITE_OK) return -1;
	sqlite3_bind_int(d, 1, id);
	sqlite3_step(d);
	int ch = sqlite3_changes(pf_db_handle());
	sqlite3_finalize(d);
	if (meat[0]) recompute_carryover_for(meat);
	return ch > 0 ? 0 : -1;
}

int pf_food_learning_clear(const char *meat, const char *done)
{
	if (!pf_db_handle()) return -1;
	ensure_food_learning_table();
	bool has_m = meat && meat[0];
	bool has_d = done && done[0];
	if (!has_m) {
		pf_db_exec("DELETE FROM food_learning;");
		pf_carryover_forget();
		return 0;
	}
	sqlite3_stmt *d = NULL;
	const char *sql = has_d
		? "DELETE FROM food_learning WHERE LOWER(meat)=LOWER(?) AND LOWER(done)=LOWER(?)"
		: "DELETE FROM food_learning WHERE LOWER(meat)=LOWER(?)";
	if (sqlite3_prepare_v2(pf_db_handle(), sql, -1, &d, NULL) != SQLITE_OK) return -1;
	sqlite3_bind_text(d, 1, meat, -1, SQLITE_TRANSIENT);
	if (has_d) sqlite3_bind_text(d, 2, done, -1, SQLITE_TRANSIENT);
	sqlite3_step(d);
	sqlite3_finalize(d);
	recompute_carryover_for(meat);
	return 0;
}

void pf_carryover_forget(void)
{
	if (!pf_db_handle()) return;
	pf_db_exec("DELETE FROM kv WHERE ns='notify' AND key LIKE 'carry:%';");
	ensure_food_learning_table();
	pf_db_exec("DELETE FROM food_learning;");
}

cJSON *pf_carryover_learned_json(void)
{
	cJSON *arr = cJSON_CreateArray();
	if (!pf_db_handle()) return arr;
	sqlite3_stmt *st = NULL;
	if (sqlite3_prepare_v2(pf_db_handle(),
	                       "SELECT key, value FROM kv WHERE ns='notify' AND key LIKE 'carry:%' ORDER BY key ASC",
	                       -1, &st, NULL) != SQLITE_OK) return arr;
	while (sqlite3_step(st) == SQLITE_ROW) {
		const char *kstr = (const char *)sqlite3_column_text(st, 0);
		const char *vstr = (const char *)sqlite3_column_text(st, 1);
		if (!kstr || !vstr) continue;
		cJSON *j = cJSON_Parse(vstr);
		if (!j) continue;
		double k = pf_json_num(j, "k", 1.0);
		int n = (int)pf_json_num(j, "n", 0);
		cJSON_Delete(j);
		if (n <= 0) continue;
		cJSON *o = cJSON_CreateObject();
		cJSON_AddStringToObject(o, "scope", kstr + 6);   /* strip "carry:" */
		cJSON_AddNumberToObject(o, "k", round(k * 100.0) / 100.0);
		cJSON_AddNumberToObject(o, "rests", n);
		cJSON_AddItemToArray(arr, o);
	}
	sqlite3_finalize(st);
	return arr;
}

/* Stateless Fourier-Biot + Wet-Bulb carryover model for callers without a live 8-node PDE state. */
double pf_carryover_model_c(double rate_c_s, double centre_c, double cook_c)
{
	if (!isfinite(cook_c) || !isfinite(centre_c) || !(rate_c_s > 1e-5)) return pf_carryover_c(rate_c_s);
	double gap = cook_c - centre_c;
	if (!(gap > 0)) return 0;
	double sear = sear_factor_c(cook_c);
	double tau = gap / rate_c_s;
	/* Fundamental 1D slab Fourier eigenvalue: tau = 4 * L^2 / (pi^2 * alpha) => L = sqrt((pi^2/4)*alpha*tau) */
	double L_hat = pf_clamp(sqrt(2.467 * 1.25e-7 * tau), 0.0045, 0.085);
	double Bi_rest = (26.0 * L_hat) / 0.46;
	double retention = Bi_rest / (3.2 + Bi_rest);
	double wet_factor = 0.0565 + 0.010 * fmin(1.0, sear);
	if (centre_c > 85.0)
		wet_factor *= fmax(0.25, 1.0 - (centre_c - 85.0) / 18.0);
	double c = gap * wet_factor * (0.20 + 1.55 * retention);
	if (rate_c_s < CARRY_FADE_RATE_C_S) c *= rate_c_s / CARRY_FADE_RATE_C_S;
	return pf_clamp(c, 0.0, CARRY_MODEL_MAX_C);
}

double pf_carryover_learned_c(double rate_c_s, double centre_c, double cook_c, const char *meat)
{
	double c = pf_carryover_model_c(rate_c_s, centre_c, cook_c) * pf_carryover_k(meat);
	return pf_clamp(c, 0.0, CARRY_LEARNED_MAX_C);
}

double pf_notify_rest_pull_c(double rest_c, double rate_c_s, double centre_c, double cook_c, const char *meat)
{
	double pull = rest_c - pf_carryover_learned_c(rate_c_s, centre_c, cook_c, meat);
	double floor_c = pf_notify_safe_pull_floor_c(meat, "", rest_c);
	if (floor_c > 0 && pull < floor_c) pull = floor_c;
	return pull > rest_c ? rest_c : pull;
}

/* Effective thermal environment driving heat into probe `si`: fuses live pit temperature, grill
 * setpoint, and the wireless probe's own companion ambient sensor (which detects local grate hot
 * spots / sear zones while preventing early cold-meat steam boundary layers from understating pit heat). */
static double effective_cook_temp_c(const pf_notify *n, const pf_sensors *s, int si, const pf_notify_probe *p)
{
	double sp_c = (n->cook_temp_c > 0 && isfinite(n->cook_temp_c)) ? n->cook_temp_c : NAN;
	double pit_c = (isfinite(n->pit_temp_c) && n->pit_temp_c > 0) ? n->pit_temp_c
	             : (s->primary >= 0 && s->primary < s->n && s->p[s->primary].valid) ? s->p[s->primary].temp_c : NAN;
	/* Anchor forward prediction to the grill setpoint when set (so preheating or lid-open dips
	 * don't under-predict), while allowing higher live pit temperatures (overshoot/sear) through. */
	double grill_c = isfinite(sp_c) ? (isfinite(pit_c) ? fmax(sp_c, pit_c) : sp_c) : pit_c;

	int a = s->p[si].companion;
	bool amb_ok = a >= 0 && a < s->n && s->p[a].valid && isfinite(s->p[a].temp_c);
	double amb = amb_ok ? s->p[a].temp_c : NAN;

	if (amb_ok && isfinite(grill_c)) {
		if (amb >= grill_c) return 0.70 * amb + 0.30 * grill_c;
		double blend = 0.50 * amb + 0.50 * grill_c;
		/* In the first ~2 min on the grate while the probe stem warms up, or inside a wet steam
		 * boundary layer, never let companion ambient drag effective grill heat >28 C below pit. */
		double min_env = p && p->hist_len < 40 ? grill_c - 10.0 : grill_c - 28.0;
		return fmax(blend, min_env);
	}
	if (amb_ok) return amb;
	return grill_c;
}

int pf_notify_set_rest(pf_notify *n, const char *label, double rest_c, int after)
{
	if (!(rest_c > 0)) return pf_notify_set_target(n, label, 0, after);
	double rate = pf_notify_probe_rate(n, label);
	pf_notify_probe *p0 = find_mut(n, label);
	double keep_mm = p0 ? p0->thickness_mm : 0;
	bool keep_ins = p0 ? p0->rest_insulated : false;
	int keep_rmin = p0 ? p0->rest_min : 0;
	if (pf_notify_set_target(n, label, pf_notify_rest_pull_c(rest_c, rate, NAN, NAN, p0 ? p0->meat : ""), after)) return -1;
	pf_notify_probe *p = find_mut(n, label);
	p->rest_c = rest_c;
	p->carry_sm_c = -1;   /* unset: the first tick seeds it from the 1D thermal model */
	p->finish_c = rest_c;
	p->thickness_mm = keep_mm;
	p->rest_insulated = keep_ins;
	p->rest_min = keep_rmin;
	p->cook_start_t = pf_now();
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
	n->timer.expired = false;
	n->timer.expired_until = 0;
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
	if (n < 10) return -1;
	double maxv = temps[0];
	for (int i = 1; i < n; i++) if (temps[i] > maxv) maxv = temps[i];
	if (target <= maxv) return -1;
	double last;
	double slope = weighted_slope(temps, n, &last);
	if (!(slope > 0)) return -1;
	double rate = slope / interval_s;   /* C per second */
	if (rate < 0.05 / 60.0) return -1;
	double gap = cook_c - last, to_go = cook_c - target, eta;
	if (isfinite(cook_c) && gap > 0 && to_go > 2.0 && gap > to_go) eta = gap / rate * log(gap / to_go);
	else eta = (target - last) / rate;
	return (eta < 0 || isinf(eta) || isnan(eta) || eta > 24 * 3600.0) ? -1 : eta;
}

double pf_notify_estimate_eta(const double *temps, int n, double target, double interval_s)
{
	return pf_notify_estimate_eta_to(temps, n, target, interval_s, NAN);
}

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
	if (!p || p->hist_len < 50) return 0;
	int cnt = p->hist_len < 100 ? p->hist_len : 100;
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

static void purge_stale_hist(pf_notify_probe *p)
{
	if (p->hist_len <= 3) return;
	double keep[3];
	int k = 3;
	for (int i = 0; i < k; i++) {
		keep[i] = p->hist[(p->hist_head - k + i + PF_ETA_SAMPLES) % PF_ETA_SAMPLES];
	}
	for (int i = 0; i < k; i++) p->hist[i] = keep[i];
	p->hist_head = k % PF_ETA_SAMPLES;
	p->hist_len = k;
	p->eta_s = -1;
	p->eta_step_s = -1;
}

static double combine_eta(double e_slope, double e_pde, double cur_c, bool has_climbed);

double pf_notify_probe_eta_to(const pf_notify *n, const char *label, double target_c)
{
	const pf_notify_probe *p = pf_notify_find(n, label);
	if (!p || p->hist_len < 1 || !(target_c > 0)) return -1;
	double lin[PF_ETA_SAMPLES];
	int cnt = p->hist_len;
	for (int i = 0; i < cnt; i++) lin[i] = p->hist[(p->hist_head - cnt + i + PF_ETA_SAMPLES) % PF_ETA_SAMPLES];
	double cur_c = lin[cnt - 1];
	if (cur_c >= target_c) return 0;
	double cook_c = p->cook_sm_c > 0 ? p->cook_sm_c : (n->cook_temp_c > 0 ? n->cook_temp_c : NAN);
	if (n->cook_temp_c > 0 && (!isfinite(cook_c) || n->cook_temp_c > cook_c + 3.0)) cook_c = n->cook_temp_c;
	double eff_mm = p->thickness_mm > 0 ? p->thickness_mm : (p->pull_thick_mm > 0 ? p->pull_thick_mm : pf_notify_default_thickness_mm(p->meat, p->done));
	double L_m = pf_clamp(eff_mm, 8.0, 180.0) / 2000.0;
	meat_thermo mt = thermo_for(p->meat, p->done, eff_mm);
	double sear_fac = sear_factor_c(cook_c);
	bool has_climbed = p->max_rate_c_s >= 0.0015;
	double e_slope = pf_notify_estimate_eta_to(lin, cnt, target_c, ETA_INTERVAL_S, cook_c);
	double e_pde = (p->pde_init && isfinite(cook_c) && cook_c > cur_c + 2.0)
		? predict_pde_eta_s(p->pde_T, p->pde_w, L_m, &mt, cook_c, sear_fac, p->flux_gain, target_c)
		: -1;
	return combine_eta(e_slope, e_pde, cur_c, has_climbed);
}

static void push_sample(pf_notify_probe *p, double c)
{
	p->hist[p->hist_head] = c;
	p->hist_head = (p->hist_head + 1) % PF_ETA_SAMPLES;
	if (p->hist_len < PF_ETA_SAMPLES) p->hist_len++;
}

static double active_thickness_mm(pf_notify_probe *p, double r_short, double r_long, double centre_c, double cook_c, double dt)
{
	if (p->thickness_mm > 0) return p->thickness_mm;
	double def_mm = pf_notify_default_thickness_mm(p->meat, p->done);
	if (!(p->pull_thick_mm > 0)) p->pull_thick_mm = def_mm;
	/* Use sustained 5-min slope once available, and never interpret a sudden pause/flip
	 * (r_short << r_long) as the cut growing thicker. */
	double rate = p->hist_len >= 50 ? r_long : r_short;
	bool paused = p->hist_len >= 50 && r_long > 1e-4 && r_short < 0.55 * r_long;
	if (!paused && p->hist_len >= 25 && rate > 0.0025 && isfinite(cook_c) && cook_c > centre_c + 10.0) {
		double tau = (cook_c - centre_c) / rate;
		double inf_mm = pf_clamp(2000.0 * sqrt(0.62 * 1.25e-7 * tau), 12.0, 115.0);
		double t_sm = p->hist_len < 60 ? 30.0 : 240.0;
		p->pull_thick_mm += (inf_mm - p->pull_thick_mm) * fmin(1.0, fmax(dt, 1.0) / t_sm);
	}
	return p->pull_thick_mm;
}

static double combine_eta(double e_slope, double e_pde, double cur_c, bool has_climbed)
{
	bool in_stall_zone = cur_c >= pf_f_to_c(145.0) && cur_c <= pf_f_to_c(176.0);
	if (e_slope > 0 && e_pde > 0) {
		/* When approaching or inside the BBQ evaporative stall, give greater weight to the
		 * wet-bulb PDE so pre-stall slope doesn't underestimate by hours. */
		double wp = in_stall_zone ? 0.70 : 0.45;
		return wp * e_pde + (1.0 - wp) * e_slope;
	}
	if (e_slope > 0) return e_slope;
	/* During initial thermal penetration lag (before heat reaches the center probe, so slope is
	 * still ~0) or an active evaporative stall (145-176 F), keep the setpoint-driven 1D PDE
	 * countdown active instead of blanking ETA to -1. */
	if (e_pde > 0 && (!has_climbed || in_stall_zone)) return e_pde;
	return -1;
}

static void recalc_eta(pf_notify_probe *p, double cook_c, double sear_fac, double eff_mm, double now)
{
	double lin[PF_ETA_SAMPLES];
	int n = p->hist_len;
	for (int i = 0; i < n; i++) lin[i] = p->hist[(p->hist_head - n + i + PF_ETA_SAMPLES) % PF_ETA_SAMPLES];
	double cur_c = n > 0 ? lin[n - 1] : 0;
	double L_m = pf_clamp(eff_mm, 8.0, 180.0) / 2000.0;
	meat_thermo mt = thermo_for(p->meat, p->done, eff_mm);
	bool has_climbed = p->max_rate_c_s >= 0.0015;   /* ~0.16 F/min: heat has reached the center probe */

	p->eta_step_s = -1;
	p->next_step[0] = 0;
	p->next_step_temp_c = 0;
	const pf_notify_step *next = NULL;
	for (int k = 0; k < p->nsteps; k++) {
		if (!p->steps[k].fired) { next = &p->steps[k]; break; }
	}
	if (next) {
		double es_temp = -1;
		if (next->temp_c > 0) {
			double es_slope = pf_notify_estimate_eta_to(lin, n, next->temp_c, ETA_INTERVAL_S, cook_c);
			double es_pde = (p->pde_init && n >= 1) ? predict_pde_eta_s(p->pde_T, p->pde_w, L_m, &mt, cook_c, sear_fac, p->flux_gain, next->temp_c) : -1;
			es_temp = combine_eta(es_slope, es_pde, cur_c, has_climbed);
		}
		double es_dur = -1;
		if (next->duration_s > 0) {
			double elapsed = next->started_t > 0 ? fmax(0.0, now - next->started_t) : 0.0;
			es_dur = fmax(0.0, (double)next->duration_s - elapsed);
		}
		double es = -1;
		if (es_temp >= 0 && es_dur >= 0) es = next->match_all ? fmax(es_temp, es_dur) : fmin(es_temp, es_dur);
		else if (es_temp >= 0) es = es_temp;
		else if (es_dur >= 0) es = es_dur;
		if (es >= 0) p->eta_step_s = es;
		snprintf(p->next_step, sizeof p->next_step, "%s", next->name);
		p->next_step_temp_c = next->temp_c;
	}

	double e_slope = pf_notify_estimate_eta_to(lin, n, p->target_c, ETA_INTERVAL_S, cook_c);
	double e_pde = (p->pde_init && n >= 1) ? predict_pde_eta_s(p->pde_T, p->pde_w, L_m, &mt, cook_c, sear_fac, p->flux_gain, p->target_c) : -1;
	double e = combine_eta(e_slope, e_pde, cur_c, has_climbed);
	if (e < 0) { p->eta_s = -1; return; }
	double prev = p->eta_s > 0 ? p->eta_s - ETA_RECALC_S : -1;
	p->eta_s = prev > 0 ? 0.6 * e + 0.4 * prev : e;
	/* Never show a next-step countdown that falls after the meat will already reach its final target. */
	if (p->eta_s > 0 && p->eta_step_s > p->eta_s) {
		p->eta_step_s = -1;
		p->next_step[0] = 0;
		p->next_step_temp_c = 0;
	}
}

/* ---- evaluation ---- */

static const char *after_text(int after)
{
	return after == PF_AFTER_SHUTDOWN ? " · Shutting down" : after == PF_AFTER_KEEPWARM ? " · Keep warm" : "";
}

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
		int dur = (int)pf_json_num(it, "duration_s", 0);
		int fs = (int)pf_json_num(it, "for_s", 0);
		if (!(t > 0) && dur <= 0) continue;
		pf_notify_step *st = &p->steps[p->nsteps++];
		memset(st, 0, sizeof *st);
		pf_strlcpy(st->name, pf_json_str(it, "name", "Step"), sizeof st->name);
		pf_strlcpy(st->rule_id, pf_json_str(it, "rule_id", ""), sizeof st->rule_id);
		cJSON *sacts = cJSON_GetObjectItem(it, "actions");
		if (cJSON_IsArray(sacts) && cJSON_GetArraySize(sacts) > 0) {
			char *atxt = cJSON_PrintUnformatted(sacts);
			if (atxt && strlen(atxt) < sizeof st->actions) pf_strlcpy(st->actions, atxt, sizeof st->actions);
			free(atxt);
		}
		st->temp_c = t > 0 ? pf_to_c(t, units) : 0;
		st->duration_s = dur > 0 ? dur : 0;
		st->for_s = fs > 0 ? fs : 0;
		st->match_all = pf_json_bool(it, "match_all", false);
		st->fired = false;
		st->started_t = 0;
		st->held_since = 0;
		for (int k = 0; k < nkeep; k++) {
			if (fabs(keep[k].temp_c - st->temp_c) < 0.01 && keep[k].duration_s == st->duration_s
			    && keep[k].for_s == st->for_s && keep[k].match_all == st->match_all && !strcmp(keep[k].name, st->name)) {
				st->fired = keep[k].fired;
				st->started_t = keep[k].started_t;
				st->held_since = keep[k].held_since;
				break;
			}
		}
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
		/* Ignore counter-sitting time before food goes onto the running grill. */
		bool on_counter = !cooking || (amb_ok && amb < 45.0 && !p->removed && !(p->amb_on >= 50.0));
		if (on_counter && !p->rest_watch) {
			p->hist_len = 0; p->hist_head = 0; p->last_sample_t = 0;
			p->amb_hist_len = 0; p->amb_hist_head = 0; p->amb_hist_last_t = 0;
			p->eta_s = -1; p->eta_step_s = -1;
			p->carry_sm_c = -1;
			p->cook_sm_c = 0;
			p->pde_init = false;
			p->max_rate_c_s = 0;
			p->pull_thick_mm = 0;
			p->last_tick_t = now;
			continue;
		}

		if (p->last_sample_t > 0 && now - p->last_sample_t > 5 * ETA_INTERVAL_S) {
			p->hist_len = 0; p->hist_head = 0; p->pde_init = false;
		}
		if (now - p->last_sample_t >= ETA_INTERVAL_S) { p->last_sample_t = now; push_sample(p, t); }

		double cook_raw = effective_cook_temp_c(n, s, si, p);
		double rate_now = p->target_c > 0 ? pf_notify_probe_rate(n, p->label) : 0;
		if (cooking && !p->removed && rate_now > p->max_rate_c_s) p->max_rate_c_s = rate_now;
		double tick_dt = p->last_tick_t > 0 ? now - p->last_tick_t : 0;
		/* Detect pit temperature regime transitions (e.g. 180 F smoke -> 225 F wrap in 3-2-1 ribs)
		 * and purge stale slow-regime samples so ETA reflects the new cooking temperature immediately
		 * without multi-minute lag from the lower-temp stage. */
		double regime_c = (n->cook_temp_c > 0 && isfinite(cook_raw)) ? fmax(cook_raw, n->cook_temp_c)
			: (n->cook_temp_c > 0 ? n->cook_temp_c : cook_raw);
		if (cooking && isfinite(regime_c) && regime_c > 40.0) {
			if (p->last_regime_cook_c > 40.0 && fabs(regime_c - p->last_regime_cook_c) >= 8.0) {
				purge_stale_hist(p);
				p->cook_sm_c = regime_c;
				p->flux_gain = 0.5 * (p->flux_gain + 1.0);
				p->last_regime_cook_c = regime_c;
			} else if (!(p->last_regime_cook_c > 40.0)) {
				p->last_regime_cook_c = regime_c;
			}
		}
		if (isfinite(cook_raw)) {
			if (!(p->cook_sm_c > 0)) p->cook_sm_c = cook_raw;
			else {
				double ctau = cook_raw > p->cook_sm_c ? 20.0 : 120.0;
				p->cook_sm_c += (cook_raw - p->cook_sm_c) * fmin(1.0, tick_dt / ctau);
			}
		}
		p->last_tick_t = now;
		double cook_c = isfinite(cook_raw) ? p->cook_sm_c : NAN;
		double eta_cook_c = (n->cook_temp_c > 0 && isfinite(cook_c) && n->cook_temp_c > cook_c + 3.0) ? n->cook_temp_c : cook_c;
		double sear_intent_c = isfinite(eta_cook_c) ? eta_cook_c : cook_c;
		double sear_fac = sear_factor_c(sear_intent_c);

		double r_short = pf_notify_probe_rate(n, p->label);
		double r_long = p->hist_len >= 50 ? pf_notify_probe_rate_long(n, p->label) : 0;
		double rate_best = r_short > r_long ? r_short : r_long;
		double eff_mm = active_thickness_mm(p, r_short, r_long, t, cook_c, tick_dt);
		double L_m = pf_clamp(eff_mm, 8.0, 180.0) / 2000.0;
		meat_thermo mt = thermo_for(p->meat, p->done, eff_mm);

		/* Step live 8-node 1D radial finite-volume thermal + wet-bulb observer while on the grill */
		if (cooking && !p->removed && isfinite(cook_c) && cook_c > t) {
			if (!p->pde_init) {
				for (int k = 0; k < PDE_NODES; k++) p->pde_T[k] = t;
				/* Seed mild initial skin warmup so second-1 forward solver starts smoothly */
				p->pde_T[PDE_NODES - 1] = t + 0.12 * (cook_c - t);
				p->pde_w = 1.0;
				p->flux_gain = 1.0;
				p->pde_last_t = now;
				p->pde_init = true;
			} else if (now > p->pde_last_t) {
				double pdt = fmin(15.0, now - p->pde_last_t);
				p->pde_last_t = now;
				double before_p = pde_probe_temp(p->pde_T, L_m);
				pde_step(p->pde_T, &p->pde_w, 0.0, pdt, L_m, &mt, cook_c, sear_fac, p->flux_gain, false, p->rest_insulated);
				double after_p = pde_probe_temp(p->pde_T, L_m);
				double r_pde = pdt > 0 ? (after_p - before_p) / pdt : 0;

				/* Shift profile to anchor core reading to measured probe temp while preserving outer gradient */
				double err_c = t - after_p;
				for (int k = 0; k < PDE_NODES; k++) {
					double w_shift = k == PDE_NODES - 1 ? 0.35 : 1.0;
					p->pde_T[k] += err_c * w_shift;
				}
				if (p->pde_T[PDE_NODES - 1] < p->pde_T[0]) p->pde_T[PDE_NODES - 1] = p->pde_T[0];
				if (p->pde_T[PDE_NODES - 1] > cook_c) p->pde_T[PDE_NODES - 1] = cook_c;

				/* When explicit cut thickness is known, adapt surface heat-flux observer gain from
				 * measured vs predicted climb rate; when thickness is inferred from slope, keep 1.0
				 * so thickness and flux_gain never double-count the same slope. */
				if (p->thickness_mm > 0 && p->hist_len >= 20 && rate_best > 0.002 && r_pde > 0.0004) {
					double want_fg = pf_clamp(rate_best / r_pde, 0.55, 1.85);
					p->flux_gain += (want_fg - p->flux_gain) * fmin(1.0, pdt / 45.0);
				} else if (!(p->thickness_mm > 0)) {
					p->flux_gain = 1.0;
				}
			}
		}

		/* Track cook start time for food-learning duration logging */
		if (p->target_c > 0 && p->cook_start_t <= 0 && !p->resting) p->cook_start_t = now;

		/* Wireless ambient removal detection: only trigger automatically when ambient drops
		 * >= 50 F (27.8 C) within 45 s AND (when pit temp is available) is >= 50 F below the
		 * current measured pit temp (never above pit temp), sustained for 2 readings.
		 * Requiring both an active ambient drop and >=50 F below pit prevents lid-open dips
		 * (pit drops with ambient) and cooler rack zones (no sudden ambient drop) from falsely
		 * triggering rest. If ambient climbs back onto the grill, cancel auto-entered rest. */
		{
			double amb_max_45s = 0.0;
			double pit_c = (isfinite(n->pit_temp_c) && n->pit_temp_c > 0) ? n->pit_temp_c
			             : (s->primary >= 0 && s->primary < s->n && s->p[s->primary].valid && isfinite(s->p[s->primary].temp_c))
			               ? s->p[s->primary].temp_c : NAN;
			bool pit_ok = isfinite(pit_c) && pit_c > 0;
			if (amb_ok && !p->removed) {
				if (p->amb_hist_len == 0 || now - p->amb_hist_last_t >= 1.0) {
					p->amb_hist_t[p->amb_hist_head] = now;
					p->amb_hist_c[p->amb_hist_head] = amb;
					p->amb_hist_head = (p->amb_hist_head + 1) % PF_AMB_HIST;
					if (p->amb_hist_len < PF_AMB_HIST) p->amb_hist_len++;
					p->amb_hist_last_t = now;
				}
				for (int k = 0; k < p->amb_hist_len; k++) {
					int idx = (p->amb_hist_head - p->amb_hist_len + k + PF_AMB_HIST) % PF_AMB_HIST;
					if (now - p->amb_hist_t[idx] <= REMOVE_WINDOW_S && p->amb_hist_c[idx] > amb_max_45s)
						amb_max_45s = p->amb_hist_c[idx];
				}
				if (amb_max_45s > 0.0) p->amb_on = amb_max_45s;
			}
			bool amb_dropped = amb_ok && amb_max_45s > t + 8.0 && (amb_max_45s - amb) >= REMOVE_DROP_C;
			bool below_pit = !pit_ok || (pit_c - amb) >= REMOVE_DROP_C;
			if (amb_dropped && below_pit && !p->removed && p->target_c > 0) {
				if (++p->removed_n >= 2) {
					p->removed = true;
					p->auto_removed = true;
					p->resting = true;
					p->rest_done = false;
					p->rest_end_t = p->rest_min > 0 ? now + p->rest_min * 60.0 : 0;
					p->rest_watch = true; p->pull_c = t; p->pull_rate = rate_now;
					p->pull_predicted_c = p->carry_sm_c > 0 ? p->carry_sm_c : 0;
					p->pull_cook_c = cook_c;
					p->pull_thick_mm = eff_mm;
					p->pull_amb_c = amb_max_45s > 0 ? amb_max_45s : cook_c;
					p->pull_setpoint_c = n->cook_temp_c;
					p->rest_peak_c = t; p->rest_peak_t = now; p->rest_watch_t = now;
					char key[96];
					snprintf(key, sizeof key, "RULE_probe-target:%.32s", p->label);
					pf_alarms_ack(key);
					LOGI("notify", "%s came off the heat at %.1f C (ambient %.0f C, dropped %.0f C in <=45s); entering rest (%d min)",
					     p->label, t, amb, amb_max_45s - amb, p->rest_min);
				}
			} else if (amb_ok && p->removed && p->amb_on > 60.0 && amb > p->amb_on - 15.0) {
				p->removed = false; p->removed_n = 0;
				p->amb_hist_len = 0; p->amb_hist_head = 0; p->amb_hist_last_t = 0;
				if (p->auto_removed) {
					p->auto_removed = false;
					p->resting = false;
					p->rest_done = false;
					p->rest_end_t = 0;
					p->rest_watch = false;
					LOGI("notify", "%s ambient recovered to %.0f C; returned to grill, cancelling auto-rest", p->label, amb);
				}
				/* Probe returned to the grill (e.g. after wrapping ribs or closing lid): purge stale slope. */
				purge_stale_hist(p);
			} else if (!p->removed) p->removed_n = 0;
		}

		/* Dynamic carryover & take-off calculation for targeted probes */
		if (p->target_c > 0 && !p->reached && !p->rest_watch) {
			double raw = 0;
			if (p->pde_init && isfinite(cook_c) && cook_c > t + 2.0) {
				if (p->rest_c > 0) {
					/* Bisection for exact pull temp where pull + k * pde_carry(pull) == rest_c */
					double aim = p->rest_c;
					double k_corr = pf_carryover_k_ex(p->meat, eff_mm, cook_c);
					double lo = fmax(t - 2.0, p->rest_c - CARRY_LEARNED_MAX_C), hi = p->rest_c;
					if (lo > hi) lo = hi;
					double carry_at_pull = 0;
					for (int it = 0; it < 8; it++) {
						double mid = 0.5 * (lo + hi);
						double c_mid = predict_pde_carryover_at_pull_c(p->pde_T, p->pde_w, L_m, &mt, cook_c, sear_fac, p->flux_gain, mid, p->rest_insulated);
						carry_at_pull = c_mid;
						if (mid + c_mid * k_corr > aim) hi = mid;
						else lo = mid;
					}
					raw = pf_clamp(carry_at_pull, 0.0, CARRY_MODEL_MAX_C);
				} else {
					raw = pf_clamp(simulate_rest_rise_c(p->pde_T, p->pde_w, L_m, &mt, cook_c, sear_fac, p->flux_gain, p->rest_insulated), 0.0, CARRY_MODEL_MAX_C);
				}
				/* When explicit thickness was NOT given and a climb has stalled near target, fade carryover gently.
				 * Only fade once the meat has actually started climbing (never during initial penetration lag). */
				if (!(p->thickness_mm > 0) && p->hist_len >= 50 && p->max_rate_c_s >= CARRY_FADE_RATE_C_S && rate_best < CARRY_FADE_RATE_C_S)
					raw *= rate_best / CARRY_FADE_RATE_C_S;
			} else {
				raw = pf_carryover_model_c(rate_best, t, cook_c);
			}

			if (!(p->carry_sm_c >= 0) || (p->carry_sm_c < 0.1 && raw > 0.3)) {
				p->carry_sm_c = raw;
			} else {
				/* Fast 35 s convergence during initial 3 min on grate; settled 300 s smoothing thereafter */
				double tau = (raw > p->carry_sm_c && p->hist_len < 60) ? 35.0 : CARRY_SMOOTH_S;
				p->carry_sm_c += (raw - p->carry_sm_c) * fmin(1.0, tick_dt / tau);
			}

			if (p->rest_c > 0) {
				double k_corr = pf_carryover_k_ex(p->meat, eff_mm, cook_c);
				double carry = pf_clamp(p->carry_sm_c * k_corr, 0.0, CARRY_LEARNED_MAX_C);
				double off = p->rest_c - carry;
				double safe_floor = pf_notify_safe_pull_floor_c(p->meat, p->done, p->rest_c);
				if (safe_floor > 0 && off < safe_floor) off = safe_floor;
				if (off > p->rest_c) off = p->rest_c;
				if (p->target_c > 0 && t >= p->target_c - CARRY_FREEZE_C && off > p->target_c) off = p->target_c;
				p->target_c = off;
			}

			/* Wired probes (no ambient sensor): if cooking stops while close to target, start rest_watch */
			if (!amb_ok && !cooking && p->carry_sm_c > 0.3 && t >= p->target_c - 15.0) {
				p->rest_watch = true; p->pull_c = t; p->pull_rate = rate_now;
				p->pull_predicted_c = p->carry_sm_c;
				p->pull_cook_c = cook_c;
				p->pull_thick_mm = eff_mm;
				p->pull_amb_c = amb_ok ? amb : cook_c;
				p->pull_setpoint_c = n->cook_temp_c;
				p->rest_peak_c = t; p->rest_peak_t = now; p->rest_watch_t = now;
			}
		}

		/* Watch post-removal rest peak and update hierarchical Empirical-Bayes carryover calibration */
		if (p->rest_watch) {
			/* For wired probes (no companion ambient) where alarm fired while grill is still running,
			 * do not count continued full-rate on-grate cooking before removal as resting carryover:
			 * advance pull_c until grill stops OR climb decelerates sharply below on-grate pace. */
			if (!amb_ok && cooking && p->max_rate_c_s > 0.004 && rate_now > 0.65 * p->max_rate_c_s && now - p->rest_watch_t < 300.0) {
				p->pull_c = t;
				p->rest_peak_c = t;
				p->rest_peak_t = now;
			}
			if (t > p->rest_peak_c) { p->rest_peak_c = t; p->rest_peak_t = now; }
			if (amb_ok && amb < 40.0 && t <= amb + 3.0) {
				LOGI("notify", "%s reads the air its ambient sensor reads: the probe is out of the meat, nothing learned", p->label);
				p->rest_watch = false;
			} else if (p->rest_peak_c - t >= 1.1) {
				if ((p->rest_peak_c - t) / fmax(now - p->rest_peak_t, 1.0) < 0.1) {
					double predicted = p->pull_predicted_c, actual = p->rest_peak_c - p->pull_c;
					record_food_learning(p, now, predicted, actual);
				} else {
					LOGI("notify", "%s fell straight off its peak: the probe came out, nothing learned", p->label);
				}
				p->rest_watch = false;
			} else if (now - p->rest_watch_t > 1800) {
				p->rest_watch = false;
			}
		}

		/* Rest phase timer completion */
		if (p->resting && !p->rest_done && p->rest_end_t > 0 && now >= p->rest_end_t) {
			p->rest_done = true;
			pf_events_emit("Probe_Rest_Done", "Rest Complete", "%s rested %d min · %.0f%s", name, p->rest_min, pf_from_c(t, units), u);
			pf_alarms_flash_probe_code("Probe_Rest_Done", p->label, name, "REST");
			LOGI("notify", "%s rest complete (%d min) at %.1f C", p->label, p->rest_min, t);
		}

		if (p->target_c > 0 && !p->reached && !p->resting && !p->removed) {
			if (t >= p->target_c) {
				/* Wireless probes start rest_watch on actual ambient drop (removal from heat);
				 * wired probes (no companion ambient) start rest_watch here with on-grate guard above. */
				if (p->rest_c > 0 && !p->removed && !amb_ok) {
					p->rest_watch = true; p->pull_c = t; p->pull_rate = rate_now;
					p->pull_predicted_c = p->carry_sm_c;
					p->pull_cook_c = cook_c;
					p->pull_thick_mm = eff_mm;
					p->pull_amb_c = amb_ok ? amb : cook_c;
					p->pull_setpoint_c = n->cook_temp_c;
					p->rest_peak_c = t; p->rest_peak_t = now; p->rest_watch_t = now;
				}
				p->reached = true;
				p->eta_s = -1;
				{
					char rpath[128], rid[48];
					snprintf(rpath, sizeof rpath, "notify.probe_target_rules.%s", p->label);
					pf_set_str(rpath, rid, sizeof rid, "");
					if (rid[0]) pf_rules_trigger_id(rid, p->label);
					snprintf(rpath, sizeof rpath, "notify.probe_target_actions.%s", p->label);
					cJSON *tacts = pf_set_dup(rpath);
					if (cJSON_IsArray(tacts) && cJSON_GetArraySize(tacts) > 0) pf_rules_trigger_actions(tacts, p->label);
					cJSON_Delete(tacts);
				}
				if (p->after != PF_AFTER_NONE) { n->pending_action = p->after; p->after = PF_AFTER_NONE; }
			} else if (do_eta) {
				recalc_eta(p, eta_cook_c, sear_fac, eff_mm, now);
			}
		}

		load_steps(p, units);
		/* If the meat is already well past a later temperature step (e.g. 199 F past a 165 F Wrap
		 * after a restart or late probe insert), silently retire that step and any earlier steps
		 * so stale timed actions like Spritz can never linger near finish. */
		for (int j = p->nsteps - 1; j >= 0; j--) {
			if (!p->steps[j].fired && p->steps[j].temp_c > 0 && t >= p->steps[j].temp_c + 2.0) {
				for (int m = 0; m <= j; m++) p->steps[m].fired = true;
				break;
			}
		}
		pf_notify_step *next_st = NULL;
		for (int k = 0; k < p->nsteps; k++) {
			if (!p->steps[k].fired) { next_st = &p->steps[k]; break; }
		}
		if (next_st) {
			if (cooking && next_st->started_t <= 0) next_st->started_t = now;
			bool has_temp = next_st->temp_c > 0;
			bool has_dur = next_st->duration_s > 0;
			bool temp_met = has_temp && t >= next_st->temp_c;
			bool dur_met = has_dur && next_st->started_t > 0 && (now - next_st->started_t) >= next_st->duration_s;
			bool met = (has_temp && has_dur)
				? (next_st->match_all ? (temp_met && dur_met) : (temp_met || dur_met))
				: (temp_met || dur_met);
			bool held_ok = met;
			if (next_st->for_s > 0) {
				if (!met || !cooking) {
					next_st->held_since = 0;
					held_ok = false;
				} else {
					if (next_st->held_since <= 0) next_st->held_since = now;
					held_ok = (now - next_st->held_since) >= next_st->for_s;
				}
			}
			if (cooking && held_ok) {
				next_st->fired = true;
				if (next_st->actions[0]) {
					cJSON *acts = cJSON_Parse(next_st->actions);
					if (acts) { pf_rules_trigger_actions(acts, p->label); cJSON_Delete(acts); }
				} else if (next_st->rule_id[0]) {
					pf_rules_trigger_id(next_st->rule_id, p->label);
				} else {
					pf_events_emit("Probe_Step", next_st->name, "%s: %s · %.0f%s", name, next_st->name, pf_from_c(t, units), u);
					pf_alarms_flash_probe_code("Probe_Step", p->label, name, next_st->name);
				}
				next_st = NULL;
				for (int k = 0; k < p->nsteps; k++) {
					if (!p->steps[k].fired) { next_st = &p->steps[k]; break; }
				}
				if (next_st && cooking) next_st->started_t = now;
			}
		}
		if (next_st) {
			pf_strlcpy(p->next_step, next_st->name, sizeof p->next_step);
			p->next_step_temp_c = next_st->temp_c;
			/* Keep timer-only or hybrid countdown fresh every tick */
			if (next_st->duration_s > 0) {
				double rem = next_st->started_t > 0 ? fmax(0.0, (double)next_st->duration_s - (now - next_st->started_t)) : (double)next_st->duration_s;
				if (next_st->temp_c <= 0) p->eta_step_s = rem;
				else if (p->eta_step_s >= 0) p->eta_step_s = next_st->match_all ? fmax(p->eta_step_s, rem) : fmin(p->eta_step_s, rem);
				else p->eta_step_s = rem;
			}
		} else {
			p->next_step[0] = 0;
			p->next_step_temp_c = 0;
			p->eta_step_s = -1;
		}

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

	if (n->timer.expired && now >= n->timer.expired_until) {
		n->timer.expired = false;
		n->timer.expired_until = 0;
	}
	if (n->timer.running && !n->timer.paused && now >= n->timer.end_t) {
		int after = n->timer.after;
		int mins = (int)(n->timer.duration / 60), secs = (int)n->timer.duration % 60;
		LOGI("notify", "timer complete (%d:%02d%s)", mins, secs, after_text(after));
		pf_notify_timer_cancel(n);
		n->timer.expired = true;
		n->timer.expired_until = now + 8.0;
		if (after != PF_AFTER_NONE) n->pending_action = after;
	}
}

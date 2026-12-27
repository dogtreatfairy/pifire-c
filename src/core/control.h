#pragma once
/* Mode state machine + cycle engine + safety. Driven by pf_control_step(now) from the control
 * thread (real time) or from tests (fake time). All temperatures Celsius. */
#include "core/cycle.h"
#include "core/notify.h"
#include "features/recipe.h"
#include "features/rules.h"
#include "pifire/common.h"
#include "pifire/controller.h"
#include "probes/probes.h"

#define PF_SS_MAX 8

typedef struct {
	pf_units units;
	int pit_combine;     /* multi-pit mode: 0 = avg (default), 1 = max (highest), 2 = min (lowest) */
	double hold_cycle_s, smoke_on_s, smoke_off_s;
	int pmode;
	double u_min, u_max;
	bool lid_detect; double lid_threshold_pct, lid_pause_s;
	double lid_resume_rise_c;   /* the climb off the low that says the lid is back on */
	bool fan_pid;
	/* safety */
	double max_temp_c, restart_hot_c;
	double min_target_c, max_target_c;   /* the set points the grill accepts */
	double smoke_min_c;                  /* Smoke's working temperature: P-mode keeps it at or above */
	/* power loss: whether to pick a cook back up, and how long a loss may be */
	bool power_loss_recovery; double power_loss_max_s;
	int reignite_retries;
	bool allow_manual;
	double manual_override_s, igniter_max_on_s, auger_max_on_s, probe_fault_s, error_cooldown_fan_s;
	bool   use_library;         /* let measured anchors override the typed-in PB/Ti/Td */
	/* Flame-out: how far the pit may fall from where the fire had it, whether that relights or
	 * stops, and how long the igniter proves the fire after a set-point decrease. */
	bool   relight_enabled;
	double relight_drop_c, relight_prove_s, relight_confirm_s;
	/* Smart Start: a rise within the time proves ignition; a larger one ends startup */
	double ss_prove_s, ss_prove_rise_c, ss_exit_rise_c;
	/* startup / shutdown */
	double prime_on_startup_g;
	pf_mode after_startup_mode; double after_startup_setpoint_c;
	int ss_n; double ss_ranges_c[PF_SS_MAX];
	struct { double augerontime; int p_mode; } ss_prof[PF_SS_MAX + 1];
	int startup_pwm_duty;
	double shutdown_s; bool auto_power_off;
	/* smoke plus */
	bool splus_default; double splus_max_c, splus_on_s, splus_off_s; int splus_duty; bool splus_ramp;
	/* pwm fan */
	bool dc_fan, pwm_control_default; double pwm_update_s; int pwm_hz, pwm_min_duty, pwm_max_duty;
	int pwm_n; double pwm_ranges_c[PF_SS_MAX]; int pwm_profiles[PF_SS_MAX + 1];
	double augerrate; bool prime_ignition;
	double keepwarm_c; bool keepwarm_splus;
	double history_sample_s; bool clear_history_on_startup;
	char controller_id[32];
} pf_cfg;

typedef struct {
	/* Smart Start, in Startup and Relight: ignition is proven by a rise over the lowest reading */
	bool   ss_active, ss_proven;
	double ss_baseline_c;       /* lowest filtered pit since the light began */
	double ss_deadline;         /* the rise by then; once proven, the exit rise by then */
	double ss_budget_s;         /* dynamic startup prove budget (ambient + learned) */
	double ss_above_since;      /* when the filtered pit first held the rise, 0 if it is not */
	double ss_start, ss_entry_c; /* when the light began, and the filtered pit then */
	bool   ss_held;             /* proven by a hot pit held up, rather than by a rise */
	double ss_flat_c, ss_flat_t; /* the lowest reading and since when it has not slipped */
	double filt_c;              /* filtered pit (PROVE_FILTER_S) */
	double fire_c;              /* the pit the fire is judged on: filtered over FIRE_FILTER_S, so a flare is not a peak and a gust not a fall */
	double fall_since;          /* when the pit first read a flame-out's drop under its reference; 0 while it does not */
	double fall_start_c;        /* filtered pit when fall_since started, to detect upward recovery */
	double jump_ref_c, jump_ref_t, jump_said_t;   /* the raw pit three seconds ago, for the jump diagnostic */
	/* flame supervision in Smoke and Hold */
	double peak_c;              /* the highest the pit has been since it left startup (NAN outside) */
	bool   heating;             /* from the end of startup until the working temperature */
	double handover_c;          /* the pit when startup handed over */
	bool   established;         /* the pit has climbed exit_rise past the handover */
	double progress_c, progress_t;   /* where and when the pit last gained while heating */
	bool   stepdown_armed;      /* a coast: the pit above the working temperature, coming down to it */
	bool   proving;             /* igniter on after the pit reached a lowered set point */
	bool   reached;             /* the pit has been at the working temperature in this mode */
	bool   stall_said;          /* "not heating" reported for this stall */
	double prove_until;
	double last_sp_c;           /* the set point on the previous tick, to notice it being changed */
	int    reignite_retries_left;
	pf_mode reignite_last;
	double primary_invalid_since;
	double igniter_on_since;
	bool   igniter_locked_out;
	int    ctrl_fault_count;
	double error_fan_until;
	double error_pit_c;         /* the pit when the error was raised (the overtemperature fan watches it) */
	bool   stop_overtemp_said;
	char   error_code[32];
	char   error_msg[128];
} pf_safety;

typedef struct {
	pf_cfg cfg;
	bool sim;
	/* mode */
	pf_mode mode, next_mode;
	double mode_start;
	/* When the grill was last given something new to aim at: a mode change or a new set point.
	 * A pit below its target is only worth reporting once it has had time to climb, and this is
	 * what "had time" is measured from. */
	double aim_since;
	/* the pit when the aim was given, and the smoothed countdown to it: see setpoint_countdown() */
	double aim_pit_c, eta_s, eta_last_t;
	double climb_t0_c, climb_start_t;
	double startup_t0_c, startup_pred_s, startup_hold_eta_s;
	bool   climb_dirty;
	/* a checkpoint of the cook, written every few seconds while one is on, for power-loss recovery */
	char checkpoint_path[512]; double checkpoint_t; bool checkpoint_on_disk;
	bool req_pending; pf_mode req_mode; double req_setpoint_c; bool req_prime_then_startup;
	double setpoint_c;
	bool s_plus, pwm_control; int duty_cycle;
	/* cycle + controller */
	pf_cycle cycle; pf_cycle_cfg ccfg;
	const pf_controller_ops *cops; void *cinst; pf_env cenv; pf_ctrl_dbg dbg;
	double u_raw, u_applied; int saturated; bool ctrl_reset_needed;
	/* The starting Proportional Band, Integral Time and Derivative Time as last seen, so a change
	 * typed on the controller page can be told apart from the daemon writing back a tuning. */
	double typed_gains[3];
	bool target_reached;
	bool fan_pid_active;
	/* lid / fan */
	bool lid_open; double lid_open_until;
	double lid_low_c;           /* the lowest the pit has been since the lid opened: the pause ends once it has climbed back from there */
	double lid_pre_u;           /* auger duty right before the lid opened, so cold-weather holds aren't starved by a low u_ff */
	bool lid_recovering; double lid_recover_t;   /* gentle post-lid smart recovery ramp to setpoint */
	/* A lid event: the pit falling faster than a grill can cool by itself, and the recovery after it.
	 * Recognised whether or not the feed pause is switched on, so notifications and learning can
	 * tell a cook checking the meat from a fire going out. */
	bool lid_event; double lid_event_t;
	char restart_reason[96]; double restart_wall; bool restart_resumed;
	int recoveries;            /* power-loss/crash recoveries already made during this cook */
	double auger_rest_until;   /* after the auger cap trips, it stays off until then */
	double lid_hist_t[40], lid_hist_c[40]; int lid_hist_n, lid_hist_head; double lid_hist_last;
	double fan_toggle_t, fan_update_t; bool fan_ramping; double ramp_end_t;
	/* manual */
	double manual_until[PF_OUT_COUNT];
	/* prime / startup / shutdown */
	double prime_duration_s, prime_amount_g, prime_setpoint_c;
	pf_mode prime_after_mode;
	int ss_profile;
	double pit_rate_c_min, pit_rate_last_c, pit_rate_last_t;   /* filtered pit slope, C per minute (30 s) */
	double pit_trend_c_min;                                    /* multi-cycle pit trend, C per minute (~3 cycles) */
	bool   stop_targets_cleared;                               /* true once post-Stop 15 min target cleanup has run */
	pf_safety safety;
	pf_notify notify;
	struct {
		bool active, triggered, waiting;   /* waiting = paused for the user after a trigger */
		bool lead_fired;      /* the "ten minutes until you wrap" warning went out for this step */
		/* The signals only a person/food-load can give, latched for as long as the step lasts:
		 * a tap, lid open, or a food probe placed onto the heat (+10 F ambient rise in 30 s).
		 * All are cleared when the step changes. */
		bool prompt_given, lid_seen, probe_heat_seen, needs_lid;
		struct {
			double last_t;
			int head, count;
			double temps[PF_MAX_PROBES][128];
			double times[128];
		} heat_hist;
		/* per-step overrides the cook sets while the run is going: 1 = pause when this step ends
		 * until the cook continues, 2 = skip this step when the run reaches it */
		unsigned char flags[16];
		bool wants_prompt;    /* this step's ending mentions the cook at all */
		bool said;            /* the step's message has gone out */
		/* When the step ends, parsed once when it begins, and the clocks behind any "for N
		 * minutes" inside it. */
		cJSON *ends;
		pf_rules_clocks clocks;
		double last_eval;
		/* The recipe finished and left a fire burning. A recipe that ends in Shutdown puts itself
		 * out; one that does not has handed a lit grill back with nothing managing it, and the
		 * cook has to be told and asked what to do about it. */
		bool left_running;
		int step;
		double step_start;
		double at_temp_since; /* when a Hold step's pit first reached its set point: its clock starts here, not at the step */
		double eta_s;         /* seconds until this step is due to end, -1 unknown; published */
		double clock_s;       /* seconds left on the step's own clock term alone, -1 when it has none; published */
		pf_recipe r;
	} recipe;
	/* learning: steady-state observation window and startup-rise identification */
	struct {
		double steady_since, last_obs_t, last_disturb_t;
		double u_sum, pit_sum, pit_sq; int n;
		double u_ff;
		double rise_t0, rise_T0_c, rise_u_sum; int rise_n; double rise_t28, rise_t63, rise_arrived_t, rise_sp_c;
		double sp_seen_c, sp_since; bool sp_reached, rise_active, rise_from_step;
	} learn;
	/* relay autotune (core-owned; controller update() is bypassed while active) */
/* Half-cycles kept. The conditioning can spend eight of these -- two centrings and two resizes,
 * two crossings each -- and the settling test needs two consecutive cycles that agree, so a budget
 * of fourteen left a well-behaved run barely three cycles to settle in. It is the time limit that
 * is meant to end a hopeless run, not the crossing count ending a healthy one early. */
#define PF_AT_MAX 24
#define PF_AT_MIN_CROSS 5   /* the fewest crossings that can produce a result: two full cycles after the centring */
	struct {
		bool active; int phase; double u_center, h, hyst_c, start_t, last_cross_t;
		/* A ceiling on the swing, set once the relay has shown that the swing it was given
		 * produces far more amplitude than the measurement needs, so that re-centring cannot put
		 * the oversized swing back. Zero until then. */
		double h_cap;
		/* and the other way: a swing deliberately grown because the oscillation was too thin to
		 * read must not be undone by the next re-centring, which sizes the swing from the room
		 * around the centre and knows nothing about why it was widened. */
		double h_floor;
		int resizes;            /* swing resizes this run, kept apart from the centring budget */

		/* `halves` holds the time between successive crossings. A full oscillation is one half
		 * plus the next, which is not the same as twice either one: a grill heats far faster
		 * than it cools, so its limit cycle is lopsided. */
		/* Per half-cycle: how long it lasted and the highest and lowest the pit reached in it.
		 * A full oscillation is two halves, and its amplitude spans both, so the peaks are kept
		 * separately rather than collapsed into one span. */
		double peak_max, peak_min; int crossings;
		double halves[PF_AT_MAX]; double hi_peak[PF_AT_MAX]; double lo_peak[PF_AT_MAX];
		int recentres;          /* times the swing has been re-centred after a stalled half-cycle */
		double err_at_move;     /* pit error when the centre last moved, to notice the pit walking away */
		double last_recentre_t; /* the grill needs time to answer a new centre before it is judged again */
		/* The duty actually delivered on each half of the swing. The cycle engine clamps to
		 * [u_min, u_max], so on a grill that holds a low set point on very little fuel the low
		 * half arrives at the minimum feed rather than where it was aimed. The ultimate gain is
		 * computed from the size of the swing, so it has to be the delivered size, not the
		 * requested one. */
		double hi_sum, lo_sum; int hi_n, lo_n;
		/* The feed delivered over the full cycle just finished. At a limit cycle the average of a
		 * relay's output over one period is the load the plant actually needs, so this is the
		 * grill's own answer to "what does it take to hold this?" and where the centre belongs. */
		double cyc_sum; int cyc_n;
		double worst_split;     /* the most lopsided full cycle seen, as time-high / time-low */
		int adjusts;            /* times the relay has been re-conditioned (centre or swing) */
		double last_c_step;     /* how far the last centring moved, so a run can tell converging from wandering */
		int adjust_at_cross;    /* the crossing it was last conditioned at: what follows is the measurement */
		/* Where the swing actually sat, over the cycles the result is taken from. A limit cycle
		 * that averages off the set point is measuring the grill somewhere other than where it is
		 * being asked to hold, and every number that comes out of it inherits the error. */
		double meas_err_sum; int meas_err_n;
		double last_load;       /* the average feed the last complete cycle delivered */
		char note[64];
	} autotune;
	/* sensors */
	pf_sensors sensors; double pit_c; bool pit_valid; double ambient_c; bool ambient_from_probe;
	double sensors_seen_t, sensors_seen_real; bool sensors_stale_said;   /* when the sensor snapshot last changed, on the real clock */
	bool shutdown_in_prev;      /* the shutdown input on the previous tick: it acts on the press */
	/* bookkeeping */
	double auger_on_since, auger_total_on_s, cook_start_wall, cook_max_pit_c;
	/* pit oscillation tracker around current Hold setpoint (last up to 5 cycles since first crossing) */
	struct {
		double sp_c;
		bool   crossed;
		int    side;       /* +1 above sp_c, -1 below sp_c, 0 uninitialized */
		int    crossings;
		double cur_hi_c, cur_lo_c;
		double hi_ring[5], lo_ring[5];
		int    hi_head, hi_n, lo_head, lo_n;
	} osc;
	int hopper_pct;
	int hopper_ref_pct;
	double hopper_ref_t, hopper_ref_auger_s, hopper_eta_s, hopper_eta_t;
	double last_step;
	bool power_off_requested;
} pf_control;

void pf_control_init(pf_control *c, bool sim);
/* Size the relay's swing to the room around its centre, honouring the cap and floor a run has
 * learned. Exposed so the tests can check that a deliberate widening survives a re-centring. */
void pf_control_autotune_size(pf_control *c);
/* Have the last two oscillations agreed closely enough to call this a limit cycle? A run that
 * cannot say yes has measured a transient, and files nothing. Exposed for the tests. */
bool pf_control_autotune_settled(const pf_control *c);
void pf_control_shutdown(pf_control *c);
void pf_control_reload_settings(pf_control *c);
/* One tick: consume commands, read sensors, run mode logic + safety, drive outputs, publish status. */
void pf_control_step(pf_control *c, double now);
/* Request a mode change (from the queue handler or tests). setpoint_c <= 0 keeps the current one. */
void pf_control_request(pf_control *c, pf_mode mode, double setpoint_c);
/* Called once after the first sensor poll: handle unclean-restart recovery. */
void pf_control_boot_check(pf_control *c, bool unclean_restart, bool resuming, double now);
/* Power-loss recovery: the checkpoint the last daemon wrote while cooking, read after an unclean
 * start. Within safety.power_loss.max_s of it the cook is taken back up through a relight of
 * safety.power_loss.igniter_s; beyond that the grill goes to Error and stays there, since a pot
 * that has been out for that long has to be looked at before it is lit again. Returns true when
 * it decided the mode (either way). */
bool pf_control_recover(pf_control *c, const char *json, double now);
/* Why this start follows a restart that was not asked for from the app (NULL when it was a normal
 * start). Shown in the status for ten minutes, so the "Grill Restarted" rule can say so. */
void pf_control_note_restart(pf_control *c, const char *reason);
/* where the checkpoint is written; nothing is written until this is set */
void pf_control_set_checkpoint_path(pf_control *c, const char *path);
/* Warm restart (software update while cooking): snapshot the running cook as JSON (NULL when nothing
 * is worth resuming), and restore it in the new process. Resume returns true when a mode was re-entered. */
char *pf_control_resume_json(const pf_control *c, double now);
bool  pf_control_resume(pf_control *c, const char *json, double now);

/* safety.c */
void pf_safety_reset(pf_control *c);
/* Smart Start: on entering Startup or Relight, on leaving it for Smoke or Hold, and whether the
 * fire has done enough to leave (proven, and the exit rise reached or its time run out) */
void pf_safety_on_startup_enter(pf_control *c, double now);
void pf_safety_on_startup_exit(pf_control *c, double now);
void pf_safety_start_proving(pf_control *c, double now, const char *why);
bool pf_safety_startup_done(pf_control *c, double now);
/* entering Smoke or Hold by any route: flame supervision starts from the pit as it is */
void pf_safety_on_run_enter(pf_control *c, pf_mode prev, double now);
/* Evaluate every tick. Returns 0, or a requested mode (PF_MODE_REIGNITE / PF_MODE_ERROR) with
 * error_code set for ERROR. May also force individual outputs off via pf_outputs. */
int  pf_safety_tick(pf_control *c, double now);
void pf_safety_set_error(pf_control *c, const char *code, const char *fmt, ...) __attribute__((format(printf, 3, 4)));

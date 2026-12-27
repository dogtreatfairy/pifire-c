#pragma once
/* Published status snapshot: what the UI, MQTT, display and CLI see. Written by the control
 * thread, copied by readers. All temperatures Celsius; pf_status_to_json converts to user units. */
#include "pifire/common.h"
#include "pifire/controller.h"
#include "probes/probes.h"
#include "core/notify.h"
#include <cJSON.h>

/* The tuning that governs the set point being asked for: the library entry if there is one, else
 * what the controller is carrying, else what was typed. */
typedef struct { double PB_c, Ti, Td; char src[8]; bool valid; } pf_ctrl_tuning;

typedef struct {
	double t;                 /* monotonic */
	double wall;              /* unix seconds */
	pf_mode mode, next_mode;
	double mode_start;        /* monotonic */
	double aim_since;         /* monotonic: last mode change or set-point change */
	double setpoint_eta_s;    /* smoothed countdown to the set point, -1 unknown */
	double setpoint_c;
	bool s_plus, pwm_control;
	int duty_cycle;           /* configured DC fan % */
	unsigned outputs;         /* bitmask pf_output */
	int fan_pct;
	double u_raw, u_applied;
	int saturated;
	double cycle_s;
	bool lid_open;
	bool lid_event;   /* a lid opening, and the recovery after it */
	bool lid_recovering; /* gentle smart recovery after lid closes */
	char restart_reason[96]; double restart_wall; bool restart_resumed;
	double lid_open_until;
	bool target_reached;
	double shutdown_duration, prime_duration, prime_amount;
	/* Smart Start (Startup, Relight): proving ignition, then the exit rise, each against a deadline */
	bool ss_active, ss_proven;
	double ss_baseline_c, ss_deadline;
	bool heating;               /* Smoke or Hold, from the end of startup to the working temperature */
	bool proving;               /* igniter proving the fire after a set-point decrease */
	int pmode;
	double cook_start_wall;     /* 0 when no cook is running */
	char error_code[32];
	char error_msg[128];
	char controller_id[32];
	pf_ctrl_dbg ctrl_dbg;
	/* The tuning that governs the set point being asked for, recomputed every publish rather than
	 * left over from the last cycle the controller ran. The note inside ctrl_dbg is only written
	 * while the grill is holding, so between cooks it showed whatever was in force during the last
	 * one -- which after a tuning run is the one moment it is most certainly wrong. */
	pf_ctrl_tuning tuning;
	double ambient_c;
	double pit_trend_c_min;     /* multi-cycle pit temperature trend (C/min) */
	struct { bool valid; double plus_c, minus_c; int cycles; } pit_osc;
	int reignite_retries_left;
	pf_sensors sensors;
	struct {
		int after; double eta_s, limit_high_c, limit_low_c;
		/* the same estimate aimed at the next step rather than the target, and which step that is */
		double eta_step_s; char next_step[24]; double next_step_temp_c;
		char meat[24], done[24];   /* what the target was chosen for */
		double finish_c;           /* what it rests up to off the heat, 0 = not said */
		double rest_c;             /* a rest-to target: the rest wanted; target is then the moving take-off */
		double thickness_mm;       /* full cut thickness in mm (0 = default) */
		bool rest_insulated;       /* true = foil/cooler insulated rest */
		int rest_min;              /* configured rest time in minutes (0 = untimed) */
		bool resting;              /* off the heat (auto ambient drop or manual), in rest phase */
		bool rest_done;            /* rest timer completed */
		double rest_remaining_s;   /* seconds remaining in rest timer (-1 if untimed) */
		double rest_peak_c;
		/* the named temperatures on the way to the target, and what each has already said */
		int nsteps; struct { char name[24]; double temp_c; int duration_s; int for_s; bool match_all; bool fired; } steps[PF_MAX_STEPS];
	} notify[PF_MAX_PROBES]; /* parallel to sensors.p */
	struct { bool running, paused, expired; double remaining, duration; int after; } timer;
	struct { bool active, waiting, needs_lid; char name[64]; int step, nsteps, stage, stages; pf_mode step_mode; double remaining_s; double clock_s; bool at_temp; int id; unsigned char flags[16]; char message[128]; } recipe;
	bool autotune_active; int autotune_crossings; double u_ff;
	int hopper_pct;           /* -1 unknown */
	double hopper_eta_s;      /* estimated seconds until hopper empty while cooking, -1 unknown/idle */
	bool sim;
} pf_status;

void pf_status_publish(const pf_status *s);
void pf_status_get(pf_status *out);
unsigned pf_status_generation(void);
/* Just the mode, without copying the whole status. */
pf_mode  pf_status_mode(void);
/* Full JSON for /api/v1/status and the WebSocket stream (caller frees). */
cJSON *pf_status_to_json(const pf_status *s, pf_units units);

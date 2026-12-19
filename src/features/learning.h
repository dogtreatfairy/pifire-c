#pragma once
/* Learning across cooks (all Celsius):
 *   - steady-state observations (setpoint, ambient, feed ratio) -> ridge-regularised, recency
 *     weighted fit  u_ff = a + b * (setpoint - ambient)   used as feed-forward
 *   - passive FOPDT (K, tau, theta) identification from each startup rise
 *   - relay autotune results (Ku, Pu -> PB/Ti/Td) */
#include <cJSON.h>
#include <stdbool.h>

typedef struct { double a, b; int n; double rms; } pf_ff_fit;
/* Which fit produced a stored plant. 1 was the 28 %/63 % two-point method, which took the set point
 * as the step's final value and so understated the gain and roughly halved the time constant; 2 is
 * the least-squares fit over the whole capture. A fit is only ever averaged with one of its own
 * method -- see pf_learning_store_fopdt. */
#define PF_FOPDT_METHOD 2
typedef struct { double K, tau, theta; double ts; int method; bool valid; } pf_fopdt;
typedef struct { double Ku, Pu, PB_c, Ti, Td, amplitude_c; double load; double ts; bool valid; } pf_autotune_result;   /* load: the average feed the settled cycles delivered, i.e. what holding this set point takes */

void pf_learning_init(void);
bool pf_learning_enabled(void);
/* Record one steady-state observation. */
void pf_learning_observe(const char *controller, double setpoint_c, double ambient_c, double u_mean, double pit_stdev_c, const char *pellet);
/* Feed-forward for a set point / ambient; returns clamped u_ff (or fallback when n < 3). */
double pf_learning_uff(double setpoint_c, double ambient_c, double u_min, double u_max, int *n_out);
/* degrees C above ambient per unit of feed at this set point, from the learned heat loss (1/g);
 * 0 when fewer than `min_support` observations' worth of evidence is near it */
double pf_learning_hold_gain(double setpoint_c, double min_support);
pf_ff_fit pf_learning_fit(void);
void pf_learning_store_fopdt(double K, double tau, double theta);
pf_fopdt pf_learning_fopdt(void);
void pf_learning_store_autotune(const pf_autotune_result *r);
pf_autotune_result pf_learning_autotune(void);
/* Bumped on every stored result, so a caller can tell a fresh measurement from the previous one
 * without relying on the clock (two results can land in the same second). */
unsigned pf_learning_autotune_gen(void);

/* Gain schedule: one controller, tuning that follows the set point.
 * A pellet grill loses more heat the hotter it runs, so its process gain falls as the set point
 * rises and a single proportional band cannot suit 180 F and 450 F at once. Autotune measures
 * the loop at a temperature and stores one entry per temperature; the controller interpolates
 * between them. This is the tuning library the app shows. */
#define PF_TUNE_ANCHORS 8
/* `ambient_c` and `wind` are the conditions the measurement was taken in. A grill behaves
 * differently on a still 80 F afternoon than in a 20 F wind, so an anchor is only fully meaningful
 * alongside the weather it was measured in, and the app shows both. */
/* An entry in the tuning library: everything one run at one set point found out about the grill
 * there. The gains are what the relay measured; K, tau and theta are the plant the step into that
 * set point fitted, and they are what the controller's prediction runs on. A pellet grill is a
 * different plant at 180 F than at 450 F -- less gain, more loss -- so a prediction built from one
 * model for the whole range mis-states how much fuel is already on its way at the far end of it. */
typedef struct {
	double setpoint_c, Ku, Pu, PB_c, Ti, Td, K, tau, theta, ts, ambient_c, wind;
	/* The feed that held this set point when it was last measured. It is where the next relay run
	 * centres its swing, so a tune starts from what the grill needs rather than from whatever the
	 * controller happened to be doing on the way in. */
	double load;
	int runs;
	/* Where this entry's plant came from: 1 the passive fit of a capture, 2 the relay. A relay is a
	 * designed experiment and a capture is a guess made from whatever the cook happened to do, so
	 * they are not two samples of one thing to be averaged -- see anchor_take_plant. */
	int plant_src;
	bool valid;
} pf_tune_anchor;
#define PF_PLANT_FROM_CAPTURE 1
#define PF_PLANT_FROM_RELAY   2

/* Store a measurement. A set point already in the library is REFINED rather than replaced: a relay
 * test measures the grill on one afternoon, with that day's wind and that hopper's pellets, and a
 * single run carries that day's noise with it. Successive runs average the noise out. */
void pf_learning_store_anchor(double setpoint_c, const pf_autotune_result *r, double ambient_c, double wind);
/* Restore an anchor exactly as given, runs count and all -- for a backup, which is not new evidence
 * about the grill and must not be averaged into anything. */
void pf_learning_put_anchor(const pf_tune_anchor *a);
/* Gains for this set point, interpolated between anchors and clamped outside their range.
 * False when the schedule is empty, in which case the controller keeps its own tuning. */
bool pf_learning_gains(double setpoint_c, double *PB_c, double *Ti, double *Td);
/* File the plant fitted from the step into `setpoint_c` against that set point's library entry.
 * Silently does nothing when there is no entry there: a plant without a measured band is half an
 * anchor, and the library's own rules about which entries survive are about measurements. */
void pf_learning_store_anchor_plant(double setpoint_c, double K, double tau, double theta);
/* The plant model for a set point, interpolated between library entries the same way the gains
 * are, falling back to the last cold-start fit. False when nothing has ever been fitted. */
bool pf_learning_plant(double setpoint_c, double *K, double *tau, double *theta);
/* How long the pit should take to get from where it is to where it has just been asked to go, in
 * seconds, or -1 when the grill does not yet know enough to say. It answers before the climb has
 * started, which is the point: the question is asked the moment the set point changes. */
double pf_learning_time_to(double from_c, double to_c, double ambient_c, double u_max);
/* Seconds until the pit reaches to_c, from where the climb stands: t0_c is the pit when the set
 * point was given, elapsed the seconds since, now_c the pit now. Built from the tuning data at
 * that set point -- gain, time constant, dead time and proportional band -- with the dead time
 * counted once from the step, the climb's own progress calibrating the ceiling, and the last
 * band of the climb taken at the rate the controller's own law -- feed-forward, proportional
 * band, derivative, and its prediction of heat already on its way -- actually produces, then
 * re-paced by how this climb has gone so far against the model.
 * -1 when the library cannot say; 0 once it is there. */
double pf_learning_climb_eta(double t0_c, double elapsed, double now_c, double to_c, double ambient_c, double u_min, double u_max);
double pf_learning_climb_eta_ex(double t0_c, double elapsed, double now_c, double to_c, double ambient_c, double u_min, double u_max, bool from_startup);
void   pf_learning_record_climb(double t0_c, double to_c, double ambient_c, double elapsed_s, bool from_startup);
/* Stage 1 (Startup duration) prediction and recording, kept strictly separate from Hold climbs. */
double pf_learning_startup_eta(double t0_c, double ambient_c, double fallback_s);
void   pf_learning_record_startup(double t0_c, double ambient_c, double elapsed_s);
int    pf_learning_remove_startup(int index);
int    pf_learning_remove_climb(int index);
int  pf_learning_anchor_list(pf_tune_anchor *out, int max);
/* The load measured at this set point (within 5 C), or 0 when it has never been measured. */
double pf_learning_anchor_load(double setpoint_c);
void pf_learning_clear_anchors(void);
/* Take one measurement out of the library -- the one within 5 C of this set point -- and keep the
 * rest: the tuner taking back a run that held worse than the old one, or the cook pruning a
 * duplicate or a bad run without starting over. 0 removed, -1 no such entry. */
int  pf_learning_remove_anchor(double setpoint_c);
/* Two clearings, because two different things can be wrong.
 *
 * `forget` throws away what the grill taught itself -- the observations behind the feed-forward and
 * the per-temperature corrections the controller settled on -- and keeps what was measured. It is
 * what happens when the ground the learning stood on moves: a new baseline, or the starting
 * Proportional Band, Integral Time and Derivative Time typed in again.
 *
 * `clear_tuning` throws away what was measured -- the tuning library, the last relay result and the
 * plant fitted from startup rises -- so the grill goes back to the numbers that were typed. Both
 * also reach into the controller, which holds its own copy; the control thread does that part. */
void pf_learning_forget(void);
void pf_learning_clear_tuning(void);
/* Both at once. */
void pf_learning_reset(void);
cJSON *pf_learning_json(void);   /* everything above, temperatures in user units */

/* Back up and restore everything the grill has learned about itself.
 *
 * The tuning library is hours of the grill's own time and a hopper of pellets, and it lives in a
 * database on an SD card. An export is canonical: temperatures in Celsius as the daemon holds them,
 * so a backup taken in Fahrenheit still restores correctly on a grill set to Celsius. It carries
 * the whole picture rather than the anchors alone -- the plant model, the feed-forward fit, and the
 * controller and gains actually in force -- because a restored library that lands on a different
 * controller is not the tuning that was measured. */
cJSON *pf_learning_export(void);
/* Returns the number of anchors restored, or -1 if the document is not one of ours. */
int pf_learning_import(const cJSON *doc, char *err, size_t n);
/* Full grill learning backup: tuning library + steady-state observations + startup & climb history. */
cJSON *pf_learning_export_all(void);
int pf_learning_import_all(const cJSON *doc, char *err, size_t n);

#define _GNU_SOURCE
/* The conditional-notification engine.
 *
 * A rule selects some entities, describes a condition over their traits, and carries the message to
 * send when that condition becomes true. Everything is read straight out of the status JSON, so the
 * set of testable traits is whatever the status publishes.
 *
 * Firing is edge triggered on the whole condition set, after any hold time: a rule sends once when
 * what it describes becomes true and stays quiet until it becomes false again. A deadband, a
 * cooldown and an optional repeat sit on top, and by default a rule only runs while the grill is
 * cooking so a probe charging on the bench cannot page anyone. */
#include "features/rules.h"
#include "features/alarms.h"
#include "core/cmdq.h"
#include "core/events.h"
#include "core/log.h"
#include "core/settings.h"
#include "core/status.h"
#include "core/util.h"
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TAG "rules"
#define MAX_RULES 32
#define MAX_INST 12          /* instances one rule may track at once */
#define MAX_STATE 96

/* ------------------------------------------------------------------ values */

typedef enum { VT_NONE = 0, VT_NUM, VT_BOOL, VT_STR } vtype;
typedef struct { vtype t; double num; bool b; const char *str; } val;

static val v_none(void) { val v = { VT_NONE, 0, false, NULL }; return v; }
static val v_num(double n) { val v = { VT_NUM, n, false, NULL }; return v; }
static val v_bool(bool b) { val v = { VT_BOOL, b ? 1 : 0, b, NULL }; return v; }
static val v_str(const char *s) { val v = { VT_STR, 0, false, s }; return v; }

/* ------------------------------------------------------------------ entity lookup
 * An instance is one row of the status: a probe object, an output name, or the grill itself. */

typedef struct {
	const char *domain;      /* "probe", "output", "grill", ... */
	const char *name;        /* what a message calls it */
	const char *label;       /* stable key for per-instance state */
	const cJSON *obj;        /* the probe object, when the domain has one */
} inst;

static const cJSON *jget(const cJSON *o, const char *k) { return cJSON_GetObjectItemCaseSensitive((cJSON *)o, k); }

/* A trait of one instance, or of the grill / a named probe or output when the condition names another entity. */
static val trait_of(const cJSON *status, const inst *in, const char *entity, const char *trait)
{
	const cJSON *o = in ? in->obj : NULL;
	const char *domain = in ? in->domain : "grill";
	const char *out_name = (in && in->label) ? in->label : "auger";
	if (entity && *entity && strcmp(entity, "this")) {
		if (!strncmp(entity, "probe:", 6)) {
			const char *want = entity + 6;
			domain = "probe";
			o = NULL;
			const cJSON *p;
			cJSON_ArrayForEach(p, jget(status, "probes")) {
				const char *lbl = pf_json_str((cJSON *)p, "label", "");
				const char *nm = pf_json_str((cJSON *)p, "name", "");
				if (!strcasecmp(lbl, want) || !strcasecmp(nm, want)) { o = p; break; }
			}
		} else if (!strncmp(entity, "output:", 7)) {
			domain = "output";
			out_name = entity + 7;
			o = NULL;
		} else if (!strncmp(entity, "sensor:", 7)) {
			domain = "sensor";
			out_name = entity + 7;
			o = NULL;
		} else if (!strcmp(entity, "probe") && in && in->domain && !strcmp(in->domain, "probe") && in->obj) {
			/* Keep inline per-probe reference! Probe 1's conditions strictly inspect Probe 1. */
			domain = "probe";
			o = in->obj;
		} else {
			domain = entity;
			o = NULL;
		}
	}

	if (!strcmp(domain, "probe") && o) {
		const cJSON *t = jget(o, trait);
		/* A target of zero is not a target of zero degrees, it is no target: the pit probe never
		 * has one, and food probes only get one when somebody sets it. Reporting it as a number
		 * makes "reached its target" true for every probe nobody is watching. "over" has always
		 * treated it this way; now the trait itself agrees. */
		if (!strcmp(trait, "target")) {
			const cJSON *tg = jget(o, "target");
			return (cJSON_IsNumber(tg) && tg->valuedouble > 0) ? v_num(tg->valuedouble) : v_none();
		}
		if (!strcmp(trait, "next_step")) {
			const cJSON *ns = jget(o, "next_step");
			return cJSON_IsString(ns) ? v_str(ns->valuestring) : v_none();
		}
		if (!strcmp(trait, "eta_step")) {
			const cJSON *e = jget(o, "eta_step_s");
			return cJSON_IsNumber(e) && e->valuedouble >= 0 ? v_num(e->valuedouble) : v_none();
		}
		if (!strcmp(trait, "temp") || !strcmp(trait, "battery") ||
		    !strcmp(trait, "signal") || !strcmp(trait, "rssi") || !strcmp(trait, "eta") ||
		    !strcmp(trait, "limit_high") || !strcmp(trait, "limit_low") || !strcmp(trait, "ambient")) {
			if (!strcmp(trait, "eta")) t = jget(o, "eta_s");
			return cJSON_IsNumber(t) ? v_num(t->valuedouble) : v_none();
		}
		if (!strcmp(trait, "over")) {   /* how far past its target it is */
			const cJSON *tp = jget(o, "temp"), *tg = jget(o, "target");
			if (!cJSON_IsNumber(tp) || !cJSON_IsNumber(tg) || tg->valuedouble <= 0) return v_none();
			return v_num(tp->valuedouble - tg->valuedouble);
		}
		if (!strcmp(trait, "at_target")) {
			const cJSON *tp = jget(o, "temp"), *tg = jget(o, "target");
			bool valid = cJSON_IsTrue(jget(o, "valid"));
			return v_bool(valid && cJSON_IsNumber(tp) && cJSON_IsNumber(tg) && tg->valuedouble > 0 && tp->valuedouble >= tg->valuedouble);
		}
		if (!strcmp(trait, "step_due")) {
			const cJSON *ns = jget(o, "next_step"), *nt = jget(o, "next_step_temp"), *tp = jget(o, "temp");
			bool valid = cJSON_IsTrue(jget(o, "valid"));
			bool has_step = cJSON_IsString(ns) && ns->valuestring[0] != 0;
			bool reached = has_step && valid && cJSON_IsNumber(tp) && cJSON_IsNumber(nt) && nt->valuedouble > 0 && tp->valuedouble >= nt->valuedouble;
			return v_bool(reached);
		}
		if (!strcmp(trait, "resting")) return v_bool(cJSON_IsTrue(jget(o, "resting")));
		if (!strcmp(trait, "rest_done")) return v_bool(cJSON_IsTrue(jget(o, "rest_done")));
		if (!strcmp(trait, "valid") || !strcmp(trait, "connected")) {
			/* a wireless probe that has gone quiet reads invalid, which is what "connected" means here */
			return v_bool(cJSON_IsTrue(jget(o, "valid")));
		}
		if (!strcmp(trait, "wireless")) return v_bool(cJSON_IsTrue(jget(o, "wireless")));
		/* Is this probe part of what is being cooked? A grill can have nine configured and two in
		 * the meat; the rest are switched on in a drawer and there is nothing to say about them. */
		if (!strcmp(trait, "in_use")) return v_bool(cJSON_IsTrue(jget(o, "in_use")));
		if (!strcmp(trait, "enabled")) return v_bool(cJSON_IsTrue(jget(o, "enabled")));
		if (!strcmp(trait, "name")) return v_str(pf_json_str((cJSON *)o, "name", ""));
		if (!strcmp(trait, "role")) return v_str(pf_json_str((cJSON *)o, "role", ""));
		return v_none();
	}

	if (!strcmp(domain, "output")) {
		char key[48];
		snprintf(key, sizeof key, "outputs.%.24s", out_name);
		if (!strcmp(trait, "state")) return v_bool(pf_json_bool((cJSON *)status, key, false));
		if (!strcmp(trait, "percent")) return v_num(pf_json_num((cJSON *)status, "outputs.fan_pct", 0));
		return v_none();
	}

	if (!strcmp(domain, "sensor")) {
		const char *sn = (out_name && *out_name && strcmp(out_name, "auger")) ? out_name : "lid";
		char key[48];
		snprintf(key, sizeof key, "sensors.%.24s", sn);
		const cJSON *v = pf_json_path((cJSON *)status, key);
		if (!v) {
			snprintf(key, sizeof key, "inputs.%.24s", sn);
			v = pf_json_path((cJSON *)status, key);
		}
		if (!v && !strcasecmp(sn, "lid")) v = jget(status, "lid_open");
		if (cJSON_IsBool(v)) return v_bool(cJSON_IsTrue(v));
		if (cJSON_IsNumber(v)) return v_bool(v->valuedouble != 0);
		return v_none();
	}

	/* everything else lives at a fixed path in the status */
	static const struct { const char *domain, *trait, *path; } MAP[] = {
		{ "grill", "mode", "mode" }, { "grill", "temp", NULL }, { "grill", "over", NULL }, { "grill", "within", NULL }, { "grill", "setpoint", "setpoint" },
		{ "grill", "target_reached", "target_reached" },
		{ "grill", "rate", "pit_rate" },
		{ "grill", "error", "safety.error_code" }, { "grill", "cook_elapsed", "cook_elapsed" },
		{ "grill", "mode_remaining", "timers.mode_remaining" }, { "grill", "lid_open", "lid_open" },
		{ "grill", "lid_recovering", "lid_recovering" }, { "grill", "smoke_plus", "s_plus" },
		{ "grill", "hopper", "hopper_pct" },
		/* seconds since the grill was last given a new mode or set point: a pit short of its
		 * target is ordinary while it climbs, and only worth reporting once it has had time */
		{ "grill", "aiming_s", "aiming_s" },
		/* from the end of startup until the pit reaches its working temperature */
		{ "grill", "heating", "heating.active" }, { "grill", "heating_to", "heating.text" },
		{ "hopper", "level", "hopper_pct" },
		{ "controller", "duty", "cycle.u_applied" }, { "controller", "feedforward", "cycle.u_ff" },
		{ "controller", "error", "controller.error" },
		{ "weather", "temp", "weather.temp" }, { "weather", "wind", "weather.wind_kmh" },
		{ "weather", "humidity", "weather.humidity" },
		{ "system", "wifi_signal", "net.signal" }, { "system", "tailscale_online", "net.tailscale.online" },
		{ "system", "update_available", "update.available" }, { "system", "update_version", "update.latest" },
		{ "system", "system_updates", "update.system" },
		{ "system", "backup_done", "backup.done" }, { "system", "backup_failed", "backup.failed" },
		{ "system", "restarted", "restarted.active" }, { "system", "restart_reason", "restarted.reason" },
		{ "system", "restart_resuming", "restarted.resuming" },
		{ "timer", "remaining", "timer.remaining" }, { "timer", "running", "timer.running" },
		{ "timer", "paused", "timer.paused" }, { "timer", "expired", "timer.expired" },
		{ "recipe", "active", "recipe.active" }, { "recipe", "waiting", "recipe.waiting" },
		{ "recipe", "step", "recipe.step" }, { "recipe", "remaining", "recipe.remaining_s" },
		/* A recipe step, asked about while it is running. These only exist inside the facts a step
		 * is evaluated against, which is why they are not in the status the UI receives. */
		{ "step", "elapsed", "step.elapsed" },
		{ "step", "pit_temp", "step.pit_temp" },
		{ "step", "pit_diff", "step.pit_diff" },
		{ "step", "pit_within", "step.pit_within" },
		{ "step", "food_max", "step.food_max" }, { "step", "food_min", "step.food_min" },
		{ "step", "food_rested", "step.food_rested" },
		{ "step", "food_avg", "step.food_avg" }, { "step", "food_battery", "step.food_battery" },
		{ "step", "food_eta", "step.food_eta" },
		{ "step", "all_probes_done", "step.all_probes_done" }, { "step", "any_probe_done", "step.any_probe_done" },
		{ "step", "prompt", "step.prompt" }, { "step", "lid", "step.lid" },
		{ "step", "probe_heat", "step.probe_heat" },
	};
	if (!strcmp(domain, "system") && (!strcmp(trait, "mem_free_pct") || !strcmp(trait, "cpu_temp"))) {
		static double sys_at = 0, mem_pct = -1, cpu_c = -1;
		double now = pf_now();
		if (now - sys_at > 10.0) {
			sys_at = now;
			FILE *mf = fopen("/proc/meminfo", "r");
			if (mf) {
				long tot = 0, avail = 0;
				char line[128];
				while (fgets(line, sizeof line, mf)) {
					if (!strncmp(line, "MemTotal:", 9)) tot = strtol(line + 9, NULL, 10);
					else if (!strncmp(line, "MemAvailable:", 13)) avail = strtol(line + 13, NULL, 10);
				}
				fclose(mf);
				if (tot > 0 && avail >= 0) mem_pct = round((double)avail * 1000.0 / (double)tot) / 10.0;
			}
			FILE *tf = fopen("/sys/class/thermal/thermal_zone0/temp", "r");
			if (tf) {
				long mc = 0;
				if (fscanf(tf, "%ld", &mc) == 1 && mc > 0) cpu_c = (double)mc / 1000.0;
				fclose(tf);
			}
		}
		if (!strcmp(trait, "mem_free_pct")) return mem_pct >= 0 ? v_num(mem_pct) : v_none();
		return cpu_c >= 0 ? v_num(pf_from_c(cpu_c, pf_settings_units())) : v_none();
	}
	if (!strcmp(domain, "grill") && (!strcmp(trait, "temp") || !strcmp(trait, "over") || !strcmp(trait, "within"))) {
		/* "over" is how far the pit sits from its set point: positive is hot, negative is cold.
		 * "within" is the unsigned distance |pit - setpoint|, so "within <= 10 for 3 min"
		 * cleanly expresses "within +/-10 degrees of setpoint for at least 3 minutes". */
		double sp = pf_json_num((cJSON *)status, "setpoint", 0);
		if (strcmp(trait, "temp") && (sp <= 0 || pf_json_bool((cJSON *)status, "autotune.active", false))) return v_none();
		const cJSON *p;
		cJSON_ArrayForEach(p, jget(status, "probes"))
			if (!strcmp(pf_json_str((cJSON *)p, "role", ""), "Primary")) {
				const cJSON *t = jget(p, "temp");
				if (!cJSON_IsNumber(t)) return v_none();
				if (!strcmp(trait, "temp")) return v_num(t->valuedouble);
				if (!strcmp(trait, "within")) return v_num(fabs(t->valuedouble - sp));
				return v_num(t->valuedouble - sp);
			}
		return v_none();
	}
	for (size_t i = 0; i < sizeof MAP / sizeof MAP[0]; i++) {
		if (strcmp(MAP[i].domain, domain) || strcmp(MAP[i].trait, trait) || !MAP[i].path) continue;
		const cJSON *t = pf_json_path((cJSON *)status, MAP[i].path);
		if (cJSON_IsNumber(t)) return v_num(t->valuedouble);
		if (cJSON_IsBool(t)) return v_bool(cJSON_IsTrue(t));
		if (cJSON_IsString(t)) return v_str(t->valuestring);
		return v_none();
	}
	return v_none();
}

/* ------------------------------------------------------------------ selection
 * Which entities a rule watches: a domain, optional filters, and explicit include/exclude lists. */

static bool str_in_array(const cJSON *arr, const char *s)
{
	const cJSON *it;
	cJSON_ArrayForEach(it, arr) if (cJSON_IsString(it) && !strcasecmp(it->valuestring, s)) return true;
	return false;
}

static int select_instances(const cJSON *status, const cJSON *rule, inst *out, int max)
{
	const cJSON *sel = jget(rule, "select");
	const char *domain = pf_json_str((cJSON *)sel, "domain", "grill");
	int n = 0;

	if (!strcmp(domain, "probe")) {
		const char *role = pf_json_str((cJSON *)sel, "role", "any");
		const char *link = pf_json_str((cJSON *)sel, "link", "any");
		const cJSON *inc = jget(sel, "include"), *exc = jget(sel, "exclude");
		const cJSON *p;
		cJSON_ArrayForEach(p, jget(status, "probes")) {
			if (n >= max) break;
			if (!cJSON_IsTrue(jget(p, "enabled"))) continue;
			if (cJSON_IsTrue(jget(p, "companion"))) continue;   /* shown inside its sibling's card */
			const char *prole = pf_json_str((cJSON *)p, "role", "");
			if (!strcasecmp(role, "Ambient")) {
				bool has_amb = cJSON_IsNumber(jget(p, "ambient"));
				if (strcasecmp(prole, "Aux") && !has_amb) continue;
			} else if (strcmp(role, "any") && strcasecmp(role, prole)) continue;
			bool wireless = cJSON_IsTrue(jget(p, "wireless"));
			if (!strcmp(link, "bluetooth") && !wireless) continue;
			if (!strcmp(link, "wired") && wireless) continue;
			const char *label = pf_json_str((cJSON *)p, "label", "");
			const char *name = pf_json_str((cJSON *)p, "name", label);
			if (cJSON_IsArray(inc) && cJSON_GetArraySize((cJSON *)inc) > 0 &&
			    !str_in_array(inc, label) && !str_in_array(inc, name)) continue;
			if (str_in_array(exc, label) || str_in_array(exc, name)) continue;
			out[n].domain = "probe";
			out[n].name = name;
			out[n].label = label;
			out[n].obj = p;
			n++;
		}
		return n;
	}

	if (!strcmp(domain, "output")) {
		static const char *const OUTS[] = { "auger", "fan", "igniter", "power" };
		const cJSON *inc = jget(sel, "include");
		for (size_t i = 0; i < sizeof OUTS / sizeof OUTS[0] && n < max; i++) {
			if (cJSON_IsArray(inc) && cJSON_GetArraySize((cJSON *)inc) > 0 && !str_in_array(inc, OUTS[i])) continue;
			out[n].domain = "output";
			out[n].name = OUTS[i];
			out[n].label = OUTS[i];
			out[n].obj = NULL;
			n++;
		}
		return n;
	}

	if (n < max) {   /* single-instance domains */
		out[n].domain = domain;
		out[n].name = domain;
		out[n].label = domain;
		out[n].obj = NULL;
		n++;
	}
	return n;
}

/* ------------------------------------------------------------------ conditions */

/* the other side of a comparison: a literal, or another trait of the same instance */
static val resolve_operand(const cJSON *status, const inst *in, const cJSON *v)
{
	if (cJSON_IsNumber(v)) return v_num(v->valuedouble);
	if (cJSON_IsBool(v)) return v_bool(cJSON_IsTrue(v));
	if (cJSON_IsString(v)) return v_str(v->valuestring);
	if (cJSON_IsObject(v)) {
		const cJSON *t = jget(v, "trait");
		if (cJSON_IsString(t)) {
			val a = trait_of(status, in, pf_json_str((cJSON *)v, "entity", "this"), t->valuestring);
			/* A reading can be compared against with an offset on it: "below the set point plus 15",
			 * "above its target minus 5". Without one, a band around a moving number has to be
			 * written as a fixed pair that stops meaning anything the moment the set point changes,
			 * which is the whole reason for comparing against a reading in the first place. */
			const cJSON *off = jget(v, "offset");
			if (a.t == VT_NUM && cJSON_IsNumber(off)) a.num += off->valuedouble;
			return a;
		}
	}
	return v_none();
}

/* `db` is the deadband: how far the reading must come back before the condition is allowed to go
 * false again, applied only while the rule is already reporting. Without it a reading that sits on
 * its threshold re-arms and re-fires every time it wobbles across -- a hopper sensor reading 18,
 * then 21, then 13, then 21 announces itself four times while the hopper simply gets emptier. */
static bool compare(const val *a, const char *op, const val *b, const val *b2, double db)
{
	if (!strcmp(op, "unavailable")) return a->t == VT_NONE;
	if (!strcmp(op, "available")) return a->t != VT_NONE;
	if (a->t == VT_NONE) return false;

	if (a->t == VT_STR || b->t == VT_STR) {
		const char *as = a->t == VT_STR ? a->str : "", *bs = b->t == VT_STR ? b->str : "";
		if (!strcmp(op, "is") || !strcmp(op, "==")) return !strcasecmp(as, bs);
		if (!strcmp(op, "is_not") || !strcmp(op, "!=")) return strcasecmp(as, bs) != 0;
		if (!strcmp(op, "empty")) return as[0] == 0;
		if (!strcmp(op, "not_empty")) return as[0] != 0;
		if (!strcmp(op, "contains")) return strcasestr(as, bs) != NULL;
		return false;
	}
	if (a->t == VT_BOOL || b->t == VT_BOOL) {
		bool av = a->b, bv = b->t == VT_NONE ? true : b->b;
		if (!strcmp(op, "is_on") || !strcmp(op, "on")) return av;
		if (!strcmp(op, "is_off") || !strcmp(op, "off")) return !av;
		if (!strcmp(op, "is") || !strcmp(op, "==")) return av == bv;
		if (!strcmp(op, "is_not") || !strcmp(op, "!=")) return av != bv;
		return false;
	}
	/* Nothing is not zero. A reading the grill cannot give -- a trait this entity does not have,
	 * or one that is not set -- used to arrive here as a plain 0 and make "temperature is at or
	 * above its target" true the moment the probe read anything at all. There is no number to
	 * compare against, so the comparison is simply not satisfied. */
	if (b->t == VT_NONE) return false;
	double x = a->num, y = b->num;
	/* The threshold is widened in whichever direction keeps the condition true, so an alarm clears
	 * only once the reading has genuinely recovered rather than the moment it grazes back. */
	if (!strcmp(op, ">")) return x > y - db;
	if (!strcmp(op, ">=")) return x >= y - db;
	if (!strcmp(op, "<")) return x < y + db;
	if (!strcmp(op, "<=")) return x <= y + db;
	if (!strcmp(op, "==") || !strcmp(op, "is")) return fabs(x - y) < (db > 0 ? db : 1e-9);
	if (!strcmp(op, "!=") || !strcmp(op, "is_not")) return fabs(x - y) >= 1e-9;
	if (!strcmp(op, "between")) return b2->t != VT_NONE && x >= y - db && x <= b2->num + db;
	if (!strcmp(op, "within")) return b2->t != VT_NONE && fabs(x - y) <= b2->num + db;
	return false;
}

/* A condition can carry a time of its own -- "above 200 for five minutes", "in Hold for half an
 * hour" -- so each node that asks for one needs somewhere to remember when it first became true.
 * The node is identified by its position in the tree, hashed as we descend, which costs nothing in
 * the stored rule and needs no migration; editing the tree resets the timers, which is right,
 * because a condition that has been rewritten has not been true for any length of time. */
#define MAX_NODE_TIMERS PF_RULES_NODE_TIMERS
typedef pf_rules_node_timer node_timer;

typedef struct {
	uint32_t path;
	uint8_t vt;
	bool b;
	double num;
	char str[24];
	bool init;
} node_prev;

typedef struct rstate_s {
	bool used;
	char rule[40], inst[40];
	node_timer timers[MAX_NODE_TIMERS];
	node_prev prev[MAX_NODE_TIMERS];
	double held_since;    /* when the condition first became true, 0 = not true */
	double false_since;   /* when it went false, for the delay before it is declared over */
	double last_fired;
	double last_sp;       /* last observed setpoint, for rearm_on_setpoint rules */
	char last_mode[24];   /* last observed mode, for rearm_on_mode rules */
	bool armed;           /* false once fired, until the condition goes false again */
	bool raised;          /* there is an entry in the alarm table waiting to be cleared */
} rstate;

/* What a whole evaluation of one rule against one instance needs to carry with it. */
typedef struct {
	const cJSON *status;
	const inst *in;
	double db;
	double now;
	node_timer *timers;    /* where the per-condition clocks live; NULL while previewing */
	node_prev *prev;       /* previous values per node for edge/transition operators */
} evalctx;

static bool eval_transition(evalctx *cx, uint32_t path, const char *op, const val *a)
{
	if (!cx->prev) return false;
	node_prev *p = NULL, *spare = NULL;
	for (int i = 0; i < MAX_NODE_TIMERS; i++) {
		if (cx->prev[i].path == path) { p = &cx->prev[i]; break; }
		if (!spare && cx->prev[i].path == 0) spare = &cx->prev[i];
	}
	if (!p) p = spare;
	if (!p) return false;
	p->path = path;

	bool result = false;
	if (p->init) {
		if (!strcmp(op, "changed")) {
			if (p->vt != (uint8_t)a->t) result = true;
			else if (a->t == VT_BOOL) result = (p->b != a->b);
			else if (a->t == VT_NUM) result = fabs(p->num - a->num) > 0.05;
			else if (a->t == VT_STR) result = strcasecmp(p->str, a->str ? a->str : "") != 0;
		} else if (!strcmp(op, "became_on") || !strcmp(op, "connects")) {
			bool was = (p->vt == VT_BOOL && p->b);
			bool cur = (a->t == VT_BOOL && a->b);
			result = !was && cur;
		} else if (!strcmp(op, "became_off") || !strcmp(op, "disconnects")) {
			bool was = (p->vt == VT_BOOL && p->b);
			bool cur = (a->t == VT_BOOL && a->b);
			result = was && !cur;
		} else if (!strcmp(op, "new_target")) {
			double prev_n = (p->vt == VT_NUM) ? p->num : 0;
			double cur_n = (a->t == VT_NUM) ? a->num : 0;
			result = cur_n > 0 && fabs(cur_n - prev_n) > 0.05;
		} else if (!strcmp(op, "target_cleared")) {
			double prev_n = (p->vt == VT_NUM) ? p->num : 0;
			double cur_n = (a->t == VT_NUM) ? a->num : 0;
			result = prev_n > 0 && cur_n <= 0;
		}
	}

	p->init = true;
	p->vt = (uint8_t)a->t;
	p->b = a->b;
	p->num = a->num;
	pf_strlcpy(p->str, (a->t == VT_STR && a->str) ? a->str : "", sizeof p->str);
	return result;
}

/* Has this node been true long enough? A node with no time of its own is answered at once.
 *
 * While previewing there is no state to keep a clock in, and none is wanted: the editor is asking
 * "is this true now", so it can show the condition, not "has it been true for five minutes". */
static bool held_long_enough(evalctx *cx, uint32_t path, const cJSON *node, bool now_true)
{
	double need = pf_json_num((cJSON *)node, "for_s", 0);
	if (need <= 0 || !cx->timers) return now_true;
	node_timer *t = NULL, *spare = NULL;
	for (int i = 0; i < MAX_NODE_TIMERS; i++) {
		if (cx->timers[i].path == path) { t = &cx->timers[i]; break; }
		if (!spare && cx->timers[i].path == 0) spare = &cx->timers[i];
	}
	if (!t) t = spare;
	/* More timed conditions than there is room for. Refusing is the safe direction: a rule that
	 * cannot time itself must not fire early. */
	if (!t) return false;
	t->path = path;
	if (!now_true) { t->since = 0; return false; }
	if (t->since == 0) t->since = cx->now;
	return cx->now - t->since >= need;
}

static bool eval_path(evalctx *cx, const cJSON *node, val *matched, uint32_t path);

/* A condition node is either a comparison or a group of them joined by all, any or not. */
static bool eval_node_inner(evalctx *cx, const cJSON *node, val *matched, uint32_t path)
{
	const cJSON *status = cx->status;
	const inst *in = cx->in;
	double db = cx->db;
	const cJSON *kids = jget(node, "conditions");
	if (cJSON_IsArray(kids)) {
		/* A group with nothing in it describes nothing, so it cannot be true. It used to return
		 * true, which meant a rule still being written matched every instance it watched and
		 * started sending the moment it was saved. NOT of nothing is nothing either: inverting an
		 * empty group would make a half-written rule fire, the same fault in a new hat. */
		if (cJSON_GetArraySize((cJSON *)kids) == 0) return false;
		const char *gop = pf_json_str((cJSON *)node, "op", "all");
		bool invert = !strcasecmp(gop, "not");
		bool any = !strcasecmp(gop, "any");
		bool result = !any;   /* all: start true; any: start false */
		const cJSON *k;
		int i = 0;
		cJSON_ArrayForEach(k, kids) {
			bool r = eval_path(cx, k, matched, path * 31u + (uint32_t)(++i));
			if (any) result = result || r; else result = result && r;
		}
		/* Not holds everything inside it and denies the lot: "not (this and that)". With one
		 * condition in it, which is how it is nearly always used, that is plain negation. */
		return invert ? !result : result;
	}
	const cJSON *tr = jget(node, "trait");
	if (!cJSON_IsString(tr)) return true;
	val a = trait_of(status, in, pf_json_str((cJSON *)node, "entity", "this"), tr->valuestring);
	const char *op = pf_json_str((cJSON *)node, "op", "==");

	if (!strcmp(op, "changed") || !strcmp(op, "became_on") || !strcmp(op, "connects") ||
	    !strcmp(op, "became_off") || !strcmp(op, "disconnects") ||
	    !strcmp(op, "new_target") || !strcmp(op, "target_cleared")) {
		bool r = eval_transition(cx, path, op, &a);
		if (r && matched && matched->t == VT_NONE) *matched = a;
		return r;
	}

	/* Membership. "The mode is Hold or Smoke" is one thought and reads badly as a nested group of
	 * two comparisons, so it is one row with a list on the right. */
	if (!strcmp(op, "is_one_of") || !strcmp(op, "is_none_of")) {
		if (a.t == VT_NONE) return false;
		val none = v_none();
		bool found = false;
		const cJSON *it;
		cJSON_ArrayForEach(it, jget(node, "value")) {
			val b = resolve_operand(status, in, it);
			if (compare(&a, "is", &b, &none, 0)) { found = true; break; }
		}
		bool r = !strcmp(op, "is_one_of") ? found : !found;
		if (r && matched && matched->t == VT_NONE) *matched = a;
		return r;
	}

	val b = resolve_operand(status, in, jget(node, "value"));
	val b2 = resolve_operand(status, in, jget(node, "value2"));
	bool r = compare(&a, op, &b, &b2, db);
	if (r && matched && matched->t == VT_NONE) *matched = a;
	return r;
}

/* One node: what it says right now, then how long it has been saying it. */
static bool eval_path(evalctx *cx, const cJSON *node, val *matched, uint32_t path)
{
	return held_long_enough(cx, path, node, eval_node_inner(cx, node, matched, path));
}

/* `st` and `now` are what the per-condition clocks run on. Preview and Test pass neither: there is
 * no cook in progress to have been true for any length of time, and the editor is asking what the
 * conditions say right now. */
static bool eval_node_at(const cJSON *status, const inst *in, const cJSON *node, val *matched,
                         double db, rstate *st, double now)
{
	evalctx cx = { .status = status, .in = in, .db = db, .now = now,
	               .timers = st ? st->timers : NULL, .prev = st ? st->prev : NULL };
	return eval_path(&cx, node, matched, 1u);
}

static bool eval_node(const cJSON *status, const inst *in, const cJSON *node, val *matched, double db)
{
	return eval_node_at(status, in, node, matched, db, NULL, 0);
}

/* ------------------------------------------------------------------ message templates */

static void fmt_temp_token(char *out, size_t n, double v, const char *unit)
{
	snprintf(out, n, "%.0f\xC2\xB0%s", v, unit);
}

static void fmt_dur_token(char *out, size_t n, double secs)
{
	if (!(secs >= 0) || secs > 99 * 3600.0) { snprintf(out, n, "\xE2\x80\x94"); return; }   /* no estimate: a dash, not a cast of infinity */
	int m = (int)(secs / 60 + 0.5);
	if (m >= 60) snprintf(out, n, "%dh %dm", m / 60, m % 60);
	else snprintf(out, n, "%d min", m < 1 ? 1 : m);
}

/* Substitute {tokens}. Unknown tokens render as a dash so a half-written template still sends. */
static void render(char *out, size_t cap, const char *tpl, const cJSON *status, const inst *in, const val *matched)
{
	const char *units = pf_json_str((cJSON *)status, "units", "F");
	size_t o = 0;
	for (const char *p = tpl; *p && o + 1 < cap;) {
		if (*p == '{' && p[1] == '{') { out[o++] = '{'; p += 2; continue; }
		if (*p != '{') { out[o++] = *p++; continue; }
		const char *end = strchr(p, '}');
		if (!end) { out[o++] = *p++; continue; }
		char key[32];
		size_t klen = (size_t)(end - p - 1);
		if (klen >= sizeof key) klen = sizeof key - 1;
		memcpy(key, p + 1, klen);
		key[klen] = 0;
		p = end + 1;

		char buf[64] = "\xE2\x80\x94";   /* an em dash when we cannot resolve it */
		val v = v_none();
		if (!strcasecmp(key, "probe") || !strcasecmp(key, "probe_name") || !strcasecmp(key, "name"))
			snprintf(buf, sizeof buf, "%s", in && in->name ? in->name : "");
		/* The grill ships without a name, and the setting is an empty string rather than absent,
		 * so the default only applied to a settings file that had never heard of it. Every fresh
		 * install therefore read the built-in rule as " is up to temperature". A grill nobody has
		 * named is "The grill". */
		else if (!strcasecmp(key, "grill") || !strcasecmp(key, "grill_name")) { char g[48]; pf_set_str("globals.grill_name", g, sizeof g, ""); snprintf(buf, sizeof buf, "%s", g[0] ? g : "The grill"); }
		else if (!strcasecmp(key, "mode")) snprintf(buf, sizeof buf, "%s", pf_json_str((cJSON *)status, "mode", ""));
		else if (!strcasecmp(key, "time")) { char t[16]; time_t now = (time_t)pf_wall(); struct tm tmv; localtime_r(&now, &tmv); strftime(t, sizeof t, "%H:%M", &tmv); snprintf(buf, sizeof buf, "%s", t); }
		else if (!strcasecmp(key, "value") && matched && matched->t == VT_NUM) snprintf(buf, sizeof buf, "%.0f", matched->num);
		/* what the target was chosen for, and what it rests up to: "Beef · Medium", "; rests to 140°" */
		else if (!strcasecmp(key, "food")) {
			const char *m = in && in->obj ? pf_json_str((cJSON *)in->obj, "meat", "") : "", *d = in && in->obj ? pf_json_str((cJSON *)in->obj, "done", "") : "";
			if (m[0] && d[0]) snprintf(buf, sizeof buf, "%.20s \xC2\xB7 %.20s", m, d); else if (m[0] || d[0]) snprintf(buf, sizeof buf, "%.30s", m[0] ? m : d); else snprintf(buf, sizeof buf, "it");
		} else if (!strcasecmp(key, "rest")) {
			double f = in && in->obj ? pf_json_num((cJSON *)in->obj, "finish", 0) : 0;
			if (f > 0) { char t[24]; fmt_temp_token(t, sizeof t, f, units); snprintf(buf, sizeof buf, " · Rest to %s", t); } else buf[0] = 0;
		}
		else {
			/* anything else is a trait: of the matched instance first, then the grill */
			bool is_temp_tok = false;
			if (!strcasecmp(key, "step")) v = trait_of(status, in, "this", "next_step");
			else if (!strcasecmp(key, "eta_step")) v = trait_of(status, in, "this", "eta_step");
			else if (!strcasecmp(key, "eta") || !strcasecmp(key, "eta_min")) v = trait_of(status, in, "this", "eta");
			else if (!strcasecmp(key, "cook_time")) v = trait_of(status, in, "grill", "cook_elapsed");
			else if (!strcasecmp(key, "grill_temp") || !strcasecmp(key, "pit_temp")) { v = trait_of(status, in, "grill", "temp"); is_temp_tok = true; }
			else if (!strcasecmp(key, "pit_rate")) v = trait_of(status, in, "grill", "rate");
			else if (!strcasecmp(key, "setpoint") || !strcasecmp(key, "pit_target")) { v = trait_of(status, in, "grill", "setpoint"); is_temp_tok = true; }
			else if (!strcasecmp(key, "hopper")) v = trait_of(status, in, "hopper", "level");
			else if (!strcasecmp(key, "outdoor_temp")) { v = trait_of(status, in, "weather", "temp"); is_temp_tok = true; }
			else if (!strcasecmp(key, "probe_temp") || !strcasecmp(key, "temp")) { v = trait_of(status, in, "this", "temp"); is_temp_tok = true; }
			else if (!strcasecmp(key, "probe_ambient") || !strcasecmp(key, "ambient")) { v = trait_of(status, in, "this", "ambient"); is_temp_tok = true; }
			else if (!strcasecmp(key, "probe_target") || !strcasecmp(key, "target")) { v = trait_of(status, in, "this", "target"); is_temp_tok = true; }
			else if (!strcasecmp(key, "over")) { v = trait_of(status, in, "this", "over"); is_temp_tok = true; }
			else v = trait_of(status, in, "this", key);
			if (v.t == VT_NUM) {
				if (!strcasecmp(key, "eta") || !strcasecmp(key, "eta_step") || !strcasecmp(key, "cook_time")) fmt_dur_token(buf, sizeof buf, v.num);
				else if (!strcasecmp(key, "eta_min")) snprintf(buf, sizeof buf, "%.0f", v.num / 60);
				else if (is_temp_tok) fmt_temp_token(buf, sizeof buf, v.num, units);
				else if (!strcasecmp(key, "battery") || !strcasecmp(key, "hopper")) snprintf(buf, sizeof buf, "%.0f%%", v.num);
				else snprintf(buf, sizeof buf, "%.0f", v.num);
			} else if (v.t == VT_BOOL) snprintf(buf, sizeof buf, "%s", v.b ? "on" : "off");
			else if (v.t == VT_STR) snprintf(buf, sizeof buf, "%s", v.str);
		}
		for (const char *q = buf; *q && o + 1 < cap; q++) out[o++] = *q;
	}
	out[o < cap ? o : cap - 1] = 0;
}

/* ------------------------------------------------------------------ per-rule state */

static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static rstate g_state[MAX_STATE];
static unsigned g_fired_total;

/* Non-blocking queue for delayed automation actions (e.g. Emergency Stop -> Run Fan for 5 min -> Fan Off). */
#define MAX_PENDING_ACTIONS 32
typedef struct {
	bool used;
	double run_at;
	char rule_id[40];
	char inst_label[40];
	char inst_name[40];
	cJSON *actions;   /* array of remaining actions to run starting at idx */
	int idx;
} pending_act;
static pending_act g_pending[MAX_PENDING_ACTIONS];

static void clear_pending_actions(void)
{
	for (int i = 0; i < MAX_PENDING_ACTIONS; i++) {
		if (g_pending[i].used) {
			cJSON_Delete(g_pending[i].actions);
			memset(&g_pending[i], 0, sizeof g_pending[i]);
		}
	}
}

static void queue_action_chain(double run_at, const char *rule_id, const inst *in, const cJSON *arr, int start_idx)
{
	if (!cJSON_IsArray(arr) || start_idx >= cJSON_GetArraySize((cJSON *)arr)) return;
	pthread_mutex_lock(&g_mu);
	for (int i = 0; i < MAX_PENDING_ACTIONS; i++) {
		if (!g_pending[i].used) {
			g_pending[i].used = true;
			g_pending[i].run_at = run_at;
			pf_strlcpy(g_pending[i].rule_id, rule_id ? rule_id : "", sizeof g_pending[i].rule_id);
			pf_strlcpy(g_pending[i].inst_label, (in && in->label) ? in->label : "", sizeof g_pending[i].inst_label);
			pf_strlcpy(g_pending[i].inst_name, (in && in->name) ? in->name : "", sizeof g_pending[i].inst_name);
			g_pending[i].actions = cJSON_Duplicate((cJSON *)arr, 1);
			g_pending[i].idx = start_idx;
			break;
		}
	}
	pthread_mutex_unlock(&g_mu);
}

static void queue_single_action(double run_at, const char *rule_id, const inst *in, cJSON *act)
{
	if (!act) return;
	cJSON *arr = cJSON_CreateArray();
	cJSON_AddItemToArray(arr, act);
	queue_action_chain(run_at, rule_id, in, arr, 0);
	cJSON_Delete(arr);
}

static rstate *state_for(const char *rule, const char *instance)
{
	rstate *free_slot = NULL;
	for (int i = 0; i < MAX_STATE; i++) {
		if (g_state[i].used && !strcmp(g_state[i].rule, rule) && !strcmp(g_state[i].inst, instance)) return &g_state[i];
		if (!g_state[i].used && !free_slot) free_slot = &g_state[i];
	}
	if (!free_slot) return NULL;
	memset(free_slot, 0, sizeof *free_slot);
	free_slot->used = true;
	free_slot->armed = true;
	pf_strlcpy(free_slot->rule, rule, sizeof free_slot->rule);
	pf_strlcpy(free_slot->inst, instance, sizeof free_slot->inst);
	return free_slot;
}

/* Everything this rule is still reporting is over, because the rule itself has stopped applying --
 * it was switched off, or the cook it only watches during has ended. A condition nobody is
 * evaluating any more cannot be true, and leaving its entry standing would be the system claiming
 * to know something it has stopped looking at. Caller holds the lock. */
static void retire_rule(const char *id)
{
	for (int i = 0; i < MAX_STATE; i++) {
		rstate *st = &g_state[i];
		if (!st->used || strcmp(st->rule, id) || !st->raised) continue;
		char key[96];
		snprintf(key, sizeof key, "RULE_%.32s:%.32s", id, st->inst);
		pf_alarms_retire(key);
		st->raised = false;
		st->held_since = 0;
		st->false_since = 0;
		st->armed = true;
	}
}

static unsigned sink_mask(const cJSON *rule)
{
	const cJSON *arr = jget(rule, "sinks");
	if (!cJSON_IsArray(arr) || cJSON_GetArraySize((cJSON *)arr) == 0) return PF_SINK_ALL;
	unsigned m = 0;
	const cJSON *it;
	cJSON_ArrayForEach(it, arr) {
		if (!cJSON_IsString(it)) continue;
		if (!strcmp(it->valuestring, "app")) m |= PF_SINK_APP;
		else if (!strcmp(it->valuestring, "pushover")) m |= PF_SINK_PUSHOVER;
		else if (!strcmp(it->valuestring, "ntfy")) m |= PF_SINK_NTFY;
		else if (!strcmp(it->valuestring, "webpush")) m |= PF_SINK_WEBPUSH;
		else if (!strcmp(it->valuestring, "mqtt")) m |= PF_SINK_MQTT;
		else if (!strcmp(it->valuestring, "webhook")) m |= PF_SINK_WEBHOOK;
	}
	return m ? m : PF_SINK_ALL;
}

static int crit_of(const cJSON *rule)
{
	const char *s = pf_json_str((cJSON *)rule, "level", "normal");
	if (!strcasecmp(s, "info")) return PF_CRIT_INFO;
	if (!strcasecmp(s, "high")) return PF_CRIT_HIGH;
	if (!strcasecmp(s, "critical")) return PF_CRIT_CRITICAL;
	return PF_CRIT_NORMAL;
}

/* What this rule is about, for this instance: the identity the alarm table keys on. It must not
 * contain the message, which carries a temperature that changes every tick. */
static void rule_key(char *out, size_t n, const cJSON *rule, const inst *in)
{
	snprintf(out, n, "RULE_%.32s:%.32s", pf_json_str((cJSON *)rule, "id", "custom"),
	         in && in->label ? in->label : "-");
}

/* does this condition tree test the given trait anywhere? */
static bool when_has_trait(const cJSON *node, const char *trait)
{
	if (!node) return false;
	const cJSON *tr = jget(node, "trait");
	if (tr && cJSON_IsString(tr) && !strcmp(tr->valuestring, trait)) return true;
	const cJSON *kids = jget(node, "conditions"), *k;
	cJSON_ArrayForEach(k, kids) if (when_has_trait(k, trait)) return true;
	return false;
}

/* Does this condition ask where the pit is? The grill's temperature or its distance from the set
 * point, named directly or through a rule that watches the grill. */
static bool when_about_pit(const cJSON *node, const char *domain)
{
	if (!node) return false;
	const cJSON *tr = jget(node, "trait");
	if (cJSON_IsString(tr) && (!strcmp(tr->valuestring, "over") || !strcmp(tr->valuestring, "temp"))) {
		const char *ent = pf_json_str((cJSON *)node, "entity", "");
		if (!strcmp(ent, "grill") || ((!ent[0] || !strcmp(ent, "this")) && !strcmp(domain, "grill"))) return true;
	}
	const cJSON *kids = jget(node, "conditions"), *k;
	cJSON_ArrayForEach(k, kids) if (when_about_pit(k, domain)) return true;
	return false;
}

/* `renotify` is a deliberate re-announcement of a condition that is still true -- the rule's own
 * repeat interval, which exists so a critical standing alarm keeps asking to be dealt with. It is
 * the one reason to speak again about something already on the list. */
/* Informational status rules (like grill reaching setpoint, heating started, ETA heads-ups) send a
 * quick toast/push without sticking in the persistent notification drawer. Actionable cook/safety
 * rules (food probe targets, low hopper, flame-out, overheat, limits) persist until cleared. */
static bool is_ephemeral_rule(const cJSON *rule, int crit)
{
	if (crit >= PF_CRIT_HIGH) return false;
	const char *id = pf_json_str((cJSON *)rule, "id", "");
	if (!strcmp(id, "grill-at-temp") || !strcmp(id, "grill-heating") ||
	    !strcmp(id, "probe-eta") || !strcmp(id, "probe-step-soon") ||
	    !strcmp(id, "update-available") || !strcmp(id, "system-updates"))
		return true;
	return crit <= PF_CRIT_INFO;
}

static void fire_ex(const cJSON *rule, const cJSON *status, const inst *in, const val *matched, bool renotify, bool is_test, double now);
static int g_rule_depth = 0;

static void exec_action_item(const cJSON *act, const cJSON *rule, const cJSON *status, const inst *in,
                             const val *matched, bool renotify, bool is_test, double now)
{
	const char *type = pf_json_str((cJSON *)act, "type", "notify");
	const char *rid = pf_json_str((cJSON *)rule, "id", "custom");

	if (!strcmp(type, "notify")) {
		char title[160], body[320];
		const char *tpl_t = pf_json_str((cJSON *)act, "title", pf_json_str((cJSON *)rule, "title", "{grill}"));
		const char *tpl_b = pf_json_str((cJSON *)act, "body", pf_json_str((cJSON *)rule, "body", ""));
		render(title, sizeof title, tpl_t, status, in, matched);
		render(body, sizeof body, tpl_b, status, in, matched);
		char code[40], key[96];
		snprintf(code, sizeof code, "RULE_%.32s", rid);
		rule_key(key, sizeof key, rule, in);
		int crit = jget(act, "level") ? crit_of(act) : crit_of(rule);
		unsigned sinks = jget(act, "sinks") ? sink_mask(act) : sink_mask(rule);
		if (is_ephemeral_rule(rule, crit) || is_test) {
			pf_events_emit_ex(code, crit, sinks, title, "%s", body);
			g_fired_total++;
			return;
		}
		const char *name = pf_json_str((cJSON *)rule, "name", code);
		bool fresh = pf_alarms_raise(key, code, name, crit, sinks, title, body);
		if (!fresh && !renotify) return;
		pf_events_emit_ex(code, crit, sinks, title, "%s", body);
		g_fired_total++;
		return;
	}

	if (!strcmp(type, "display")) {
		char text[160];
		const char *tpl = pf_json_str((cJSON *)act, "text", pf_json_str((cJSON *)rule, "title", "Alert"));
		render(text, sizeof text, tpl, status, in, matched);
		char key[96];
		rule_key(key, sizeof key, rule, in);
		if (in && in->name && in->domain && !strcmp(in->domain, "probe"))
			pf_alarms_flash_probe(key, in->label ? in->label : in->name, in->name, text);
		else
			pf_alarms_flash_probe(key, "", "", text);
		return;
	}

	if (is_test) return; /* Never trigger hardware/control actions during a notification test */

	if (!strcmp(type, "mode")) {
		const char *mstr = pf_json_str((cJSON *)act, "mode", "Stop");
		double sp = pf_json_num((cJSON *)act, "setpoint", 0);
		if (!strcasecmp(mstr, "Stop")) {
			pf_cmd_simple(PF_CMD_STOP);
			LOGI(TAG, "rule '%s' action: Emergency Stop", rid);
		} else {
			int m = pf_mode_from_name(mstr);
			if (m >= 0) {
				pf_cmd_mode((pf_mode)m, sp);
				LOGI(TAG, "rule '%s' action: mode %s (sp=%.0f)", rid, mstr, sp);
			}
		}
		return;
	}

	if (!strcmp(type, "set_target")) {
		const char *kind = pf_json_str((cJSON *)act, "target_kind", "pit");
		double temp = pf_json_num((cJSON *)act, "temp", 0);
		if (!strcmp(kind, "pit")) {
			if (temp > 0) {
				pf_cmd c = { .type = PF_CMD_SETPOINT, .num = temp };
				pf_cmdq_push(&c);
				LOGI(TAG, "rule '%s' action: pit setpoint %.0f", rid, temp);
			}
		} else {
			const char *lbl = pf_json_str((cJSON *)act, "label", "");
			if ((!lbl[0] || !strcmp(lbl, "this")) && in && in->label) lbl = in->label;
			if (lbl[0]) {
				pf_cmd c = { .type = PF_CMD_NOTIFY_TARGET, .num = temp };
				pf_strlcpy(c.str, lbl, sizeof c.str);
				pf_cmdq_push(&c);
				LOGI(TAG, "rule '%s' action: probe '%s' target %.0f", rid, lbl, temp);
			}
		}
		return;
	}

	if (!strcmp(type, "output")) {
		const char *out = pf_json_str((cJSON *)act, "output", "fan");
		bool on = pf_json_bool((cJSON *)act, "state", true);
		double pct = pf_json_num((cJSON *)act, "fan_pct", 100);
		double dur = pf_json_num((cJSON *)act, "duration_s", 0);
		if (on) {
			/* Ensure grill is in Manual mode so manual output control takes effect even right after Stop */
			const char *cur_m = status ? pf_json_str((cJSON *)status, "mode", "") : "";
			if (strcmp(cur_m, "Manual")) pf_cmd_mode(PF_MODE_MANUAL, 0);
		}
		pf_cmd c = { .type = PF_CMD_MANUAL_OUTPUT, .flag = on, .num = pct };
		pf_strlcpy(c.str, out, sizeof c.str);
		pf_cmdq_push(&c);
		LOGI(TAG, "rule '%s' action: output %s %s (dur=%.0fs)", rid, out, on ? "ON" : "OFF", dur);
		if (on && dur > 0) {
			cJSON *off = cJSON_CreateObject();
			cJSON_AddStringToObject(off, "type", "output");
			cJSON_AddStringToObject(off, "output", out);
			cJSON_AddBoolToObject(off, "state", false);
			queue_single_action(now + dur, rid, in, off);
		}
		return;
	}

	if (!strcmp(type, "timer")) {
		double secs = pf_json_num((cJSON *)act, "seconds", 600);
		int after = (int)pf_json_num((cJSON *)act, "after", 0);
		if (secs > 0) {
			pf_cmd c = { .type = PF_CMD_TIMER_START, .num = secs, .aux = after };
			pf_cmdq_push(&c);
			LOGI(TAG, "rule '%s' action: start timer %.0fs", rid, secs);
		}
		return;
	}

	if (!strcmp(type, "recipe")) {
		int rec_id = (int)pf_json_num((cJSON *)act, "recipe_id", 0);
		if (rec_id > 0) {
			pf_cmd c = { .type = PF_CMD_RECIPE_START, .num = rec_id };
			pf_cmdq_push(&c);
			LOGI(TAG, "rule '%s' action: start recipe %d", rid, rec_id);
		}
		return;
	}

	if (!strcmp(type, "lid")) {
		bool open = pf_json_bool((cJSON *)act, "state", true);
		pf_cmd c = { .type = PF_CMD_LID_TOGGLE, .aux = open ? 1 : -1 };
		pf_cmdq_push(&c);
		LOGI(TAG, "rule '%s' action: lid %s", rid, open ? "OPEN" : "CANCEL");
		return;
	}

	if (!strcmp(type, "recipe_step")) {
		const char *op = pf_json_str((cJSON *)act, "op", "next");
		pf_cmd_type ct = !strcmp(op, "skip") ? PF_CMD_RECIPE_SKIP
		               : !strcmp(op, "back") ? PF_CMD_RECIPE_BACK
		               : !strcmp(op, "stop") ? PF_CMD_RECIPE_STOP : PF_CMD_RECIPE_NEXT;
		pf_cmd_simple(ct);
		LOGI(TAG, "rule '%s' action: recipe_step %s", rid, op);
		return;
	}

	if (!strcmp(type, "smoke_plus")) {
		bool en = pf_json_bool((cJSON *)act, "enabled", true);
		pf_cmd c = { .type = PF_CMD_SMOKE_PLUS, .flag = en };
		pf_cmdq_push(&c);
		LOGI(TAG, "rule '%s' action: smoke_plus %s", rid, en ? "ON" : "OFF");
		return;
	}

	if (!strcmp(type, "run_rule")) {
		const char *target_id = pf_json_str((cJSON *)act, "rule_id", "");
		if (target_id[0] && g_rule_depth < 4) {
			cJSON *all = pf_set_dup("notify.rules");
			cJSON *tr = NULL, *it;
			cJSON_ArrayForEach(it, all) {
				if (!strcmp(pf_json_str(it, "id", ""), target_id)) { tr = it; break; }
			}
			if (tr) {
				g_rule_depth++;
				fire_ex(tr, status, in, matched, true, is_test, now);
				g_rule_depth--;
				LOGI(TAG, "rule '%s' action: triggered linked rule '%s'", rid, target_id);
			}
			cJSON_Delete(all);
		}
		return;
	}
}

static void run_action_chain(const cJSON *actions, int start_idx, const cJSON *rule, const cJSON *status,
                             const inst *in, const val *matched, bool renotify, bool is_test, double now)
{
	int n = cJSON_GetArraySize((cJSON *)actions);
	const char *rid = pf_json_str((cJSON *)rule, "id", "custom");
	for (int i = start_idx; i < n; i++) {
		const cJSON *act = cJSON_GetArrayItem((cJSON *)actions, i);
		if (!cJSON_IsObject(act)) continue;
		const char *type = pf_json_str((cJSON *)act, "type", "notify");
		if (!strcmp(type, "delay")) {
			double dur = pf_json_num((cJSON *)act, "duration_s", 0);
			if (!is_test && dur > 0 && i + 1 < n) {
				queue_action_chain(now + dur, rid, in, actions, i + 1);
				return;
			}
			continue;
		}
		exec_action_item(act, rule, status, in, matched, renotify, is_test, now);
	}
}

static void drain_pending_actions(const cJSON *status, double now)
{
	for (;;) {
		pending_act item = { 0 };
		bool found = false;
		pthread_mutex_lock(&g_mu);
		for (int i = 0; i < MAX_PENDING_ACTIONS; i++) {
			if (g_pending[i].used && g_pending[i].run_at <= now) {
				item = g_pending[i];
				memset(&g_pending[i], 0, sizeof g_pending[i]);
				found = true;
				break;
			}
		}
		pthread_mutex_unlock(&g_mu);
		if (!found) break;

		inst in = { .domain = "grill", .name = item.inst_name, .label = item.inst_label, .obj = NULL };
		cJSON *dummy_rule = cJSON_CreateObject();
		cJSON_AddStringToObject(dummy_rule, "id", item.rule_id);
		val none = v_none();
		run_action_chain(item.actions, item.idx, dummy_rule, status, &in, &none, true, false, now);
		cJSON_Delete(dummy_rule);
		cJSON_Delete(item.actions);
	}
}

static void fire_ex(const cJSON *rule, const cJSON *status, const inst *in, const val *matched, bool renotify, bool is_test, double now)
{
	const cJSON *actions = jget(rule, "actions");
	if (cJSON_IsArray(actions) && cJSON_GetArraySize((cJSON *)actions) > 0) {
		run_action_chain(actions, 0, rule, status, in, matched, renotify, is_test, now);
		return;
	}

	char title[160], body[320];
	render(title, sizeof title, pf_json_str((cJSON *)rule, "title", "{grill}"), status, in, matched);
	render(body, sizeof body, pf_json_str((cJSON *)rule, "body", ""), status, in, matched);
	char code[40], key[96];
	snprintf(code, sizeof code, "RULE_%.32s", pf_json_str((cJSON *)rule, "id", "custom"));
	rule_key(key, sizeof key, rule, in);

	int crit = crit_of(rule);
	unsigned sinks = sink_mask(rule);
	if (is_ephemeral_rule(rule, crit) || is_test) {
		pf_events_emit_ex(code, crit, sinks, title, "%s", body);
		g_fired_total++;
		return;
	}

	const char *name = pf_json_str((cJSON *)rule, "name", code);
	bool fresh = pf_alarms_raise(key, code, name, crit, sinks, title, body);
	const cJSON *when = jget(rule, "when");
	bool arrival = when_has_trait(when, "target") && !when_has_trait(when, "eta");
	const cJSON *fl = jget(rule, "flash");
	bool want_flash = cJSON_IsString(fl) ? fl->valuestring[0] != 0 : cJSON_IsTrue(fl);
	if (fresh && (arrival || want_flash)) {
		const char *act = (cJSON_IsString(fl) && fl->valuestring[0]) ? fl->valuestring : (arrival ? "Remove from Heat" : title);
		if (in && in->name && in->domain && !strcmp(in->domain, "probe"))
			pf_alarms_flash_probe(key, in->label ? in->label : in->name, in->name, act);
		else
			pf_alarms_flash_probe(key, "", "", act);
	}
	if (!fresh && !renotify) return;
	pf_events_emit_ex(code, crit, sinks, title, "%s", body);
	g_fired_total++;
}

static void fire(const cJSON *rule, const cJSON *status, const inst *in, const val *matched, bool renotify, double now)
{
	fire_ex(rule, status, in, matched, renotify, false, now);
}

/* ------------------------------------------------------------------ tick */

static void convert_rules_units(void);

void pf_rules_tick(const cJSON *status, double now)
{
	if (!status) return;
	drain_pending_actions(status, now);
	/* The rules' numbers are in the user's unit, and were only brought across to a new one when the
	 * daemon next started: switch to Celsius and, until then, "flame-out at 50 below" meant 50 C
	 * below and "at temperature between 180 and 230" could not be true. Looked at whenever the
	 * settings have changed; it does nothing unless the unit has. */
	static unsigned gen_seen;
	unsigned gen = pf_settings_generation();
	if (gen != gen_seen) { gen_seen = gen; convert_rules_units(); gen_seen = pf_settings_generation(); }
	cJSON *rules = pf_set_dup("notify.rules");
	if (!cJSON_IsArray(rules)) { cJSON_Delete(rules); return; }

	const char *mode = pf_json_str((cJSON *)status, "mode", "Stop");
	/* The lid is open, or the pit is climbing back after it was. What the pit does meanwhile is the
	 * cook checking the meat, not the grill failing to hold: a rule about the pit's temperature is
	 * left exactly as it was -- not fired, not cleared and re-armed -- until the pit has recovered.
	 * Otherwise every look under the lid was "running cold" twenty minutes later and "reached
	 * temperature" again once it came back. */
	bool lid = pf_json_bool((cJSON *)status, "lid_event", false) || pf_json_bool((cJSON *)status, "lid_open", false);
	bool cooking = !strcmp(mode, "Startup") || !strcmp(mode, "Relight") || !strcmp(mode, "Smoke") ||
	               !strcmp(mode, "Hold") || !strcmp(mode, "Shutdown");

	pthread_mutex_lock(&g_mu);
	/* One situation, one alarm. Two rules can describe the same thing at two severities -- the
	 * hopper under 20% and the hopper under 10% -- and at 9% both are true, so the phone got two
	 * notifications and the bell showed two rows about one empty hopper. A rule may name the rules
	 * it supersedes; while it stands, those are retired and not raised. Decided from what stood
	 * on the last tick, which is one second behind and simpler than ordering the rules. */
	const char *superseded[64]; int nsup = 0;
	const cJSON *rule;
	cJSON_ArrayForEach(rule, rules) {
		const cJSON *sup = jget(rule, "supersedes");
		if (!cJSON_IsArray(sup) || !cJSON_IsTrue(jget(rule, "enabled"))) continue;
		const char *id = pf_json_str((cJSON *)rule, "id", "");
		bool standing = false;
		for (int i = 0; i < MAX_STATE && !standing; i++)
			if (g_state[i].used && !strcmp(g_state[i].rule, id) && g_state[i].raised) standing = true;
		if (!standing) continue;
		const cJSON *it;
		cJSON_ArrayForEach(it, sup) if (cJSON_IsString(it) && nsup < 64) superseded[nsup++] = it->valuestring;
	}
	cJSON_ArrayForEach(rule, rules) {
		const char *id = pf_json_str((cJSON *)rule, "id", "");
		if (!id[0]) continue;
		if (!cJSON_IsTrue(jget(rule, "enabled"))) { retire_rule(id); continue; }
		if (pf_json_bool((cJSON *)rule, "only_while_cooking", true) && !cooking) { retire_rule(id); continue; }
		bool covered = false;
		for (int i = 0; i < nsup && !covered; i++) if (!strcmp(superseded[i], id)) covered = true;
		if (covered) { retire_rule(id); continue; }
		if (lid && when_about_pit(jget(rule, "when"), pf_json_str((cJSON *)rule, "select.domain", "grill"))) continue;

		inst instances[MAX_INST];
		int ni = select_instances(status, rule, instances, MAX_INST);
		bool every = !strcasecmp(pf_json_str((cJSON *)rule, "select.match", "any"), "every");
		double hold = pf_json_num((cJSON *)rule, "for_s", 0);
		double cooldown = pf_json_num((cJSON *)rule, "cooldown_s", 300);
		double repeat = pf_json_num((cJSON *)rule, "repeat_s", 0);
		const char *tmode = pf_json_str((cJSON *)rule, "trigger_mode", "edge");
		bool monitor_mode = !strcasecmp(tmode, "monitor");
		bool ignore_unavail = pf_json_bool((cJSON *)rule, "ignore_unavailable", false);
		bool rearm_sp = pf_json_bool((cJSON *)rule, "rearm_on_setpoint", false);
		bool rearm_mode = pf_json_bool((cJSON *)rule, "rearm_on_mode", false);
		double cur_sp = pf_json_num((cJSON *)status, "setpoint", 0);
		const char *cur_mode = pf_json_str((cJSON *)status, "mode", "");
		const cJSON *when = jget(rule, "when");
		const cJSON *trigger = jget(rule, "trigger");
		const cJSON *triggers = jget(rule, "triggers");
		bool has_triggers = cJSON_IsArray(triggers) && cJSON_GetArraySize((cJSON *)triggers) > 0;
		bool has_when_conds = when && (!cJSON_IsArray(jget(when, "conditions")) || cJSON_GetArraySize((cJSON *)jget(when, "conditions")) > 0);

		int matches = 0;
		for (int i = 0; i < ni; i++) {
			if (ignore_unavail && instances[i].domain && !strcmp(instances[i].domain, "probe") &&
			    instances[i].obj && !cJSON_IsTrue(jget(instances[i].obj, "valid"))) {
				continue;
			}
			val matched = v_none();
			/* The deadband only applies to a rule that is already reporting: it decides when the
			 * report ends, never when it starts. */
			rstate *pre = state_for(id, instances[i].label);
			if (pre && trigger) {
				val tm = v_none();
				evalctx tcx = { .status = status, .in = &instances[i], .db = 0, .now = now,
				                .timers = pre->timers, .prev = pre->prev };
				if (eval_path(&tcx, trigger, &tm, 0x55u)) {
					if (pre->raised) {
						char k[96];
						rule_key(k, sizeof k, rule, &instances[i]);
						pf_alarms_clear(k);
						pre->raised = false;
					}
					pre->armed = true;
					pre->held_since = 0;
					pre->last_fired = 0;
					/* Clear condition hold timers (paths starting from 1u) while keeping trigger history */
					for (int ti = 0; ti < MAX_NODE_TIMERS; ti++)
						if (pre->timers[ti].path != 0 && pre->timers[ti].path < 0x55u) pre->timers[ti].since = 0;
				}
			}
			if (pre && rearm_sp && cur_sp > 0) {
				if (pre->last_sp > 0 && fabs(cur_sp - pre->last_sp) > 0.5) {
					pre->armed = true;
					pre->held_since = 0;
					pre->last_fired = 0;
					memset(pre->timers, 0, sizeof pre->timers);
				}
				pre->last_sp = cur_sp;
			}
			if (pre && rearm_mode && cur_mode[0]) {
				if (pre->last_mode[0] && strcmp(cur_mode, pre->last_mode)) {
					pre->armed = true;
					pre->held_since = 0;
					pre->last_fired = 0;
					memset(pre->timers, 0, sizeof pre->timers);
				}
				pf_strlcpy(pre->last_mode, cur_mode, sizeof pre->last_mode);
			}
			double db = (pre && pre->raised) ? pf_json_num((cJSON *)rule, "deadband", 0) : 0;
			bool ok = false;
			if (has_triggers) {
				/* Home Assistant model: ANY trigger in triggers[] fires the automation,
				 * guarded by optional when (And if) conditions. */
				bool trig_ok = false;
				evalctx tcx = { .status = status, .in = &instances[i], .db = db, .now = now,
				                .timers = pre ? pre->timers : NULL, .prev = pre ? pre->prev : NULL };
				const cJSON *tk;
				int ti = 0;
				cJSON_ArrayForEach(tk, triggers) {
					if (eval_path(&tcx, tk, &matched, 0x100u + (uint32_t)(++ti))) trig_ok = true;
				}
				bool cond_ok = !has_when_conds || eval_node_at(status, &instances[i], when, &matched, db, pre, now);
				ok = trig_ok && cond_ok;
			} else {
				ok = when ? eval_node_at(status, &instances[i], when, &matched, db, pre, now) : false;
			}
			if (every) { matches += ok ? 1 : 0; continue; }

			rstate *st = pre;
			if (!st) continue;
			if (!ok) {
				st->held_since = 0;
				/* Rules with rearm_on_setpoint / rearm_on_mode stay disarmed until a new setpoint or
				 * mode is selected (or cooking stops), so brief pit dips never re-fire "At Temperature". */
				if (!rearm_sp && !rearm_mode) st->armed = true;
				/* The condition is false again, so the thing it was reporting is over. Saying so
				 * is the whole difference between a notification system and a pile of receipts:
				 * a probe that has been plugged back in should not still be reported missing, and
				 * nobody should have to tell the grill that. */
				if (st->raised) {
					double off = pf_json_num((cJSON *)rule, "clear_after_s", 0);
					if (st->false_since == 0) st->false_since = now;
					if (now - st->false_since >= off) {
						char key[96];
						rule_key(key, sizeof key, rule, &instances[i]);
						pf_alarms_clear(key);
						st->raised = false;
						st->false_since = 0;
					}
				}
				continue;
			}
			st->false_since = 0;
			if (st->held_since == 0) st->held_since = now;
			if (now - st->held_since < hold) continue;
			double eff_cd = monitor_mode ? (cooldown > 0 ? cooldown : 60) : cooldown;
			bool due = st->armed || monitor_mode || (repeat > 0 && now - st->last_fired >= repeat);
			if (!due) continue;
			if (st->last_fired > 0 && now - st->last_fired < eff_cd) continue;
			bool renotify = !st->armed;   /* already reported; this is the repeat interval */
			st->armed = false;
			st->last_fired = now;
			st->raised = true;
			pthread_mutex_unlock(&g_mu);
			fire(rule, status, &instances[i], &matched, renotify, now);
			pthread_mutex_lock(&g_mu);
		}

		if (every && ni > 0) {
			rstate *st = state_for(id, "*");
			bool ok = matches == ni;
			if (st) {
				if (!ok) {
					st->held_since = 0;
					st->armed = true;
					if (st->raised) {
						char key[96];
						rule_key(key, sizeof key, rule, ni > 0 ? &instances[0] : NULL);
						pf_alarms_clear(key);
						st->raised = false;
					}
				} else {
					if (st->held_since == 0) st->held_since = now;
					double eff_cd = monitor_mode ? (cooldown > 0 ? cooldown : 60) : cooldown;
					bool due = st->armed || monitor_mode || (repeat > 0 && now - st->last_fired >= repeat);
					if (now - st->held_since >= hold && due && !(st->last_fired > 0 && now - st->last_fired < eff_cd)) {
						bool renotify = !st->armed;
						st->armed = false;
						st->last_fired = now;
						st->raised = true;
						val none = v_none();
						pthread_mutex_unlock(&g_mu);
						fire(rule, status, ni > 0 ? &instances[0] : NULL, &none, renotify, now);
						pthread_mutex_lock(&g_mu);
					}
				}
			}
		}
	}
	pthread_mutex_unlock(&g_mu);
	cJSON_Delete(rules);
}

void pf_rules_preview(const cJSON *rule, const cJSON *status, char *title, size_t tn, char *body, size_t bn,
                      int *selected, int *matching)
{
	if (title && tn) title[0] = 0;
	if (body && bn) body[0] = 0;
	if (selected) *selected = 0;
	if (matching) *matching = 0;
	if (!rule || !status) return;
	inst instances[MAX_INST];
	int ni = select_instances(status, rule, instances, MAX_INST);
	if (selected) *selected = ni;
	const cJSON *when = jget(rule, "when");
	const cJSON *triggers = jget(rule, "triggers");
	bool has_triggers = cJSON_IsArray(triggers) && cJSON_GetArraySize((cJSON *)triggers) > 0;
	bool has_when_conds = when && (!cJSON_IsArray(jget(when, "conditions")) || cJSON_GetArraySize((cJSON *)jget(when, "conditions")) > 0);

	/* prefer an instance that actually matches, so the preview shows what would really be sent */
	int show = ni > 0 ? 0 : -1;
	val matched = v_none();
	for (int i = 0; i < ni; i++) {
		val m = v_none();
		bool ok = false;
		if (has_triggers) {
			const cJSON *tk;
			bool trig_ok = false;
			cJSON_ArrayForEach(tk, triggers) if (eval_node(status, &instances[i], tk, &m, 0)) trig_ok = true;
			bool cond_ok = !has_when_conds || eval_node(status, &instances[i], when, &m, 0);
			ok = trig_ok && cond_ok;
		} else {
			ok = when && eval_node(status, &instances[i], when, &m, 0);
		}
		if (ok) {
			if (matching) (*matching)++;
			if (show <= 0 || matched.t == VT_NONE) { show = i; matched = m; }
		}
	}
	const inst *in = show >= 0 ? &instances[show] : NULL;
	if (title && tn) render(title, tn, pf_json_str((cJSON *)rule, "title", ""), status, in, &matched);
	if (body && bn) render(body, bn, pf_json_str((cJSON *)rule, "body", ""), status, in, &matched);
}

bool pf_rules_eval_tree(const cJSON *node, const cJSON *facts, const char *domain,
                        pf_rules_clocks *clocks, double now)
{
	if (!node || !facts) return false;
	inst in = { .domain = domain && *domain ? domain : "grill", .name = "", .label = "", .obj = NULL };
	val matched = v_none();
	evalctx cx = { .status = facts, .in = &in, .db = 0, .now = now, .timers = clocks ? clocks->t : NULL };
	return eval_path(&cx, node, &matched, 1u);
}

int pf_rules_test(const cJSON *rule, const cJSON *status, char *err, size_t n)
{
	if (!rule || !status) { snprintf(err, n, "no rule"); return -1; }
	inst instances[MAX_INST];
	int ni = select_instances(status, rule, instances, MAX_INST);
	val none = v_none();
	fire_ex(rule, status, ni > 0 ? &instances[0] : NULL, &none, true, true, pf_now());   /* a test always speaks, never fires hardware */
	return 0;
}

/* Everything the grill can be asked about.
 *
 * `delta` marks a temperature that is a DIFFERENCE rather than a reading: "degrees past target" and
 * "degrees from set point" are gaps, not places. It matters when the units change, because a gap
 * converts by the ratio alone while a reading also moves by the freezing point -- treating -50 F of
 * shortfall as an absolute would file it as -45 C instead of -27.8, and the rule would fire
 * somewhere else entirely. */
struct trait_def { const char *domain, *trait, *type, *unit, *label; bool delta; };
static const struct trait_def TRAIT_TABLE[] = {
		{ "probe", "temp", "temperature", "deg", "Temperature", false }, { "probe", "target", "temperature", "deg", "Target", false },
		{ "probe", "ambient", "temperature", "deg", "Ambient Temperature", false },
		{ "probe", "over", "temperature", "deg", "Degrees Past Target", true }, { "probe", "eta", "duration", "s", "Time To Target", false },
		{ "probe", "battery", "percent", "%", "Battery", false }, { "probe", "signal", "number", "bars", "Signal Bars", false },
		{ "probe", "rssi", "number", "dBm", "Signal Strength", false }, { "probe", "connected", "bool", "", "Connected", false },
		{ "probe", "at_target", "bool", "", "At Target (Rest To / Remove At)", false },
		{ "probe", "step_due", "bool", "", "Next Cook Step Reached", false },
		{ "probe", "resting", "bool", "", "Resting", false },
		{ "probe", "rest_done", "bool", "", "Rest Complete", false },
		{ "probe", "wireless", "bool", "", "Is Bluetooth", false }, { "probe", "name", "string", "", "Name", false },
		{ "probe", "in_use", "bool", "", "In This Cook", false },
		{ "grill", "mode", "enum", "", "Mode", false }, { "grill", "temp", "temperature", "deg", "Pit Temperature", false },
		{ "grill", "over", "temperature", "deg", "Degrees From Set Point", true },
		{ "grill", "within", "temperature", "deg", "Distance From Set Point", true },
		{ "grill", "setpoint", "temperature", "deg", "Set Point", false }, { "grill", "target_reached", "bool", "", "Set Point Reached", false }, { "grill", "rate", "number", "°/min", "Pit Trend", false }, { "grill", "error", "string", "", "Error Code", false },
		{ "grill", "cook_elapsed", "duration", "s", "Cook Time", false }, { "grill", "mode_remaining", "duration", "s", "Time Left In Mode", false },
		/* How long the grill has been aiming at the target it has now. A pit short of its set point
		 * is ordinary while it climbs; this is what separates climbing from not getting there. */
		{ "grill", "aiming_s", "duration", "s", "Time Since Mode Or Target Changed", false },
		{ "grill", "lid_open", "bool", "", "Lid Open", false },
		{ "grill", "lid_recovering", "bool", "", "Lid Recovering", false },
		{ "grill", "smoke_plus", "bool", "", "Smoke+", false },
		{ "grill", "heating", "bool", "", "Heating To Working Temperature", false },
		{ "grill", "heating_to", "string", "", "Heating Text", false },
		{ "output", "state", "bool", "", "State", false }, { "output", "percent", "percent", "%", "Fan Percent", false },
		{ "sensor", "state", "bool", "", "Sensor State", false },
		{ "recipe", "active", "bool", "", "Recipe Running", false }, { "recipe", "waiting", "bool", "", "Recipe Waiting", false },
		{ "recipe", "step", "number", "", "Recipe Step", false }, { "recipe", "remaining", "duration", "s", "Step Time Remaining", false },
		{ "hopper", "level", "percent", "%", "Hopper Level", false },
		{ "controller", "duty", "number", "", "Auger Duty", false }, { "controller", "feedforward", "number", "", "Feed Forward", false },
		{ "weather", "temp", "temperature", "deg", "Outdoor Temperature", false }, { "weather", "wind", "number", "km/h", "Wind", false },
		{ "weather", "humidity", "percent", "%", "Humidity", false },
		{ "system", "wifi_signal", "percent", "%", "Wi-Fi Signal", false }, { "system", "tailscale_online", "bool", "", "Tailscale Online", false },
		{ "system", "mem_free_pct", "percent", "%", "Pi Available RAM", false }, { "system", "cpu_temp", "temperature", "deg", "Pi CPU Temperature", false },
		{ "system", "update_available", "bool", "", "PiFire Update Available", false },
		{ "system", "update_version", "string", "", "PiFire Update Version", false },
		{ "system", "system_updates", "number", "", "System Updates Pending", false },
		/* true for ten minutes after a backup finishes, so a rule on it fires once per backup */
		{ "system", "backup_done", "bool", "", "Backup Just Finished", false },
		{ "system", "backup_failed", "bool", "", "Last Backup Failed", false },
		/* for ten minutes after a restart nobody asked for: a power blip, a crash, or the grill
		 * restarting itself to recover its Wi-Fi */
		{ "system", "restarted", "bool", "", "Grill Restarted", false },
		{ "system", "restart_reason", "string", "", "Restart Reason", false },
		{ "timer", "remaining", "duration", "s", "Time Remaining", false }, { "timer", "running", "bool", "", "Timer Running", false },
		{ "timer", "paused", "bool", "", "Timer Paused", false },
		/* What a recipe step can be asked about. The food probes are given as the hottest and the
		 * coolest of the ones in this cook, so "any of them has got there" and "all of them have"
		 * are each one row rather than a group that has to know how many probes are in the meat.
		 * "Rested" is the hottest one plus the climb it will still do off the heat, so a step that
		 * ends at 205 rested ends where the meat finishes rather than where it came off. */
		{ "step", "elapsed", "duration", "s", "Time In This Step", false },
		{ "step", "pit_temp", "temperature", "deg", "Pit Temperature", false },
		{ "step", "pit_diff", "temperature", "deg", "Pit Offset From Setpoint", true },
		{ "step", "pit_within", "temperature", "deg", "Pit Distance From Setpoint", true },
		{ "step", "food_max", "temperature", "deg", "Hottest Food Probe", false },
		{ "step", "food_min", "temperature", "deg", "Coolest Food Probe", false },
		{ "step", "food_rested", "temperature", "deg", "Hottest Food Probe, Rested", false },
		{ "step", "food_avg", "temperature", "deg", "Average Food Probe", false },
		{ "step", "food_battery", "percent", "%", "Lowest Food Probe Battery", false },
		{ "step", "food_eta", "duration", "s", "Soonest Food Probe To Its Target", false },
		{ "step", "all_probes_done", "bool", "", "All Selected Probes Reached Target", false },
		{ "step", "any_probe_done", "bool", "", "Any Selected Probe Reached Target", false },
		{ "step", "prompt", "bool", "", "You Confirmed", false },
		{ "step", "lid", "bool", "", "Lid Opened", false },
		{ "step", "probe_heat", "bool", "", "Probe Put On Heat (+10°F / 30s)", false },
	
};
#define N_TRAITS (sizeof TRAIT_TABLE / sizeof TRAIT_TABLE[0])

static const struct trait_def *trait_def_of(const char *domain, const char *trait)
{
	for (size_t i = 0; i < N_TRAITS; i++)
		if (!strcmp(TRAIT_TABLE[i].domain, domain) && !strcmp(TRAIT_TABLE[i].trait, trait)) return &TRAIT_TABLE[i];
	return NULL;
}

/* ------------------------------------------------------------------ catalogue and state */

cJSON *pf_rules_catalogue_json(const cJSON *status)
{
	/* type drives the editor: which operators to offer and how to render the value box */
	const struct trait_def *TRAITS = TRAIT_TABLE;
	static const char *const NUM_OPS[] = { ">", ">=", "<", "<=", "==", "!=", "between", "within", NULL };
	static const char *const BOOL_OPS[] = { "is_on", "is_off", NULL };
	static const char *const STR_OPS[] = { "is", "is_not", "is_one_of", "is_none_of", "contains", "empty", "not_empty", NULL };

	cJSON *o = cJSON_CreateObject();
	cJSON *domains = cJSON_AddArrayToObject(o, "domains");
	static const char *const DOMS[] = { "step", "probe", "grill", "output", "sensor", "recipe", "hopper", "controller", "weather", "system", "timer" };
	for (size_t d = 0; d < sizeof DOMS / sizeof DOMS[0]; d++) {
		cJSON *dj = cJSON_CreateObject();
		cJSON_AddStringToObject(dj, "id", DOMS[d]);
		cJSON_AddBoolToObject(dj, "multi", !strcmp(DOMS[d], "probe") || !strcmp(DOMS[d], "output"));
		cJSON *tj = cJSON_AddArrayToObject(dj, "traits");
		for (size_t i = 0; i < N_TRAITS; i++) {
			if (strcmp(TRAITS[i].domain, DOMS[d])) continue;
			cJSON *t = cJSON_CreateObject();
			cJSON_AddStringToObject(t, "id", TRAITS[i].trait);
			cJSON_AddStringToObject(t, "type", TRAITS[i].type);
			cJSON_AddStringToObject(t, "unit", TRAITS[i].unit);
			cJSON_AddStringToObject(t, "label", TRAITS[i].label);
			/* Which heading the picker lists it under. A step's readings are about three different
			 * things -- the step itself, the food, the cook -- and the list is easier to scan when
			 * it says so; every other domain is its own heading. */
			const char *cat = DOMS[d];
			if (!strcmp(DOMS[d], "step"))
				cat = !strncmp(TRAITS[i].trait, "food_", 5) ? "Probes"
				    : (!strcmp(TRAITS[i].trait, "prompt") || !strcmp(TRAITS[i].trait, "lid") || !strcmp(TRAITS[i].trait, "probe_heat")) ? "You" : "Step";
			cJSON_AddStringToObject(t, "category", cat);
			const char *const *ops = !strcmp(TRAITS[i].type, "bool") ? BOOL_OPS
			                       : (!strcmp(TRAITS[i].type, "string") || !strcmp(TRAITS[i].type, "enum")) ? STR_OPS : NUM_OPS;
			cJSON *oj = cJSON_AddArrayToObject(t, "operators");
			for (int k = 0; ops[k]; k++) cJSON_AddItemToArray(oj, cJSON_CreateString(ops[k]));
			cJSON_AddItemToArray(tj, t);
		}
		/* the instances this domain currently has, so the editor can offer them by name */
		cJSON *ij = cJSON_AddArrayToObject(dj, "instances");
		if (status && !strcmp(DOMS[d], "probe")) {
			const cJSON *p;
			cJSON_ArrayForEach(p, jget(status, "probes")) {
				if (cJSON_IsTrue(jget(p, "companion"))) continue;
				cJSON *e = cJSON_CreateObject();
				cJSON_AddStringToObject(e, "label", pf_json_str((cJSON *)p, "label", ""));
				cJSON_AddStringToObject(e, "name", pf_json_str((cJSON *)p, "name", ""));
				cJSON_AddStringToObject(e, "role", pf_json_str((cJSON *)p, "role", ""));
				cJSON_AddBoolToObject(e, "wireless", cJSON_IsTrue(jget(p, "wireless")));
				cJSON_AddItemToArray(ij, e);
			}
		} else if (!strcmp(DOMS[d], "output")) {
			static const char *const OUTS[] = { "auger", "fan", "igniter", "power" };
			for (size_t i = 0; i < sizeof OUTS / sizeof OUTS[0]; i++) {
				cJSON *e = cJSON_CreateObject();
				cJSON_AddStringToObject(e, "label", OUTS[i]);
				cJSON_AddStringToObject(e, "name", OUTS[i]);
				cJSON_AddItemToArray(ij, e);
			}
		}
		cJSON_AddItemToArray(domains, dj);
	}

	static const char *const TOKENS[] = { "probe", "temp", "ambient", "target", "over", "eta", "eta_min", "step", "eta_step", "battery",
		"signal", "grill", "grill_temp", "pit_rate", "setpoint", "mode", "hopper", "outdoor_temp", "cook_time", "value", "time", NULL };
	cJSON *tk = cJSON_AddArrayToObject(o, "tokens");
	for (int i = 0; TOKENS[i]; i++) cJSON_AddItemToArray(tk, cJSON_CreateString(TOKENS[i]));
	cJSON *md = cJSON_AddArrayToObject(o, "modes");
	for (const char *const *m = (const char *const[]){ "Stop", "Monitor", "Prime", "Startup", "Relight", "Smoke",
	     "Hold", "Shutdown", "Manual", "Error", NULL }; *m; m++)
		cJSON_AddItemToArray(md, cJSON_CreateString(*m));
	cJSON *lv = cJSON_AddArrayToObject(o, "levels");
	for (const char *const *l = (const char *const[]){ "info", "normal", "high", "critical", NULL }; *l; l++)
		cJSON_AddItemToArray(lv, cJSON_CreateString(*l));
	return o;
}

cJSON *pf_rules_state_json(void)
{
	cJSON *arr = cJSON_CreateArray();
	pthread_mutex_lock(&g_mu);
	for (int i = 0; i < MAX_STATE; i++) {
		if (!g_state[i].used) continue;
		cJSON *o = cJSON_CreateObject();
		cJSON_AddStringToObject(o, "rule", g_state[i].rule);
		cJSON_AddStringToObject(o, "instance", g_state[i].inst);
		cJSON_AddBoolToObject(o, "holding", g_state[i].held_since > 0);
		cJSON_AddBoolToObject(o, "armed", g_state[i].armed);
		if (g_state[i].last_fired > 0) cJSON_AddNumberToObject(o, "last_fired_ago", round(pf_now() - g_state[i].last_fired));
		cJSON_AddItemToArray(arr, o);
	}
	pthread_mutex_unlock(&g_mu);
	return arr;
}

/* Every temperature written into one condition, converted between units.
 *
 * A rule says "above 250" and means 250 of whatever the grill was showing when it was written. Left
 * alone, switching the grill to Celsius turns that into 250 C -- a rule that can never be true --
 * and a -50 F flame-out into -50 C, which fires on a grill that is merely a little cool. So the
 * rules carry the units they were written in, and the first load after a change rewrites them. A
 * difference converts by the ratio alone; a reading also moves by the freezing point. */
static void convert_node_units(cJSON *node, const char *domain, bool to_c)
{
	cJSON *kids = (cJSON *)jget(node, "conditions");
	if (cJSON_IsArray(kids)) {
		cJSON *k;
		cJSON_ArrayForEach(k, kids) convert_node_units(k, domain, to_c);
		return;
	}
	const cJSON *tr = jget(node, "trait");
	if (!cJSON_IsString(tr)) return;
	const char *dom = pf_json_str((cJSON *)node, "entity", "this");
	char dom_base[32];
	const char *colon = strchr(dom, ':');
	if (colon) {
		size_t n = (size_t)(colon - dom);
		if (n >= sizeof dom_base) n = sizeof dom_base - 1;
		memcpy(dom_base, dom, n);
		dom_base[n] = 0;
		dom = dom_base;
	}
	const struct trait_def *d = trait_def_of(!strcmp(dom, "this") ? domain : dom, tr->valuestring);
	if (!d) return;
	const bool is_probe_heat = !strcmp(tr->valuestring, "probe_heat");
	if (!is_probe_heat && strcmp(d->type, "temperature")) return;

	/* absolute unless the trait is a gap; an offset and the width of a "within" are always gaps */
	const double R = 9.0 / 5.0;
	#define CONV(x, delta) (to_c ? ((delta) ? (x) / R : ((x) - 32.0) / R) : ((delta) ? (x) * R : (x) * R + 32.0))
	cJSON *v = (cJSON *)jget(node, "value");
	if (cJSON_IsNumber(v)) cJSON_SetNumberValue(v, CONV(v->valuedouble, d->delta || is_probe_heat));
	else if (cJSON_IsObject(v)) {
		cJSON *off = (cJSON *)jget(v, "offset");
		if (cJSON_IsNumber(off)) cJSON_SetNumberValue(off, CONV(off->valuedouble, true));
	}
	cJSON *v2 = (cJSON *)jget(node, "value2");
	if (cJSON_IsNumber(v2)) {
		bool width = !strcmp(pf_json_str(node, "op", ""), "within");
		cJSON_SetNumberValue(v2, CONV(v2->valuedouble, d->delta || width));
	}
	cJSON *dbv = (cJSON *)jget(node, "deadband");
	if (cJSON_IsNumber(dbv)) cJSON_SetNumberValue(dbv, CONV(dbv->valuedouble, true));
	#undef CONV
}

void pf_rules_convert_tree(cJSON *node, const char *domain, pf_units from, pf_units to)
{
	if (!node || from == to) return;
	convert_node_units(node, domain && *domain ? domain : "grill", to == PF_UNITS_C);
}

static void convert_rules_units(void)
{
	char u[8];
	pf_set_str("globals.units", u, sizeof u, "F");
	char was[8];
	pf_set_str("notify.rules_units", was, sizeof was, "");
	if (was[0] && was[0] == u[0]) return;

	cJSON *rules = pf_set_dup("notify.rules");
	if (cJSON_IsArray(rules) && was[0] && was[0] != u[0]) {
		bool to_c = u[0] == 'C';
		cJSON *r;
		cJSON_ArrayForEach(r, rules) {
			const char *dom = pf_json_str(r, "select.domain", "grill");
			cJSON *when = (cJSON *)jget(r, "when");
			if (when) convert_node_units(when, dom, to_c);
			cJSON *trig = (cJSON *)jget(r, "trigger");
			if (trig) convert_node_units(trig, dom, to_c);
			cJSON *trigs = (cJSON *)jget(r, "triggers");
			if (cJSON_IsArray(trigs)) {
				cJSON *tk;
				cJSON_ArrayForEach(tk, trigs) convert_node_units(tk, dom, to_c);
			}
			cJSON *db = (cJSON *)jget(r, "deadband");
			/* a deadband is in whatever the rule measures: only a rule about temperatures has one in
			 * degrees. The hopper's five percent was being scaled to 2.78. */
			bool degrees = !strcmp(dom, "grill") || !strcmp(dom, "probe");
			if (degrees && cJSON_IsNumber(db)) cJSON_SetNumberValue(db, to_c ? db->valuedouble / (9.0 / 5.0) : db->valuedouble * (9.0 / 5.0));
		}
		char *txt = cJSON_PrintUnformatted(rules);
		if (txt) {
			cJSON *patch = cJSON_CreateObject();
			cJSON_AddItemToObject(patch, "rules", cJSON_Parse(txt));
			cJSON_AddStringToObject(patch, "rules_units", u[0] == 'C' ? "C" : "F");
			char *ptxt = cJSON_PrintUnformatted(patch);
			if (ptxt) { pf_settings_patch("notify", ptxt, NULL, 0); free(ptxt); }
			cJSON_Delete(patch);
			free(txt);
		}
		LOGI(TAG, "notification rules converted to %s", u[0] == 'C' ? "C" : "F");
	} else if (!was[0]) {
		cJSON *patch = cJSON_CreateObject();
		cJSON_AddStringToObject(patch, "rules_units", u[0] == 'C' ? "C" : "F");
		char *ptxt = cJSON_PrintUnformatted(patch);
		if (ptxt) { pf_settings_patch("notify", ptxt, NULL, 0); free(ptxt); }
		cJSON_Delete(patch);
	}
	cJSON_Delete(rules);
}

void pf_rules_init(void)
{
	pthread_mutex_lock(&g_mu);
	memset(g_state, 0, sizeof g_state);
	clear_pending_actions();
	pthread_mutex_unlock(&g_mu);
	/* Rules are being reloaded, so nothing in the table is being tracked any more. Whatever is
	 * still true will raise itself again on the next tick. */
	pf_alarms_init();
	convert_rules_units();
	cJSON *rules = pf_set_dup("notify.rules");
	LOGI(TAG, "%d notification rule(s)", cJSON_IsArray(rules) ? cJSON_GetArraySize(rules) : 0);
	cJSON_Delete(rules);
}

void pf_rules_trigger_id(const char *rule_id, const char *probe_label)
{
	if (!rule_id || !*rule_id || g_rule_depth >= 4) return;
	cJSON *all = pf_set_dup("notify.rules");
	if (!cJSON_IsArray(all)) { cJSON_Delete(all); return; }
	cJSON *tr = NULL, *it;
	cJSON_ArrayForEach(it, all) {
		if (!strcmp(pf_json_str(it, "id", ""), rule_id)) { tr = it; break; }
	}
	if (!tr) { cJSON_Delete(all); return; }

	pf_status snap;
	pf_status_get(&snap);
	cJSON *status = pf_status_to_json(&snap, pf_settings_units());
	if (!status) { cJSON_Delete(all); return; }

	inst in = { .domain = "grill", .name = "Grill", .label = "grill", .obj = NULL };
	if (probe_label && *probe_label) {
		const cJSON *p;
		cJSON_ArrayForEach(p, jget(status, "probes")) {
			const char *lbl = pf_json_str((cJSON *)p, "label", "");
			const char *nm = pf_json_str((cJSON *)p, "name", "");
			if (!strcasecmp(lbl, probe_label) || !strcasecmp(nm, probe_label)) {
				in.domain = "probe";
				in.label = lbl;
				in.name = nm[0] ? nm : lbl;
				in.obj = p;
				break;
			}
		}
	}
	val none = v_none();
	g_rule_depth++;
	fire_ex(tr, status, &in, &none, true, false, pf_now());
	g_rule_depth--;
	LOGI(TAG, "triggered rule '%s' (context=%s)", rule_id, in.label ? in.label : "grill");
	cJSON_Delete(status);
	cJSON_Delete(all);
}

void pf_rules_trigger_actions(const cJSON *actions, const char *probe_label)
{
	if (!cJSON_IsArray(actions) || cJSON_GetArraySize((cJSON *)actions) == 0 || g_rule_depth >= 4) return;
	pf_status snap;
	pf_status_get(&snap);
	cJSON *status = pf_status_to_json(&snap, pf_settings_units());
	if (!status) return;

	inst in = { .domain = "grill", .name = "Grill", .label = "grill", .obj = NULL };
	if (probe_label && *probe_label) {
		const cJSON *p;
		cJSON_ArrayForEach(p, jget(status, "probes")) {
			const char *lbl = pf_json_str((cJSON *)p, "label", "");
			const char *nm = pf_json_str((cJSON *)p, "name", "");
			if (!strcasecmp(lbl, probe_label) || !strcasecmp(nm, probe_label)) {
				in.domain = "probe";
				in.label = lbl;
				in.name = nm[0] ? nm : lbl;
				in.obj = p;
				break;
			}
		}
	}
	cJSON *dummy = cJSON_CreateObject();
	cJSON_AddStringToObject(dummy, "id", probe_label && *probe_label ? probe_label : "inline");
	cJSON_AddStringToObject(dummy, "name", in.name ? in.name : "Action");
	val none = v_none();
	g_rule_depth++;
	run_action_chain(actions, 0, dummy, status, &in, &none, true, false, pf_now());
	g_rule_depth--;
	cJSON_Delete(dummy);
	cJSON_Delete(status);
}

void pf_rules_shutdown(void)
{
	pthread_mutex_lock(&g_mu);
	clear_pending_actions();
	pthread_mutex_unlock(&g_mu);
}

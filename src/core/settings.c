#define _GNU_SOURCE   /* strcasestr */
#include "core/settings.h"
#include "core/embedded.h"
#include "core/log.h"
#include "core/util.h"
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TAG "settings"

static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static cJSON *g_root;
static char g_path[512];
static unsigned g_gen;

/* Settings whose values are temperatures and must be converted when units change. */
static const char *const temp_paths[] = {
	"safety.maxtemp", "safety.min_target", "safety.max_target", "safety.smoke_min", "safety.restart_hot_temp",
	"startup.start_to_mode.primary_setpoint",
	"keep_warm.temp", "smoke_plus.max_temp", "learning.tune_baseline",
	NULL
};
/* Temperature *deltas* (no offset). The proportional band is one: it is typed in the user's degrees
 * and was left as it stood, so 60 F of band became 60 C of band -- the loop at 0.56 of its gain. */
static const char *const delta_paths[] = {
	"startup.smartstart.prove_rise", "startup.smartstart.exit_rise", "safety.relight_drop",
	"cycle_data.LidOpenResumeRise", "notify.rest_margin",
	"controller.config.pid.PB", "controller.config.adaptive.PB",
	NULL
};
/* Lists of temperatures, and of deltas, converted element by element. */
static const char *const temp_list_paths[] = { "startup.smartstart.temp_range_list", "learning.tune_setpoints", NULL };
static const char *const delta_list_paths[] = { "pwm.temp_range_list", NULL };

/* ---------------- generic JSON path helpers ---------------- */

cJSON *pf_json_path(cJSON *root, const char *path)
{
	if (!root) return NULL;
	if (!path || !*path) return root;
	char buf[256];
	pf_strlcpy(buf, path, sizeof buf);
	cJSON *cur = root;
	char *save = NULL;
	for (char *tok = strtok_r(buf, ".", &save); tok; tok = strtok_r(NULL, ".", &save)) {
		if (cJSON_IsArray(cur)) {
			char *end;
			long idx = strtol(tok, &end, 10);
			if (*end) return NULL;
			cur = cJSON_GetArrayItem(cur, (int)idx);
		} else {
			cur = cJSON_GetObjectItemCaseSensitive(cur, tok);
		}
		if (!cur) return NULL;
	}
	return cur;
}

double pf_json_num(cJSON *root, const char *path, double dflt)
{
	cJSON *n = pf_json_path(root, path);
	if (cJSON_IsNumber(n)) return n->valuedouble;
	if (cJSON_IsBool(n)) return cJSON_IsTrue(n) ? 1 : 0;
	if (cJSON_IsString(n)) { char *e; double v = strtod(n->valuestring, &e); if (e != n->valuestring) return v; }
	return dflt;
}
int pf_json_int(cJSON *root, const char *path, int dflt) { return (int)pf_json_num(root, path, dflt); }
bool pf_json_bool(cJSON *root, const char *path, bool dflt)
{
	cJSON *n = pf_json_path(root, path);
	if (cJSON_IsBool(n)) return cJSON_IsTrue(n);
	if (cJSON_IsNumber(n)) return n->valuedouble != 0;
	/* An empty string is not "false", it is nothing at all -- a control that failed to write a
	 * value. Reading it as false is how a panel set to BGR stayed stubbornly RGB. */
	if (cJSON_IsString(n) && n->valuestring[0])
		return !strcasecmp(n->valuestring, "true") || !strcmp(n->valuestring, "1") || !strcasecmp(n->valuestring, "yes");
	return dflt;
}
const char *pf_json_str(cJSON *root, const char *path, const char *dflt)
{
	cJSON *n = pf_json_path(root, path);
	return cJSON_IsString(n) ? n->valuestring : dflt;
}

void pf_json_merge(cJSON *dst, const cJSON *src)
{
	if (!cJSON_IsObject(dst) || !cJSON_IsObject(src)) return;
	for (const cJSON *it = src->child; it; it = it->next) {
		cJSON *d = cJSON_GetObjectItemCaseSensitive(dst, it->string);
		if (d && cJSON_IsObject(d) && cJSON_IsObject(it)) {
			pf_json_merge(d, it);
		} else {
			cJSON *dup = cJSON_Duplicate(it, 1);
			if (d) cJSON_ReplaceItemInObjectCaseSensitive(dst, it->string, dup);
			else cJSON_AddItemToObject(dst, it->string, dup);
		}
	}
}

/* Fill keys missing in dst from src (never overwrite). Returns number of keys added. */
static int fill_defaults(cJSON *dst, const cJSON *src)
{
	int added = 0;
	if (!cJSON_IsObject(dst) || !cJSON_IsObject(src)) return 0;
	for (const cJSON *it = src->child; it; it = it->next) {
		cJSON *d = cJSON_GetObjectItemCaseSensitive(dst, it->string);
		if (!d) { cJSON_AddItemToObject(dst, it->string, cJSON_Duplicate(it, 1)); added++; }
		else if (cJSON_IsObject(d) && cJSON_IsObject(it)) added += fill_defaults(d, it);
	}
	return added;
}

/* ---------------- validation ---------------- */

/* Built-in notification rules are adopted once each, by id. A rule a new release introduces appears
 * for people who already have a settings file, and one the user deleted stays deleted, because the
 * ids that have ever been offered are remembered alongside the rules. */
static int adopt_builtin_rules(cJSON *root, cJSON *defaults)
{
	cJSON *drules = pf_json_path(defaults, "notify.rules");
	cJSON *notify = pf_json_path(root, "notify");
	if (!cJSON_IsArray(drules) || !notify) return 0;
	cJSON *rules = cJSON_GetObjectItem(notify, "rules");
	if (!cJSON_IsArray(rules)) rules = cJSON_AddArrayToObject(notify, "rules");
	cJSON *seen = cJSON_GetObjectItem(notify, "builtins");
	if (!cJSON_IsArray(seen)) seen = cJSON_AddArrayToObject(notify, "builtins");
	int added = 0, offered = 0;
	cJSON *d;
	cJSON_ArrayForEach(d, drules) {
		const char *id = pf_json_str(d, "id", "");
		if (!id[0]) continue;
		bool known = false, have = false;
		cJSON *it;
		cJSON_ArrayForEach(it, seen) if (cJSON_IsString(it) && !strcmp(it->valuestring, id)) known = true;
		if (known) continue;
		offered++;
		cJSON_ArrayForEach(it, rules) if (!strcmp(pf_json_str(it, "id", ""), id)) have = true;
		if (!have && rules != drules) { cJSON_AddItemToArray(rules, cJSON_Duplicate(d, 1)); added++; }
	}
	/* record the ids only after the walk, so appending to `seen` cannot disturb it */
	cJSON_ArrayForEach(d, drules) {
		const char *id = pf_json_str(d, "id", "");
		if (!id[0]) continue;
		bool known = false;
		cJSON *it;
		cJSON_ArrayForEach(it, seen) if (cJSON_IsString(it) && !strcmp(it->valuestring, id)) known = true;
		if (!known) cJSON_AddItemToArray(seen, cJSON_CreateString(id));
	}
	if (added) LOGI(TAG, "%d new built-in notification rule(s) added", added);
	return offered;
}

static int validate(cJSON *root, char *err, size_t errn)
{
#define CHECK(cond, ...) do { if (!(cond)) { snprintf(err, errn, __VA_ARGS__); return -1; } } while (0)
	const char *units = pf_json_str(root, "globals.units", "F");
	CHECK(!strcmp(units, "F") || !strcmp(units, "C"), "globals.units must be F or C");
	double umin = pf_json_num(root, "cycle_data.u_min", 0.1), umax = pf_json_num(root, "cycle_data.u_max", 0.9);
	CHECK(umin >= 0 && umin < umax && umax <= 1.0, "cycle_data.u_min/u_max must satisfy 0 <= u_min < u_max <= 1");
	CHECK(pf_json_num(root, "cycle_data.HoldCycleTime", 25) >= 5, "cycle_data.HoldCycleTime must be >= 5 s");
	/* The safety limits have ceilings as well as floors. A limit that can be set to anything is not
	 * a limit: an overtemperature at 900 F, an auger allowed to run for ten minutes, or an igniter
	 * left on for an hour is a grill with its protection switched off. */
	bool c = !strcmp(units, "C");
	double maxtemp = pf_json_num(root, "safety.maxtemp", 650);
	CHECK(maxtemp > (c ? 65 : 150) && maxtemp <= (c ? 343 : 650), "safety.maxtemp must be between %s", c ? "66 and 343 C" : "151 and 650 F");
	/* the set points the grill accepts: a floor it can hold a fire at, and a ceiling under the
	 * overheat limit so a set point is never a guaranteed trip on the way to it */
	double tmin = pf_json_num(root, "safety.min_target", c ? 71 : 160), tmax = pf_json_num(root, "safety.max_target", c ? 288 : 550);
	CHECK(tmax > tmin && tmax < maxtemp, "safety.max_target must be above the minimum target and below the overheat limit");
	CHECK(tmin >= (c ? 38 : 100), "safety.min_target must be at least %s", c ? "38 C" : "100 F");
	CHECK(pf_json_num(root, "smoke_plus.max_temp", c ? 104 : 220) > tmin, "smoke_plus.max_temp must be above the minimum set point");
	double smin = pf_json_num(root, "safety.smoke_min", c ? 82 : 180);
	CHECK(smin >= (c ? 38 : 100) && smin < tmax, "safety.smoke_min must be at least %s and below the maximum target", c ? "38 C" : "100 F");
	double prove = pf_json_num(root, "startup.smartstart.prove_s", 300);
	CHECK(prove >= 60 && prove <= PF_IGNITER_MAX_S, "startup.smartstart.prove_s must be 60-300 s");
	double prise = pf_json_num(root, "startup.smartstart.prove_rise", c ? 2 : 3), xrise = pf_json_num(root, "startup.smartstart.exit_rise", c ? 7 : 12);
	CHECK(prise > 0 && prise <= (c ? 14 : 25), "startup.smartstart.prove_rise must be above 0 and at most %s", c ? "14 C" : "25 F");
	CHECK(xrise > prise && xrise <= (c ? 28 : 50), "startup.smartstart.exit_rise must be above the ignition rise and at most %s", c ? "28 C" : "50 F");
	double rdrop = pf_json_num(root, "safety.relight_drop", c ? 11 : 20);
	CHECK(rdrop >= (c ? 3 : 5) && rdrop <= (c ? 28 : 50), "safety.relight_drop must be %s", c ? "3-28 C" : "5-50 F");
	double rprove = pf_json_num(root, "safety.relight_prove_s", 180);
	CHECK(rprove >= 0 && rprove <= PF_IGNITER_MAX_S, "safety.relight_prove_s must be 0-300 s");
	double aug = pf_json_num(root, "safety.auger_max_on_s", 60);
	CHECK(aug >= 5 && aug <= 120, "safety.auger_max_on_s must be 5-120 s");
	double ign = pf_json_num(root, "safety.igniter_max_on_s", 300);
	CHECK(ign >= 60 && ign <= PF_IGNITER_MAX_S, "safety.igniter_max_on_s must be 60-300 s");
	double rr = pf_json_num(root, "safety.reigniteretries", 1);
	CHECK(rr >= 0 && rr <= 3, "safety.reigniteretries must be 0-3");
	double pf = pf_json_num(root, "safety.probe_fault_s", 10);
	CHECK(pf >= 2 && pf <= 60, "safety.probe_fault_s must be 2-60 s");
	double plm = pf_json_num(root, "safety.power_loss.max_s", 300);
	CHECK(plm >= 0 && plm <= 900, "safety.power_loss.max_s must be 0-900 s");
	double mo = pf_json_num(root, "safety.manual_override_time", 30);
	CHECK(mo >= 5 && mo <= 600, "safety.manual_override_time must be 5-600 s");
	int port = pf_json_int(root, "web.port", 80);
	CHECK(port > 0 && port < 65536, "web.port out of range");
	CHECK(pf_json_num(root, "history.sample_s", 3) >= 1, "history.sample_s must be >= 1");
	CHECK(strlen(pf_json_str(root, "network.hotspot_password", "pifire1234")) >= 8, "network.hotspot_password must be at least 8 characters");
	return 0;
#undef CHECK
}

/* A settings file from outside the running daemon -- a backup about to be restored -- is held
 * to the same rules as an edit made on the settings page, before it is allowed to replace the
 * live file. A restore cannot be used to put the safety limits outside their bounds. */
int pf_settings_validate_json(const char *json, char *err, size_t errn)
{
	cJSON *root = json ? cJSON_Parse(json) : NULL;
	if (!cJSON_IsObject(root)) { snprintf(err, errn, "settings are not a JSON object"); cJSON_Delete(root); return -1; }
	int rc = validate(root, err, errn);
	cJSON_Delete(root);
	return rc;
}

/* ---------------- lifecycle ---------------- */

static cJSON *load_defaults(void)
{
	const pf_embedded_file *f = pf_embedded_share("settings.default.json");
	if (!f) { LOGE(TAG, "embedded settings.default.json missing"); return NULL; }
	cJSON *d = cJSON_ParseWithLength((const char *)f->data, f->len);
	if (!d) LOGE(TAG, "embedded defaults do not parse: %s", cJSON_GetErrorPtr());
	return d;
}

static int save_locked(void)
{
	char *txt = cJSON_Print(g_root);
	if (!txt) return -1;
	int rc = pf_write_file_atomic(g_path, txt, strlen(txt));
	free(txt);
	if (rc) LOGE(TAG, "save %s failed: %s", g_path, strerror(-rc));
	else g_gen++;
	return rc;
}

static void del_path(cJSON *root, const char *parent, const char *leaf)
{
	cJSON *p = pf_json_path(root, parent);
	if (p) cJSON_DeleteItemFromObject(p, leaf);
}

static void set_num(cJSON *root, const char *parent, const char *leaf, double v)
{
	cJSON *p = pf_json_path(root, parent);
	if (!p) return;
	cJSON_DeleteItemFromObject(p, leaf);
	cJSON_AddNumberToObject(p, leaf, v);
}

/* "Reignite" became "Relight" wherever a rule names the mode */
static void rename_mode_in(cJSON *node)
{
	for (cJSON *it = node ? node->child : NULL; it; it = it->next) {
		if (cJSON_IsString(it) && !strcmp(it->valuestring, "Reignite")) cJSON_SetValuestring(it, "Relight");
		else if (cJSON_IsObject(it) || cJSON_IsArray(it)) rename_mode_in(it);
	}
}

/* Schema 29. Startup had three answers to "is it lit" -- a timer, an exit temperature and the
 * cold-start check under safety -- and they are one now: Smart Start, under startup. The keys the
 * defaults just added arrive in Fahrenheit, so a Celsius grill has them converted here; a user's
 * own timeout and rise carry over. The set point gets its own limits, the overheat limit moves to
 * 650 F where it was still the 550 F that shipped, and Reignite is Relight. */
static void migrate_smart_start(cJSON *r)
{
	bool c = !strcmp(pf_json_str(r, "globals.units", "F"), "C");
	if (c) {
		set_num(r, "safety", "min_target", 71);
		set_num(r, "safety", "max_target", 288);
		set_num(r, "safety", "smoke_min", 82);
		set_num(r, "startup.smartstart", "prove_rise", 2);
		set_num(r, "startup.smartstart", "exit_rise", 7);
	}
	cJSON *to = pf_json_path(r, "safety.coldstart.timeout_s");
	if (cJSON_IsNumber(to) && to->valuedouble >= 60)
		set_num(r, "startup.smartstart", "prove_s", fmin(to->valuedouble, PF_IGNITER_MAX_S));
	cJSON *dr = pf_json_path(r, "safety.coldstart.delta_rise");
	if (cJSON_IsNumber(dr) && dr->valuedouble > (c ? 2 : 3) && dr->valuedouble <= (c ? 28 : 50))
		set_num(r, "startup.smartstart", "exit_rise", dr->valuedouble);
	cJSON *mt = pf_json_path(r, "safety.maxtemp");
	if (cJSON_IsNumber(mt) && mt->valuedouble == (c ? 288 : 550)) cJSON_SetNumberValue(mt, c ? 343 : 650);
	cJSON *profs = pf_json_path(r, "startup.smartstart.profiles");
	cJSON *p;
	cJSON_ArrayForEach(p, profs) cJSON_DeleteItemFromObject(p, "startuptime");
	static const char *const gone[][2] = {
		{ "safety", "minstartuptemp" }, { "safety", "maxstartuptemp" }, { "safety", "startup_check" }, { "safety", "coldstart" },
		{ "safety.power_loss", "igniter_s" }, { "safety", "relight_recover" }, { "safety", "relight_recover_step" },
		{ "safety", "relight_timeout_s" }, { "startup", "duration" }, { "startup", "startup_exit_temp" }, { "startup", "exit_rise" },
		{ "startup.smartstart", "enabled" }, { "startup.smartstart", "exit_temp" },
	};
	for (size_t i = 0; i < sizeof gone / sizeof gone[0]; i++) del_path(r, gone[i][0], gone[i][1]);
	rename_mode_in(pf_json_path(r, "notify.rules"));
}

int pf_settings_init(const char *path)
{
	pf_strlcpy(g_path, path, sizeof g_path);
	cJSON *defaults = load_defaults();
	if (!defaults) return -1;

	cJSON *loaded = NULL;
	size_t len = 0;
	char *txt = pf_read_file(path, &len);
	if (txt) {
		loaded = cJSON_ParseWithLength(txt, len);
		if (!loaded) {
			LOGE(TAG, "%s is not valid JSON near '%.20s' - keeping a copy as %s.bad and using defaults",
			     path, cJSON_GetErrorPtr() ? cJSON_GetErrorPtr() : "?", path);
			char bad[600];
			snprintf(bad, sizeof bad, "%s.bad", path);
			pf_write_file_atomic(bad, txt, len);
		}
		free(txt);
	}

	int added = 0;
	if (loaded) {
		added = fill_defaults(loaded, defaults);
		g_root = loaded;
		/* schema migrations for settings written by older builds */
		int ver = (int)pf_json_num(g_root, "schema_version", 1);
		if (ver < 2) {
			/* v1 shipped "never turn the panel off" (0) as the default; the panel now sleeps 5 s after the
			 * last input while stopped, and nobody chose 0 on purpose */
			cJSON *bt = pf_json_path(g_root, "display.backlight_timeout_s");
			if (cJSON_IsNumber(bt) && bt->valuedouble <= 0) cJSON_SetNumberValue(bt, 5);
			cJSON *sv = cJSON_GetObjectItem(g_root, "schema_version");
			if (sv) cJSON_SetNumberValue(sv, 2); else cJSON_AddNumberToObject(g_root, "schema_version", 2);
			LOGI(TAG, "settings migrated to schema 2");
			added = 1;
		}
		if (ver < 3) {
			/* Chef iQ port BT_Food was renamed BT_Probe (the internal sensor; BT_Ambient is the handle) */
			cJSON *devs = pf_json_path(g_root, "probe_settings.probe_map.probe_devices"), *d;
			cJSON_ArrayForEach(d, devs) {
				if (strcmp(pf_json_str(d, "module", ""), "chefiq")) continue;
				cJSON *ports = cJSON_GetObjectItem(d, "ports"), *pt;
				cJSON_ArrayForEach(pt, ports) if (cJSON_IsString(pt) && !strcmp(pt->valuestring, "BT_Food")) cJSON_SetValuestring(pt, "BT_Probe");
				cJSON *infos = pf_json_path(g_root, "probe_settings.probe_map.probe_info"), *pi;
				cJSON_ArrayForEach(pi, infos) {
					if (strcmp(pf_json_str(pi, "device", ""), pf_json_str(d, "device", "")) || strcmp(pf_json_str(pi, "port", ""), "BT_Food")) continue;
					cJSON *pp = cJSON_GetObjectItem(pi, "port");
					if (cJSON_IsString(pp)) cJSON_SetValuestring(pp, "BT_Probe");
				}
			}
			cJSON *sv = cJSON_GetObjectItem(g_root, "schema_version");
			if (sv) cJSON_SetNumberValue(sv, 3); else cJSON_AddNumberToObject(g_root, "schema_version", 3);
			LOGI(TAG, "settings migrated to schema 3");
			added = 1;
		}
		if (ver < 4) {
			/* earlier builds removed a Bluetooth probe's readings but left its device entry behind, so
			 * settings accumulated stale devices (often several for one physical probe). A wireless
			 * device without readings, or a second entry for an address that already has one, is
			 * dropped: those addresses were being hidden from the pairing list forever. */
			cJSON *devs = pf_json_path(g_root, "probe_settings.probe_map.probe_devices");
			cJSON *infos = pf_json_path(g_root, "probe_settings.probe_map.probe_info");
			int removed = 0;
			for (int pass = 0; pass < 2; pass++) {
				/* pass 0: wireless devices without readings; pass 1: a second device for an address that
				 * already has one (keeping the earlier entry, whose readings the user has been using) */
				for (int i = cJSON_GetArraySize(devs) - 1; i >= 0; i--) {
					cJSON *d = cJSON_GetArrayItem(devs, i);
					const char *mod = pf_json_str(d, "module", "");
					if (strcmp(mod, "chefiq") && strcmp(mod, "meater") && strcmp(mod, "ibbq")) continue;
					const char *name = pf_json_str(d, "device", ""), *addr = pf_json_str(d, "config.hardware_id", "");
					bool drop = false;
					if (pass == 0) {
						drop = true;
						cJSON *pi;
						cJSON_ArrayForEach(pi, infos) if (!strcmp(pf_json_str(pi, "device", ""), name)) { drop = false; break; }
					} else {
						for (int j = 0; j < i && addr[0]; j++)
							if (!strcasecmp(pf_json_str(cJSON_GetArrayItem(devs, j), "config.hardware_id", ""), addr)) { drop = true; break; }
					}
					if (!drop) continue;
					LOGW(TAG, "dropping stale Bluetooth device '%s' (%s)", name, pass == 0 ? "no readings" : "duplicate address");
					for (int k = cJSON_GetArraySize(infos) - 1; k >= 0; k--)
						if (!strcmp(pf_json_str(cJSON_GetArrayItem(infos, k), "device", ""), name)) cJSON_DeleteItemFromArray(infos, k);
					cJSON_DeleteItemFromArray(devs, i);
					removed++;
				}
			}
			cJSON *sv = cJSON_GetObjectItem(g_root, "schema_version");
			if (sv) cJSON_SetNumberValue(sv, 4); else cJSON_AddNumberToObject(g_root, "schema_version", 4);
			LOGI(TAG, "settings migrated to schema 4 (%d stale Bluetooth device%s removed)", removed, removed == 1 ? "" : "s");
			added = 1;
		}
		if (ver < 5) {
			/* conditional notifications: the fixed alerts become editable rules. fill_defaults() has
			 * already put the built-in set in place, so all that is left is to carry the one setting
			 * the old predictive warning had into the rule that replaces it. */
			double warn = pf_json_num(g_root, "notify.eta_warn_min", 15);
			cJSON *rules = pf_json_path(g_root, "notify.rules"), *r;
			cJSON_ArrayForEach(r, rules) {
				if (strcmp(pf_json_str(r, "id", ""), "probe-eta")) continue;
				cJSON *conds = pf_json_path(r, "when.conditions"), *c;
				cJSON_ArrayForEach(c, conds)
					if (!strcmp(pf_json_str(c, "trait", ""), "eta") && !strcmp(pf_json_str(c, "op", ""), "<=")) {
						cJSON *v = cJSON_GetObjectItem(c, "value");
						if (cJSON_IsNumber(v)) cJSON_SetNumberValue(v, warn * 60);
					}
				if (warn <= 0) cJSON_ReplaceItemInObject(r, "enabled", cJSON_CreateFalse());
			}
			cJSON *sv = cJSON_GetObjectItem(g_root, "schema_version");
			if (sv) cJSON_SetNumberValue(sv, 5); else cJSON_AddNumberToObject(g_root, "schema_version", 5);
			LOGI(TAG, "settings migrated to schema 5 (notification rules)");
			added = 1;
		}
		if (ver < 6) {
			/* the hopper now has its own low and critical rules, which say more than the single
			 * built-in warning did, so the old one steps aside rather than doubling up */
			cJSON *we = pf_json_path(g_root, "pelletlevel.warning_enabled");
			if (cJSON_IsBool(we)) cJSON_ReplaceItemInObject(pf_json_path(g_root, "pelletlevel"), "warning_enabled", cJSON_CreateFalse());
			cJSON *sv = cJSON_GetObjectItem(g_root, "schema_version");
			if (sv) cJSON_SetNumberValue(sv, 6); else cJSON_AddNumberToObject(g_root, "schema_version", 6);
			LOGI(TAG, "settings migrated to schema 6 (grill and hopper rules)");
			added = 1;
		}
		if (ver < 7) {
			/* The grill-hot and grill-cold rules fired while the grill was simply on its way to a
			 * new set point, which is not a fault, it is a climb. They now wait until the grill
			 * has had twenty minutes to get there, so what they report is a stall. Existing copies
			 * are updated in place rather than offered as new rules, and one a user has already
			 * rewritten to their own conditions is left alone. */
			int fixed = 0;
			cJSON *rules = pf_json_path(g_root, "notify.rules"), *r;
			cJSON_ArrayForEach(r, rules) {
				const char *id = pf_json_str(r, "id", "");
				bool hot = !strcmp(id, "grill-hot"), cold = !strcmp(id, "grill-cold");
				if (!hot && !cold) continue;
				cJSON *conds = pf_json_path(r, "when.conditions");
				if (!cJSON_IsArray(conds)) continue;
				cJSON *cd; bool already = false;
				cJSON_ArrayForEach(cd, conds) if (!strcmp(pf_json_str(cd, "trait", ""), "aiming_s")) already = true;
				if (already) continue;
				cJSON *add = cJSON_CreateObject();
				cJSON_AddStringToObject(add, "entity", "grill");
				cJSON_AddStringToObject(add, "trait", "aiming_s");
				cJSON_AddStringToObject(add, "op", ">");
				cJSON_AddNumberToObject(add, "value", 1200);
				cJSON_AddItemToArray(conds, add);
				cJSON_ReplaceItemInObject(r, "name", cJSON_CreateString(hot ? "Grill Stalled Hot" : "Grill Stalled Cold"));
				cJSON_ReplaceItemInObject(r, "title", cJSON_CreateString(hot ? "{grill} is not coming down" : "{grill} is not getting there"));
				cJSON_ReplaceItemInObject(r, "body", cJSON_CreateString(hot
					? "Still {grill_temp} against a {setpoint} target, twenty minutes after being asked for it."
					: "Still {grill_temp} against a {setpoint} target, twenty minutes after being asked for it. Check the fire and the hopper."));
				cJSON *fs = cJSON_GetObjectItem(r, "for_s");
				if (fs) cJSON_SetNumberValue(fs, 120);
				fixed++;
			}
			cJSON *sv = cJSON_GetObjectItem(g_root, "schema_version");
			if (sv) cJSON_SetNumberValue(sv, 7); else cJSON_AddNumberToObject(g_root, "schema_version", 7);
			LOGI(TAG, "settings migrated to schema 7 (%d deviation rule%s now wait for a stall)", fixed, fixed == 1 ? "" : "s");
			added = 1;
		}
		if (ver < 8) {
			/* Probe rules fired for probes nobody was using: a grill can have nine configured and
			 * two in the meat, and the other seven sat in a drawer announcing that they were
			 * offline or had reached a target of zero. They now require the probe to be part of
			 * the cook, and to be a cook at all. A rule the user has rewritten is left alone. */
			int fixed = 0;
			cJSON *rules = pf_json_path(g_root, "notify.rules"), *r;
			cJSON_ArrayForEach(r, rules) {
				const char *id = pf_json_str(r, "id", "");
				if (strncmp(id, "probe-", 6)) continue;
				cJSON *conds = pf_json_path(r, "when.conditions");
				if (!cJSON_IsArray(conds)) continue;
				cJSON *cd; bool already = false;
				cJSON_ArrayForEach(cd, conds) if (!strcmp(pf_json_str(cd, "trait", ""), "in_use")) already = true;
				if (!already) {
					cJSON *add = cJSON_CreateObject();
					cJSON_AddStringToObject(add, "trait", "in_use");
					cJSON_AddStringToObject(add, "op", "is_on");
					cJSON_InsertItemInArray(conds, 0, add);
					fixed++;
				}
				cJSON *owc = cJSON_GetObjectItem(r, "only_while_cooking");
				if (owc && !cJSON_IsTrue(owc)) cJSON_ReplaceItemInObject(r, "only_while_cooking", cJSON_CreateTrue());
			}
			cJSON *sv = cJSON_GetObjectItem(g_root, "schema_version");
			if (sv) cJSON_SetNumberValue(sv, 8); else cJSON_AddNumberToObject(g_root, "schema_version", 8);
			LOGI(TAG, "settings migrated to schema 8 (%d probe rule%s now need the probe to be in the cook)", fixed, fixed == 1 ? "" : "s");
			added = 1;
		}
		if (ver < 9) {
			/* "Grill Reached Temp" only ever covered Hold, because a single condition could not say
			 * "Hold or Smoke" -- the rule language could nest groups but the editor could not build
			 * one, so the shipped rule took the narrower reading. Now that a condition can carry a
			 * list, the rule says what it always meant. Only a copy still holding the original
			 * single condition is widened; one the user has rewritten is left alone. */
			int fixed = 0;
			cJSON *rules = pf_json_path(g_root, "notify.rules"), *r;
			cJSON_ArrayForEach(r, rules) {
				if (strcmp(pf_json_str(r, "id", ""), "grill-at-temp")) continue;
				cJSON *conds = pf_json_path(r, "when.conditions"), *cd;
				if (!cJSON_IsArray(conds)) continue;
				cJSON_ArrayForEach(cd, conds) {
					if (strcmp(pf_json_str(cd, "trait", ""), "mode")) continue;
					if (strcmp(pf_json_str(cd, "op", ""), "is")) continue;
					if (strcmp(pf_json_str(cd, "value", ""), "Hold")) continue;
					cJSON *list = cJSON_CreateArray();
					cJSON_AddItemToArray(list, cJSON_CreateString("Hold"));
					cJSON_AddItemToArray(list, cJSON_CreateString("Smoke"));
					cJSON_ReplaceItemInObject(cd, "op", cJSON_CreateString("is_one_of"));
					cJSON_ReplaceItemInObject(cd, "value", list);
					fixed++;
				}
			}
			cJSON *sv = cJSON_GetObjectItem(g_root, "schema_version");
			if (sv) cJSON_SetNumberValue(sv, 9); else cJSON_AddNumberToObject(g_root, "schema_version", 9);
			LOGI(TAG, "settings migrated to schema 9 (%d at-temperature rule%s now cover Smoke too)", fixed, fixed == 1 ? "" : "s");
			added = 1;
		}
		if (ver < 10) {
			/* A profile used to climb from the bottom: 180, 225, 350, 450. The bottom is the worst
			 * place to start. A grill holds 180 F on so little fuel that the relay has almost no
			 * room to swing below its centre, and a lopsided swing reports an ultimate gain that is
			 * too high -- so the least trustworthy measurement of the four was the one setting the
			 * grill's baseline and seeding everything after it. The run now measures its baseline
			 * near 250 F first, where there is real room either side, then walks the rest upward.
			 * A list the user has edited is left alone. */
			cJSON *ln = pf_json_path(g_root, "learning");
			cJSON *sp = ln ? cJSON_GetObjectItem(ln, "tune_setpoints") : NULL;
			bool stock = cJSON_IsArray(sp) && cJSON_GetArraySize(sp) == 4;
			if (stock) {
				static const double was[4] = { 180, 225, 350, 450 };
				for (int i = 0; i < 4; i++) {
					cJSON *it = cJSON_GetArrayItem(sp, i);
					if (!cJSON_IsNumber(it) || fabs(it->valuedouble - was[i]) > 0.5) stock = false;
				}
			}
			if (ln && stock) {
				cJSON *fresh = cJSON_CreateArray();
				static const double now_f[4] = { 250, 180, 350, 450 };
				for (int i = 0; i < 4; i++) cJSON_AddItemToArray(fresh, cJSON_CreateNumber(now_f[i]));
				cJSON_ReplaceItemInObject(ln, "tune_setpoints", fresh);
			}
			if (ln && !cJSON_GetObjectItem(ln, "tune_baseline")) cJSON_AddNumberToObject(ln, "tune_baseline", 250);
			cJSON *sv = cJSON_GetObjectItem(g_root, "schema_version");
			if (sv) cJSON_SetNumberValue(sv, 10); else cJSON_AddNumberToObject(g_root, "schema_version", 10);
			LOGI(TAG, "settings migrated to schema 10 (%s)", stock ? "profile now measures its baseline first" : "profile set points left as edited");
			added = 1;
		}
		if (ver < 11) {
			/* "Grill Reached Temp" compared the pit with the set point in both Hold and Smoke. Only
			 * Hold has a set point. Smoke is driven by the P-mode rather than the controller, so
			 * there is no target to be near -- the rule was measuring the distance to zero, which
			 * is how it came to announce that the grill had reached 0 degrees. Smoke gets the range
			 * it actually runs in instead, and the message stops quoting a set point that may not
			 * exist. A rule the user has rewritten is left alone. */
			int fixed = 0;
			cJSON *rules = pf_json_path(g_root, "notify.rules"), *r;
			cJSON_ArrayForEach(r, rules) {
				if (strcmp(pf_json_str(r, "id", ""), "grill-at-temp")) continue;
				cJSON *conds = pf_json_path(r, "when.conditions");
				if (!cJSON_IsArray(conds) || cJSON_GetArraySize(conds) != 2) continue;
				cJSON *mode = cJSON_GetArrayItem(conds, 0);
				const char *op = pf_json_str(mode, "op", "");
				if (strcmp(pf_json_str(mode, "trait", ""), "mode") || (strcmp(op, "is_one_of") && strcmp(op, "is"))) continue;
				cJSON *when = cJSON_Parse(
					"{\"op\":\"any\",\"conditions\":["
					  "{\"op\":\"all\",\"conditions\":["
					    "{\"entity\":\"grill\",\"trait\":\"mode\",\"op\":\"is\",\"value\":\"Hold\"},"
					    "{\"entity\":\"grill\",\"trait\":\"over\",\"op\":\"within\",\"value\":0,\"value2\":15}]},"
					  "{\"op\":\"all\",\"conditions\":["
					    "{\"entity\":\"grill\",\"trait\":\"mode\",\"op\":\"is\",\"value\":\"Smoke\"},"
					    "{\"entity\":\"grill\",\"trait\":\"temp\",\"op\":\"between\",\"value\":180,\"value2\":230}]}]}");
				if (!when) continue;
				cJSON_ReplaceItemInObject(r, "when", when);
				cJSON_ReplaceItemInObject(r, "body", cJSON_CreateString("The pit is at {grill_temp}."));
				fixed++;
			}
			cJSON *sv = cJSON_GetObjectItem(g_root, "schema_version");
			if (sv) cJSON_SetNumberValue(sv, 11); else cJSON_AddNumberToObject(g_root, "schema_version", 11);
			LOGI(TAG, "settings migrated to schema 11 (%d at-temperature rule%s now separate Hold from Smoke)", fixed, fixed == 1 ? "" : "s");
			added = 1;
		}
		if (ver < 12) {
			/* A profile of four set points is most of a day of the grill's time and a good part of a
			 * hopper, and most of that is spent walking between temperatures rather than measuring.
			 * The baseline near 250 F is the measurement worth having -- it is where the relay has
			 * the most room to swing either side of its centre -- and the gain schedule clamps
			 * outside its range, so one honest anchor governs the whole range sensibly. The other
			 * temperatures are worth adding one at a time, when a cook actually calls for them.
			 * A list the user has edited to something other than the shipped four is left alone. */
			cJSON *ln = pf_json_path(g_root, "learning");
			cJSON *sp = ln ? cJSON_GetObjectItem(ln, "tune_setpoints") : NULL;
			bool stock = cJSON_IsArray(sp) && cJSON_GetArraySize(sp) == 4;
			if (stock) {
				static const double was[4] = { 250, 180, 350, 450 };
				for (int i = 0; i < 4; i++) {
					cJSON *it = cJSON_GetArrayItem(sp, i);
					if (!cJSON_IsNumber(it) || fabs(it->valuedouble - was[i]) > 0.5) stock = false;
				}
			}
			if (ln && stock) {
				cJSON *fresh = cJSON_CreateArray();
				cJSON_AddItemToArray(fresh, cJSON_CreateNumber(250));
				cJSON_ReplaceItemInObject(ln, "tune_setpoints", fresh);
			}
			cJSON *sv = cJSON_GetObjectItem(g_root, "schema_version");
			if (sv) cJSON_SetNumberValue(sv, 12); else cJSON_AddNumberToObject(g_root, "schema_version", 12);
			LOGI(TAG, "settings migrated to schema 12 (%s)", stock ? "a profile is now the 250 F baseline alone" : "tuning set points left as edited");
			added = 1;
		}
		if (ver < 13) {
			/* A hopper sensor looks at a sloping pile of pellets through a tube, so its reading
			 * wanders by a few per cent while the hopper only ever gets emptier. Sitting on a
			 * threshold, it crossed back and forth and announced itself each time: 18, then 21,
			 * then 13, then 21. A deadband makes the alarm clear only once the reading has
			 * genuinely recovered, rather than the moment it grazes back over the line. The
			 * deviation rules get a smaller one for the same reason. */
			static const struct { const char *id; double db; } DB[] = {
				{ "hopper-low", 5 }, { "hopper-critical", 4 }, { "grill-hot", 3 }, { "grill-cold", 3 },
			};
			int fixed = 0;
			cJSON *rules = pf_json_path(g_root, "notify.rules"), *r;
			cJSON_ArrayForEach(r, rules) {
				const char *id = pf_json_str(r, "id", "");
				for (size_t i = 0; i < sizeof DB / sizeof DB[0]; i++) {
					if (strcmp(id, DB[i].id) || cJSON_GetObjectItem(r, "deadband")) continue;
					cJSON_AddNumberToObject(r, "deadband", DB[i].db);
					fixed++;
				}
			}
			cJSON *sv = cJSON_GetObjectItem(g_root, "schema_version");
			if (sv) cJSON_SetNumberValue(sv, 13); else cJSON_AddNumberToObject(g_root, "schema_version", 13);
			LOGI(TAG, "settings migrated to schema 13 (%d rule%s given a deadband)", fixed, fixed == 1 ? "" : "s");
			added = 1;
		}
		if (ver < 14) {
			/* Web push arrived after every existing rule was written, so not one of them named it and
			 * a subscribed phone was addressed by nothing at all -- the delivery path shipped, and
			 * the rules that would have used it did not. Any rule that already sends to a phone gets
			 * it, because that is plainly what it was for; a rule that deliberately goes only to the
			 * app or only to a webhook is left as it is. */
			int fixed = 0;
			cJSON *rules = pf_json_path(g_root, "notify.rules"), *r;
			cJSON_ArrayForEach(r, rules) {
				cJSON *sinks = cJSON_GetObjectItem(r, "sinks");
				if (!cJSON_IsArray(sinks)) continue;
				bool phone = false, already = false;
				cJSON *it;
				cJSON_ArrayForEach(it, sinks) {
					if (!cJSON_IsString(it)) continue;
					if (!strcmp(it->valuestring, "webpush")) already = true;
					if (!strcmp(it->valuestring, "pushover") || !strcmp(it->valuestring, "ntfy")) phone = true;
				}
				if (phone && !already) { cJSON_AddItemToArray(sinks, cJSON_CreateString("webpush")); fixed++; }
			}
			cJSON *sv = cJSON_GetObjectItem(g_root, "schema_version");
			if (sv) cJSON_SetNumberValue(sv, 14); else cJSON_AddNumberToObject(g_root, "schema_version", 14);
			LOGI(TAG, "settings migrated to schema 14 (%d rule%s now also reach this browser)", fixed, fixed == 1 ? "" : "s");
			added = 1;
		}
		if (ver < 15) {
			/* Five PID variants retired. They differed in details nobody could choose between
			 * without a trace to read, and the adaptive controller measures for itself what they
			 * asked to be told. A grill left on one of them is moved to the adaptive controller
			 * rather than silently falling back, and its own starting values are carried across so
			 * the first cook afterwards starts from familiar numbers. Their stored settings go too:
			 * a section for a controller that no longer exists is a page of dead options. */
			static const char *GONE[] = { "pid_clamping", "pid_clamping_percent_pb", "pid_ac", "pid_sp", "pid_parallel" };
			cJSON *cfg = pf_json_path(g_root, "controller.config");
			cJSON *sel = pf_json_path(g_root, "controller.selected");
			/* a copy: the selection is rewritten inside the loop, which frees the string this pointed at */
			char cur[48];
			pf_strlcpy(cur, cJSON_IsString(sel) ? sel->valuestring : "", sizeof cur);
			bool moved = false;
			for (size_t i = 0; i < sizeof GONE / sizeof GONE[0]; i++) {
				cJSON *old = cfg ? cJSON_GetObjectItem(cfg, GONE[i]) : NULL;
				if (old && !strcmp(cur, GONE[i])) {
					cJSON *ad = cJSON_GetObjectItem(cfg, "adaptive");
					const char *keep[] = { "PB", "Ti", "Td" };
					for (size_t k = 0; ad && k < 3; k++) {
						cJSON *v = cJSON_GetObjectItem(old, keep[k]);
						if (cJSON_IsNumber(v)) cJSON_ReplaceItemInObject(ad, keep[k], cJSON_CreateNumber(v->valuedouble));
					}
					cJSON_SetValuestring(sel, "adaptive");
					moved = true;
				}
				if (old) cJSON_DeleteItemFromObject(cfg, GONE[i]);
			}
			/* Three switches asked one question. "Learn from cooks", "Apply learned tuning
			 * automatically" and the adaptive controller's own "Learn tuning automatically" could
			 * disagree with each other, and two of them sat on the same page. One switch survives,
			 * off if any of them was off, because that was plainly the intent. */
			cJSON *learn = pf_json_path(g_root, "learning");
			cJSON *lat = learn ? cJSON_GetObjectItem(learn, "auto_tune") : NULL;
			cJSON *ad = cfg ? cJSON_GetObjectItem(cfg, "adaptive") : NULL;
			cJSON *cat = ad ? cJSON_GetObjectItem(ad, "auto_tune") : NULL;
			bool want = pf_json_bool(learn, "enabled", true) && (!lat || cJSON_IsTrue(lat)) && (!cat || cJSON_IsTrue(cat));
			if (learn) {
				cJSON_DeleteItemFromObject(learn, "enabled");
				cJSON_AddBoolToObject(learn, "enabled", want);
				cJSON_DeleteItemFromObject(learn, "auto_tune");
			}
			if (ad) cJSON_DeleteItemFromObject(ad, "auto_tune");
			cJSON *sv = cJSON_GetObjectItem(g_root, "schema_version");
			if (sv) cJSON_SetNumberValue(sv, 15); else cJSON_AddNumberToObject(g_root, "schema_version", 15);
			LOGI(TAG, "settings migrated to schema 15 (retired PID variants removed%s)", moved ? ", this grill moved to the adaptive controller" : "");
			added = 1;
		}
		if (ver < 16) {
			/* A Bluetooth probe's ambient sensor was typed Food, because that is what its meat
			 * sensor is and they were added together. It is not food: it reads the air, so it
			 * belongs with the other Aux readings and not in a list of things that can be brought
			 * to temperature. The reading itself does not change, only where it is filed. */
			int moved = 0;
			cJSON *pi = pf_json_path(g_root, "probe_settings.probe_map.probe_info"), *p2;
			cJSON_ArrayForEach(p2, pi) {
				const char *port = pf_json_str(p2, "port", ""), *type = pf_json_str(p2, "type", "Food");
				if (!strcasestr(port, "ambient") || !strcasecmp(type, "Primary") || !strcasecmp(type, "Aux")) continue;
				cJSON_DeleteItemFromObject(p2, "type");
				cJSON_AddStringToObject(p2, "type", "Aux");
				moved++;
			}
			cJSON *sv = cJSON_GetObjectItem(g_root, "schema_version");
			if (sv) cJSON_SetNumberValue(sv, 16); else cJSON_AddNumberToObject(g_root, "schema_version", 16);
			LOGI(TAG, "settings migrated to schema 16 (%d ambient sensor%s filed under Aux)", moved, moved == 1 ? "" : "s");
			added = 1;
		}
		if (ver < 17) {
			/* Three rules shipped in alpha.86 that cried wolf.
			 *
			 * "Flame Out" fired whenever the pit was 50 degrees under its set point in Hold -- which
			 * is every climb from cold, so a grill lighting normally announced that it had gone out,
			 * as a critical, every ten minutes until it arrived. A pit short of its target is
			 * ordinary while it climbs; what separates climbing from not getting there is
			 * `aiming_s`, the guard the older stall rules already carried and this one did not.
			 *
			 * "Grill Over Temperature" and "Grill Under Temperature" said nothing that "Grill
			 * Stalled Hot" and "Grill Stalled Cold" had not already said at twenty degrees, so they
			 * are removed rather than fixed: one situation, one notification. */
			cJSON *rules = pf_json_path(g_root, "notify.rules");
			int removed = 0, fixed = 0;
			for (int i = cJSON_GetArraySize(rules) - 1; i >= 0; i--) {
				cJSON *r = cJSON_GetArrayItem(rules, i);
				const char *id = pf_json_str(r, "id", "");
				if (!strcmp(id, "grill-over") || !strcmp(id, "grill-under")) { cJSON_DeleteItemFromArray(rules, i); removed++; continue; }
				if (strcmp(id, "grill-flameout")) continue;
				cJSON *conds = pf_json_path(r, "when.conditions"), *c;
				bool guarded = false;
				cJSON_ArrayForEach(c, conds) if (!strcmp(pf_json_str(c, "trait", ""), "aiming_s")) guarded = true;
				if (!guarded) {
					cJSON *g = cJSON_CreateObject();
					cJSON_AddStringToObject(g, "entity", "grill");
					cJSON_AddStringToObject(g, "trait", "aiming_s");
					cJSON_AddStringToObject(g, "op", ">");
					cJSON_AddNumberToObject(g, "value", 1200);
					cJSON_AddItemToArray(conds, g);
					fixed++;
				}
			}
			cJSON *sv = cJSON_GetObjectItem(g_root, "schema_version");
			if (sv) cJSON_SetNumberValue(sv, 17); else cJSON_AddNumberToObject(g_root, "schema_version", 17);
			LOGI(TAG, "settings migrated to schema 17 (%d duplicate rule%s removed, %d flame-out rule guarded)",
			     removed, removed == 1 ? "" : "s", fixed);
			added = 1;
		}
		if (ver < 18) {
			cJSON *rules = pf_json_path(g_root, "notify.rules"), *r;
			/* The probe-target alert used to say the probe had reached its target. What the cook
			 * needs at that moment is the instruction -- take it off the heat -- and what it will
			 * rest up to. Updated only where the wording is still the shipped default. */
			cJSON_ArrayForEach(r, rules) {
				if (strcmp(pf_json_str(r, "id", ""), "probe-target")) continue;
				if (!strcmp(pf_json_str(r, "title", ""), "{probe} reached {target}"))
					cJSON_ReplaceItemInObject(r, "title", cJSON_CreateString("{probe}: off the heat"));
				if (!strcmp(pf_json_str(r, "body", ""), "{probe} is at {temp} after {cook_time}."))
					cJSON_ReplaceItemInObject(r, "body", cJSON_CreateString("{food} is at {temp}{rest}."));
			}
			cJSON *sv = cJSON_GetObjectItem(g_root, "schema_version");
			if (sv) cJSON_SetNumberValue(sv, 18); else cJSON_AddNumberToObject(g_root, "schema_version", 18);
			LOGI(TAG, "settings migrated to schema 18 (probe-target alert says to take it off the heat)");
			added = 1;
		}
		if (ver < 19) {
			/* The install hour became a local time of day ("02:30") and a set of weekdays. */
			cJSON *up = cJSON_GetObjectItem(g_root, "update");
			cJSON *h = up ? cJSON_GetObjectItem(up, "auto_install_hour") : NULL;
			if (cJSON_IsNumber(h)) {
				char t[8];
				int hh = h->valueint >= 0 && h->valueint <= 23 ? h->valueint : 2;
				snprintf(t, sizeof t, "%02d:00", hh);
				if (cJSON_GetObjectItem(up, "auto_install_time")) cJSON_ReplaceItemInObject(up, "auto_install_time", cJSON_CreateString(t));
				else cJSON_AddStringToObject(up, "auto_install_time", t);
			}
			if (up) cJSON_DeleteItemFromObject(up, "auto_install_hour");
			cJSON *sv = cJSON_GetObjectItem(g_root, "schema_version");
			if (sv) cJSON_SetNumberValue(sv, 19); else cJSON_AddNumberToObject(g_root, "schema_version", 19);
			LOGI(TAG, "settings migrated to schema 19 (update install time and days)");
			added = 1;
		}
		if (ver < 20) {
			/* "Take It Off The Heat" warned two minutes before a target that "Almost There" had
			 * already warned about, and the target itself says to take it off: a 155 F chicken breast
			 * spoke at 148, 150 and 155. One warning and the moment are enough. Removed where it is
			 * still the shipped rule; one somebody has reworded is theirs and stays. */
			cJSON *rules = pf_json_path(g_root, "notify.rules");
			for (int i = cJSON_GetArraySize(rules) - 1; i >= 0; i--) {
				cJSON *r = cJSON_GetArrayItem(rules, i);
				if (!strcmp(pf_json_str(r, "id", ""), "probe-off-heat") && !strcmp(pf_json_str(r, "title", ""), "Take {probe} off soon"))
					cJSON_DeleteItemFromArray(rules, i);
			}
			cJSON *sv = cJSON_GetObjectItem(g_root, "schema_version");
			if (sv) cJSON_SetNumberValue(sv, 20); else cJSON_AddNumberToObject(g_root, "schema_version", 20);
			LOGI(TAG, "settings migrated to schema 20 (one warning before a probe target)");
			added = 1;
		}
		if (ver < 21) {
			/* Ryan's words, as he gave them: "Remove from Heat" and "Almost There". Changed only
			 * where the text is still what shipped; a rule somebody has reworded is theirs. */
			cJSON *rules = pf_json_path(g_root, "notify.rules"), *r;
			cJSON_ArrayForEach(r, rules) {
				const char *id = pf_json_str(r, "id", "");
				if (!strcmp(id, "probe-target")) {
					if (!strcmp(pf_json_str(r, "title", ""), "{probe}: off the heat") || !strcmp(pf_json_str(r, "title", ""), "{probe} reached {target}"))
						cJSON_ReplaceItemInObject(r, "title", cJSON_CreateString("{probe}: Remove from Heat"));
					if (!strcmp(pf_json_str(r, "name", ""), "Probe Reached Target"))
						cJSON_ReplaceItemInObject(r, "name", cJSON_CreateString("Remove from Heat"));
				}
				if (!strcmp(id, "probe-eta")) {
					if (!strcmp(pf_json_str(r, "title", ""), "{probe} is {eta} from {target}"))
						cJSON_ReplaceItemInObject(r, "title", cJSON_CreateString("{probe}: Almost There"));
					if (!strcmp(pf_json_str(r, "body", ""), "{probe} is at {temp}, climbing towards {target}."))
						cJSON_ReplaceItemInObject(r, "body", cJSON_CreateString("{temp}, {eta} to {target}."));
				}
			}
			cJSON *sv = cJSON_GetObjectItem(g_root, "schema_version");
			if (sv) cJSON_SetNumberValue(sv, 21); else cJSON_AddNumberToObject(g_root, "schema_version", 21);
			LOGI(TAG, "settings migrated to schema 21 (Remove from Heat, Almost There)");
			added = 1;
		}
		if (ver < 22) {
			/* The notifications read like an instrument, not a person: a condition or an action in
			 * the title, readings in the body. Each field is replaced only where it is still exactly
			 * what shipped, so a rule somebody has reworded keeps their words. */
			static const struct { const char *id, *on, *ot, *ob, *nn, *nt, *nb; } T[] = {
				{ "probe-target", "Remove from Heat", "{probe}: Remove from Heat", "{food} is at {temp}{rest}.", "Remove from Heat", "{probe}: Remove from Heat", "{food} · {temp}{rest}" },
				{ "probe-eta", "Almost There", "{probe}: Almost There", "{temp}, {eta} to {target}.", "Almost There", "{probe}: Almost There", "{temp} · {eta} to {target}" },
				{ "probe-offline", "Probe Went Offline", "{probe} went offline", "No readings from {probe}. Check the battery, the range, or whether it went back in its charger.", "Probe Offline", "{probe}: Offline", "No signal. Check battery and range." },
				{ "probe-battery", "Probe Battery Low", "{probe} battery at {battery}", "{probe} will need charging before the next cook.", "Probe Battery Low", "{probe}: Battery {battery}", "Charge before next cook." },
				{ "grill-at-temp", "Grill Reached Temp", "{grill} is up to temperature", "The pit is at {grill_temp}.", "At Temperature", "{grill}: At Temperature", "Pit {grill_temp}" },
				{ "grill-hot", "Grill Stalled Hot", "{grill} is not coming down", "Still {grill_temp} against a {setpoint} target, twenty minutes after being asked for it.", "Above Set Point", "{grill}: Above Set Point", "Pit {grill_temp} · Set {setpoint} · 20 min" },
				{ "grill-cold", "Grill Stalled Cold", "{grill} is not getting there", "Still {grill_temp} against a {setpoint} target, twenty minutes after being asked for it. Check the fire and the hopper.", "Below Set Point", "{grill}: Below Set Point", "Pit {grill_temp} · Set {setpoint} · 20 min. Check fire and hopper." },
				{ "hopper-low", "Hopper Low", "Pellets are low", "The hopper is at {hopper}. Top it up before it runs out.", "Hopper Low", "{grill}: Hopper Low", "Hopper {hopper}. Refill." },
				{ "hopper-critical", "Hopper Critical", "Pellets about to run out", "The hopper is at {hopper}. The fire will go out if it is not filled now.", "Hopper Critical", "{grill}: Hopper Critical", "Hopper {hopper}. Refill now." },
				{ "grill-emergency", "Emergency Shutdown", "{grill} shut itself down", "Over temperature at {grill_temp}. The fire is out and the fan is cooling it.", "Emergency Shutdown", "{grill}: Emergency Shutdown", "Over temperature at {grill_temp}. Fire out, fan cooling." },
				{ "grill-flameout", "Flame Out", "{grill} may have gone out", "Down to {grill_temp} from a {setpoint} target.", "Flame Out", "{grill}: Flame Out", "Pit {grill_temp} · Set {setpoint}" },
				{ "probe-step-soon", "Step Coming Up", "{step} coming up on {probe}", "{probe} is at {temp} — about a minute to {step}.", "Step Next", "{probe}: {step} in 1 min", "{temp}" },
				{ "update-available", "PiFire Update", "PiFire {update_version} available", "Settings › Software Updates", "PiFire Update", "PiFire {update_version} Available", "Settings › Software Updates" },
				{ "system-updates", "System Updates", "{system_updates} system updates", "Settings › Software Updates", "System Updates", "{system_updates} System Updates", "Settings › Software Updates" },
				{ "backup-done", "Backup Done", "Backup done", "", "Backup Complete", "Backup Complete", "" },
				{ "backup-failed", "Backup Failed", "Backup failed", "Settings › Backup", "Backup Failed", "Backup Failed", "Settings › Backup" },
				{ "grill-restarted", "Grill Restarted", "{grill} restarted", "{restart_reason}{restart_resuming}.", "Grill Restarted", "{grill}: Restarted", "{restart_reason}{restart_resuming}" },
				{ "probe-target", "Probe Reached Target", "{probe}: off the heat", "{food} is at {temp}{rest}.", "Remove from Heat", "{probe}: Remove from Heat", "{food} · {temp}{rest}" },
				{ "probe-eta", "Almost There", "{probe} is {eta} from {target}", "{probe} is at {temp}, climbing towards {target}.", "Almost There", "{probe}: Almost There", "{temp} · {eta} to {target}" },
			};
			cJSON *rules = pf_json_path(g_root, "notify.rules"), *r;
			cJSON_ArrayForEach(r, rules) {
				const char *id = pf_json_str(r, "id", "");
				for (size_t k = 0; k < sizeof T / sizeof T[0]; k++) {
					if (strcmp(id, T[k].id)) continue;
					if (!strcmp(pf_json_str(r, "name", ""), T[k].on)) cJSON_ReplaceItemInObject(r, "name", cJSON_CreateString(T[k].nn));
					if (!strcmp(pf_json_str(r, "title", ""), T[k].ot)) cJSON_ReplaceItemInObject(r, "title", cJSON_CreateString(T[k].nt));
					if (!strcmp(pf_json_str(r, "body", ""), T[k].ob)) cJSON_ReplaceItemInObject(r, "body", cJSON_CreateString(T[k].nb));
				}
			}
			cJSON *sv = cJSON_GetObjectItem(g_root, "schema_version");
			if (sv) cJSON_SetNumberValue(sv, 22); else cJSON_AddNumberToObject(g_root, "schema_version", 22);
			LOGI(TAG, "settings migrated to schema 22 (notification wording)");
			added = 1;
		}
		if (ver < 23) {
			/* Smart Start (the cold-start check) is on for every grill, with five minutes for the
			 * pit to rise before startup errors out. A timeout of 0 meant "the startup duration". */
			cJSON *cs = pf_json_path(g_root, "safety.coldstart");
			if (cs) {
				cJSON_ReplaceItemInObject(cs, "enabled", cJSON_CreateBool(1));
				cJSON *to = cJSON_GetObjectItem(cs, "timeout_s");
				if (!cJSON_IsNumber(to) || to->valuedouble <= 0) {
					if (to) cJSON_ReplaceItemInObject(cs, "timeout_s", cJSON_CreateNumber(300));
					else cJSON_AddNumberToObject(cs, "timeout_s", 300);
				}
			}
			cJSON *sv = cJSON_GetObjectItem(g_root, "schema_version");
			if (sv) cJSON_SetNumberValue(sv, 23); else cJSON_AddNumberToObject(g_root, "schema_version", 23);
			LOGI(TAG, "settings migrated to schema 23 (Smart Start on, 5 min)");
			added = 1;
		}
		if (ver < 24) {
			/* Safety audit: the igniter's cap comes down from twenty minutes to ten -- a startup and
			 * a relight each light in under five -- where it is still what shipped. */
			cJSON *sf = cJSON_GetObjectItem(g_root, "safety");
			cJSON *ig = sf ? cJSON_GetObjectItem(sf, "igniter_max_on_s") : NULL;
			if (cJSON_IsNumber(ig) && ig->valuedouble == 1200) cJSON_SetNumberValue(ig, 600);
			cJSON *sv = cJSON_GetObjectItem(g_root, "schema_version");
			if (sv) cJSON_SetNumberValue(sv, 24); else cJSON_AddNumberToObject(g_root, "schema_version", 24);
			LOGI(TAG, "settings migrated to schema 24 (igniter cap 600 s)");
			added = 1;
		}
		if (ver < 25) {
			/* The igniter is never on for more than five minutes at a stretch, whatever the file
			 * says: the cap and the power-loss relight both come down to it. */
			cJSON *sf = cJSON_GetObjectItem(g_root, "safety");
			cJSON *ig = sf ? cJSON_GetObjectItem(sf, "igniter_max_on_s") : NULL;
			if (cJSON_IsNumber(ig) && ig->valuedouble > PF_IGNITER_MAX_S) cJSON_SetNumberValue(ig, PF_IGNITER_MAX_S);
			cJSON *pl = sf ? cJSON_GetObjectItem(sf, "power_loss") : NULL;
			cJSON *pi = pl ? cJSON_GetObjectItem(pl, "igniter_s") : NULL;
			if (cJSON_IsNumber(pi) && pi->valuedouble > PF_IGNITER_MAX_S) cJSON_SetNumberValue(pi, PF_IGNITER_MAX_S);
			cJSON *sv = cJSON_GetObjectItem(g_root, "schema_version");
			if (sv) cJSON_SetNumberValue(sv, 25); else cJSON_AddNumberToObject(g_root, "schema_version", 25);
			LOGI(TAG, "settings migrated to schema 25 (igniter cap 300 s)");
			added = 1;
		}
		if (ver < 26) {
			/* the fuel-without-heat limit is gone: the flame-out relight bounds the feed instead */
			cJSON *sf = cJSON_GetObjectItem(g_root, "safety");
			if (sf) cJSON_DeleteItemFromObject(sf, "max_unburnt_g");
			cJSON *sv = cJSON_GetObjectItem(g_root, "schema_version");
			if (sv) cJSON_SetNumberValue(sv, 26); else cJSON_AddNumberToObject(g_root, "schema_version", 26);
			LOGI(TAG, "settings migrated to schema 26 (fuel-without-heat limit removed)");
			added = 1;
		}
		if (ver < 27) {
			/* alpha.189 replaced the standard hotspot password with a generated one: ten characters
			 * of lower case and digits without 0 o 1 l i. That is rolled back, and a grill carrying
			 * one of those goes back to the documented password. */
			cJSON *net = cJSON_GetObjectItem(g_root, "network");
			cJSON *pw = net ? cJSON_GetObjectItem(net, "hotspot_password") : NULL;
			if (cJSON_IsString(pw) && strlen(pw->valuestring) == 10 &&
			    strspn(pw->valuestring, "abcdefghjkmnpqrstuvwxyz23456789") == 10)
				cJSON_SetValuestring(pw, "pifire1234");
			cJSON *sv = cJSON_GetObjectItem(g_root, "schema_version");
			if (sv) cJSON_SetNumberValue(sv, 27); else cJSON_AddNumberToObject(g_root, "schema_version", 27);
			LOGI(TAG, "settings migrated to schema 27 (standard hotspot password)");
			added = 1;
		}
		if (ver < 28) {
			/* alpha.189's MQTT gate is rolled back: Home Assistant controls the grill again */
			cJSON *mq = pf_json_path(g_root, "notify.mqtt");
			if (mq) cJSON_DeleteItemFromObject(mq, "allow_control");
			cJSON *sv = cJSON_GetObjectItem(g_root, "schema_version");
			if (sv) cJSON_SetNumberValue(sv, 28); else cJSON_AddNumberToObject(g_root, "schema_version", 28);
			LOGI(TAG, "settings migrated to schema 28 (MQTT control restored)");
			added = 1;
		}
		if (ver < 29) {
			migrate_smart_start(g_root);
			cJSON *sv = cJSON_GetObjectItem(g_root, "schema_version");
			if (sv) cJSON_SetNumberValue(sv, 29); else cJSON_AddNumberToObject(g_root, "schema_version", 29);
			LOGI(TAG, "settings migrated to schema 29 (Smart Start, set point limits, Relight)");
			added = 1;
		}
		if (ver < 30) {
			/* Smoke+ works below one temperature; above the minimum set point is implied */
			cJSON *sp = cJSON_GetObjectItem(g_root, "smoke_plus");
			if (sp) cJSON_DeleteItemFromObject(sp, "min_temp");
			cJSON *sv = cJSON_GetObjectItem(g_root, "schema_version");
			if (sv) cJSON_SetNumberValue(sv, 30); else cJSON_AddNumberToObject(g_root, "schema_version", 30);
			LOGI(TAG, "settings migrated to schema 30 (Smoke+ lower bound is the minimum set point)");
			added = 1;
		}
		if (ver < 31) {
			/* Trim noisy non-critical default notification rules so only critical safety,
			 * reached-temp, flameout, and probe decision-point alerts push by default. */
			static const char *const QUIET[] = {
				"grill-heating", "probe-eta", "probe-step-soon", "probe-offline", "probe-battery",
				"grill-hot", "grill-cold", "hopper-low", "update-available", "system-updates",
				"backup-failed", "grill-restarted", NULL
			};
			cJSON *rules = pf_json_path(g_root, "notify.rules"), *r;
			cJSON_ArrayForEach(r, rules) {
				const char *id = pf_json_str(r, "id", "");
				for (int i = 0; QUIET[i]; i++) {
					if (!strcmp(id, QUIET[i])) {
						cJSON *en = cJSON_GetObjectItem(r, "enabled");
						if (en) cJSON_ReplaceItemInObject(r, "enabled", cJSON_CreateFalse());
						else cJSON_AddBoolToObject(r, "enabled", false);
						break;
					}
				}
			}
			cJSON *sv = cJSON_GetObjectItem(g_root, "schema_version");
			if (sv) cJSON_SetNumberValue(sv, 31); else cJSON_AddNumberToObject(g_root, "schema_version", 31);
			LOGI(TAG, "settings migrated to schema 31 (quiet non-critical default notification rules)");
			added = 1;
		}
		if (ver < 32) {
			/* Rename default Primary probe terminology from "Grill" to "Pit". */
			cJSON *pi = pf_json_path(g_root, "probe_settings.probe_map.probe_info"), *p;
			cJSON_ArrayForEach(p, pi) {
				if (!strcmp(pf_json_str(p, "type", ""), "Primary")) {
					if (!strcmp(pf_json_str(p, "name", ""), "Grill"))
						cJSON_ReplaceItemInObject(p, "name", cJSON_CreateString("Pit"));
					if (!strcmp(pf_json_str(p, "label", ""), "Grill"))
						cJSON_ReplaceItemInObject(p, "label", cJSON_CreateString("Pit"));
				}
			}
			cJSON *sv = cJSON_GetObjectItem(g_root, "schema_version");
			if (sv) cJSON_SetNumberValue(sv, 32); else cJSON_AddNumberToObject(g_root, "schema_version", 32);
			LOGI(TAG, "settings migrated to schema 32 (Primary probe renamed Grill -> Pit)");
			added = 1;
		}
		if (ver < 33) {
			/* Default startup hold setpoint: 225 F (107 C) instead of 350 F if untouched. */
			cJSON *stm = pf_json_path(g_root, "startup.start_to_mode");
			if (stm) {
				bool is_c = !strcasecmp(pf_json_str(g_root, "globals.units", "F"), "C");
				double cur = pf_json_num(stm, "primary_setpoint", 0);
				if ((!is_c && fabs(cur - 350.0) < 1.0) || (is_c && fabs(cur - 177.0) < 2.0)) {
					double nv = is_c ? 107.0 : 225.0;
					cJSON *sp = cJSON_GetObjectItem(stm, "primary_setpoint");
					if (sp) cJSON_SetNumberValue(sp, nv); else cJSON_AddNumberToObject(stm, "primary_setpoint", nv);
				}
			}
			cJSON *sv = cJSON_GetObjectItem(g_root, "schema_version");
			if (sv) cJSON_SetNumberValue(sv, 33); else cJSON_AddNumberToObject(g_root, "schema_version", 33);
			LOGI(TAG, "settings migrated to schema 33 (default startup hold setpoint 225 F)");
			added = 1;
		}
		if (ver < 36) {
			/* Unify Emergency Shutdown & Flame Out into Safety Automations, keep Hopper Critical
			 * as a critical alert only (no shutdown), tighten At Temperature (+/-10 F, re-arm on
			 * setpoint), and drop any legacy duplicate safety-* IDs. */
			cJSON *rules = pf_json_path(g_root, "notify.rules");
			cJSON *drules = pf_json_path(defaults, "notify.rules");
			if (cJSON_IsArray(rules) && cJSON_IsArray(drules)) {
				for (int i = cJSON_GetArraySize(rules) - 1; i >= 0; i--) {
					cJSON *r = cJSON_GetArrayItem(rules, i);
					const char *id = pf_json_str(r, "id", "");
					if (!strcmp(id, "safety-overheat-shutdown") ||
					    !strcmp(id, "safety-flameout-shutdown") ||
					    !strcmp(id, "safety-hopper-empty-shutdown")) {
						cJSON_DeleteItemFromArray(rules, i);
					}
				}
				static const char *const UPGRADE[] = { "grill-emergency", "grill-flameout", "hopper-critical", "grill-at-temp", "monitor-idle-stop", NULL };
				for (int k = 0; UPGRADE[k]; k++) {
					cJSON *def = NULL, *dr;
					cJSON_ArrayForEach(dr, drules)
						if (!strcmp(pf_json_str(dr, "id", ""), UPGRADE[k])) { def = dr; break; }
					if (!def) continue;
					for (int i = 0; i < cJSON_GetArraySize(rules); i++) {
						cJSON *r = cJSON_GetArrayItem(rules, i);
						if (!strcmp(pf_json_str(r, "id", ""), UPGRADE[k])) {
							bool was_en = pf_json_bool(r, "enabled", true);
							cJSON *repl = cJSON_Duplicate(def, 1);
							cJSON_ReplaceItemInObject(repl, "enabled", cJSON_CreateBool(was_en));
							cJSON_ReplaceItemInArray(rules, i, repl);
							break;
						}
					}
				}
			}
			cJSON *sv = cJSON_GetObjectItem(g_root, "schema_version");
			if (sv) cJSON_SetNumberValue(sv, 36); else cJSON_AddNumberToObject(g_root, "schema_version", 36);
			LOGI(TAG, "settings migrated to schema 36 (coherent safety & notification rules)");
			added = 1;
		}
		if (ver < 38) {
			/* Require directional multi-cycle Pit Trend (rate) on flame-out and temperature deviation
			 * rules so healthy climbs/recoveries and setpoint stepdowns never false-trigger. */
			cJSON *rules = pf_json_path(g_root, "notify.rules");
			cJSON *drules = pf_json_path(defaults, "notify.rules");
			if (cJSON_IsArray(rules) && cJSON_IsArray(drules)) {
				static const char *const UPGRADE38[] = { "grill-flameout", "grill-hot", "grill-cold", NULL };
				for (int k = 0; UPGRADE38[k]; k++) {
					cJSON *def = NULL, *dr;
					cJSON_ArrayForEach(dr, drules)
						if (!strcmp(pf_json_str(dr, "id", ""), UPGRADE38[k])) { def = dr; break; }
					if (!def) continue;
					for (int i = 0; i < cJSON_GetArraySize(rules); i++) {
						cJSON *r = cJSON_GetArrayItem(rules, i);
						if (!strcmp(pf_json_str(r, "id", ""), UPGRADE38[k])) {
							bool was_en = pf_json_bool(r, "enabled", true);
							cJSON *repl = cJSON_Duplicate(def, 1);
							cJSON_ReplaceItemInObject(repl, "enabled", cJSON_CreateBool(was_en));
							cJSON_ReplaceItemInArray(rules, i, repl);
							break;
						}
					}
				}
			}
			cJSON *sv = cJSON_GetObjectItem(g_root, "schema_version");
			if (sv) cJSON_SetNumberValue(sv, 38); else cJSON_AddNumberToObject(g_root, "schema_version", 38);
			LOGI(TAG, "settings migrated to schema 38 (trend-gated flame-out, overheat warning, and temp alerts)");
			added = 1;
		}
		/* after the migrations so a new release's built-in rules reach an existing settings file */
		if (adopt_builtin_rules(g_root, defaults)) added = 1;
		cJSON_Delete(defaults);
	} else {
		g_root = defaults;
		adopt_builtin_rules(g_root, g_root);   /* record what shipped, so none is offered twice */
		added = 1;
	}

	char err[256];
	if (validate(g_root, err, sizeof err)) {
		/* A file that fails validation -- edited by hand, restored from somewhere, written by an
		 * older build -- does not get to run the grill with its protection outside the limits.
		 * The safety group falls back to what ships, value by value, and the rest stands. */
		LOGE(TAG, "settings validation: %s -- resetting out-of-range safety limits to defaults", err);
		static const struct { const char *path; double f, c; } SAFE[] = {
			{ "safety.maxtemp", 650, 343 }, { "safety.max_target", 550, 288 }, { "safety.min_target", 160, 71 }, { "safety.smoke_min", 180, 82 },
			{ "safety.auger_max_on_s", 60, 60 }, { "safety.igniter_max_on_s", 300, 300 },
			{ "safety.reigniteretries", 1, 1 }, { "safety.probe_fault_s", 10, 10 }, { "safety.power_loss.max_s", 300, 300 },
			{ "startup.smartstart.prove_s", 300, 300 }, { "startup.smartstart.prove_rise", 3, 2 }, { "startup.smartstart.exit_rise", 12, 7 }, { "safety.relight_drop", 20, 11 }, { "safety.relight_prove_s", 180, 180 },
			{ "safety.manual_override_time", 30, 30 },
		};
		bool celsius = !strcmp(pf_json_str(g_root, "globals.units", "F"), "C");
		for (int pass = 0; pass < 12 && validate(g_root, err, sizeof err); pass++) {
			bool fixed = false;
			for (size_t i = 0; i < sizeof SAFE / sizeof SAFE[0] && !fixed; i++) {
				if (!strstr(err, SAFE[i].path)) continue;
				const char *leaf = strrchr(SAFE[i].path, '.') + 1;
				char parent[64];
				snprintf(parent, sizeof parent, "%.*s", (int)(leaf - 1 - SAFE[i].path), SAFE[i].path);
				cJSON *pr = pf_json_path(g_root, parent);
				if (!pr) break;
				cJSON_DeleteItemFromObject(pr, leaf);
				cJSON_AddNumberToObject(pr, leaf, celsius ? SAFE[i].c : SAFE[i].f);
				LOGW(TAG, "%s reset to its default", SAFE[i].path);
				fixed = true;
				added = 1;
			}
			if (!fixed) break;   /* not a safety limit: reported above, left as it is */
		}
	}

	pthread_mutex_lock(&g_mu);
	int rc = 0;
	if (added) {
		char dir[512];
		pf_strlcpy(dir, path, sizeof dir);
		char *s = strrchr(dir, '/');
		if (s) { *s = 0; pf_mkdir_p(dir); }
		rc = save_locked();
		LOGI(TAG, "%s %s (%d default keys added)", loaded ? "updated" : "created", path, added);
	} else {
		LOGI(TAG, "loaded %s", path);
	}
	pthread_mutex_unlock(&g_mu);
	return rc;
}

void pf_settings_shutdown(void)
{
	pthread_mutex_lock(&g_mu);
	cJSON_Delete(g_root);
	g_root = NULL;
	pthread_mutex_unlock(&g_mu);
}

cJSON *pf_settings_lock(void) { pthread_mutex_lock(&g_mu); return g_root; }
void pf_settings_unlock(void) { pthread_mutex_unlock(&g_mu); }

int pf_settings_save(void)
{
	pthread_mutex_lock(&g_mu);
	int rc = save_locked();
	pthread_mutex_unlock(&g_mu);
	return rc;
}

unsigned pf_settings_generation(void) { return __atomic_load_n(&g_gen, __ATOMIC_RELAXED); }

/* ---------------- typed accessors ---------------- */

double pf_set_num(const char *path, double dflt)
{
	pthread_mutex_lock(&g_mu);
	double v = pf_json_num(g_root, path, dflt);
	pthread_mutex_unlock(&g_mu);
	return v;
}
int pf_set_int(const char *path, int dflt) { return (int)pf_set_num(path, dflt); }
bool pf_set_bool(const char *path, bool dflt)
{
	pthread_mutex_lock(&g_mu);
	bool v = pf_json_bool(g_root, path, dflt);
	pthread_mutex_unlock(&g_mu);
	return v;
}
bool pf_set_str(const char *path, char *buf, size_t n, const char *dflt)
{
	pthread_mutex_lock(&g_mu);
	const char *s = pf_json_str(g_root, path, NULL);
	bool found = s != NULL;
	pf_strlcpy(buf, s ? s : (dflt ? dflt : ""), n);
	pthread_mutex_unlock(&g_mu);
	return found;
}
cJSON *pf_set_dup(const char *path)
{
	pthread_mutex_lock(&g_mu);
	cJSON *n = pf_json_path(g_root, path);
	cJSON *d = n ? cJSON_Duplicate(n, 1) : NULL;
	pthread_mutex_unlock(&g_mu);
	return d;
}

/* Walk/create parents; returns parent object and leaf key. */
static cJSON *parent_of(cJSON *root, const char *path, char *leaf, size_t leafn, bool create)
{
	char buf[256];
	pf_strlcpy(buf, path, sizeof buf);
	char *last = strrchr(buf, '.');
	if (!last) { pf_strlcpy(leaf, buf, leafn); return root; }
	*last = 0;
	pf_strlcpy(leaf, last + 1, leafn);
	cJSON *cur = root;
	char *save = NULL;
	for (char *tok = strtok_r(buf, ".", &save); tok; tok = strtok_r(NULL, ".", &save)) {
		cJSON *next = cJSON_GetObjectItemCaseSensitive(cur, tok);
		if (!next) {
			if (!create) return NULL;
			next = cJSON_AddObjectToObject(cur, tok);
		}
		cur = next;
	}
	return cur;
}

int pf_set_put(const char *path, cJSON *v)
{
	char leaf[64];
	pthread_mutex_lock(&g_mu);
	cJSON *p = parent_of(g_root, path, leaf, sizeof leaf, true);
	int rc = -1;
	if (p && cJSON_IsObject(p)) {
		if (cJSON_GetObjectItemCaseSensitive(p, leaf)) cJSON_ReplaceItemInObjectCaseSensitive(p, leaf, v);
		else cJSON_AddItemToObject(p, leaf, v);
		rc = 0;
	} else {
		cJSON_Delete(v);
	}
	pthread_mutex_unlock(&g_mu);
	return rc;
}
int pf_set_put_num(const char *path, double v) { return pf_set_put(path, cJSON_CreateNumber(v)); }
int pf_set_put_bool(const char *path, bool v) { return pf_set_put(path, cJSON_CreateBool(v)); }
int pf_set_put_str(const char *path, const char *v) { return pf_set_put(path, cJSON_CreateString(v)); }

int pf_settings_patch(const char *path, const char *json, char *err, size_t errn)
{
	cJSON *patch = cJSON_Parse(json);
	if (!patch) { snprintf(err, errn, "invalid JSON"); return -1; }

	pthread_mutex_lock(&g_mu);
	cJSON *trial = cJSON_Duplicate(g_root, 1);
	int rc = -1;
	cJSON *target = trial;
	if (path && *path) {
		char leaf[64];
		cJSON *p = parent_of(trial, path, leaf, sizeof leaf, true);
		target = p ? cJSON_GetObjectItemCaseSensitive(p, leaf) : NULL;
		if (!target) { target = cJSON_AddObjectToObject(p, leaf); }
	}
	if (cJSON_IsObject(target) && cJSON_IsObject(patch)) {
		pf_json_merge(target, patch);
		rc = 0;
	} else if (path && *path) {
		char leaf[64];
		cJSON *p = parent_of(trial, path, leaf, sizeof leaf, true);
		cJSON_ReplaceItemInObjectCaseSensitive(p, leaf, cJSON_Duplicate(patch, 1));
		rc = 0;
	} else {
		snprintf(err, errn, "root patch must be an object");
	}
	cJSON_Delete(patch);

	/* A change of units is taken out of the trial before it is judged. The numbers in it are still
	 * in the old unit -- converting them is the next step -- and judged as though they were already
	 * in the new one, every switch was refused: "safety.maxtemp must be between 66 and 343 C", for
	 * a 650 that was Fahrenheit. The switch in the app has not worked since that check was added. */
	char old_u[4] = "", new_u[4] = "";
	if (rc == 0) {
		pf_strlcpy(old_u, pf_json_str(g_root, "globals.units", "F"), sizeof old_u);
		pf_strlcpy(new_u, pf_json_str(trial, "globals.units", "F"), sizeof new_u);
		if (new_u[0] != 'C' && new_u[0] != 'F') { snprintf(err, errn, "globals.units must be F or C"); rc = -1; }
		else if (strcmp(old_u, new_u)) {
			cJSON *n = pf_json_path(trial, "globals.units");
			if (cJSON_IsString(n)) cJSON_SetValuestring(n, old_u); else rc = -1;
		}
	}
	if (rc == 0 && validate(trial, err, errn) == 0) {
		cJSON_Delete(g_root);
		g_root = trial;
		if (strcmp(old_u, new_u)) {
			pthread_mutex_unlock(&g_mu);
			pf_settings_set_units(new_u[0] == 'C' ? PF_UNITS_C : PF_UNITS_F);
			return 0;
		}
		rc = save_locked();
		if (rc) snprintf(err, errn, "save failed");
	} else {
		cJSON_Delete(trial);
		rc = -1;
	}
	pthread_mutex_unlock(&g_mu);
	return rc;
}

pf_units pf_settings_units(void)
{
	char u[4];
	pf_set_str("globals.units", u, sizeof u, "F");
	return u[0] == 'C' ? PF_UNITS_C : PF_UNITS_F;
}

/* whole degrees each way, as the settings are typed */
static double unit_round(double v) { return floor(v + 0.5); }
static void convert_paths(cJSON *root, const char *const *paths, double (*fn)(double))
{
	for (int i = 0; paths[i]; i++) {
		cJSON *n = pf_json_path(root, paths[i]);
		if (cJSON_IsNumber(n)) cJSON_SetNumberValue(n, unit_round(fn(n->valuedouble)));
	}
}
static void convert_node(cJSON *n, double (*fn)(double))
{
	if (cJSON_IsNumber(n)) cJSON_SetNumberValue(n, unit_round(fn(n->valuedouble)));
}
static void convert_lists(cJSON *root, const char *const *paths, double (*fn)(double))
{
	for (int i = 0; paths[i]; i++) {
		cJSON *it;
		cJSON_ArrayForEach(it, pf_json_path(root, paths[i])) convert_node(it, fn);
	}
}
static double f2c(double f) { return pf_f_to_c(f); }
static double c2f(double c) { return pf_c_to_f(c); }
static double df2c(double d) { return d * 5.0 / 9.0; }
static double dc2f(double d) { return d * 9.0 / 5.0; }

int pf_settings_set_units(pf_units u)
{
	pthread_mutex_lock(&g_mu);
	const char *cur = pf_json_str(g_root, "globals.units", "F");
	pf_units cu = cur[0] == 'C' ? PF_UNITS_C : PF_UNITS_F;
	int rc = 0;
	if (cu != u) {
		convert_paths(g_root, temp_paths, u == PF_UNITS_C ? f2c : c2f);
		convert_paths(g_root, delta_paths, u == PF_UNITS_C ? df2c : dc2f);
		convert_lists(g_root, temp_list_paths, u == PF_UNITS_C ? f2c : c2f);
		convert_lists(g_root, delta_list_paths, u == PF_UNITS_C ? df2c : dc2f);
		/* each probe's step alerts: "Wrap at 165" is a temperature like any other */
		cJSON *probe, *st;
		cJSON_ArrayForEach(probe, pf_json_path(g_root, "notify.probe_steps"))
			cJSON_ArrayForEach(st, probe) convert_node(cJSON_GetObjectItemCaseSensitive(st, "temp"), u == PF_UNITS_C ? f2c : c2f);
		cJSON *n = pf_json_path(g_root, "globals.units");
		if (n) cJSON_SetValuestring(n, u == PF_UNITS_C ? "C" : "F");
		LOGI(TAG, "units changed to %s; temperature settings converted", u == PF_UNITS_C ? "C" : "F");
	}
	rc = save_locked();
	pthread_mutex_unlock(&g_mu);
	return rc;
}

void pf_settings_force_sim(void)
{
	pf_set_put_str("platform.system_type", "sim");
	pf_set_put_str("modules.grillplat", "sim");
	pf_set_put_str("modules.display", "none");
	pf_set_put_str("modules.dist", "none");
	cJSON *root = pf_settings_lock();
	cJSON *devs = pf_json_path(root, "probe_settings.probe_map.probe_devices"), *d;
	cJSON_ArrayForEach(d, devs) {
		const char *m = pf_json_str(d, "module", "");
		if (strcmp(m, "sim") && strcmp(m, "virtual")) cJSON_ReplaceItemInObject(d, "module", cJSON_CreateString("sim"));
	}
	pf_settings_unlock();
}

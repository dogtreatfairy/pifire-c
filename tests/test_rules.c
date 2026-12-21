/* The conditional-notification engine: selection, conditions, hold times, edge firing and the
 * message templates. Events are captured through a sink instead of being sent anywhere. */
#include "core/events.h"
#include "core/settings.h"
#include "core/util.h"
#include "features/rules.h"
#include "features/alarms.h"
#include "core/cmdq.h"
#include "features/push.h"
#include "core/status.h"
#include <math.h>
#include "unity.h"
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static char cfg_path[256];

/* ---- captured events ---- */
#define CAP_MAX 16
static struct { char code[40], title[160], body[320]; int crit; unsigned sinks; } g_cap[CAP_MAX];
static int g_ncap;

static void capture(const pf_event *e, void *ctx)
{
	(void)ctx;
	if (g_ncap >= CAP_MAX) return;
	snprintf(g_cap[g_ncap].code, sizeof g_cap[0].code, "%s", e->code);
	snprintf(g_cap[g_ncap].title, sizeof g_cap[0].title, "%s", e->title);
	snprintf(g_cap[g_ncap].body, sizeof g_cap[0].body, "%s", e->body);
	g_cap[g_ncap].crit = e->crit;
	g_cap[g_ncap].sinks = e->sinks;
	g_ncap++;
}

static const char *STATUS =
"{\"units\":\"F\",\"mode\":\"Hold\",\"setpoint\":225,\"cook_elapsed\":3600,\"hopper_pct\":40,"
"\"outputs\":{\"auger\":true,\"fan\":true,\"igniter\":false,\"power\":true,\"fan_pct\":100},"
"\"cycle\":{\"u_applied\":0.4,\"u_ff\":0.35},\"timers\":{\"mode_remaining\":0},"
"\"timer\":{\"running\":false,\"remaining\":0},\"safety\":{\"error_code\":\"\",\"error_msg\":\"\"},"
"\"probes\":["
 "{\"label\":\"Grill\",\"name\":\"Grill\",\"role\":\"Primary\",\"enabled\":true,\"valid\":true,\"temp\":227,\"target\":0},"
 "{\"label\":\"BT1\",\"name\":\"BT1\",\"role\":\"Food\",\"enabled\":true,\"valid\":true,\"temp\":150,\"target\":203,"
   "\"eta_s\":1800,\"wireless\":true,\"battery\":45,\"signal\":3},"
 "{\"label\":\"BT1Amb\",\"name\":\"BT1 Ambient\",\"role\":\"Food\",\"enabled\":true,\"valid\":true,\"temp\":221,"
   "\"target\":0,\"wireless\":true,\"companion\":true},"
 "{\"label\":\"Probe2\",\"name\":\"Probe 2\",\"role\":\"Food\",\"enabled\":true,\"valid\":true,\"temp\":195,\"target\":195}"
"]}";

void setUp(void)
{
	snprintf(cfg_path, sizeof cfg_path, "/tmp/pf_rules_%d.json", (int)getpid());
	unlink(cfg_path);
	TEST_ASSERT_EQUAL_INT(0, pf_settings_init(cfg_path));
	pf_events_init();
	pf_events_add_sink(capture, NULL);
	g_ncap = 0;
	pf_rules_init();
}

void tearDown(void)
{
	pf_settings_shutdown();
	unlink(cfg_path);
}

/* replace the shipped rules with just this one */
static void only_rule(const char *json)
{
	char buf[2048];
	snprintf(buf, sizeof buf, "{\"rules\":[%s]}", json);
	char err[160];
	TEST_ASSERT_EQUAL_INT(0, pf_settings_patch("notify", buf, err, sizeof err));
	pf_rules_init();
	g_ncap = 0;
}

static cJSON *status(void) { return cJSON_Parse(STATUS); }

/* A step is worth knowing about BEFORE it arrives. "Flip it" said at the moment the meat reaches
   the flip temperature is a minute late: you have to get up, find the tongs and open the lid. The
   same estimator that answers "how long to the target" answers "how long to the next step" when it
   is aimed at a nearer number, which is what the step eta is, and a rule can then fire a minute
   ahead of it and name the step it is about. */
static void test_a_step_is_seen_coming(void)
{
	only_rule("{\"id\":\"s\",\"enabled\":true,\"only_while_cooking\":true,"
	          "\"select\":{\"domain\":\"probe\",\"role\":\"Food\",\"link\":\"any\",\"match\":\"any\"},"
	          "\"when\":{\"op\":\"all\",\"conditions\":["
	            "{\"trait\":\"next_step\",\"op\":\"not_empty\"},"
	            "{\"trait\":\"eta_step\",\"op\":\">\",\"value\":0},"
	            "{\"trait\":\"eta_step\",\"op\":\"<=\",\"value\":60}]},"
	          "\"title\":\"{step} coming up on {probe}\",\"body\":\"{probe} is at {temp}.\","
	          "\"level\":\"high\",\"sinks\":[\"app\"]}");

	/* a probe forty seconds from a step called Flip */
	cJSON *st = status();
	cJSON *probes = cJSON_GetObjectItem(st, "probes"), *p;
	cJSON_ArrayForEach(p, probes) {
		if (strcmp(pf_json_str(p, "role", ""), "Food")) continue;
		cJSON_AddStringToObject(p, "next_step", "Flip");
		cJSON_AddNumberToObject(p, "eta_step_s", 40);
		break;
	}
	pf_rules_tick(st, 1000);
	TEST_ASSERT_EQUAL_INT_MESSAGE(1, g_ncap, "a step a minute away should be announced");
	TEST_ASSERT_EQUAL_STRING("Flip coming up on BT1", g_cap[0].title);
	cJSON_Delete(st);

	/* and not one that is still ten minutes off */
	g_ncap = 0;
	cJSON *far = status();
	cJSON_ArrayForEach(p, cJSON_GetObjectItem(far, "probes")) {
		if (strcmp(pf_json_str(p, "role", ""), "Food")) continue;
		cJSON_AddStringToObject(p, "next_step", "Flip");
		cJSON_AddNumberToObject(p, "eta_step_s", 600);
		break;
	}
	pf_rules_tick(far, 2000);
	TEST_ASSERT_EQUAL_INT_MESSAGE(0, g_ncap, "ten minutes out is not \"coming up\"");
	cJSON_Delete(far);
}

/* A rule says "above 250" and means 250 of whatever the grill was showing when it was written.
   Switch the grill to Celsius and, left alone, that becomes 250 C -- a rule that can never be true
   -- while a -50 F flame-out becomes -50 C and fires on a grill that is merely a little cool. The
   rules carry the units they were written in, and the first load after a change rewrites them: a
   reading moves by the ratio and the freezing point, a difference by the ratio alone. */
static void test_temperatures_follow_a_units_change(void)
{
	only_rule("{\"id\":\"u\",\"enabled\":true,\"only_while_cooking\":true,"
	          "\"select\":{\"domain\":\"grill\",\"match\":\"any\"},"
	          "\"when\":{\"op\":\"all\",\"conditions\":["
	            "{\"trait\":\"temp\",\"op\":\">\",\"value\":250},"
	            "{\"trait\":\"over\",\"op\":\"<\",\"value\":-50}]},"
	          "\"title\":\"x\",\"body\":\"x\",\"level\":\"normal\",\"sinks\":[\"app\"]}");
	char err[160];
	TEST_ASSERT_EQUAL_INT(0, pf_settings_patch("notify", "{\"rules_units\":\"F\"}", err, sizeof err));

	TEST_ASSERT_EQUAL_INT(0, pf_settings_set_units(PF_UNITS_C));
	pf_rules_init();

	cJSON *rules = pf_set_dup("notify.rules");
	cJSON *when = cJSON_GetObjectItem(cJSON_GetArrayItem(rules, 0), "when");
	cJSON *cs = cJSON_GetObjectItem(when, "conditions");
	double t = cJSON_GetObjectItem(cJSON_GetArrayItem(cs, 0), "value")->valuedouble;
	double o = cJSON_GetObjectItem(cJSON_GetArrayItem(cs, 1), "value")->valuedouble;
	printf("units F->C: 250 -> %.1f, -50 -> %.1f\n", t, o);
	/* a reading: (250 - 32) / 1.8 = 121.1 */
	TEST_ASSERT_DOUBLE_WITHIN_MESSAGE(0.2, 121.1, t, "a reading moves by the ratio and the freezing point");
	/* a difference: -50 / 1.8 = -27.8, NOT (-50 - 32) / 1.8 = -45.6 */
	TEST_ASSERT_DOUBLE_WITHIN_MESSAGE(0.2, -27.8, o, "a difference moves by the ratio alone");
	cJSON_Delete(rules);

	/* and back again, to what it started as */
	TEST_ASSERT_EQUAL_INT(0, pf_settings_set_units(PF_UNITS_F));
	pf_rules_init();
	rules = pf_set_dup("notify.rules");
	when = cJSON_GetObjectItem(cJSON_GetArrayItem(rules, 0), "when");
	cs = cJSON_GetObjectItem(when, "conditions");
	TEST_ASSERT_DOUBLE_WITHIN(0.3, 250.0, cJSON_GetObjectItem(cJSON_GetArrayItem(cs, 0), "value")->valuedouble);
	TEST_ASSERT_DOUBLE_WITHIN(0.3, -50.0, cJSON_GetObjectItem(cJSON_GetArrayItem(cs, 1), "value")->valuedouble);
	cJSON_Delete(rules);
}

/* A band around a number that moves. "Within 15 of the set point" written as a fixed pair of
   numbers stops meaning anything the moment the set point changes, which is the whole reason for
   comparing against a reading rather than a constant. An offset on the reading is what lets the
   pair be written as the set point plus and minus something, the way it would be said out loud. */
static void test_a_band_around_a_moving_reading(void)
{
	/* the fixture holds 225 with the pit at 223, so it sits inside a +/- 15 band and outside +/- 1 */
	only_rule("{\"id\":\"b\",\"enabled\":true,\"only_while_cooking\":true,"
	          "\"select\":{\"domain\":\"grill\",\"match\":\"any\"},"
	          "\"when\":{\"op\":\"all\",\"conditions\":["
	            "{\"trait\":\"temp\",\"op\":\"<\",\"value\":{\"trait\":\"setpoint\",\"offset\":15}},"
	            "{\"trait\":\"temp\",\"op\":\">\",\"value\":{\"trait\":\"setpoint\",\"offset\":-15}}]},"
	          "\"title\":\"settled\",\"body\":\"x\",\"level\":\"normal\",\"sinks\":[\"app\"]}");
	cJSON *st = status();
	pf_rules_tick(st, 1000);
	TEST_ASSERT_EQUAL_INT_MESSAGE(1, g_ncap, "the pit is inside the set point +/- 15");

	g_ncap = 0;
	only_rule("{\"id\":\"b2\",\"enabled\":true,\"only_while_cooking\":true,"
	          "\"select\":{\"domain\":\"grill\",\"match\":\"any\"},"
	          "\"when\":{\"op\":\"all\",\"conditions\":["
	            "{\"trait\":\"temp\",\"op\":\"<\",\"value\":{\"trait\":\"setpoint\",\"offset\":1}},"
	            "{\"trait\":\"temp\",\"op\":\">\",\"value\":{\"trait\":\"setpoint\",\"offset\":-1}}]},"
	          "\"title\":\"tight\",\"body\":\"x\",\"level\":\"normal\",\"sinks\":[\"app\"]}");
	pf_rules_tick(st, 2000);
	TEST_ASSERT_EQUAL_INT_MESSAGE(0, g_ncap, "and outside the set point +/- 1");
	cJSON_Delete(st);
}

/* Not holds conditions and denies the lot. It is what you reach for when the thing worth saying is
   that something is NOT so -- the grill is not in Hold, the probe is not within reach of its target
   -- and writing that as a comparison turned inside out is how a rule ends up meaning the opposite
   of what it reads. An empty Not is still an empty group and says nothing, so it cannot be true:
   inverting nothing would make a half-written rule fire, which is the same fault in a new hat. */
static void test_not_denies_what_is_inside_it(void)
{
	only_rule("{\"id\":\"n\",\"enabled\":true,\"only_while_cooking\":true,"
	          "\"select\":{\"domain\":\"grill\",\"match\":\"any\"},"
	          "\"when\":{\"op\":\"not\",\"conditions\":["
	            "{\"trait\":\"mode\",\"op\":\"is\",\"value\":\"Smoke\"}]},"
	          "\"title\":\"not smoking\",\"body\":\"x\",\"level\":\"normal\",\"sinks\":[\"app\"]}");
	cJSON *st = status();
	/* the fixture is in Hold, so "not Smoke" is true and it speaks */
	pf_rules_tick(st, 1000);
	TEST_ASSERT_EQUAL_INT(1, g_ncap);
	cJSON_Delete(st);

	g_ncap = 0;
	only_rule("{\"id\":\"n2\",\"enabled\":true,\"only_while_cooking\":true,"
	          "\"select\":{\"domain\":\"grill\",\"match\":\"any\"},"
	          "\"when\":{\"op\":\"not\",\"conditions\":["
	            "{\"trait\":\"mode\",\"op\":\"is\",\"value\":\"Hold\"}]},"
	          "\"title\":\"not holding\",\"body\":\"x\",\"level\":\"normal\",\"sinks\":[\"app\"]}");
	cJSON *st2 = status();
	pf_rules_tick(st2, 2000);
	TEST_ASSERT_EQUAL_INT_MESSAGE(0, g_ncap, "the grill IS in Hold, so \"not Hold\" must say nothing");

	g_ncap = 0;
	only_rule("{\"id\":\"n3\",\"enabled\":true,\"only_while_cooking\":true,"
	          "\"select\":{\"domain\":\"grill\",\"match\":\"any\"},"
	          "\"when\":{\"op\":\"not\",\"conditions\":[]},"
	          "\"title\":\"empty\",\"body\":\"x\",\"level\":\"normal\",\"sinks\":[\"app\"]}");
	pf_rules_tick(st2, 3000);
	TEST_ASSERT_EQUAL_INT_MESSAGE(0, g_ncap, "an empty Not describes nothing and cannot be true");
	cJSON_Delete(st2);
}

/* "in Hold for half an hour", "above 200 for five minutes": a time that belongs to one condition
   rather than to the whole rule, so it can be one arm of an And while the other arms answer at
   once. This is what makes "in Hold, within 5 degrees of the set point, for ten minutes" one rule
   instead of three that cannot be combined. */
static void test_a_condition_can_carry_its_own_time(void)
{
	only_rule("{\"id\":\"h\",\"enabled\":true,\"only_while_cooking\":true,"
	          "\"select\":{\"domain\":\"grill\",\"match\":\"any\"},"
	          "\"when\":{\"op\":\"all\",\"conditions\":["
	            "{\"trait\":\"mode\",\"op\":\"is\",\"value\":\"Hold\",\"for_s\":600},"
	            "{\"trait\":\"over\",\"op\":\"within\",\"value\":0,\"value2\":20}]},"
	          "\"title\":\"settled\",\"body\":\"x\",\"level\":\"normal\",\"sinks\":[\"app\"]}");
	cJSON *st = status();
	pf_rules_tick(st, 1000);
	TEST_ASSERT_EQUAL_INT_MESSAGE(0, g_ncap, "it has only just become true");
	pf_rules_tick(st, 1000 + 599);
	TEST_ASSERT_EQUAL_INT_MESSAGE(0, g_ncap, "still a second short");
	pf_rules_tick(st, 1000 + 601);
	TEST_ASSERT_EQUAL_INT_MESSAGE(1, g_ncap, "ten minutes in Hold, and within reach of the set point");
	cJSON_Delete(st);
}

/* And the clock is a clock: it starts again from nothing when the condition lapses, rather than
   totting up the time it has been true across the gaps. */
static void test_a_timed_condition_starts_over_when_it_lapses(void)
{
	only_rule("{\"id\":\"h2\",\"enabled\":true,\"only_while_cooking\":true,"
	          "\"select\":{\"domain\":\"grill\",\"match\":\"any\"},"
	          "\"when\":{\"op\":\"all\",\"conditions\":["
	            "{\"trait\":\"mode\",\"op\":\"is\",\"value\":\"Hold\",\"for_s\":600}]},"
	          "\"title\":\"held\",\"body\":\"x\",\"level\":\"normal\",\"sinks\":[\"app\"]}");
	cJSON *st = status();
	pf_rules_tick(st, 1000);
	pf_rules_tick(st, 1500);            /* 500 s of it */

	cJSON *other = status();
	cJSON_ReplaceItemInObject(other, "mode", cJSON_CreateString("Smoke"));
	pf_rules_tick(other, 1600);         /* lapsed */
	pf_rules_tick(st, 1700);            /* true again, but from scratch */
	pf_rules_tick(st, 1700 + 599);
	TEST_ASSERT_EQUAL_INT_MESSAGE(0, g_ncap, "the clock restarted when the condition lapsed");
	pf_rules_tick(st, 1700 + 601);
	TEST_ASSERT_EQUAL_INT_MESSAGE(1, g_ncap, "and ten minutes later it speaks");
	cJSON_Delete(other);
	cJSON_Delete(st);
}

/* a rule over every food probe fires once per probe that matches, naming the one that did */
static void test_class_rule_fires_per_probe(void)
{
	only_rule("{\"id\":\"t\",\"enabled\":true,\"only_while_cooking\":true,"
	          "\"select\":{\"domain\":\"probe\",\"role\":\"Food\",\"link\":\"any\",\"match\":\"any\"},"
	          "\"when\":{\"op\":\"all\",\"conditions\":["
	            "{\"trait\":\"target\",\"op\":\">\",\"value\":0},"
	            "{\"trait\":\"temp\",\"op\":\">=\",\"value\":{\"trait\":\"target\"}}]},"
	          "\"title\":\"{probe} reached {target}\",\"body\":\"{probe} is at {temp}.\","
	          "\"level\":\"high\",\"sinks\":[\"app\"],\"cooldown_s\":600}");
	cJSON *st = status();
	pf_rules_tick(st, 1000);
	/* Probe 2 is at its target, BT1 is not, and the ambient companion is never selected */
	TEST_ASSERT_EQUAL_INT(1, g_ncap);
	TEST_ASSERT_EQUAL_STRING("Probe 2 reached 195\xC2\xB0""F", g_cap[0].title);
	TEST_ASSERT_EQUAL_STRING("Probe 2 is at 195\xC2\xB0""F.", g_cap[0].body);
	TEST_ASSERT_EQUAL_INT(PF_CRIT_HIGH, g_cap[0].crit);
	TEST_ASSERT_EQUAL_UINT(PF_SINK_APP, g_cap[0].sinks);

	/* edge triggered: still true a second later, but it does not send again */
	pf_rules_tick(st, 1001);
	TEST_ASSERT_EQUAL_INT(1, g_ncap);
	cJSON_Delete(st);
}

/* link and exclude narrow a class down */
static void test_selectors(void)
{
	only_rule("{\"id\":\"t\",\"enabled\":true,\"only_while_cooking\":true,"
	          "\"select\":{\"domain\":\"probe\",\"role\":\"any\",\"link\":\"bluetooth\",\"match\":\"any\"},"
	          "\"when\":{\"op\":\"all\",\"conditions\":[{\"trait\":\"temp\",\"op\":\">\",\"value\":0}]},"
	          "\"title\":\"{probe}\",\"body\":\"\",\"level\":\"info\",\"cooldown_s\":600}");
	cJSON *st = status();
	pf_rules_tick(st, 1000);
	TEST_ASSERT_EQUAL_INT(1, g_ncap);                 /* only BT1: wired probes and the companion are out */
	TEST_ASSERT_EQUAL_STRING("BT1", g_cap[0].title);

	only_rule("{\"id\":\"t2\",\"enabled\":true,\"only_while_cooking\":true,"
	          "\"select\":{\"domain\":\"probe\",\"role\":\"Food\",\"link\":\"any\",\"match\":\"any\",\"exclude\":[\"BT1\"]},"
	          "\"when\":{\"op\":\"all\",\"conditions\":[{\"trait\":\"temp\",\"op\":\">\",\"value\":0}]},"
	          "\"title\":\"{probe}\",\"body\":\"\",\"level\":\"info\",\"cooldown_s\":600}");
	pf_rules_tick(st, 2000);
	TEST_ASSERT_EQUAL_INT(1, g_ncap);
	TEST_ASSERT_EQUAL_STRING("Probe 2", g_cap[0].title);
	cJSON_Delete(st);
}

/* a condition must hold for its duration before the rule sends */
static void test_hold_time(void)
{
	only_rule("{\"id\":\"t\",\"enabled\":true,\"only_while_cooking\":true,\"for_s\":10,"
	          "\"select\":{\"domain\":\"probe\",\"role\":\"any\",\"link\":\"bluetooth\",\"match\":\"any\"},"
	          "\"when\":{\"op\":\"all\",\"conditions\":[{\"trait\":\"battery\",\"op\":\"<\",\"value\":50}]},"
	          "\"title\":\"{probe} battery {battery}\",\"body\":\"\",\"level\":\"info\",\"cooldown_s\":600}");
	cJSON *st = status();
	pf_rules_tick(st, 1000);
	TEST_ASSERT_EQUAL_INT(0, g_ncap);     /* true, but not for long enough */
	pf_rules_tick(st, 1005);
	TEST_ASSERT_EQUAL_INT(0, g_ncap);
	pf_rules_tick(st, 1011);
	TEST_ASSERT_EQUAL_INT(1, g_ncap);
	TEST_ASSERT_EQUAL_STRING("BT1 battery 45%", g_cap[0].title);
	cJSON_Delete(st);
}

/* any/all groups, and comparing a trait of another entity */
static void test_condition_groups(void)
{
	/* all: the grill must be holding AND the probe past 190 */
	only_rule("{\"id\":\"t\",\"enabled\":true,\"only_while_cooking\":true,"
	          "\"select\":{\"domain\":\"probe\",\"role\":\"Food\",\"link\":\"any\",\"match\":\"any\"},"
	          "\"when\":{\"op\":\"all\",\"conditions\":["
	            "{\"entity\":\"grill\",\"trait\":\"mode\",\"op\":\"is\",\"value\":\"Hold\"},"
	            "{\"trait\":\"temp\",\"op\":\">\",\"value\":190}]},"
	          "\"title\":\"{probe}\",\"body\":\"\",\"level\":\"info\",\"cooldown_s\":600}");
	cJSON *st = status();
	pf_rules_tick(st, 1000);
	TEST_ASSERT_EQUAL_INT(1, g_ncap);
	TEST_ASSERT_EQUAL_STRING("Probe 2", g_cap[0].title);

	/* any: either of two thresholds is enough, so both probes qualify */
	only_rule("{\"id\":\"t2\",\"enabled\":true,\"only_while_cooking\":true,"
	          "\"select\":{\"domain\":\"probe\",\"role\":\"Food\",\"link\":\"any\",\"match\":\"any\"},"
	          "\"when\":{\"op\":\"any\",\"conditions\":["
	            "{\"trait\":\"temp\",\"op\":\">\",\"value\":190},"
	            "{\"trait\":\"battery\",\"op\":\"<\",\"value\":50}]},"
	          "\"title\":\"{probe}\",\"body\":\"\",\"level\":\"info\",\"cooldown_s\":600}");
	pf_rules_tick(st, 2000);
	TEST_ASSERT_EQUAL_INT(2, g_ncap);
	cJSON_Delete(st);
}

/* the predictive case the user asked for, and the duration token */
static void test_eta_rule_and_tokens(void)
{
	only_rule("{\"id\":\"t\",\"enabled\":true,\"only_while_cooking\":true,"
	          "\"select\":{\"domain\":\"probe\",\"role\":\"Food\",\"link\":\"any\",\"match\":\"any\"},"
	          "\"when\":{\"op\":\"all\",\"conditions\":["
	            "{\"trait\":\"eta\",\"op\":\">\",\"value\":0},"
	            "{\"trait\":\"eta\",\"op\":\"<=\",\"value\":1800}]},"
	          "\"title\":\"{probe} - {eta} to {target}\","
	          "\"body\":\"now {temp}, grill {grill_temp}, cook {cook_time}, hopper {hopper}\","
	          "\"level\":\"normal\",\"cooldown_s\":600}");
	cJSON *st = status();
	pf_rules_tick(st, 1000);
	TEST_ASSERT_EQUAL_INT(1, g_ncap);
	TEST_ASSERT_EQUAL_STRING("BT1 - 30 min to 203\xC2\xB0""F", g_cap[0].title);
	TEST_ASSERT_EQUAL_STRING("now 150\xC2\xB0""F, grill 227\xC2\xB0""F, cook 1h 0m, hopper 40%", g_cap[0].body);
	cJSON_Delete(st);
}

/* a rule that only runs while cooking stays quiet when the grill is stopped */
static void test_only_while_cooking(void)
{
	only_rule("{\"id\":\"t\",\"enabled\":true,\"only_while_cooking\":true,"
	          "\"select\":{\"domain\":\"probe\",\"role\":\"Food\",\"link\":\"any\",\"match\":\"any\"},"
	          "\"when\":{\"op\":\"all\",\"conditions\":[{\"trait\":\"temp\",\"op\":\">\",\"value\":0}]},"
	          "\"title\":\"{probe}\",\"body\":\"\",\"level\":\"info\",\"cooldown_s\":600}");
	cJSON *st = status();
	cJSON_ReplaceItemInObject(st, "mode", cJSON_CreateString("Stop"));
	pf_rules_tick(st, 1000);
	TEST_ASSERT_EQUAL_INT(0, g_ncap);
	cJSON_ReplaceItemInObject(st, "mode", cJSON_CreateString("Hold"));
	pf_rules_tick(st, 1001);
	TEST_ASSERT_TRUE(g_ncap > 0);
	cJSON_Delete(st);
}

/* the shipped rules load and the catalogue describes what the editor can offer */
static void test_builtin_rules_and_catalogue(void)
{
	cJSON *rules = pf_set_dup("notify.rules");
	TEST_ASSERT_TRUE(cJSON_IsArray(rules));
	TEST_ASSERT_TRUE(cJSON_GetArraySize(rules) >= 9);
	bool saw_target = false, saw_offline = false;
	cJSON *r;
	cJSON_ArrayForEach(r, rules) {
		const char *id = pf_json_str(r, "id", "");
		if (!strcmp(id, "probe-target")) { saw_target = true; TEST_ASSERT_EQUAL_STRING("high", pf_json_str(r, "level", "")); }
		if (!strcmp(id, "probe-offline")) saw_offline = true;
	}
	TEST_ASSERT_TRUE(saw_target);
	TEST_ASSERT_TRUE(saw_offline);
	cJSON_Delete(rules);

	cJSON *st = status();
	cJSON *cat = pf_rules_catalogue_json(st);
	cJSON *domains = cJSON_GetObjectItem(cat, "domains");
	TEST_ASSERT_TRUE(cJSON_GetArraySize(domains) >= 6);
	bool probe_has_eta = false;
	cJSON *d;
	cJSON_ArrayForEach(d, domains) {
		if (strcmp(pf_json_str(d, "id", ""), "probe")) continue;
		TEST_ASSERT_TRUE(cJSON_IsTrue(cJSON_GetObjectItem(d, "multi")));
		cJSON *t;
		cJSON_ArrayForEach(t, cJSON_GetObjectItem(d, "traits"))
			if (!strcmp(pf_json_str(t, "id", ""), "eta")) {
				probe_has_eta = true;
				TEST_ASSERT_EQUAL_STRING("duration", pf_json_str(t, "type", ""));
			}
		/* the companion probe is not offered as an instance */
		TEST_ASSERT_EQUAL_INT(3, cJSON_GetArraySize(cJSON_GetObjectItem(d, "instances")));
	}
	TEST_ASSERT_TRUE(probe_has_eta);
	TEST_ASSERT_TRUE(cJSON_GetArraySize(cJSON_GetObjectItem(cat, "tokens")) > 10);
	cJSON_Delete(cat);
	cJSON_Delete(st);
}

/* the grill's distance from its set point, the tolerance operator, and a mode condition */
static void test_grill_stability_rules(void)
{
	/* stabilised: within 15 of the set point, and only while holding */
	only_rule("{\"id\":\"t\",\"enabled\":true,\"only_while_cooking\":true,\"for_s\":0,"
	          "\"select\":{\"domain\":\"grill\",\"match\":\"any\"},"
	          "\"when\":{\"op\":\"all\",\"conditions\":["
	            "{\"entity\":\"grill\",\"trait\":\"mode\",\"op\":\"is\",\"value\":\"Hold\"},"
	            "{\"entity\":\"grill\",\"trait\":\"over\",\"op\":\"within\",\"value\":0,\"value2\":15}]},"
	          "\"title\":\"up to temperature\",\"body\":\"{grill_temp} against {setpoint}\","
	          "\"level\":\"normal\",\"cooldown_s\":600}");
	cJSON *st = status();   /* pit 227, set point 225: two degrees over */
	pf_rules_tick(st, 1000);
	TEST_ASSERT_EQUAL_INT(1, g_ncap);
	TEST_ASSERT_EQUAL_STRING("227\xC2\xB0""F against 225\xC2\xB0""F", g_cap[0].body);

	/* 30 over is outside the band, so it says nothing */
	only_rule("{\"id\":\"t2\",\"enabled\":true,\"only_while_cooking\":true,"
	          "\"select\":{\"domain\":\"grill\",\"match\":\"any\"},"
	          "\"when\":{\"op\":\"all\",\"conditions\":[{\"entity\":\"grill\",\"trait\":\"over\",\"op\":\"within\",\"value\":0,\"value2\":15}]},"
	          "\"title\":\"x\",\"body\":\"\",\"level\":\"normal\",\"cooldown_s\":600}");
	cJSON *probes = cJSON_GetObjectItem(st, "probes");
	cJSON_ReplaceItemInObject(cJSON_GetArrayItem(probes, 0), "temp", cJSON_CreateNumber(255));
	pf_rules_tick(st, 2000);
	TEST_ASSERT_EQUAL_INT(0, g_ncap);

	/* running hot is the same reading past a threshold */
	only_rule("{\"id\":\"t3\",\"enabled\":true,\"only_while_cooking\":true,"
	          "\"select\":{\"domain\":\"grill\",\"match\":\"any\"},"
	          "\"when\":{\"op\":\"all\",\"conditions\":[{\"entity\":\"grill\",\"trait\":\"over\",\"op\":\">\",\"value\":20}]},"
	          "\"title\":\"running hot\",\"body\":\"\",\"level\":\"high\",\"cooldown_s\":600}");
	pf_rules_tick(st, 3000);
	TEST_ASSERT_EQUAL_INT(1, g_ncap);
	TEST_ASSERT_EQUAL_INT(PF_CRIT_HIGH, g_cap[0].crit);

	/* a mode condition keeps it quiet outside Hold */
	only_rule("{\"id\":\"t4\",\"enabled\":true,\"only_while_cooking\":true,"
	          "\"select\":{\"domain\":\"grill\",\"match\":\"any\"},"
	          "\"when\":{\"op\":\"all\",\"conditions\":["
	            "{\"entity\":\"grill\",\"trait\":\"mode\",\"op\":\"is\",\"value\":\"Smoke\"},"
	            "{\"entity\":\"grill\",\"trait\":\"over\",\"op\":\">\",\"value\":20}]},"
	          "\"title\":\"x\",\"body\":\"\",\"level\":\"high\",\"cooldown_s\":600}");
	pf_rules_tick(st, 4000);
	TEST_ASSERT_EQUAL_INT(0, g_ncap);   /* the grill is in Hold, not Smoke */
	cJSON_Delete(st);
}

/* While a tuning measurement runs, the relay deliberately drives the pit either side of the set
 * point. A rule about the grill running hot would then be reporting the tuner's own doing, several
 * times per set point, so the distance from the target stops being testable for the duration. The
 * pit temperature itself is still a fact and still fires. */
static void test_deviation_rules_are_quiet_during_a_measurement(void)
{
	only_rule("{\"id\":\"hot\",\"enabled\":true,\"only_while_cooking\":true,"
	          "\"select\":{\"domain\":\"grill\",\"match\":\"any\"},"
	          "\"when\":{\"op\":\"all\",\"conditions\":[{\"entity\":\"grill\",\"trait\":\"over\",\"op\":\">\",\"value\":20}]},"
	          "\"title\":\"running hot\",\"body\":\"\",\"level\":\"high\",\"cooldown_s\":600}");
	cJSON *st = status();
	cJSON *probes = cJSON_GetObjectItem(st, "probes");
	cJSON_ReplaceItemInObject(cJSON_GetArrayItem(probes, 0), "temp", cJSON_CreateNumber(255));   /* 30 over */

	pf_rules_tick(st, 1000);
	TEST_ASSERT_EQUAL_INT_MESSAGE(1, g_ncap, "ordinarily 30 degrees over should be reported");

	cJSON *at = cJSON_GetObjectItem(st, "autotune");
	if (at) cJSON_ReplaceItemInObject(at, "active", cJSON_CreateBool(true));
	else { at = cJSON_AddObjectToObject(st, "autotune"); cJSON_AddBoolToObject(at, "active", true); }
	g_ncap = 0;
	pf_rules_tick(st, 5000);
	TEST_ASSERT_EQUAL_INT_MESSAGE(0, g_ncap, "the tuner's own swing must not raise a running-hot alert");

	/* the pit temperature is untouched: a rule written against it still works */
	only_rule("{\"id\":\"temp\",\"enabled\":true,\"only_while_cooking\":true,"
	          "\"select\":{\"domain\":\"grill\",\"match\":\"any\"},"
	          "\"when\":{\"op\":\"all\",\"conditions\":[{\"entity\":\"grill\",\"trait\":\"temp\",\"op\":\">\",\"value\":250}]},"
	          "\"title\":\"very hot\",\"body\":\"\",\"level\":\"high\",\"cooldown_s\":600}");
	g_ncap = 0;
	pf_rules_tick(st, 9000);
	TEST_ASSERT_EQUAL_INT_MESSAGE(1, g_ncap, "the pit temperature is still a fact during a measurement");
	cJSON_Delete(st);
}

/* the hopper thresholds, including the critical one that keeps reminding */
static void test_hopper_rules(void)
{
	only_rule("{\"id\":\"t\",\"enabled\":true,\"only_while_cooking\":true,\"for_s\":0,"
	          "\"select\":{\"domain\":\"hopper\",\"match\":\"any\"},"
	          "\"when\":{\"op\":\"all\",\"conditions\":[{\"trait\":\"level\",\"op\":\"<\",\"value\":20}]},"
	          "\"title\":\"Pellets are low\",\"body\":\"at {hopper}\",\"level\":\"normal\",\"cooldown_s\":600}");
	cJSON *st = status();   /* the fixture sits at 40 % */
	pf_rules_tick(st, 1000);
	TEST_ASSERT_EQUAL_INT(0, g_ncap);
	cJSON_ReplaceItemInObject(st, "hopper_pct", cJSON_CreateNumber(12));
	pf_rules_tick(st, 1001);
	TEST_ASSERT_EQUAL_INT(1, g_ncap);
	TEST_ASSERT_EQUAL_STRING("at 12%", g_cap[0].body);

	/* the critical one repeats while it stays true */
	only_rule("{\"id\":\"t2\",\"enabled\":true,\"only_while_cooking\":true,\"for_s\":0,"
	          "\"select\":{\"domain\":\"hopper\",\"match\":\"any\"},"
	          "\"when\":{\"op\":\"all\",\"conditions\":[{\"trait\":\"level\",\"op\":\"<\",\"value\":10}]},"
	          "\"title\":\"x\",\"body\":\"\",\"level\":\"critical\",\"cooldown_s\":60,\"repeat_s\":120}");
	cJSON_ReplaceItemInObject(st, "hopper_pct", cJSON_CreateNumber(5));
	pf_rules_tick(st, 2000);
	TEST_ASSERT_EQUAL_INT(1, g_ncap);
	TEST_ASSERT_EQUAL_INT(PF_CRIT_CRITICAL, g_cap[0].crit);
	pf_rules_tick(st, 2060);
	TEST_ASSERT_EQUAL_INT(1, g_ncap);          /* inside the repeat interval */
	pf_rules_tick(st, 2130);
	TEST_ASSERT_EQUAL_INT(2, g_ncap);          /* and again once it has passed */
	cJSON_Delete(st);
}

/* A tuning run takes hours with nobody there, so being told it started, finished or gave up is the
 * whole point of having a phone. Those events used to be filed under "system", which is off by
 * default on every sink, so none of them ever left the grill. */
static void test_tuning_events_are_their_own_category(void)
{
	TEST_ASSERT_EQUAL_STRING("tuning", pf_push_category("Tune_Started"));
	TEST_ASSERT_EQUAL_STRING("tuning", pf_push_category("Tune_Done"));
	TEST_ASSERT_EQUAL_STRING("tuning", pf_push_category("Tune_Failed"));
	TEST_ASSERT_EQUAL_STRING("tuning", pf_push_category("Autotune_Done"));
	TEST_ASSERT_EQUAL_STRING("tuning", pf_push_category("Autotune_Failed"));
	/* and they are not lumped in with the notices that default to off */
	TEST_ASSERT_EQUAL_STRING("system", pf_push_category("UPDATE_AVAILABLE"));
	TEST_ASSERT_EQUAL_STRING("alarms", pf_push_category("E02_FLAMEOUT"));
	TEST_ASSERT_EQUAL_STRING("targets", pf_push_category("Probe_Temp_Achieved"));

	/* A rule names its own services and was written by the person holding the phone. Putting it
	 * through the category switches filed every conditional notification under "system", which is
	 * off by default, so the probe target, the hopper warnings and the Test button all went
	 * nowhere. A RULE_ code must never be filtered by category. */
	TEST_ASSERT_EQUAL_STRING("system", pf_push_category("RULE_probe-target"));
	char perr[160];
	pf_settings_patch("notify", "{\"ntfy\":{\"enabled\":true,\"system\":false}}", perr, sizeof perr);
	TEST_ASSERT_TRUE_MESSAGE(pf_push_wanted("ntfy", "RULE_probe-target"),
	                         "a rule must reach an enabled sink whatever the category switches say");
	TEST_ASSERT_FALSE_MESSAGE(pf_push_wanted("ntfy", "UPDATE_AVAILABLE"),
	                          "the daemon's own system chatter still respects the switch");
}


/* The shape Ryan asked for: the mode is one of two, AND the pit is within a band of the set point,
   AND it has held there. The "or" has to bind tighter than the "and", which is only expressible
   with a group inside a group. */
static void test_nested_groups_bind_or_tighter_than_and(void)
{
	only_rule("{\"id\":\"atsp\",\"enabled\":true,\"only_while_cooking\":true,"
	          "\"select\":{\"domain\":\"grill\"},"
	          "\"when\":{\"op\":\"all\",\"conditions\":["
	            "{\"op\":\"any\",\"conditions\":["
	              "{\"trait\":\"mode\",\"op\":\"is\",\"value\":\"Hold\"},"
	              "{\"trait\":\"mode\",\"op\":\"is\",\"value\":\"Smoke\"}]},"
	            "{\"trait\":\"temp\",\"op\":\"within\",\"value\":{\"trait\":\"setpoint\"},\"value2\":15}]},"
	          "\"title\":\"Grill is at set temp of {setpoint}\",\"body\":\"\","
	          "\"level\":\"normal\",\"sinks\":[\"app\"],\"for_s\":180,\"cooldown_s\":600}");
	cJSON *st = status();                       /* Hold, set point 225, pit 227: inside the band */

	pf_rules_tick(st, 1000);
	TEST_ASSERT_EQUAL_INT(0, g_ncap);           /* true, but it has not held for three minutes */
	pf_rules_tick(st, 1179);
	TEST_ASSERT_EQUAL_INT(0, g_ncap);
	pf_rules_tick(st, 1180);
	TEST_ASSERT_EQUAL_INT(1, g_ncap);
	TEST_ASSERT_EQUAL_STRING("Grill is at set temp of 225\xC2\xB0""F", g_cap[0].title);

	/* Smoke satisfies the same rule: the inner group is an or. The rule is edge triggered, so it
	   has to go false in between before it can say anything again. */
	cJSON_ReplaceItemInObject(st, "mode", cJSON_CreateString("Startup"));
	pf_rules_tick(st, 1500);
	cJSON_ReplaceItemInObject(st, "mode", cJSON_CreateString("Smoke"));
	g_ncap = 0;
	pf_rules_tick(st, 2000);
	pf_rules_tick(st, 2179);
	TEST_ASSERT_EQUAL_INT(0, g_ncap);
	pf_rules_tick(st, 2180);
	TEST_ASSERT_EQUAL_INT(1, g_ncap);

	/* Startup does not, even though the pit is still sitting on the set point */
	cJSON_ReplaceItemInObject(st, "mode", cJSON_CreateString("Startup"));
	g_ncap = 0;
	pf_rules_tick(st, 3000);
	pf_rules_tick(st, 3180);
	TEST_ASSERT_EQUAL_INT(0, g_ncap);

	/* and neither does drifting out of the band while still in Hold */
	cJSON_ReplaceItemInObject(st, "mode", cJSON_CreateString("Hold"));
	cJSON *p = cJSON_GetArrayItem(cJSON_GetObjectItem(st, "probes"), 0);
	cJSON_ReplaceItemInObject(p, "temp", cJSON_CreateNumber(250));
	g_ncap = 0;
	pf_rules_tick(st, 4000);
	pf_rules_tick(st, 4180);
	TEST_ASSERT_EQUAL_INT(0, g_ncap);
	cJSON_Delete(st);
}

/* the same thought written as one row with a list, which is how the editor offers it */
static void test_is_one_of(void)
{
	only_rule("{\"id\":\"m\",\"enabled\":true,\"only_while_cooking\":true,"
	          "\"select\":{\"domain\":\"grill\"},"
	          "\"when\":{\"op\":\"all\",\"conditions\":["
	            "{\"trait\":\"mode\",\"op\":\"is_one_of\",\"value\":[\"Hold\",\"Smoke\"]}]},"
	          "\"title\":\"{mode}\",\"body\":\"\",\"level\":\"info\",\"sinks\":[\"app\"],\"cooldown_s\":600}");
	cJSON *st = status();
	pf_rules_tick(st, 1000);
	TEST_ASSERT_EQUAL_INT(1, g_ncap);
	TEST_ASSERT_EQUAL_STRING("Hold", g_cap[0].title);

	cJSON_ReplaceItemInObject(st, "mode", cJSON_CreateString("Shutdown"));
	g_ncap = 0;
	pf_rules_tick(st, 2000);
	TEST_ASSERT_EQUAL_INT(0, g_ncap);

	/* is_none_of is its mirror */
	only_rule("{\"id\":\"m2\",\"enabled\":true,\"only_while_cooking\":true,"
	          "\"select\":{\"domain\":\"grill\"},"
	          "\"when\":{\"op\":\"all\",\"conditions\":["
	            "{\"trait\":\"mode\",\"op\":\"is_none_of\",\"value\":[\"Hold\",\"Smoke\"]}]},"
	          "\"title\":\"{mode}\",\"body\":\"\",\"level\":\"info\",\"sinks\":[\"app\"],\"cooldown_s\":600}");
	pf_rules_tick(st, 3000);
	TEST_ASSERT_EQUAL_INT(1, g_ncap);
	cJSON_Delete(st);
}

/* A rule still being written describes nothing and must not fire. */
static void test_an_empty_group_never_fires(void)
{
	only_rule("{\"id\":\"e\",\"enabled\":true,\"only_while_cooking\":true,"
	          "\"select\":{\"domain\":\"grill\"},"
	          "\"when\":{\"op\":\"all\",\"conditions\":[]},"
	          "\"title\":\"nope\",\"body\":\"\",\"level\":\"info\",\"sinks\":[\"app\"],\"cooldown_s\":600}");
	cJSON *st = status();
	pf_rules_tick(st, 1000);
	pf_rules_tick(st, 2000);
	TEST_ASSERT_EQUAL_INT(0, g_ncap);

	/* nor does an empty group nested inside a real one */
	only_rule("{\"id\":\"e2\",\"enabled\":true,\"only_while_cooking\":true,"
	          "\"select\":{\"domain\":\"grill\"},"
	          "\"when\":{\"op\":\"all\",\"conditions\":["
	            "{\"trait\":\"mode\",\"op\":\"is\",\"value\":\"Hold\"},"
	            "{\"op\":\"any\",\"conditions\":[]}]},"
	          "\"title\":\"nope\",\"body\":\"\",\"level\":\"info\",\"sinks\":[\"app\"],\"cooldown_s\":600}");
	pf_rules_tick(st, 3000);
	TEST_ASSERT_EQUAL_INT(0, g_ncap);
	cJSON_Delete(st);
}


/* ---- the alarm table: conditions that end by themselves ---- */

static cJSON *alarms(void) { return pf_alarms_json(); }
static int alarm_count(void) { cJSON *j = alarms(); int n = cJSON_GetArraySize(cJSON_GetObjectItem(j, "alarms")); cJSON_Delete(j); return n; }
static cJSON *alarm_at(cJSON *j, int i) { return cJSON_GetArrayItem(cJSON_GetObjectItem(j, "alarms"), i); }

/* The complaint that started this: a probe that has gone quiet is a condition, not an event. When
   it comes back, nobody should have to tell the grill that it is no longer missing. */
static void test_a_condition_ends_when_it_stops_being_true(void)
{
	only_rule("{\"id\":\"off\",\"enabled\":true,\"only_while_cooking\":true,\"for_s\":0,"
	          "\"select\":{\"domain\":\"probe\",\"role\":\"any\",\"link\":\"bluetooth\",\"match\":\"any\"},"
	          "\"when\":{\"op\":\"all\",\"conditions\":[{\"trait\":\"connected\",\"op\":\"is_off\"}]},"
	          "\"title\":\"{probe} went offline\",\"body\":\"\",\"level\":\"normal\",\"sinks\":[\"app\"],\"cooldown_s\":600}");
	cJSON *st = status();
	cJSON *bt1 = cJSON_GetArrayItem(cJSON_GetObjectItem(st, "probes"), 1);

	cJSON_ReplaceItemInObject(bt1, "valid", cJSON_CreateFalse());
	pf_rules_tick(st, 1000);
	TEST_ASSERT_EQUAL_INT(1, g_ncap);
	TEST_ASSERT_EQUAL_INT(1, alarm_count());
	cJSON *j = alarms();
	TEST_ASSERT_TRUE_MESSAGE(cJSON_IsTrue(cJSON_GetObjectItem(alarm_at(j, 0), "active")), "it should be standing");
	TEST_ASSERT_EQUAL_STRING("BT1 went offline", cJSON_GetStringValue(cJSON_GetObjectItem(alarm_at(j, 0), "title")));
	cJSON_Delete(j);

	/* plugged back in: the condition is false, so the alarm is over and goes on its own */
	cJSON_ReplaceItemInObject(bt1, "valid", cJSON_CreateTrue());
	pf_rules_tick(st, 1010);
	TEST_ASSERT_EQUAL_INT_MESSAGE(0, alarm_count(), "a reconnected probe should not still be reported missing");

	/* and it can be reported again the next time it happens */
	g_ncap = 0;
	cJSON_ReplaceItemInObject(bt1, "valid", cJSON_CreateFalse());
	pf_rules_tick(st, 2000);
	TEST_ASSERT_EQUAL_INT(1, g_ncap);
	TEST_ASSERT_EQUAL_INT(1, alarm_count());
	cJSON_Delete(st);
}

/* Acknowledgement lives in the daemon, so clearing on one device clears on all of them. A
   condition still true stays on the list after being read; one already over leaves. */
static void test_acknowledgement_is_shared_and_respects_what_is_still_true(void)
{
	only_rule("{\"id\":\"hot\",\"enabled\":true,\"only_while_cooking\":true,\"for_s\":0,"
	          "\"select\":{\"domain\":\"grill\"},"
	          "\"when\":{\"op\":\"all\",\"conditions\":[{\"entity\":\"grill\",\"trait\":\"temp\",\"op\":\">\",\"value\":100}]},"
	          "\"title\":\"hot\",\"body\":\"\",\"level\":\"normal\",\"sinks\":[\"app\"],\"cooldown_s\":600}");
	cJSON *st = status();
	pf_rules_tick(st, 1000);
	TEST_ASSERT_EQUAL_INT(1, alarm_count());

	cJSON *j = alarms();
	char key[96];
	pf_strlcpy(key, cJSON_GetStringValue(cJSON_GetObjectItem(alarm_at(j, 0), "key")), sizeof key);
	cJSON_Delete(j);

	TEST_ASSERT_EQUAL_INT(0, pf_alarms_ack(key));
	j = alarms();
	TEST_ASSERT_EQUAL_INT_MESSAGE(1, cJSON_GetArraySize(cJSON_GetObjectItem(j, "alarms")),
	                              "reading it does not make it untrue");
	TEST_ASSERT_TRUE(cJSON_IsTrue(cJSON_GetObjectItem(alarm_at(j, 0), "acked")));
	TEST_ASSERT_EQUAL_INT(0, (int)cJSON_GetNumberValue(cJSON_GetObjectItem(j, "unacked")));
	cJSON_Delete(j);

	/* now it is no longer true, and having been read there is nothing left to keep */
	cJSON *p = cJSON_GetArrayItem(cJSON_GetObjectItem(st, "probes"), 0);
	cJSON_ReplaceItemInObject(p, "temp", cJSON_CreateNumber(50));
	pf_rules_tick(st, 1010);
	TEST_ASSERT_EQUAL_INT(0, alarm_count());
	cJSON_Delete(st);
}

/* A rule that stops applying cannot go on claiming its condition is true. */
static void test_a_rule_that_stops_applying_retires_what_it_raised(void)
{
	only_rule("{\"id\":\"cook\",\"enabled\":true,\"only_while_cooking\":true,\"for_s\":0,"
	          "\"select\":{\"domain\":\"grill\"},"
	          "\"when\":{\"op\":\"all\",\"conditions\":[{\"entity\":\"grill\",\"trait\":\"temp\",\"op\":\">\",\"value\":100}]},"
	          "\"title\":\"hot\",\"body\":\"\",\"level\":\"normal\",\"sinks\":[\"app\"],\"cooldown_s\":600}");
	cJSON *st = status();
	pf_rules_tick(st, 1000);
	TEST_ASSERT_EQUAL_INT(1, alarm_count());

	/* the cook ends: a rule that only watches during a cook is no longer watching */
	cJSON_ReplaceItemInObject(st, "mode", cJSON_CreateString("Stop"));
	pf_rules_tick(st, 1010);
	TEST_ASSERT_EQUAL_INT_MESSAGE(0, alarm_count(), "a rule that is not being evaluated must not leave a standing claim");
	cJSON_Delete(st);
}

/* Even a critical one. An alarm that goes false is worth a record -- somebody should know it
   happened and fixed itself -- but a rule that stopped being evaluated never went false: we
   stopped looking. Keeping it left a hopper warning sitting in the list for ever, which is not a
   record anybody can act on, and it is exactly what a low hopper stops being the moment the grill
   stops burning pellets. */
static void test_retiring_clears_even_a_critical_alarm(void)
{
	only_rule("{\"id\":\"hopcrit\",\"enabled\":true,\"only_while_cooking\":true,\"for_s\":0,"
	          "\"select\":{\"domain\":\"hopper\",\"match\":\"any\"},"
	          "\"when\":{\"op\":\"all\",\"conditions\":[{\"trait\":\"level\",\"op\":\"<\",\"value\":10}]},"
	          "\"title\":\"about to run out\",\"body\":\"\",\"level\":\"critical\",\"sinks\":[\"app\"],\"cooldown_s\":600}");
	cJSON *st = status();
	cJSON_ReplaceItemInObject(st, "hopper_pct", cJSON_CreateNumber(8));
	pf_rules_tick(st, 1000);
	TEST_ASSERT_EQUAL_INT(1, alarm_count());

	/* the cook ends with the hopper still low, which is the ordinary case: nobody fills it first */
	cJSON_ReplaceItemInObject(st, "mode", cJSON_CreateString("Stop"));
	pf_rules_tick(st, 1010);
	TEST_ASSERT_EQUAL_INT_MESSAGE(0, alarm_count(),
	                              "a critical alarm whose rule stopped applying must not sit in the list for ever");
	cJSON_Delete(st);
}

/* A condition on the boundary of its threshold can come and go every few seconds. A phone that
   buzzes twenty times in ten minutes teaches its owner to ignore it, so it gets silenced. */
static void test_a_chattering_condition_is_silenced(void)
{
	only_rule("{\"id\":\"chat\",\"enabled\":true,\"only_while_cooking\":true,\"for_s\":0,"
	          "\"select\":{\"domain\":\"grill\"},"
	          "\"when\":{\"op\":\"all\",\"conditions\":[{\"entity\":\"grill\",\"trait\":\"temp\",\"op\":\">\",\"value\":100}]},"
	          "\"title\":\"hot\",\"body\":\"\",\"level\":\"normal\",\"sinks\":[\"app\"],\"cooldown_s\":0}");
	cJSON *st = status();
	cJSON *p = cJSON_GetArrayItem(cJSON_GetObjectItem(st, "probes"), 0);
	double t = 1000;
	for (int i = 0; i < 8; i++) {
		cJSON_ReplaceItemInObject(p, "temp", cJSON_CreateNumber(227));
		pf_rules_tick(st, t++);
		cJSON_ReplaceItemInObject(p, "temp", cJSON_CreateNumber(50));
		pf_rules_tick(st, t++);
	}
	printf("chattering condition announced %d time(s) in %d swings\n", g_ncap, 8);
	TEST_ASSERT_TRUE_MESSAGE(g_ncap < 8, "it should stop announcing itself long before the eighth time");
	cJSON_Delete(st);
}

/* Only Hold has a set point. Smoke is driven by the P-mode rather than the controller, so there is
   no target to be near: comparing the pit with a set point of zero is how the grill came to
   announce that it had reached 0 degrees. Smoke gets the range it actually runs in. */
static void test_at_temperature_separates_hold_from_smoke(void)
{
	only_rule("{\"id\":\"at\",\"enabled\":true,\"only_while_cooking\":true,\"for_s\":0,"
	          "\"select\":{\"domain\":\"grill\"},"
	          "\"when\":{\"op\":\"any\",\"conditions\":["
	            "{\"op\":\"all\",\"conditions\":["
	              "{\"entity\":\"grill\",\"trait\":\"mode\",\"op\":\"is\",\"value\":\"Hold\"},"
	              "{\"entity\":\"grill\",\"trait\":\"over\",\"op\":\"within\",\"value\":0,\"value2\":15}]},"
	            "{\"op\":\"all\",\"conditions\":["
	              "{\"entity\":\"grill\",\"trait\":\"mode\",\"op\":\"is\",\"value\":\"Smoke\"},"
	              "{\"entity\":\"grill\",\"trait\":\"temp\",\"op\":\"between\",\"value\":180,\"value2\":230}]}]},"
	          "\"title\":\"up to temperature\",\"body\":\"The pit is at {grill_temp}.\","
	          "\"level\":\"normal\",\"sinks\":[\"app\"],\"cooldown_s\":600}");
	cJSON *st = status();                       /* Hold, set point 225, pit 227 */
	cJSON *pit = cJSON_GetArrayItem(cJSON_GetObjectItem(st, "probes"), 0);
	pf_rules_tick(st, 1000);
	TEST_ASSERT_EQUAL_INT(1, g_ncap);
	TEST_ASSERT_EQUAL_STRING("The pit is at 227\xC2\xB0""F.", g_cap[0].body);

	/* Smoke with no set point at all: the old rule measured the distance to zero and fired. */
	cJSON_ReplaceItemInObject(st, "mode", cJSON_CreateString("Smoke"));
	cJSON_ReplaceItemInObject(st, "setpoint", cJSON_CreateNumber(0));
	cJSON_ReplaceItemInObject(pit, "temp", cJSON_CreateNumber(120));
	g_ncap = 0;
	pf_rules_tick(st, 2000);
	TEST_ASSERT_EQUAL_INT_MESSAGE(0, g_ncap, "120 F in Smoke is not up to temperature");

	/* inside the range the P-mode actually holds */
	cJSON_ReplaceItemInObject(pit, "temp", cJSON_CreateNumber(205));
	pf_rules_tick(st, 3000);
	TEST_ASSERT_EQUAL_INT(1, g_ncap);
	TEST_ASSERT_EQUAL_STRING("The pit is at 205\xC2\xB0""F.", g_cap[0].body);

	/* and above it is not "up to temperature" either */
	cJSON_ReplaceItemInObject(pit, "temp", cJSON_CreateNumber(260));
	g_ncap = 0;
	pf_rules_tick(st, 4000);
	pf_rules_tick(st, 5000);
	TEST_ASSERT_EQUAL_INT(0, g_ncap);
	cJSON_Delete(st);
}

/* A probe with no target has no target, not a target of zero. Comparing against it used to be a
   comparison against 0, which made "reached its target" true for every probe nobody was watching
   -- including the pit probe, which never has one. */
static void test_an_unset_target_is_not_zero(void)
{
	only_rule("{\"id\":\"tgt\",\"enabled\":true,\"only_while_cooking\":true,\"for_s\":0,"
	          "\"select\":{\"domain\":\"probe\",\"role\":\"Primary\",\"match\":\"any\"},"
	          "\"when\":{\"op\":\"all\",\"conditions\":["
	            "{\"trait\":\"temp\",\"op\":\">=\",\"value\":0},"
	            "{\"trait\":\"temp\",\"op\":\">=\",\"value\":{\"trait\":\"target\"}}]},"
	          "\"title\":\"Grill reached {target}\",\"body\":\"\","
	          "\"level\":\"high\",\"sinks\":[\"app\"],\"cooldown_s\":600}");
	cJSON *st = status();
	pf_rules_tick(st, 1000);
	pf_rules_tick(st, 2000);
	TEST_ASSERT_EQUAL_INT_MESSAGE(0, g_ncap, "the pit probe has no target, so it cannot have reached one");
	cJSON_Delete(st);
}

/* A hopper sensor looks at a sloping pile through a tube: its reading wanders by a few per cent
   while the hopper only ever gets emptier. Sitting on its threshold it crossed back and forth and
   announced itself every time -- 18, then 21, then 13, then 21, four warnings for one emptying
   hopper. A deadband ends the report only once the reading has genuinely recovered. */
static void test_a_deadband_stops_a_wandering_reading_re_announcing(void)
{
	only_rule("{\"id\":\"hop\",\"enabled\":true,\"only_while_cooking\":true,\"for_s\":0,\"deadband\":5,"
	          "\"select\":{\"domain\":\"hopper\",\"match\":\"any\"},"
	          "\"when\":{\"op\":\"all\",\"conditions\":[{\"trait\":\"level\",\"op\":\"<\",\"value\":20}]},"
	          "\"title\":\"low\",\"body\":\"at {hopper}\",\"level\":\"normal\",\"sinks\":[\"app\"],\"cooldown_s\":0}");
	cJSON *st = status();
	const int walk[] = { 18, 21, 13, 21, 18, 22, 19 };
	double t = 1000;
	for (size_t i = 0; i < sizeof walk / sizeof walk[0]; i++) {
		cJSON_ReplaceItemInObject(st, "hopper_pct", cJSON_CreateNumber(walk[i]));
		pf_rules_tick(st, t); t += 60;
	}
	printf("wandering hopper announced %d time(s) over %zu readings\n", g_ncap, sizeof walk / sizeof walk[0]);
	TEST_ASSERT_EQUAL_INT_MESSAGE(1, g_ncap, "one emptying hopper is one warning");

	/* genuinely refilled, past the deadband: the next emptying is news again */
	cJSON_ReplaceItemInObject(st, "hopper_pct", cJSON_CreateNumber(60));
	pf_rules_tick(st, t); t += 60;
	cJSON_ReplaceItemInObject(st, "hopper_pct", cJSON_CreateNumber(15));
	pf_rules_tick(st, t);
	TEST_ASSERT_EQUAL_INT_MESSAGE(2, g_ncap, "after a real refill it should warn again");
	cJSON_Delete(st);
}

/* Without one, the same walk announces itself over and over -- which is what it used to do. */
static void test_without_a_deadband_it_still_chatters(void)
{
	only_rule("{\"id\":\"hop2\",\"enabled\":true,\"only_while_cooking\":true,\"for_s\":0,"
	          "\"select\":{\"domain\":\"hopper\",\"match\":\"any\"},"
	          "\"when\":{\"op\":\"all\",\"conditions\":[{\"trait\":\"level\",\"op\":\"<\",\"value\":20}]},"
	          "\"title\":\"low\",\"body\":\"\",\"level\":\"normal\",\"sinks\":[\"app\"],\"cooldown_s\":0}");
	cJSON *st = status();
	const int walk[] = { 18, 21, 13, 21, 18 };
	double t = 1000;
	for (size_t i = 0; i < sizeof walk / sizeof walk[0]; i++) {
		cJSON_ReplaceItemInObject(st, "hopper_pct", cJSON_CreateNumber(walk[i]));
		pf_rules_tick(st, t); t += 60;
	}
	printf("without a deadband: %d announcement(s)\n", g_ncap);
	TEST_ASSERT_TRUE_MESSAGE(g_ncap > 1, "this is the behaviour the deadband exists to stop");
	cJSON_Delete(st);
}

/* A grill nobody has named still has to read as something.
 *
 * globals.grill_name ships as an empty string rather than as an absent key, so the "PiFire"
 * default the substitution asked for never applied, and the built-in "Grill Reached Temp" rule
 * came out of every fresh install as " is up to temperature" -- leading space and all. */
static void test_an_unnamed_grill_is_called_something_in_a_message(void)
{
	char err[160];
	TEST_ASSERT_EQUAL_INT(0, pf_settings_patch("globals", "{\"grill_name\":\"\"}", err, sizeof err));
	cJSON *r = cJSON_Parse("{\"id\":\"g\",\"enabled\":true,\"select\":{\"domain\":\"grill\"},"
	                       "\"when\":{\"op\":\"all\",\"conditions\":[{\"trait\":\"mode\",\"op\":\"is\",\"value\":\"Hold\"}]},"
	                       "\"title\":\"{grill} is up to temperature\",\"body\":\"The pit is at {grill_temp}.\","
	                       "\"level\":\"normal\",\"sinks\":[\"app\"]}");
	cJSON *st = status();
	char title[160] = "", body[320] = "";
	int sel = 0, match = 0;
	pf_rules_preview(r, st, title, sizeof title, body, sizeof body, &sel, &match);
	TEST_ASSERT_EQUAL_STRING("The grill is up to temperature", title);

	/* and a grill that has been named uses its name */
	TEST_ASSERT_EQUAL_INT(0, pf_settings_patch("globals", "{\"grill_name\":\"Smokey\"}", err, sizeof err));
	pf_rules_preview(r, st, title, sizeof title, body, sizeof body, &sel, &match);
	TEST_ASSERT_EQUAL_STRING("Smokey is up to temperature", title);

	cJSON_Delete(st);
	cJSON_Delete(r);
}

/* A probe that reached its target flashes on the panel with the temperature it reads NOW: the
 * number moves while it flashes, rather than staying at what it read when the alert fired. */
static void test_a_probe_flash_shows_the_current_reading(void)
{
	pf_alarms_init();
	pf_alarms_raise("RULE_probe-target:BT1", "RULE_probe-target", "Probe Reached Target", PF_CRIT_HIGH, PF_SINK_APP, "t", "b");
	pf_alarms_flash_probe("RULE_probe-target:BT1", "BT1", "Probe 1", "Remove from Heat");
	pf_status st;
	memset(&st, 0, sizeof st);
	st.sensors.n = 1;
	snprintf(st.sensors.p[0].label, sizeof st.sensors.p[0].label, "BT1");
	snprintf(st.sensors.p[0].name, sizeof st.sensors.p[0].name, "Probe 1");
	st.sensors.p[0].valid = true;
	st.sensors.p[0].temp_c = 90;
	cJSON *j = pf_status_to_json(&st, PF_UNITS_F);
	TEST_ASSERT_EQUAL_STRING("Remove from Heat\nProbe 1 194\xC2\xB0", pf_json_str(j, "attention", ""));
	cJSON_Delete(j);
	st.sensors.p[0].temp_c = 95;
	j = pf_status_to_json(&st, PF_UNITS_F);
	TEST_ASSERT_EQUAL_STRING("Remove from Heat\nProbe 1 203\xC2\xB0", pf_json_str(j, "attention", ""));
	cJSON_Delete(j);
	st.sensors.p[0].valid = false;
	j = pf_status_to_json(&st, PF_UNITS_F);
	TEST_ASSERT_EQUAL_STRING_MESSAGE("Remove from Heat\nProbe 1", pf_json_str(j, "attention", ""), "no reading: the name alone");
	cJSON_Delete(j);
}

/* Running cold while the lid is open is the cook checking the meat. The stall rule neither fires
 * nor re-arms during the lid event; once the pit has recovered it is judged again. */
static void test_the_lid_holds_back_the_stall_rules(void)
{
	only_rule("{\"id\":\"cold\",\"enabled\":true,\"only_while_cooking\":true,"
	          "\"select\":{\"domain\":\"grill\",\"match\":\"any\"},"
	          "\"when\":{\"op\":\"all\",\"conditions\":[{\"entity\":\"grill\",\"trait\":\"over\",\"op\":\"<\",\"value\":-20}]},"
	          "\"title\":\"cold\",\"body\":\"\",\"level\":\"high\",\"sinks\":[\"app\"],\"cooldown_s\":0}");
	cJSON *st = status();
	cJSON_ReplaceItemInObject(st, "mode", cJSON_CreateString("Hold"));
	cJSON_ReplaceItemInObject(st, "setpoint", cJSON_CreateNumber(225));
	cJSON *p;
	cJSON_ArrayForEach(p, cJSON_GetObjectItem(st, "probes"))
		if (!strcmp(pf_json_str(p, "role", ""), "Primary")) cJSON_ReplaceItemInObject(p, "temp", cJSON_CreateNumber(180));
	cJSON_AddBoolToObject(st, "lid_event", true);
	for (int t = 0; t < 60; t++) pf_rules_tick(st, 1000 + t);
	TEST_ASSERT_EQUAL_INT_MESSAGE(0, g_ncap, "45 F cold with the lid open is not news");
	cJSON_ReplaceItemInObject(st, "lid_event", cJSON_CreateBool(false));
	pf_rules_tick(st, 1100);
	TEST_ASSERT_EQUAL_INT_MESSAGE(1, g_ncap, "still cold after the lid event is");
	cJSON_Delete(st);
}

/* The grill came back by itself and says why, and that the cook is going on. */
static void test_the_grill_says_it_restarted(void)
{
	only_rule("{\"id\":\"grill-restarted\",\"enabled\":true,\"only_while_cooking\":false,"
	          "\"select\":{\"domain\":\"system\",\"match\":\"any\"},"
	          "\"when\":{\"op\":\"all\",\"conditions\":[{\"entity\":\"system\",\"trait\":\"restarted\",\"op\":\"is_on\"}]},"
	          "\"title\":\"{grill} restarted\",\"body\":\"{restart_reason}{restart_resuming}\",\"level\":\"high\",\"sinks\":[\"app\"]}");
	cJSON *st = status();
	cJSON *r = cJSON_AddObjectToObject(st, "restarted");
	cJSON_AddBoolToObject(r, "active", true);
	cJSON_AddStringToObject(r, "reason", "Wi-Fi radio not responding");
	cJSON_AddStringToObject(r, "resuming", " · Cook resumed");
	pf_rules_tick(st, 1000);
	TEST_ASSERT_EQUAL_INT(1, g_ncap);
	TEST_ASSERT_EQUAL_STRING("Wi-Fi radio not responding · Cook resumed", g_cap[0].body);
	TEST_ASSERT_TRUE(strstr(g_cap[0].title, "restarted") != NULL);
	cJSON_Delete(st);
}

/* Startup hands over: the Heating rule says which mode and what it is heating to */
static void test_heating_after_startup(void)
{
	only_rule("{\"id\":\"grill-heating\",\"enabled\":true,\"only_while_cooking\":true,"
	          "\"select\":{\"domain\":\"grill\",\"match\":\"any\"},"
	          "\"when\":{\"op\":\"all\",\"conditions\":[{\"entity\":\"grill\",\"trait\":\"heating\",\"op\":\"is_on\"}]},"
	          "\"title\":\"{grill}: {mode}\",\"body\":\"{heating_to}\",\"level\":\"normal\",\"sinks\":[\"app\"]}");
	cJSON *st = status();
	cJSON_ReplaceItemInObject(st, "mode", cJSON_CreateString("Hold"));
	cJSON *h = cJSON_AddObjectToObject(st, "heating");
	cJSON_AddBoolToObject(h, "active", true);
	cJSON_AddStringToObject(h, "text", "Heating to 225°F");
	pf_rules_tick(st, 1000);
	TEST_ASSERT_EQUAL_INT(1, g_ncap);
	TEST_ASSERT_EQUAL_STRING("Heating to 225°F", g_cap[0].body);
	TEST_ASSERT_TRUE(strstr(g_cap[0].title, ": Hold") != NULL);
	pf_rules_tick(st, 1001);
	TEST_ASSERT_EQUAL_INT_MESSAGE(1, g_ncap, "once per handover");
	cJSON_Delete(st);
}

/* Explicit entity:"probe" must preserve strict inline per-probe reference isolation. */
static void test_explicit_probe_entity_preserves_inline_isolation(void)
{
	only_rule("{\"id\":\"iso\",\"enabled\":true,\"only_while_cooking\":true,"
	          "\"select\":{\"domain\":\"probe\",\"role\":\"Food\",\"link\":\"any\",\"match\":\"any\"},"
	          "\"when\":{\"op\":\"all\",\"conditions\":["
	            "{\"entity\":\"probe\",\"trait\":\"temp\",\"op\":\">=\",\"value\":{\"trait\":\"target\"}}]},"
	          "\"title\":\"{probe} hit target\",\"body\":\"{temp}\",\"level\":\"high\",\"sinks\":[\"app\"]}");
	cJSON *st = status();
	pf_rules_tick(st, 1000);
	TEST_ASSERT_EQUAL_INT(1, g_ncap);
	TEST_ASSERT_EQUAL_STRING("Probe 2 hit target", g_cap[0].title);
	cJSON_Delete(st);
}

/* Individual entity targeting: entity:"probe:BT1" targets BT1 directly even inside a grill-domain rule. */
static void test_individual_probe_entity_targeting(void)
{
	only_rule("{\"id\":\"ind\",\"enabled\":true,\"only_while_cooking\":true,"
	          "\"select\":{\"domain\":\"grill\",\"match\":\"any\"},"
	          "\"when\":{\"op\":\"all\",\"conditions\":["
	            "{\"entity\":\"probe:BT1\",\"trait\":\"battery\",\"op\":\"<\",\"value\":50}]},"
	          "\"title\":\"BT1 low\",\"body\":\"\",\"level\":\"info\",\"sinks\":[\"app\"]}");
	cJSON *st = status();
	pf_rules_tick(st, 1000);
	TEST_ASSERT_EQUAL_INT(1, g_ncap);
	TEST_ASSERT_EQUAL_STRING("BT1 low", g_cap[0].title);
	cJSON_Delete(st);
}

/* Multi-action automation chain: Notify -> Emergency Stop -> Run Fan for 300s -> Auto Fan Off. */
static void test_multi_action_automation_chain_and_delayed_fan_off(void)
{
	pf_cmdq_init();
	pf_cmd drain;
	while (pf_cmdq_pop(&drain)) {}
	only_rule("{\"id\":\"ovh\",\"enabled\":true,\"only_while_cooking\":true,"
	          "\"select\":{\"domain\":\"grill\",\"match\":\"any\"},"
	          "\"when\":{\"op\":\"all\",\"conditions\":[{\"entity\":\"grill\",\"trait\":\"temp\",\"op\":\">=\",\"value\":200}]},"
	          "\"actions\":["
	            "{\"type\":\"notify\",\"title\":\"Overheat!\",\"body\":\"Pit {grill_temp}\",\"level\":\"critical\",\"sinks\":[\"app\"]},"
	            "{\"type\":\"mode\",\"mode\":\"Stop\"},"
	            "{\"type\":\"output\",\"output\":\"fan\",\"state\":true,\"fan_pct\":100,\"duration_s\":300}"
	          "]}");
	cJSON *st = status();
	pf_rules_tick(st, 1000);
	TEST_ASSERT_EQUAL_INT(1, g_ncap);
	TEST_ASSERT_EQUAL_STRING("Overheat!", g_cap[0].title);

	bool saw_stop = false, saw_fan_on = false, saw_fan_off = false;
	pf_cmd c;
	while (pf_cmdq_pop(&c)) {
		if (c.type == PF_CMD_STOP) saw_stop = true;
		if (c.type == PF_CMD_MANUAL_OUTPUT && !strcmp(c.str, "fan") && c.flag) saw_fan_on = true;
		if (c.type == PF_CMD_MANUAL_OUTPUT && !strcmp(c.str, "fan") && !c.flag) saw_fan_off = true;
	}
	TEST_ASSERT_TRUE_MESSAGE(saw_stop, "expected Emergency Stop command");
	TEST_ASSERT_TRUE_MESSAGE(saw_fan_on, "expected Fan ON command");
	TEST_ASSERT_FALSE_MESSAGE(saw_fan_off, "fan should still be running before 300s");

	pf_rules_tick(st, 1301);
	while (pf_cmdq_pop(&c)) {
		if (c.type == PF_CMD_MANUAL_OUTPUT && !strcmp(c.str, "fan") && !c.flag) saw_fan_off = true;
	}
	TEST_ASSERT_TRUE_MESSAGE(saw_fan_off, "expected automatic Fan OFF after 300s");
	cJSON_Delete(st);
}

/* Transition events: probe disconnects, mode changed, new target, target cleared (never fires on boot). */
static void test_transition_events_disconnect_and_target(void)
{
	only_rule("{\"id\":\"disc\",\"enabled\":true,\"only_while_cooking\":true,"
	          "\"select\":{\"domain\":\"probe\",\"role\":\"Food\",\"link\":\"bluetooth\",\"match\":\"any\"},"
	          "\"when\":{\"op\":\"all\",\"conditions\":[{\"entity\":\"probe\",\"trait\":\"connected\",\"op\":\"disconnects\"}]},"
	          "\"title\":\"{probe} disconnected\",\"body\":\"\",\"level\":\"high\",\"sinks\":[\"app\"]}");
	cJSON *st = status();
	pf_rules_tick(st, 1000);
	TEST_ASSERT_EQUAL_INT_MESSAGE(0, g_ncap, "first tick only records baseline");
	/* Now disconnect BT1 (valid = false) */
	cJSON *p;
	cJSON_ArrayForEach(p, cJSON_GetObjectItem(st, "probes")) {
		if (!strcmp(pf_json_str(p, "name", ""), "BT1"))
			cJSON_ReplaceItemInObject(p, "valid", cJSON_CreateBool(false));
	}
	pf_rules_tick(st, 1001);
	TEST_ASSERT_EQUAL_INT_MESSAGE(1, g_ncap, "disconnect transition fired");
	TEST_ASSERT_EQUAL_STRING("BT1 disconnected", g_cap[0].title);
	cJSON_Delete(st);
}

/* Grill mode is Hold for 5 min -> switch to Shutdown; sensor ON -> Lid Open, OFF -> Cancel Lid Open. */
static void test_hold_timeout_and_lid_sensor_actions(void)
{
	pf_cmdq_init();
	pf_cmd drain;
	while (pf_cmdq_pop(&drain)) {}
	only_rule("{\"id\":\"h5\",\"enabled\":true,\"only_while_cooking\":true,"
	          "\"select\":{\"domain\":\"grill\",\"match\":\"any\"},"
	          "\"when\":{\"op\":\"all\",\"conditions\":[{\"entity\":\"grill\",\"trait\":\"mode\",\"op\":\"==\",\"value\":\"Hold\",\"for_s\":300}]},"
	          "\"actions\":[{\"type\":\"mode\",\"mode\":\"Shutdown\"}]}");
	cJSON *st = status();
	pf_rules_tick(st, 1000);
	TEST_ASSERT_FALSE(pf_cmdq_pop(&drain));
	pf_rules_tick(st, 1301);
	pf_cmd c;
	TEST_ASSERT_TRUE(pf_cmdq_pop(&c));
	TEST_ASSERT_EQUAL_INT(PF_CMD_MODE, c.type);
	TEST_ASSERT_EQUAL_INT(PF_MODE_SHUTDOWN, c.mode);

	/* Sensor ON -> Trigger Lid Open */
	only_rule("{\"id\":\"lidon\",\"enabled\":true,\"only_while_cooking\":true,"
	          "\"select\":{\"domain\":\"grill\",\"match\":\"any\"},"
	          "\"when\":{\"op\":\"all\",\"conditions\":[{\"entity\":\"sensor:lid\",\"trait\":\"state\",\"op\":\"is_on\"}]},"
	          "\"actions\":[{\"type\":\"lid\",\"state\":true}]}");
	cJSON *sens = cJSON_AddObjectToObject(st, "sensors");
	cJSON_AddBoolToObject(sens, "lid", true);
	pf_rules_tick(st, 2000);
	TEST_ASSERT_TRUE(pf_cmdq_pop(&c));
	TEST_ASSERT_EQUAL_INT(PF_CMD_LID_TOGGLE, c.type);
	TEST_ASSERT_EQUAL_INT(1, c.aux);
	cJSON_Delete(st);
}

/* Open-ended trigger condition re-arms an automation just like any other condition tree. */
static void test_open_ended_trigger_rearms_automation(void)
{
	only_rule("{\"id\":\"tr1\",\"enabled\":true,\"only_while_cooking\":true,"
	          "\"select\":{\"domain\":\"grill\",\"match\":\"any\"},"
	          "\"trigger\":{\"op\":\"all\",\"conditions\":[{\"entity\":\"grill\",\"trait\":\"setpoint\",\"op\":\"new_target\"}]},"
	          "\"when\":{\"op\":\"all\",\"conditions\":[{\"entity\":\"grill\",\"trait\":\"within\",\"op\":\"<=\",\"value\":15}]},"
	          "\"title\":\"At {setpoint}\",\"body\":\"\",\"level\":\"normal\",\"sinks\":[\"app\"],\"cooldown_s\":0}");
	cJSON *st = status();
	/* Pit is 225, setpoint is 225 -> fires once */
	pf_rules_tick(st, 1000);
	TEST_ASSERT_EQUAL_INT(1, g_ncap);
	pf_rules_tick(st, 1005);
	TEST_ASSERT_EQUAL_INT_MESSAGE(1, g_ncap, "stays quiet while armed=false");
	/* Setpoint changes to 230 (still within 15) -> open-ended trigger re-arms and fires again! */
	cJSON_ReplaceItemInObject(st, "setpoint", cJSON_CreateNumber(230));
	pf_rules_tick(st, 1010);
	TEST_ASSERT_EQUAL_INT_MESSAGE(2, g_ncap, "new_target trigger re-armed the automation");
	cJSON_Delete(st);
}

/* Home Assistant When (triggers[] OR) + And-If (when[] guard) + Then-Do (actions[]). */
static void test_ha_when_triggers_and_if_guards(void)
{
	pf_cmdq_init();
	pf_cmd drain;
	while (pf_cmdq_pop(&drain)) {}
	only_rule("{\"id\":\"ha1\",\"enabled\":true,\"only_while_cooking\":true,"
	          "\"select\":{\"domain\":\"grill\",\"match\":\"any\"},"
	          "\"triggers\":[{\"entity\":\"sensor:lid\",\"trait\":\"state\",\"op\":\"became_on\"}],"
	          "\"when\":{\"op\":\"all\",\"conditions\":[{\"entity\":\"grill\",\"trait\":\"mode\",\"op\":\"==\",\"value\":\"Hold\"}]},"
	          "\"actions\":[{\"type\":\"lid\",\"state\":true}]}");
	cJSON *st = status();
	cJSON *sens = cJSON_AddObjectToObject(st, "sensors");
	cJSON_AddBoolToObject(sens, "lid", false);
	/* First tick records baseline (lid=false), mode=Smoke -> must not fire */
	cJSON_ReplaceItemInObject(st, "mode", cJSON_CreateString("Smoke"));
	pf_rules_tick(st, 1000);
	cJSON_ReplaceItemInObject(sens, "lid", cJSON_CreateBool(true));
	pf_rules_tick(st, 1001);
	TEST_ASSERT_FALSE_MESSAGE(pf_cmdq_pop(&drain), "blocked by And-If guard (mode is Smoke, not Hold)");

	/* Reset lid to false, switch to Hold, then lid turns ON -> must fire Lid Open! */
	cJSON_ReplaceItemInObject(sens, "lid", cJSON_CreateBool(false));
	cJSON_ReplaceItemInObject(st, "mode", cJSON_CreateString("Hold"));
	pf_rules_tick(st, 1002);
	cJSON_ReplaceItemInObject(sens, "lid", cJSON_CreateBool(true));
	pf_rules_tick(st, 1003);
	pf_cmd c;
	TEST_ASSERT_TRUE_MESSAGE(pf_cmdq_pop(&c), "When trigger + And-If Hold guard fired Lid Open");
	TEST_ASSERT_EQUAL_INT(PF_CMD_LID_TOGGLE, c.type);
	TEST_ASSERT_EQUAL_INT(1, c.aux);
	cJSON_Delete(st);
}

int main(void)
{
	UNITY_BEGIN();
	RUN_TEST(test_class_rule_fires_per_probe);
	RUN_TEST(test_explicit_probe_entity_preserves_inline_isolation);
	RUN_TEST(test_individual_probe_entity_targeting);
	RUN_TEST(test_multi_action_automation_chain_and_delayed_fan_off);
	RUN_TEST(test_transition_events_disconnect_and_target);
	RUN_TEST(test_hold_timeout_and_lid_sensor_actions);
	RUN_TEST(test_open_ended_trigger_rearms_automation);
	RUN_TEST(test_ha_when_triggers_and_if_guards);
	RUN_TEST(test_heating_after_startup);
	RUN_TEST(test_selectors);
	RUN_TEST(test_hold_time);
	RUN_TEST(test_condition_groups);
	RUN_TEST(test_nested_groups_bind_or_tighter_than_and);
	RUN_TEST(test_is_one_of);
	RUN_TEST(test_an_empty_group_never_fires);
	RUN_TEST(test_eta_rule_and_tokens);
	RUN_TEST(test_only_while_cooking);
	RUN_TEST(test_tuning_events_are_their_own_category);
	RUN_TEST(test_grill_stability_rules);
	RUN_TEST(test_deviation_rules_are_quiet_during_a_measurement);
	RUN_TEST(test_hopper_rules);
	RUN_TEST(test_builtin_rules_and_catalogue);
	RUN_TEST(test_a_condition_ends_when_it_stops_being_true);
	RUN_TEST(test_acknowledgement_is_shared_and_respects_what_is_still_true);
	RUN_TEST(test_a_rule_that_stops_applying_retires_what_it_raised);
	RUN_TEST(test_retiring_clears_even_a_critical_alarm);
	RUN_TEST(test_a_chattering_condition_is_silenced);
	RUN_TEST(test_a_deadband_stops_a_wandering_reading_re_announcing);
	RUN_TEST(test_without_a_deadband_it_still_chatters);
	RUN_TEST(test_at_temperature_separates_hold_from_smoke);
	RUN_TEST(test_an_unset_target_is_not_zero);
	RUN_TEST(test_a_step_is_seen_coming);
	RUN_TEST(test_a_band_around_a_moving_reading);
	RUN_TEST(test_temperatures_follow_a_units_change);
	RUN_TEST(test_not_denies_what_is_inside_it);
	RUN_TEST(test_a_condition_can_carry_its_own_time);
	RUN_TEST(test_a_timed_condition_starts_over_when_it_lapses);
	RUN_TEST(test_an_unnamed_grill_is_called_something_in_a_message);
	RUN_TEST(test_a_probe_flash_shows_the_current_reading);
	RUN_TEST(test_the_lid_holds_back_the_stall_rules);
	RUN_TEST(test_the_grill_says_it_restarted);
	return UNITY_END();
}

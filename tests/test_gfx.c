/* Renders the TFT screens from canned status into PPM files so the layout can be inspected. */
#include "display/gfx.h"
#include "display/screens.h"
#include "unity.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void setUp(void) {}
void tearDown(void) {}

static const char *status_json =
"{\"units\":\"F\",\"mode\":\"Hold\",\"next_mode\":\"Hold\",\"setpoint\":225,\"mode_elapsed\":812,\"cook_elapsed\":5023,\"s_plus\":false,\"lid_open\":false,\"hopper_pct\":62,"
"\"outputs\":{\"power\":true,\"fan\":true,\"auger\":true,\"igniter\":false,\"fan_pct\":100},"
"\"cycle\":{\"u_raw\":0.41,\"u_applied\":0.41},\"timers\":{\"startup_duration\":240,\"shutdown_duration\":240,\"mode_remaining\":0,\"startup_exit_temp\":0,\"prime_amount\":0},"
"\"timer\":{\"running\":false,\"remaining\":0},\"coldstart\":{\"active\":false,\"reached\":false,\"remaining\":0},"
"\"safety\":{\"error_code\":\"\",\"error_msg\":\"\"},"
"\"net\":{\"ip\":\"10.0.0.5\",\"ssid\":\"Kitchen\",\"signal\":72,\"port\":80},"
"\"probes\":[{\"label\":\"Pit\",\"name\":\"Pit\",\"role\":\"Primary\",\"enabled\":true,\"valid\":true,\"temp\":227,\"target\":0},"
"{\"label\":\"Probe1\",\"name\":\"Probe 1\",\"role\":\"Food\",\"enabled\":true,\"valid\":true,\"temp\":164,\"target\":203,\"eta_s\":4920,\"device\":\"chefiq1\",\"wireless\":true,\"rssi\":-67,\"signal\":3,\"battery\":80,\"ambient\":221,\"ambient_label\":\"Chef1Amb\"},"
"{\"label\":\"Chef1Amb\",\"name\":\"Chef iQ 1 Ambient\",\"role\":\"Food\",\"enabled\":true,\"valid\":true,\"temp\":221,\"target\":0,\"wireless\":true,\"companion\":true},"
"{\"label\":\"Probe2\",\"name\":\"Probe 2\",\"role\":\"Food\",\"enabled\":true,\"valid\":true,\"temp\":195,\"target\":195},"
"{\"label\":\"Probe3\",\"name\":\"Probe 3\",\"role\":\"Food\",\"enabled\":true,\"valid\":false,\"temp\":null,\"target\":0}]}";

static void render_to(pf_gfx *g, cJSON *st, pf_ui_state *ui, const char *name)
{
	char path[64];
	snprintf(path, sizeof path, "/tmp/pf_screen_%s.ppm", name);
	pf_screens_render(g, st, ui);
	TEST_ASSERT_EQUAL_INT(0, pf_gfx_write_ppm(g, path));
}

static void set_mode(cJSON *st, const char *mode, double remaining)
{
	cJSON_ReplaceItemInObject(st, "mode", cJSON_CreateString(mode));
	cJSON_ReplaceItemInObject(cJSON_GetObjectItem(st, "timers"), "mode_remaining", cJSON_CreateNumber(remaining));
}

/* A tuning run holds set points like any cook, so the banner must say what it is really doing and
 * what it is aiming at, rather than reading Hold while the pit swings either side of target. */
static void test_banner_names_a_tuning_run(void)
{
	pf_gfx g;
	TEST_ASSERT_EQUAL_INT(0, pf_gfx_init(&g, 320, 240));
	pf_gfx_set_theme(&g, "dark");
	cJSON *st = cJSON_Parse(status_json);
	pf_ui_state ui = { 0 };
	set_mode(st, "Hold", 0);
	cJSON *at = cJSON_GetObjectItem(st, "autotune");
	if (!at) { at = cJSON_AddObjectToObject(st, "autotune"); cJSON_AddBoolToObject(at, "active", true); }
	else cJSON_ReplaceItemInObject(at, "active", cJSON_CreateTrue());
	render_to(&g, st, &ui, "tuning");
	/* the banner strip must differ from the plain Hold banner: same mode, different thing happening */
	unsigned tuned = 0;
	for (int x = 0; x < 320; x++) tuned = tuned * 31u + g.px[8 * g.w + x];
	cJSON_ReplaceItemInObject(at, "active", cJSON_CreateFalse());
	render_to(&g, st, &ui, "hold_plain");
	unsigned plain = 0;
	for (int x = 0; x < 320; x++) plain = plain * 31u + g.px[8 * g.w + x];
	TEST_ASSERT_TRUE_MESSAGE(tuned != plain, "a tuning run must not look like an ordinary hold");
	cJSON_Delete(st);
	pf_gfx_free(&g);
}

static void test_render_screens(void)
{
	pf_gfx g;
	TEST_ASSERT_EQUAL_INT(0, pf_gfx_init(&g, 320, 240));
	g.vw = 320 - 16;   /* default right margin */
	cJSON *st = cJSON_Parse(status_json);
	TEST_ASSERT_NOT_NULL(st);
	pf_ui_state ui = { 0 };
	render_to(&g, st, &ui, "hold3");
	ui.tick = 8;
	render_to(&g, st, &ui, "hold3_bat");
	ui.tick = 0;
	/* flash phases: probe 1 pushed 6 F over target (orange), probe 3 12 F over (red), probe 2 done (green) */
	cJSON *pr = cJSON_GetObjectItem(st, "probes");
	cJSON_ReplaceItemInObject(cJSON_GetArrayItem(pr, 1), "temp", cJSON_CreateNumber(209));
	cJSON_ReplaceItemInObject(cJSON_GetArrayItem(pr, 4), "temp", cJSON_CreateNumber(172));
	cJSON_ReplaceItemInObject(cJSON_GetArrayItem(pr, 4), "target", cJSON_CreateNumber(160));
	render_to(&g, st, &ui, "flash_on");
	ui.blink = true;
	render_to(&g, st, &ui, "flash_off");
	ui.blink = false;
	cJSON_ReplaceItemInObject(cJSON_GetArrayItem(pr, 1), "temp", cJSON_CreateNumber(164));
	cJSON_ReplaceItemInObject(cJSON_GetArrayItem(pr, 4), "temp", cJSON_CreateNull());
	cJSON_ReplaceItemInObject(cJSON_GetArrayItem(pr, 4), "target", cJSON_CreateNumber(0));

	/* the active menu, and the screens it leads to */
	pf_nav_push(&ui, PF_SCR_LIST, PF_LIST_ROOT);
	pf_nav_top(&ui)->index = 1;
	render_to(&g, st, &ui, "menu_active");
	pf_nav_reset(&ui);
	pf_nav_push(&ui, PF_SCR_LIST, PF_LIST_PROBE);
	render_to(&g, st, &ui, "menu_probe");
	pf_nav_reset(&ui);
	pf_nav_push(&ui, PF_SCR_NETINFO, 0);
	render_to(&g, st, &ui, "netinfo");
	pf_nav_reset(&ui);
	ui.temp_value = 250; ui.temp_focus = 1;
	snprintf(ui.temp_title, sizeof ui.temp_title, "%s", "STARTUP TO HOLD");
	snprintf(ui.temp_button, sizeof ui.temp_button, "%s", "Startup");
	pf_nav_push(&ui, PF_SCR_TEMP, 0);
	render_to(&g, st, &ui, "tempsel");
	ui.temp_focus = 0; ui.temp_editing = true; ui.blink = true;
	render_to(&g, st, &ui, "tempsel_edit");
	ui.temp_editing = false; ui.blink = false;
	pf_nav_reset(&ui);
	snprintf(ui.confirm_text, sizeof ui.confirm_text, "%s", "Emergency Stop?");
	snprintf(ui.confirm_yes, sizeof ui.confirm_yes, "%s", "Stop");
	ui.confirm_danger = true; ui.confirm_focus = 1;
	pf_nav_push(&ui, PF_SCR_CONFIRM, 0);
	render_to(&g, st, &ui, "confirm");
	pf_nav_reset(&ui);
	ui.manual_focus = 1;
	pf_nav_push(&ui, PF_SCR_MANUAL, 0);
	render_to(&g, st, &ui, "manual");
	pf_nav_reset(&ui);
	pf_nav_push(&ui, PF_SCR_LIST, PF_LIST_BT);
	render_to(&g, st, &ui, "menu_bt");
	pf_nav_reset(&ui);
	snprintf(ui.bt_label, sizeof ui.bt_label, "%s", "Chef iQ");
	ui.bt_n = 2;
	snprintf(ui.bt[0].name, sizeof ui.bt[0].name, "%s", "CQ60");
	ui.bt[0].bars = 3;
	snprintf(ui.bt[1].name, sizeof ui.bt[1].name, "%s", "CQ60");
	ui.bt[1].bars = 1;
	pf_nav_push(&ui, PF_SCR_BTSCAN, 0);
	render_to(&g, st, &ui, "btscan");
	pf_nav_reset(&ui);

	set_mode(st, "Startup", 187);
	render_to(&g, st, &ui, "startup3");
	/* fewer food probes: drop the last entries */
	cJSON *probes = cJSON_GetObjectItem(st, "probes");
	cJSON_DeleteItemFromArray(probes, 4);
	set_mode(st, "Smoke", 0);
	cJSON_ReplaceItemInObject(st, "s_plus", cJSON_CreateTrue());
	render_to(&g, st, &ui, "smoke2");
	cJSON_DeleteItemFromArray(probes, 3);
	set_mode(st, "Shutdown", 221);
	render_to(&g, st, &ui, "shutdown1");
	cJSON_DeleteItemFromArray(probes, 2);
	cJSON_DeleteItemFromArray(probes, 1);
	set_mode(st, "Stop", 0);
	pf_nav_push(&ui, PF_SCR_LIST, PF_LIST_ROOT);
	render_to(&g, st, &ui, "menu_stopped");
	pf_nav_reset(&ui);
	set_mode(st, "Hold", 0);
	pf_gfx_set_theme(&g, "light");
	render_to(&g, st, &ui, "hold0_light");
	pf_gfx_free(&g);
	/* portrait, three probes again */
	cJSON_Delete(st);
	st = cJSON_Parse(status_json);
	TEST_ASSERT_EQUAL_INT(0, pf_gfx_init(&g, 240, 320));
	g.vw = 240 - 16;
	render_to(&g, st, &ui, "portrait");
	cJSON_Delete(st);
	pf_gfx_free(&g);
}

/* the menus name modes and actions, and their shape follows the running mode */
static void test_menus_by_mode(void)
{
	pf_menu_item items[PF_MENU_MAX];
	pf_ui_state ui = { 0 };
	pf_nav_push(&ui, PF_SCR_LIST, PF_LIST_ROOT);

	/* Clean top-level menu: most likely choices first, secondary items under More */
	cJSON *st = cJSON_Parse("{\"mode\":\"Stop\"}");
	int n = pf_menu_build(st, &ui, items, PF_MENU_MAX);
	TEST_ASSERT_EQUAL_INT(5, n);
	TEST_ASSERT_EQUAL_STRING("Start Grill", items[0].label);
	TEST_ASSERT_EQUAL_STRING("Monitor", items[1].label);
	TEST_ASSERT_EQUAL_INT(PF_ACT_MONITOR, items[1].act);
	TEST_ASSERT_EQUAL_STRING("Set Probe Target", items[2].label);
	TEST_ASSERT_EQUAL_STRING("More", items[3].label);
	TEST_ASSERT_EQUAL_STRING("Back", items[4].label);
	pf_nav_push(&ui, PF_SCR_LIST, PF_LIST_MORE);
	n = pf_menu_build(st, &ui, items, PF_MENU_MAX);
	TEST_ASSERT_EQUAL_INT(5, n);
	TEST_ASSERT_EQUAL_STRING("Bluetooth Probes", items[0].label);
	TEST_ASSERT_EQUAL_STRING("Wi-Fi / Network", items[1].label);
	TEST_ASSERT_EQUAL_STRING("Settings", items[2].label);
	TEST_ASSERT_EQUAL_STRING("Power", items[3].label);
	TEST_ASSERT_EQUAL_STRING("Back", items[4].label);
	pf_nav_pop(&ui);
	cJSON_Delete(st);

	/* Active Hold menu: Change Pit Temp, Set Probe Target, Finish Cook, Change Mode, Emergency Stop, More, Back */
	st = cJSON_Parse("{\"mode\":\"Hold\",\"setpoint\":225,\"units\":\"F\"}");
	n = pf_menu_build(st, &ui, items, PF_MENU_MAX);
	TEST_ASSERT_EQUAL_INT(7, n);
	TEST_ASSERT_EQUAL_STRING("Change Pit Temp", items[0].label);
	TEST_ASSERT_EQUAL_STRING("Set Probe Target", items[1].label);
	TEST_ASSERT_EQUAL_STRING("Finish Cook", items[2].label);
	TEST_ASSERT_FALSE(items[2].danger);
	TEST_ASSERT_EQUAL_INT(PF_ICON_FLAG, items[2].icon);
	TEST_ASSERT_EQUAL_STRING("Change Mode", items[3].label);
	TEST_ASSERT_EQUAL_STRING("Emergency Stop", items[4].label);
	TEST_ASSERT_TRUE(items[4].danger);
	TEST_ASSERT_EQUAL_STRING("More", items[5].label);
	TEST_ASSERT_EQUAL_STRING("Back", items[6].label);
	pf_nav_push(&ui, PF_SCR_LIST, PF_LIST_MORE);
	n = pf_menu_build(st, &ui, items, PF_MENU_MAX);
	TEST_ASSERT_EQUAL_STRING("Timer", items[0].label);
	TEST_ASSERT_EQUAL_STRING("Bluetooth Probes", items[1].label);
	TEST_ASSERT_EQUAL_STRING("Wi-Fi / Network", items[2].label);
	TEST_ASSERT_EQUAL_STRING("Settings", items[3].label);
	TEST_ASSERT_EQUAL_STRING("Back", items[4].label);
	pf_nav_pop(&ui);
	pf_nav_push(&ui, PF_SCR_LIST, PF_LIST_STOP);
	n = pf_menu_build(st, &ui, items, PF_MENU_MAX);
	TEST_ASSERT_EQUAL_INT(3, n);
	TEST_ASSERT_EQUAL_STRING("Shutdown", items[0].label);
	TEST_ASSERT_EQUAL_INT(PF_ICON_FLAG, items[0].icon);
	TEST_ASSERT_EQUAL_STRING("Emergency Stop", items[1].label);
	TEST_ASSERT_TRUE(items[1].danger);
	pf_nav_pop(&ui);
	cJSON_Delete(st);
	st = cJSON_Parse("{\"mode\":\"Smoke\",\"timer\":{\"running\":true}}");
	n = pf_menu_build(st, &ui, items, PF_MENU_MAX);
	TEST_ASSERT_EQUAL_INT(7, n);
	TEST_ASSERT_EQUAL_STRING("Change P-Mode", items[0].label);
	TEST_ASSERT_EQUAL_INT(PF_ACT_PMODE, items[0].act);
	TEST_ASSERT_EQUAL_STRING("Set Probe Target", items[1].label);
	TEST_ASSERT_EQUAL_STRING("Finish Cook", items[2].label);
	TEST_ASSERT_EQUAL_STRING("Change Mode", items[3].label);
	TEST_ASSERT_EQUAL_STRING("Emergency Stop", items[4].label);
	TEST_ASSERT_EQUAL_STRING("More", items[5].label);
	TEST_ASSERT_EQUAL_STRING("Back", items[6].label);
	pf_nav_push(&ui, PF_SCR_LIST, PF_LIST_MORE);
	n = pf_menu_build(st, &ui, items, PF_MENU_MAX);
	TEST_ASSERT_EQUAL_STRING("Cancel Timer", items[0].label);
	pf_nav_pop(&ui);
	cJSON_Delete(st);

	st = cJSON_Parse("{\"mode\":\"Monitor\"}");
	n = pf_menu_build(st, &ui, items, PF_MENU_MAX);
	TEST_ASSERT_EQUAL_STRING("Control Outputs", items[0].label);
	TEST_ASSERT_EQUAL_STRING("Start Cook", items[1].label);
	TEST_ASSERT_EQUAL_STRING("Change Mode", items[2].label);
	TEST_ASSERT_EQUAL_STRING("Set Probe Target", items[3].label);
	TEST_ASSERT_EQUAL_STRING("More", items[4].label);
	cJSON_Delete(st);

	/* with a recipe running the menu is the recipe's: continue or skip, back, leave, finish, estop, more, back */
	st = cJSON_Parse("{\"mode\":\"Hold\",\"recipe\":{\"active\":true,\"waiting\":false,\"step\":1,\"nsteps\":5}}");
	n = pf_menu_build(st, &ui, items, PF_MENU_MAX);
	TEST_ASSERT_EQUAL_INT(7, n);
	TEST_ASSERT_EQUAL_STRING("Skip Forward", items[0].label);
	TEST_ASSERT_EQUAL_STRING("Skip Back", items[1].label);
	TEST_ASSERT_EQUAL_STRING("Exit Recipe", items[2].label);
	TEST_ASSERT_EQUAL_STRING("Finish Cook", items[3].label);
	TEST_ASSERT_EQUAL_STRING("Emergency Stop", items[4].label);
	TEST_ASSERT_EQUAL_STRING("More", items[5].label);
	TEST_ASSERT_EQUAL_STRING("Back", items[6].label);
	cJSON_Delete(st);
	st = cJSON_Parse("{\"mode\":\"Hold\",\"recipe\":{\"active\":true,\"waiting\":true,\"step\":1,\"nsteps\":5}}");
	n = pf_menu_build(st, &ui, items, PF_MENU_MAX);
	TEST_ASSERT_EQUAL_STRING("Continue", items[0].label);
	TEST_ASSERT_EQUAL_INT(PF_ACT_RECIPE_NEXT, items[0].act);
	cJSON_Delete(st);

	/* the Bluetooth submenu only offers Edit and Delete once something is paired */
	pf_nav_reset(&ui);
	pf_nav_push(&ui, PF_SCR_LIST, PF_LIST_BT);
	st = cJSON_Parse("{\"mode\":\"Hold\",\"probes\":[]}");
	n = pf_menu_build(st, &ui, items, PF_MENU_MAX);
	TEST_ASSERT_EQUAL_INT(2, n);
	TEST_ASSERT_EQUAL_STRING("Connect", items[0].label);
	cJSON_Delete(st);
	st = cJSON_Parse("{\"mode\":\"Hold\",\"probes\":[{\"label\":\"BT1\",\"name\":\"BT1\",\"role\":\"Food\","
	                 "\"enabled\":true,\"wireless\":true,\"device\":\"chefiq1\"}]}");
	n = pf_menu_build(st, &ui, items, PF_MENU_MAX);
	TEST_ASSERT_EQUAL_INT(4, n);
	TEST_ASSERT_EQUAL_STRING("Edit", items[1].label);
	TEST_ASSERT_EQUAL_STRING("Delete", items[2].label);
	/* the edit list shows each paired probe with its state */
	pf_nav_top(&ui)->list = PF_LIST_BTEDIT;
	n = pf_menu_build(st, &ui, items, PF_MENU_MAX);
	TEST_ASSERT_EQUAL_STRING("BT1", items[0].label);
	TEST_ASSERT_EQUAL_STRING("On", items[0].right);
	TEST_ASSERT_EQUAL_INT(PF_ACT_BT_TOGGLE, items[0].act);
	cJSON_Delete(st);

	/* the startup menu picks the mode startup runs into */
	pf_nav_reset(&ui);
	pf_nav_push(&ui, PF_SCR_LIST, PF_LIST_STARTUP);
	st = cJSON_Parse("{\"mode\":\"Stop\"}");
	n = pf_menu_build(st, &ui, items, PF_MENU_MAX);
	TEST_ASSERT_EQUAL_INT(3, n);
	TEST_ASSERT_EQUAL_INT(PF_ACT_STARTUP_HOLD, items[0].act);
	TEST_ASSERT_EQUAL_INT(PF_ACT_STARTUP_SMOKE, items[1].act);
	TEST_ASSERT_EQUAL_INT(PF_ACT_BACK, items[2].act);
	cJSON_Delete(st);
}

/* the stack unwinds one screen at a time, and a long press returns to the grill */
static void test_navigation_stack(void)
{
	pf_ui_state ui = { 0 };
	TEST_ASSERT_EQUAL_INT(PF_SCR_MAIN, pf_nav_screen(&ui));
	pf_nav_push(&ui, PF_SCR_LIST, PF_LIST_ROOT);
	pf_nav_push(&ui, PF_SCR_LIST, PF_LIST_STARTUP);
	pf_nav_push(&ui, PF_SCR_TEMP, 0);
	TEST_ASSERT_EQUAL_INT(PF_SCR_TEMP, pf_nav_screen(&ui));
	pf_nav_pop(&ui);
	TEST_ASSERT_EQUAL_INT(PF_LIST_STARTUP, pf_nav_top(&ui)->list);
	pf_nav_pop(&ui);
	TEST_ASSERT_EQUAL_INT(PF_LIST_ROOT, pf_nav_top(&ui)->list);
	pf_nav_reset(&ui);
	TEST_ASSERT_EQUAL_INT(PF_SCR_MAIN, pf_nav_screen(&ui));
	pf_nav_pop(&ui);   /* popping past the root is harmless */
	TEST_ASSERT_EQUAL_INT(PF_SCR_MAIN, pf_nav_screen(&ui));
}

static void test_text_metrics(void)
{
	int w1 = pf_gfx_text_width(PF_FONT_SEMIBOLD, 20, "225"), w2 = pf_gfx_text_width(PF_FONT_SEMIBOLD, 40, "225");
	TEST_ASSERT_TRUE(w1 > 20 && w2 > w1 * 1.8 && w2 < w1 * 2.2);
	pf_gfx g;
	pf_gfx_init(&g, 64, 32);
	pf_gfx_clear(&g, g.th.bg);
	pf_gfx_text(&g, PF_FONT_REGULAR, 20, 2, 2, "A", g.th.text);
	int lit = 0, partial = 0;
	for (int i = 0; i < 64 * 32; i++) { if (g.px[i] != g.px[64 * 32 - 1]) lit++; if (g.px[i] != g.px[64 * 32 - 1] && g.px[i] != 0xFFFF) partial++; }
	TEST_ASSERT_TRUE(lit > 30);
	TEST_ASSERT_TRUE(partial > 5);  /* anti-aliased edges */
	pf_gfx_free(&g);
}

/* The margins exist because a bezel hides the edge of the panel, which is something you can only
 * judge by looking at it, so they have to be reachable from the panel itself. */
/* Red means a fault. A Bluetooth probe at the far end of the garden is not a fault, and the
   Bluetooth rune is an identity mark -- "this probe is wireless" -- not a status light. Colouring
   it by signal strength painted it red whenever the signal was weak, which is the panel claiming
   something is wrong with a probe that is working perfectly well. */
static void test_a_weak_bluetooth_probe_is_not_an_error(void)
{
	pf_gfx g;
	TEST_ASSERT_EQUAL_INT(0, pf_gfx_init(&g, 320, 240));
	pf_gfx_set_theme(&g, "dark");
	pf_ui_state ui = { 0 };
	cJSON *st = cJSON_Parse(status_json);
	/* one wireless probe, barely in range, everything else healthy */
	cJSON *probes = cJSON_GetObjectItem(st, "probes");
	cJSON *bt = NULL;
	cJSON *it;
	cJSON_ArrayForEach(it, probes)
		if (cJSON_IsTrue(cJSON_GetObjectItem(it, "wireless")) && !cJSON_IsTrue(cJSON_GetObjectItem(it, "companion"))) { bt = it; break; }
	TEST_ASSERT_NOT_NULL(bt);
	cJSON_ReplaceItemInObject(bt, "signal", cJSON_CreateNumber(1));
	cJSON_ReplaceItemInObject(bt, "battery", cJSON_CreateNumber(80));
	cJSON_ReplaceItemInObject(st, "hopper_pct", cJSON_CreateNumber(80));
	set_mode(st, "Hold", 0);

	render_to(&g, st, &ui, "weak_bt");

	/* Nothing on this screen is faulted, so nothing on it should be drawing in the danger colour. */
	uint16_t danger = g.th.danger;
	int red = 0;
	for (int i = 0, n = g.w * g.h; i < n; i++)
		if (g.px[i] == (uint16_t)((danger << 8) | (danger >> 8))) red++;
	printf("weak bluetooth probe: %d pixels in the danger colour\n", red);
	TEST_ASSERT_EQUAL_INT_MESSAGE(0, red, "a weak signal is not a fault and must not be painted red");

	cJSON_Delete(st);
	pf_gfx_free(&g);
}

static void test_settings_menu_offers_the_margin_editor(void)
{
	pf_menu_item items[PF_MENU_MAX];
	pf_ui_state ui = { 0 };
	pf_nav_push(&ui, PF_SCR_LIST, PF_LIST_SETTINGS);
	cJSON *st = cJSON_Parse("{\"mode\":\"Stop\"}");
	int n = pf_menu_build(st, &ui, items, PF_MENU_MAX);
	TEST_ASSERT_EQUAL_INT(4, n);
	TEST_ASSERT_EQUAL_STRING("Screen Margins", items[0].label);
	TEST_ASSERT_EQUAL(PF_ACT_MARGINS, items[0].act);
	TEST_ASSERT_EQUAL_STRING("Theme", items[1].label);
	/* Whether the panel is wired RGB or BGR is a question about the thing in front of you, so it
	   is answered from the panel and shows its current answer beside it. */
	TEST_ASSERT_EQUAL_STRING("Colour Order", items[2].label);
	TEST_ASSERT_EQUAL(PF_ACT_COLOUR, items[2].act);
	TEST_ASSERT_EQUAL_STRING("RGB", items[2].right);
	TEST_ASSERT_EQUAL_STRING("Back", items[3].label);
	cJSON_Delete(st);

	/* the editor draws the drawable area, so a left or top margin has to move the picture, not
	 * merely shrink it: with an origin set, the corner pixel must be background */
	pf_gfx g;
	TEST_ASSERT_EQUAL_INT(0, pf_gfx_init(&g, 320, 240));
	pf_gfx_set_theme(&g, "dark");
	pf_gfx_clear(&g, g.th.bg);
	g.ox = 12; g.oy = 8; g.vw = 320 - 12 - 16; g.vh = 240 - 8;
	pf_gfx_rect(&g, 0, 0, g.vw, g.vh, g.th.accent);
	TEST_ASSERT_EQUAL_UINT16_MESSAGE(g.px[0], g.px[1], "the hidden edge must stay background");
	TEST_ASSERT_TRUE_MESSAGE(g.px[8 * g.w + 12] != g.px[0], "drawing must start inside the margin");
	pf_gfx_free(&g);
}

/* The big pit number is shrunk to fit its space, and digits are not all the same width, so sizing
 * from the digits actually on screen put the fit right at a boundary the next reading crossed: the
 * number visibly changed size going from 335 to 336 on a real panel. Every reading of the same
 * length has to measure the same. */
static void test_a_reading_measures_the_same_whatever_its_digits(void)
{
	for (int px = 40; px <= 120; px += 20) {
		int a = pf_gfx_number_width(PF_FONT_SEMIBOLD, px, "335");
		int b = pf_gfx_number_width(PF_FONT_SEMIBOLD, px, "336");
		TEST_ASSERT_EQUAL_INT_MESSAGE(a, b, "335 and 336 must measure the same");
		/* and it is a genuine upper bound on what any three digits really take */
		for (int v = 100; v <= 999; v += 7) {
			char t[8];
			snprintf(t, sizeof t, "%d", v);
			TEST_ASSERT_TRUE_MESSAGE(pf_gfx_text_width(PF_FONT_SEMIBOLD, px, t) <= a,
			                         "the reserved width must fit every reading of that length");
			TEST_ASSERT_EQUAL_INT(a, pf_gfx_number_width(PF_FONT_SEMIBOLD, px, t));
		}
	}
	/* the digits alone vary, which is what made this necessary */
	TEST_ASSERT_TRUE(pf_gfx_text_width(PF_FONT_SEMIBOLD, 100, "336") != pf_gfx_text_width(PF_FONT_SEMIBOLD, 100, "111"));
	/* non-digits are left alone, so a mode banner still measures as itself */
	TEST_ASSERT_EQUAL_INT(pf_gfx_text_width(PF_FONT_SEMIBOLD, 20, "HOLD"), pf_gfx_number_width(PF_FONT_SEMIBOLD, 20, "HOLD"));
}

/* The main screen picks things out: a turn of the knob rings the banner, the pit, the hopper or a
 * probe card, and a press acts on the ring. Rendered for the eye, and checked for the menus each
 * ring opens: the banner's modes, the hopper's two ends, a probe's meats and their doneness. */
static void test_main_screen_focus_and_its_menus(void)
{
	pf_gfx g;
	TEST_ASSERT_EQUAL_INT(0, pf_gfx_init(&g, 320, 240));
	pf_gfx_set_theme(&g, "dark");
	cJSON *st = cJSON_Parse(status_json);
	pf_ui_state ui = { 0 };
	pf_nav_reset(&ui);
	TEST_ASSERT_EQUAL_INT(PF_FOCUS_NONE, ui.main_focus);
	render_to(&g, st, &ui, "main_cards");
	/* from nothing, the first turn picks the pit; then it walks the ring */
	ui.main_focus = pf_main_focus_step(st, PF_FOCUS_NONE, +1);
	TEST_ASSERT_EQUAL_INT(PF_FOCUS_SETPOINT, ui.main_focus);
	render_to(&g, st, &ui, "focus_setpoint");
	ui.main_focus = pf_main_focus_step(st, ui.main_focus, -1);
	TEST_ASSERT_EQUAL_INT_MESSAGE(PF_FOCUS_MODE, ui.main_focus, "no timer running: its corner is skipped");
	render_to(&g, st, &ui, "focus_mode");
	ui.main_focus = pf_main_focus_step(st, PF_FOCUS_SETPOINT, +1);
	TEST_ASSERT_EQUAL_INT(PF_FOCUS_HOPPER, ui.main_focus);
	render_to(&g, st, &ui, "focus_hopper");
	ui.main_focus = pf_main_focus_step(st, ui.main_focus, +1);
	TEST_ASSERT_EQUAL_INT(PF_FOCUS_PROBE0, ui.main_focus);
	render_to(&g, st, &ui, "focus_probe");
	TEST_ASSERT_EQUAL_INT(1, pf_main_probe_index(st, 0));   /* Probe 1 is the second probe in the status */
	/* Main screen is a pure status readout: setting main_focus never highlights or alters pixels */
	set_mode(st, "Smoke", 0);
	ui.main_focus = PF_FOCUS_NONE;
	render_to(&g, st, &ui, "smoke_plain");
	uint16_t *plain = malloc(sizeof(uint16_t) * (size_t)g.w * (size_t)g.h);
	TEST_ASSERT_NOT_NULL(plain);
	memcpy(plain, g.px, sizeof(uint16_t) * (size_t)g.w * (size_t)g.h);
	ui.main_focus = PF_FOCUS_SETPOINT;
	render_to(&g, st, &ui, "focus_pmode");
	int changed = 0;
	for (int i = 0; i < g.w * g.h; i++) if (g.px[i] != plain[i]) changed++;
	free(plain);
	TEST_ASSERT_EQUAL_INT_MESSAGE(0, changed, "main screen must not highlight selectable widgets");
	/* the P-mode selector it opens */
	ui.main_focus = PF_FOCUS_NONE;
	ui.temp_kind = 2; ui.temp_value = 2; ui.temp_focus = 0; ui.temp_editing = true;
	snprintf(ui.temp_title, sizeof ui.temp_title, "%s", "P-MODE");
	snprintf(ui.temp_button, sizeof ui.temp_button, "%s", "Set");
	pf_nav_push(&ui, PF_SCR_TEMP, 0);
	render_to(&g, st, &ui, "pmode_select");
	pf_nav_reset(&ui);
	/* and the light theme, where the plate is the dark text colour with light words */
	pf_gfx_set_theme(&g, "light");
	ui.main_focus = PF_FOCUS_SETPOINT;
	render_to(&g, st, &ui, "focus_pmode_light");
	ui.main_focus = PF_FOCUS_PROBE0;
	render_to(&g, st, &ui, "focus_probe_light");
	ui.main_focus = PF_FOCUS_NONE;
	pf_gfx_set_theme(&g, "dark");
	ui.temp_kind = 0;
	set_mode(st, "Hold", 0);
	/* with a timer running, the banner's corner is a stop of its own, between the mode and the set point */
	cJSON *tm = cJSON_GetObjectItem(st, "timer");
	cJSON_ReplaceItemInObject(tm, "running", cJSON_CreateTrue()); cJSON_ReplaceItemInObject(tm, "remaining", cJSON_CreateNumber(754));
	ui.main_focus = pf_main_focus_step(st, PF_FOCUS_MODE, +1);
	TEST_ASSERT_EQUAL_INT(PF_FOCUS_TIMER, ui.main_focus);
	render_to(&g, st, &ui, "focus_timer");
	cJSON_ReplaceItemInObject(tm, "running", cJSON_CreateFalse());
	pf_nav_push(&ui, PF_SCR_LIST, PF_LIST_TIMER);
	{ pf_menu_item it[PF_MENU_MAX]; int k = pf_menu_build(st, &ui, it, PF_MENU_MAX); TEST_ASSERT_EQUAL_INT(3, k); TEST_ASSERT_EQUAL_STRING("Change Time", it[0].label); TEST_ASSERT_EQUAL_INT(PF_ICON_TIMER, it[0].icon); }
	pf_nav_pop(&ui);
	ui.main_focus = PF_FOCUS_NONE;
	/* the menus the rings open */
	pf_menu_item items[PF_MENU_MAX];
	pf_nav_push(&ui, PF_SCR_LIST, PF_LIST_MODE);
	int n = pf_menu_build(st, &ui, items, PF_MENU_MAX);
	TEST_ASSERT_EQUAL_STRING("Smoke Mode", items[0].label);
	TEST_ASSERT_EQUAL_STRING("Shutdown", items[1].label);
	TEST_ASSERT_EQUAL_STRING("Stop", items[2].label);
	TEST_ASSERT_TRUE(items[2].danger);
	TEST_ASSERT_EQUAL_INT(4, n);
	render_to(&g, st, &ui, "menu_mode");
	pf_nav_pop(&ui);
	pf_nav_push(&ui, PF_SCR_LIST, PF_LIST_MEAT);
	n = pf_menu_build(st, &ui, items, PF_MENU_MAX);
	TEST_ASSERT_EQUAL_INT(PF_MEAT_COUNT + 2, n);
	TEST_ASSERT_EQUAL_STRING("Custom", items[0].label);
	TEST_ASSERT_EQUAL_STRING("Beef", items[1].label);
	TEST_ASSERT_EQUAL_INT(PF_ICON_STEAK, items[1].icon);
	TEST_ASSERT_EQUAL_INT(PF_ICON_CHICKEN, items[5].icon);
	render_to(&g, st, &ui, "menu_meat");
	pf_nav_pop(&ui);
	ui.meat_idx = 0;
	pf_nav_push(&ui, PF_SCR_LIST, PF_LIST_DONE);
	n = pf_menu_build(st, &ui, items, PF_MENU_MAX);
	TEST_ASSERT_EQUAL_INT(6, n);
	TEST_ASSERT_EQUAL_STRING("Medium", items[2].label);
	TEST_ASSERT_EQUAL_STRING("145\xC2\xB0", items[2].right);   /* medium is 145, matching the web app */
	render_to(&g, st, &ui, "menu_done");
	pf_nav_pop(&ui);
	pf_nav_push(&ui, PF_SCR_LIST, PF_LIST_HOPPER);
	n = pf_menu_build(st, &ui, items, PF_MENU_MAX);
	TEST_ASSERT_EQUAL_INT(3, n);
	cJSON_Delete(st);
	pf_gfx_free(&g);
}

/* A timer running out or a probe arriving takes the whole screen: orange, with the word, in turn
 * with the interface. And a recipe shows its step in the banner. */
static void test_the_flash_and_the_recipe_banner(void)
{
	pf_gfx g;
	TEST_ASSERT_EQUAL_INT(0, pf_gfx_init(&g, 320, 240));
	pf_gfx_set_theme(&g, "dark");
	cJSON *st = cJSON_Parse(status_json);
	pf_ui_state ui = { 0 };
	pf_nav_reset(&ui);
	snprintf(ui.attention, sizeof ui.attention, "Flip\nProbe 1 165\xC2\xB0");
	ui.blink = true;
	render_to(&g, st, &ui, "flash_on");
	/* the buffer holds pixels byte-swapped for the panel's SPI order */
	uint16_t accent_px = (uint16_t)((g.th.accent << 8) | (g.th.accent >> 8));
	TEST_ASSERT_EQUAL_UINT16_MESSAGE(accent_px, g.px[4 * g.w + 4], "the flash frame is the accent, corner to corner");
	ui.blink = false;
	render_to(&g, st, &ui, "flash_off");
	TEST_ASSERT_TRUE_MESSAGE(g.px[4 * g.w + 4] != accent_px, "the other frame is the interface");
	ui.attention[0] = 0;
	cJSON *rc = cJSON_AddObjectToObject(st, "recipe");
	cJSON_AddBoolToObject(rc, "active", true); cJSON_AddNumberToObject(rc, "step", 1); cJSON_AddNumberToObject(rc, "nsteps", 5); cJSON_AddBoolToObject(rc, "waiting", true);
	render_to(&g, st, &ui, "recipe_banner");
	cJSON *tm = cJSON_GetObjectItem(st, "timer");
	cJSON_ReplaceItemInObject(tm, "running", cJSON_CreateTrue()); cJSON_ReplaceItemInObject(tm, "remaining", cJSON_CreateNumber(754));
	render_to(&g, st, &ui, "timer_running");
	ui.temp_kind = 1; ui.temp_value = 30; ui.temp_editing = true; snprintf(ui.temp_title, sizeof ui.temp_title, "TIMER"); snprintf(ui.temp_button, sizeof ui.temp_button, "Start");
	pf_nav_push(&ui, PF_SCR_TEMP, 0);
	render_to(&g, st, &ui, "timer_select");
	cJSON_Delete(st);
	pf_gfx_free(&g);
}

/* The start-up screen: the name and version on the left, how to reach it under them, a QR code
 * for the web app on the right. */
static void test_the_splash(void)
{
	pf_gfx g;
	TEST_ASSERT_EQUAL_INT(0, pf_gfx_init(&g, 320, 240));
	pf_gfx_set_theme(&g, "dark");
	cJSON *st = cJSON_Parse("{\"mode\":\"Stop\",\"net\":{\"ip\":\"192.168.4.13\",\"ssid\":\"HomeWiFi\",\"port\":80,\"signal\":70}}");
	pf_ui_state ui;
	memset(&ui, 0, sizeof ui);
	ui.splash = true;
	render_to(&g, st, &ui, "splash");
	/* the QR's quiet zone is white, on the right half */
	TEST_ASSERT_EQUAL_UINT16(0xFFFF, g.px[120 * g.w + 120]);
	cJSON_Delete(st);
	pf_gfx_free(&g);
}

static void test_probes_stay_in_natural_order(void)
{
	cJSON *st = cJSON_Parse("{\"mode\":\"Hold\",\"units\":\"F\",\"probes\":["
		"{\"label\":\"Pit\",\"name\":\"Pit\",\"role\":\"Primary\",\"enabled\":true},"
		"{\"label\":\"P10\",\"name\":\"P10\",\"role\":\"Food\",\"enabled\":true,\"home\":true},"
		"{\"label\":\"P2\",\"name\":\"P2\",\"role\":\"Food\",\"enabled\":true,\"home\":true},"
		"{\"label\":\"P1\",\"name\":\"P1\",\"role\":\"Food\",\"enabled\":true,\"home\":true}"
	"]}");
	TEST_ASSERT_NOT_NULL(st);
	/* Status indices: 0=Pit, 1=P10, 2=P2, 3=P1 -> sorted cards must be P1(3), P2(2), P10(1) */
	TEST_ASSERT_EQUAL_INT(3, pf_main_probe_index(st, 0));
	TEST_ASSERT_EQUAL_INT(2, pf_main_probe_index(st, 1));
	TEST_ASSERT_EQUAL_INT(1, pf_main_probe_index(st, 2));
	pf_ui_state ui = { 0 };
	pf_nav_push(&ui, PF_SCR_LIST, PF_LIST_PROBE);
	pf_menu_item items[PF_MENU_MAX];
	int n = pf_menu_build(st, &ui, items, PF_MENU_MAX);
	TEST_ASSERT_EQUAL_INT(4, n);
	TEST_ASSERT_EQUAL_STRING("P1", items[0].label);
	TEST_ASSERT_EQUAL_STRING("P2", items[1].label);
	TEST_ASSERT_EQUAL_STRING("P10", items[2].label);
	cJSON_Delete(st);
}

static void test_pit_osc_and_vertical_centering(void)
{
	pf_gfx g;
	TEST_ASSERT_EQUAL_INT(0, pf_gfx_init(&g, 320, 240));
	pf_gfx_set_theme(&g, "dark");
	cJSON *st = cJSON_Parse(status_json);
	TEST_ASSERT_NOT_NULL(st);
	cJSON *osc = cJSON_AddObjectToObject(st, "pit_osc");
	cJSON_AddBoolToObject(osc, "valid", true);
	cJSON_AddNumberToObject(osc, "plus", 4);
	cJSON_AddNumberToObject(osc, "minus", 3);
	cJSON_AddNumberToObject(osc, "cycles", 5);
	pf_ui_state ui = { 0 };
	render_to(&g, st, &ui, "pit_osc");
	/* Verify white pixels appear in top-left (-3) and top-right (+4) of pit box (0..211, 32..152) */
	int tl = 0, tr = 0;
	for (int y = 34; y < 54; y++) {
		for (int x = 4; x < 48; x++) if (g.px[y * g.w + x] == g.th.text) tl++;
		for (int x = 164; x < 210; x++) if (g.px[y * g.w + x] == g.th.text) tr++;
	}
	TEST_ASSERT_TRUE_MESSAGE(tl > 10, "expected white -deg text in top-left of pit box");
	TEST_ASSERT_TRUE_MESSAGE(tr > 10, "expected white +deg text in top-right of pit box");
	cJSON_Delete(st);
	pf_gfx_free(&g);
}

int main(void)
{
	UNITY_BEGIN();
	RUN_TEST(test_render_screens);
	RUN_TEST(test_banner_names_a_tuning_run);
	RUN_TEST(test_a_reading_measures_the_same_whatever_its_digits);
	RUN_TEST(test_menus_by_mode);
	RUN_TEST(test_a_weak_bluetooth_probe_is_not_an_error);
	RUN_TEST(test_settings_menu_offers_the_margin_editor);
	RUN_TEST(test_navigation_stack);
	RUN_TEST(test_text_metrics);
	RUN_TEST(test_main_screen_focus_and_its_menus);
	RUN_TEST(test_the_flash_and_the_recipe_banner);
	RUN_TEST(test_the_splash);
	RUN_TEST(test_probes_stay_in_natural_order);
	RUN_TEST(test_pit_osc_and_vertical_centering);
	return UNITY_END();
}

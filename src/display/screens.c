/* TFT screens, industrial-HMI style: a filled mode banner, big filled status tiles for fan / auger /
 * igniter, the pit temperature large with the set point and the error next to it, food probes below.
 * Everything is bold and high-contrast; nothing is decorative. */
#include "display/screens.h"
#include "display/qr.h"
#include "core/settings.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

#define R PF_FONT_REGULAR
#define B PF_FONT_SEMIBOLD
#define DEG "\xC2\xB0"

static void fmt_temp(char *out, size_t n, const cJSON *v)
{
	if (cJSON_IsNumber(v)) snprintf(out, n, "%.0f", v->valuedouble); else snprintf(out, n, "--");
}

static void fmt_clock(char *out, size_t n, double secs)
{
	int s = (int)fmax(0, secs + 0.5);
	if (s >= 3600) snprintf(out, n, "%d:%02d:%02d", s / 3600, (s / 60) % 60, s % 60);
	else snprintf(out, n, "%d:%02d", s / 60, s % 60);
}

static void upper(char *s) { for (; *s; s++) if (*s >= 'a' && *s <= 'z') *s -= 32; }

/* Black or white, chosen by how bright the fill actually is rather than by naming the colours that
 * happen to take white today. A hand-kept list goes stale the moment a theme or a tile colour
 * changes, and outdoors the wrong choice is not merely ugly: white on amber in direct sun washes
 * out to nothing. Pure black and pure white are picked deliberately -- this panel is read at arm's
 * length in sunlight, and that is where the contrast has to come from. */
static uint16_t on_fill_text(const pf_gfx *g, uint16_t fill)
{
	(void)g;
	int r = (fill >> 11) & 0x1F, gg = (fill >> 5) & 0x3F, b = fill & 0x1F;
	int lum = (54 * (r << 3) + 183 * (gg << 2) + 19 * (b << 3)) >> 8;   /* Rec. 601 on 0..255 */
	return lum > 140 ? PF_RGB(0, 0, 0) : PF_RGB(255, 255, 255);
}

static bool is_timed(const char *mode)
{
	return !strcmp(mode, "Startup") || !strcmp(mode, "Relight") || !strcmp(mode, "Shutdown") || !strcmp(mode, "Prime");
}

/* --------------------------------------------------------------- navigation */

const pf_bt_kind PF_BT_KINDS[] = {
	{ "chefiq", "Chef iQ" }, { "meater", "MEATER" }, { "ibbq", "Inkbird / iBBQ" },
};
const int PF_BT_KIND_COUNT = (int)(sizeof PF_BT_KINDS / sizeof PF_BT_KINDS[0]);

void pf_nav_reset(pf_ui_state *ui) { ui->depth = 0; ui->main_focus = PF_FOCUS_NONE; }

void pf_nav_push(pf_ui_state *ui, pf_screen screen, int list)
{
	if (ui->depth >= PF_NAV_MAX) ui->depth = PF_NAV_MAX - 1;
	ui->stack[ui->depth].screen = screen;
	ui->stack[ui->depth].list = list;
	ui->stack[ui->depth].index = 0;
	ui->depth++;
}

void pf_nav_pop(pf_ui_state *ui) { if (ui->depth > 0) ui->depth--; }

pf_screen pf_nav_screen(const pf_ui_state *ui)
{
	return ui->depth > 0 ? ui->stack[ui->depth - 1].screen : PF_SCR_MAIN;
}

pf_nav *pf_nav_top(pf_ui_state *ui) { return ui->depth > 0 ? &ui->stack[ui->depth - 1] : NULL; }

/* --------------------------------------------------------------- menus */

/* The Bluetooth probes that are paired, one row per physical probe (its ambient sibling rides
 * along). Built from the status so the panel needs no settings access to show the list. */
int pf_bt_devices(const cJSON *status, pf_bt_device *out, int max)
{
	int n = 0;
	const cJSON *p;
	cJSON_ArrayForEach(p, cJSON_GetObjectItem((cJSON *)status, "probes")) {
		if (n >= max) break;
		if (!pf_json_bool((cJSON *)p, "wireless", false)) continue;
		if (pf_json_bool((cJSON *)p, "companion", false)) continue;
		const char *dev = pf_json_str((cJSON *)p, "device", "");
		if (!dev[0]) continue;
		bool seen = false;
		for (int i = 0; i < n; i++) if (!strcmp(out[i].device, dev)) seen = true;
		if (seen) continue;
		snprintf(out[n].device, sizeof out[n].device, "%s", dev);
		snprintf(out[n].name, sizeof out[n].name, "%s", pf_json_str((cJSON *)p, "name", dev));
		out[n].enabled = pf_json_bool((cJSON *)p, "enabled", true);
		n++;
	}
	return n;
}

/* the same table the phone's picker offers: doneness, dynamic carryover indicator, default thickness (mm), step alerts */
static const pf_doneness D_BEEF[] = {
	{ "Rare", 125, 10, 25, { "Flip" }, { 100 } },
	{ "Medium rare", 135, 10, 32, { "Flip" }, { 110 } },
	{ "Medium", 145, 9, 32, { "Flip" }, { 120 } },
	{ "Medium well", 155, 8, 32, { "Flip" }, { 130 } },
	{ "Well done", 165, 7, 32, { "Flip" }, { 140 } },
};
static const pf_doneness D_BRISKET[] = {
	{ "Wrap point", 165, 0, 82, { "Spritz" }, { 150 } },
	{ "Probe tender", 203, 0, 82, { "Spritz", "Wrap" }, { 150, 165 } },
};
static const pf_doneness D_PORK[] = {
	{ "Chops and loin", 145, 6, 32, { "Flip" }, { 120 } },
	{ "Pulled pork", 203, 0, 114, { "Spritz", "Wrap" }, { 150, 165 } },
};
static const pf_doneness D_RIBS[] = {
	{ "Bend test", 195, 0, 32, { "Spritz", "Wrap", "Unwrap" }, { 150, 165, 185 } },
	{ "Fall-off-bone", 203, 0, 32, { "Spritz", "Wrap" }, { 150, 165 } },
};
static const pf_doneness D_CHICKEN[] = {
	{ "Juicy breast", 155, 4, 32, { "Flip" }, { 135 } },
	{ "Classic breast", 165, 5, 32, { "Flip" }, { 145 } },
	{ "Thighs", 175, 5, 25, { "Flip" }, { 155 } },
	{ "Crispy wings", 185, 0, 20, { "Flip" }, { 155 } },
};
static const pf_doneness D_TURKEY[] = {
	{ "Breast", 160, 6, 60, { "Baste" }, { 140 } },
	{ "Whole bird", 165, 8, 70, { "Baste" }, { 145 } },
};
static const pf_doneness D_FISH[] = {
	{ "Salmon", 125, 6, 25, { 0 }, { 0 } },
	{ "Flaky", 145, 5, 25, { 0 }, { 0 } },
};
static const pf_doneness D_LAMB[] = {
	{ "Medium rare", 135, 7, 32, { "Flip" }, { 110 } },
	{ "Medium", 145, 7, 32, { "Flip" }, { 120 } },
};
static const pf_doneness D_SAUSAGE[] = {
	{ "Cooked through", 160, 6, 32, { "Flip" }, { 140 } },
};
#define MEAT(n, d) { n, d, (int)(sizeof d / sizeof d[0]) }
const pf_meat PF_MEATS[] = { MEAT("Beef", D_BEEF), MEAT("Brisket", D_BRISKET), MEAT("Pork", D_PORK), MEAT("Ribs", D_RIBS), MEAT("Chicken", D_CHICKEN),
                             MEAT("Turkey", D_TURKEY), MEAT("Fish", D_FISH), MEAT("Lamb", D_LAMB), MEAT("Sausage", D_SAUSAGE) };
const int PF_MEAT_COUNT = (int)(sizeof PF_MEATS / sizeof PF_MEATS[0]);

/* the food probes the main screen shows, in card order: the same rule render_main uses */
static int main_food(const cJSON *status, const cJSON **food, int max)
{
	const cJSON *probes = cJSON_GetObjectItem((cJSON *)status, "probes"), *p;
	int nf = 0;
	cJSON_ArrayForEach(p, probes) {
		if (nf >= max) break;
		if (!strcmp(pf_json_str((cJSON *)p, "role", ""), "Food") && pf_json_bool((cJSON *)p, "enabled", true) && pf_json_bool((cJSON *)p, "home", true) && !pf_json_bool((cJSON *)p, "companion", false)) food[nf++] = p;
	}
	return nf;
}

int pf_main_probe_index(const cJSON *status, int card)
{
	const cJSON *food[3];
	int nf = main_food(status, food, 3);
	if (card < 0 || card >= nf) return -1;
	const cJSON *probes = cJSON_GetObjectItem((cJSON *)status, "probes"), *p;
	int i = 0;
	cJSON_ArrayForEach(p, probes) { if (p == food[card]) return i; i++; }
	return -1;
}

int pf_main_focus_step(const cJSON *status, int cur, int dir)
{
	const cJSON *food[3];
	int nf = main_food(status, food, 3);
	bool hopper = pf_json_num((cJSON *)status, "hopper_pct", -1) >= 0;
	bool timer = pf_json_bool((cJSON *)status, "timer.running", false);
	int n = PF_FOCUS_PROBE0 + nf;
	if (cur < 0) return PF_FOCUS_SETPOINT;
	for (int k = 0; k < n; k++) {
		cur = ((cur + (dir > 0 ? 1 : -1)) % n + n) % n;
		if (cur == PF_FOCUS_HOPPER && !hopper) continue;
		if (cur == PF_FOCUS_TIMER && !timer) continue;
		return cur;
	}
	return PF_FOCUS_SETPOINT;
}

/* ---- the marks on menu rows: lines, discs and arcs, nothing typed ---- */
static void draw_icon(pf_gfx *g, pf_icon ic, int x, int y, uint16_t c)
{
	/* a 16-pixel box with its top-left at (x, y) */
	double cx = x + 8, cy = y + 8, t = 1.8;
	switch (ic) {
	case PF_ICON_PLAY:
		pf_gfx_line(g, x + 4, y + 2, x + 4, y + 14, t, c); pf_gfx_line(g, x + 4, y + 2, x + 14, y + 8, t, c); pf_gfx_line(g, x + 4, y + 14, x + 14, y + 8, t, c); break;
	case PF_ICON_HOLD:
		pf_gfx_arc(g, (int)cx, (int)cy, 5, 7, 0, 360, c);
		pf_gfx_line(g, cx, y + 0.5, cx, y + 4, t, c); pf_gfx_line(g, cx, y + 12, cx, y + 15.5, t, c);
		pf_gfx_line(g, x + 0.5, cy, x + 4, cy, t, c); pf_gfx_line(g, x + 12, cy, x + 15.5, cy, t, c); break;
	case PF_ICON_SMOKE:
		pf_gfx_disc(g, x + 5, y + 10, 4, c); pf_gfx_disc(g, x + 9, y + 7, 5, c); pf_gfx_disc(g, x + 12, y + 10, 3, c);
		pf_gfx_rect(g, x + 4, y + 10, 10, 4, c); break;
	case PF_ICON_STOP:
		pf_gfx_rrect(g, x + 2, y + 2, 12, 12, 2, c); break;
	case PF_ICON_POWER:
		pf_gfx_arc(g, (int)cx, (int)cy + 1, 5, 7, 300, 600, c); pf_gfx_line(g, cx, y + 1, cx, y + 8, t, c); break;   /* degrees, 0 = right, 90 = down */
	case PF_ICON_TIMER:
		pf_gfx_arc(g, (int)cx, (int)cy, 5, 7, 0, 360, c); pf_gfx_line(g, cx, cy, cx, cy - 4, t, c); pf_gfx_line(g, cx, cy, cx + 3, cy, t, c); break;
	case PF_ICON_PROBE:
		pf_gfx_line(g, x + 8, y + 2, x + 8, y + 9, 3.2, c); pf_gfx_disc(g, x + 8, y + 12, 3, c); break;
	case PF_ICON_GEAR:
		pf_gfx_arc(g, (int)cx, (int)cy, 3, 6, 0, 360, c);
		for (int i = 0; i < 8; i++) { double a = i * 0.7854; pf_gfx_line(g, cx + 5 * cos(a), cy + 5 * sin(a), cx + 7.5 * cos(a), cy + 7.5 * sin(a), 2.2, c); } break;
	case PF_ICON_WIFI:
		pf_gfx_arc(g, (int)cx, y + 15, 10, 12, 225, 315, c); pf_gfx_arc(g, (int)cx, y + 15, 5, 7, 220, 320, c); pf_gfx_disc(g, (int)cx, y + 14, 2, c); break;
	case PF_ICON_BACK:
		pf_gfx_line(g, x + 3, cy, x + 14, cy, t, c); pf_gfx_line(g, x + 3, cy, x + 8, cy - 5, t, c); pf_gfx_line(g, x + 3, cy, x + 8, cy + 5, t, c); break;
	case PF_ICON_EYE:
		pf_gfx_arc(g, (int)cx, y + 13, 9, 11, 215, 325, c); pf_gfx_arc(g, (int)cx, y + 3, 9, 11, 35, 145, c); pf_gfx_disc(g, (int)cx, (int)cy, 2.5, c); break;
	case PF_ICON_SLIDERS:
		pf_gfx_line(g, x + 2, y + 4, x + 14, y + 4, t, c); pf_gfx_line(g, x + 2, y + 12, x + 14, y + 12, t, c);
		pf_gfx_disc(g, x + 6, y + 4, 2.4, c); pf_gfx_disc(g, x + 11, y + 12, 2.4, c); break;
	case PF_ICON_BT:
		pf_gfx_bt_rune(g, x + 4, y + 2, c); break;
	case PF_ICON_NEXT:
		pf_gfx_line(g, x + 3, y + 3, x + 8, cy, t, c); pf_gfx_line(g, x + 8, cy, x + 3, y + 13, t, c);
		pf_gfx_line(g, x + 9, y + 3, x + 14, cy, t, c); pf_gfx_line(g, x + 14, cy, x + 9, y + 13, t, c); break;
	case PF_ICON_PREV:
		pf_gfx_line(g, x + 8, y + 3, x + 3, cy, t, c); pf_gfx_line(g, x + 3, cy, x + 8, y + 13, t, c);
		pf_gfx_line(g, x + 14, y + 3, x + 9, cy, t, c); pf_gfx_line(g, x + 9, cy, x + 14, y + 13, t, c); break;
	case PF_ICON_EXIT:
		pf_gfx_line(g, x + 3, y + 3, x + 13, y + 13, t, c); pf_gfx_line(g, x + 13, y + 3, x + 3, y + 13, t, c); break;
	case PF_ICON_HOPPER:
		pf_gfx_line(g, x + 2, y + 3, x + 4, y + 14, t, c); pf_gfx_line(g, x + 14, y + 3, x + 12, y + 14, t, c);
		pf_gfx_line(g, x + 2, y + 3, x + 14, y + 3, t, c); pf_gfx_line(g, x + 4, y + 14, x + 12, y + 14, t, c);
		pf_gfx_rect(g, x + 5, y + 9, 6, 4, c); break;
	case PF_ICON_CHECK:
		pf_gfx_line(g, x + 3, cy, x + 7, y + 13, t, c); pf_gfx_line(g, x + 7, y + 13, x + 14, y + 3, t, c); break;
	case PF_ICON_FLAG:
		/* a pole and a flag of six checks */
		pf_gfx_rect(g, x + 2, y + 1, 2, 15, c);
		for (int r = 0; r < 2; r++) {
			for (int k = 0; k < 3; k++) { if ((r + k) % 2 == 0) pf_gfx_rect(g, x + 4 + k * 4, y + 2 + r * 4, 4, 4, c); }
		}
		pf_gfx_rect(g, x + 4, y + 2, 12, 1, c); pf_gfx_rect(g, x + 4, y + 9, 12, 1, c); pf_gfx_rect(g, x + 15, y + 2, 1, 8, c); break;
	case PF_ICON_STEAK:
		/* a slab with the bone's eye */
		pf_gfx_rrect(g, x + 1, y + 4, 14, 9, 4, c); pf_gfx_disc(g, x + 5, y + 8, 2, g->th.bg); break;
	case PF_ICON_BRISKET:
		pf_gfx_rrect(g, x + 1, y + 5, 14, 8, 3, c); pf_gfx_line(g, x + 3, y + 9, x + 13, y + 7, 1.2, g->th.bg); break;
	case PF_ICON_PORK:
		/* a pig's face: ears, snout */
		pf_gfx_disc(g, (int)cx, (int)cy + 1, 6, c); pf_gfx_disc(g, x + 4, y + 4, 2, c); pf_gfx_disc(g, x + 12, y + 4, 2, c);
		pf_gfx_rrect(g, x + 5, y + 9, 6, 4, 2, g->th.bg); pf_gfx_disc(g, x + 7, y + 11, 1, c); pf_gfx_disc(g, x + 9, y + 11, 1, c); break;
	case PF_ICON_RIBS:
		/* a rack: the bones under the arc */
		pf_gfx_arc(g, (int)cx, y + 14, 9, 11, 200, 340, c);
		for (int k = 0; k < 4; k++) { pf_gfx_rect(g, x + 2 + k * 4, y + 8, 2, 7, c); }
		break;
	case PF_ICON_CHICKEN:
		/* a drumstick: the meat, the bone, the knuckle */
		pf_gfx_disc(g, x + 6, y + 6, 5, c); pf_gfx_line(g, x + 8, y + 8, x + 14, y + 14, 2.4, c); pf_gfx_disc(g, x + 14, y + 14, 1.8, c); break;
	case PF_ICON_TURKEY:
		/* the whole bird: body and the two legs */
		pf_gfx_disc(g, (int)cx, y + 7, 6, c); pf_gfx_line(g, x + 5, y + 11, x + 3, y + 15, 2.2, c); pf_gfx_line(g, x + 11, y + 11, x + 13, y + 15, 2.2, c); break;
	case PF_ICON_FISH:
		/* body, tail, eye */
		pf_gfx_disc(g, x + 6, (int)cy, 5, c); pf_gfx_rect(g, x + 6, y + 5, 5, 6, c);
		pf_gfx_line(g, x + 11, cy, x + 15, y + 3, 2.2, c); pf_gfx_line(g, x + 11, cy, x + 15, y + 13, 2.2, c); pf_gfx_disc(g, x + 4, y + 7, 1, g->th.bg); break;
	case PF_ICON_LAMB:
		/* a chop: the meat with its bone */
		pf_gfx_disc(g, x + 6, y + 7, 5, c); pf_gfx_line(g, x + 9, y + 10, x + 14, y + 15, 2.4, c); break;
	case PF_ICON_SAUSAGE:
		/* a link, curved */
		pf_gfx_arc(g, (int)cx, y + 16, 7, 11, 210, 330, c); break;
	default: break;
	}
}

static pf_icon icon_for(pf_action act, int arg)
{
	switch (act) {
	case PF_ACT_STARTUP: case PF_ACT_STARTUP_HOLD: case PF_ACT_STARTUP_SMOKE: return PF_ICON_PLAY;
	case PF_ACT_HOLD: return PF_ICON_HOLD;
	case PF_ACT_SMOKE: return PF_ICON_SMOKE;
	case PF_ACT_STOP: case PF_ACT_STOP_GRILL: case PF_ACT_ESTOP: return PF_ICON_STOP;
	case PF_ACT_END_COOK: return PF_ICON_FLAG;
	case PF_ACT_RESTART: case PF_ACT_POWEROFF: return PF_ICON_POWER;
	case PF_ACT_TIMER: case PF_ACT_TIMER_CANCEL: case PF_ACT_TIMER_CHANGE: return PF_ICON_TIMER;
	case PF_ACT_PROBE_TARGET: case PF_ACT_PROBE_PICK: case PF_ACT_PROBE_CUSTOM: case PF_ACT_PROBE_CLEAR: case PF_ACT_DONE: case PF_ACT_PROBE_THICK: return PF_ICON_PROBE;
	case PF_ACT_MEAT: return arg >= 0 && arg < 9 ? (pf_icon)(PF_ICON_STEAK + arg) : PF_ICON_PROBE;
	case PF_ACT_MARGINS: case PF_ACT_THEME: case PF_ACT_COLOUR: return PF_ICON_GEAR;
	case PF_ACT_NETINFO: return PF_ICON_WIFI;
	case PF_ACT_BACK: return PF_ICON_BACK;
	case PF_ACT_MONITOR: return PF_ICON_EYE;
	case PF_ACT_MANUAL: return PF_ICON_SLIDERS;
	case PF_ACT_BT_SCAN: case PF_ACT_BT_ADD: case PF_ACT_BT_TOGGLE: case PF_ACT_BT_DELETE: return PF_ICON_BT;
	case PF_ACT_RECIPE_NEXT: case PF_ACT_RECIPE_SKIP: return PF_ICON_NEXT;
	case PF_ACT_RECIPE_BACK: return PF_ICON_PREV;
	case PF_ACT_RECIPE_EXIT: return PF_ICON_EXIT;
	case PF_ACT_HOPPER_FULL: case PF_ACT_HOPPER_EMPTY: return PF_ICON_HOPPER;
	case PF_ACT_CLEAR_ERROR: return PF_ICON_CHECK;
	case PF_ACT_LIST:
		return arg == PF_LIST_STARTUP ? PF_ICON_PLAY : arg == PF_LIST_MODE ? PF_ICON_SLIDERS : arg == PF_LIST_PROBE ? PF_ICON_PROBE : arg == PF_LIST_SETTINGS ? PF_ICON_GEAR
		     : arg == PF_LIST_POWER ? PF_ICON_POWER : arg == PF_LIST_BT || arg == PF_LIST_BTKIND || arg == PF_LIST_BTEDIT || arg == PF_LIST_BTDEL ? PF_ICON_BT
		     : arg == PF_LIST_HOPPER ? PF_ICON_HOPPER : arg == PF_LIST_TIMER ? PF_ICON_TIMER : arg == PF_LIST_STOP ? PF_ICON_FLAG : PF_ICON_NONE;
	default: return PF_ICON_NONE;
	}
}

int pf_menu_build(const cJSON *status, const pf_ui_state *ui, pf_menu_item *out, int max)
{
	const char *mode = pf_json_str((cJSON *)status, "mode", "Stop");
	int list = ui->depth > 0 ? ui->stack[ui->depth - 1].list : PF_LIST_ROOT;
	int n = 0;
#define ADD(a, ar, l) do { if (n < max) { out[n].act = (a); out[n].arg = (ar); out[n].danger = false; out[n].right[0] = 0; snprintf(out[n].label, sizeof out[n].label, "%.*s", (int)sizeof out[n].label - 1, (l)); n++; } } while (0)
#define DANGER() do { if (n > 0) out[n - 1].danger = true; } while (0)

	switch (list) {
	case PF_LIST_STARTUP:
		ADD(PF_ACT_STARTUP_HOLD, 0, "Startup To Hold");
		ADD(PF_ACT_STARTUP_SMOKE, 0, "Startup To Smoke");
		ADD(PF_ACT_BACK, 0, "Back");
		break;

	case PF_LIST_SETTINGS: {
		/* Display & hardware settings reachable from the grill panel */
		if (pf_json_num((cJSON *)status, "hopper_pct", -1) >= 0) ADD(PF_ACT_LIST, PF_LIST_HOPPER, "Hopper Calibrate");
		ADD(PF_ACT_MARGINS, 0, "Screen Margins");
		char th[16];
		pf_set_str("display.theme", th, sizeof th, "dark");
		ADD(PF_ACT_THEME, 0, "Theme");
		snprintf(out[n - 1].right, sizeof out[n - 1].right, "%s", th[0] == 'l' ? "Light" : "Dark");
		/* The one setting you cannot judge from a phone: whether this panel is wired RGB or BGR is
		 * a question about the thing in front of you, and the answer is obvious the instant it is
		 * right. Orange stops being blue. */
		ADD(PF_ACT_COLOUR, 0, "Colour Order");
		snprintf(out[n - 1].right, sizeof out[n - 1].right, "%s", pf_set_bool("display.bgr", false) ? "BGR" : "RGB");
		ADD(PF_ACT_BACK, 0, "Back");
		break;
	}

	case PF_LIST_MODE:
		/* from the banner: progressive lifecycle transitions only */
		if (!strcmp(mode, "Error")) { ADD(PF_ACT_CLEAR_ERROR, 0, "Clear Error"); DANGER(); }
		else if (!strcmp(mode, "Monitor")) {
			ADD(PF_ACT_MANUAL, 0, "Control Outputs");
			ADD(PF_ACT_STARTUP_HOLD, 0, "Startup To Hold");
			ADD(PF_ACT_STARTUP_SMOKE, 0, "Startup To Smoke");
			ADD(PF_ACT_STOP, 0, "Exit Monitor"); DANGER();
		} else if (!strcmp(mode, "Stop") || !strcmp(mode, "Prime")) {
			ADD(PF_ACT_STARTUP_HOLD, 0, "Startup To Hold");
			ADD(PF_ACT_STARTUP_SMOKE, 0, "Startup To Smoke");
			ADD(PF_ACT_MONITOR, 0, "Monitor");
			if (!strcmp(mode, "Prime")) { ADD(PF_ACT_STOP, 0, "Stop"); DANGER(); }
		} else if (!strcmp(mode, "Shutdown")) {
			ADD(PF_ACT_STARTUP_HOLD, 0, "Startup To Hold");
			ADD(PF_ACT_STARTUP_SMOKE, 0, "Startup To Smoke");
			ADD(PF_ACT_ESTOP, 0, "Emergency Stop"); DANGER();
		} else {
			if (!strcmp(mode, "Hold")) ADD(PF_ACT_SMOKE, 0, "Smoke Mode");
			else ADD(PF_ACT_HOLD, 0, "Hold Mode");
			ADD(PF_ACT_END_COOK, 0, "Shutdown");
			ADD(PF_ACT_ESTOP, 0, "Stop"); DANGER();
		}
		ADD(PF_ACT_BACK, 0, "Back");
		break;

	case PF_LIST_STOP:
		/* Finish asks which kind: the normal shutdown under the flag, the emergency stop under the
		 * square. There is no plain Stop row in the menu; Finish is the way a cook ends. */
		ADD(PF_ACT_END_COOK, 0, "Shutdown");
		ADD(PF_ACT_STOP_GRILL, 0, "Emergency Stop"); DANGER();
		ADD(PF_ACT_BACK, 0, "Back");
		break;

	case PF_LIST_TIMER:
		ADD(PF_ACT_TIMER_CHANGE, 0, "Change Time");
		ADD(PF_ACT_TIMER_CANCEL, 0, "Cancel Timer"); DANGER();
		ADD(PF_ACT_BACK, 0, "Back");
		break;

	case PF_LIST_HOPPER:
		/* the level in the hopper right now becomes one end of the scale */
		ADD(PF_ACT_HOPPER_FULL, 0, "Set Full Here");
		ADD(PF_ACT_HOPPER_EMPTY, 0, "Set Empty Here");
		ADD(PF_ACT_BACK, 0, "Back");
		break;

	case PF_LIST_PROBE_ACT: {
		/* a probe that has a target: what its sheet on the phone offers */
		const cJSON *p = cJSON_GetArrayItem(cJSON_GetObjectItem((cJSON *)status, "probes"), ui->probe_idx);
		ADD(PF_ACT_PROBE_PICK, 0, "Change Target");
		if (p) {
			const char *meat = pf_json_str((cJSON *)p, "meat", ""), *done = pf_json_str((cJSON *)p, "done", "");
			if (meat[0]) snprintf(out[n - 1].right, sizeof out[n - 1].right, "%.10s", done[0] ? done : meat);
		}
		ADD(PF_ACT_PROBE_CUSTOM, 0, "Custom Temperature");
		ADD(PF_ACT_PROBE_CLEAR, 0, "Clear Target"); DANGER();
		ADD(PF_ACT_BACK, 0, "Back");
		break;
	}

	case PF_LIST_MEAT:
		ADD(PF_ACT_PROBE_CUSTOM, 0, "Custom");   /* a temperature of your own, first, as on the phone */
		for (int i = 0; i < PF_MEAT_COUNT && i < max - 2; i++) ADD(PF_ACT_MEAT, i, PF_MEATS[i].name);
		ADD(PF_ACT_BACK, 0, "Back");
		break;

	case PF_LIST_DONE: {
		const char *units = pf_json_str((cJSON *)status, "units", "F");
		int m = ui->meat_idx >= 0 && ui->meat_idx < PF_MEAT_COUNT ? ui->meat_idx : 0;
		for (int i = 0; i < PF_MEATS[m].n; i++) {
			ADD(PF_ACT_DONE, i, PF_MEATS[m].d[i].name);
			double done_f = PF_MEATS[m].d[i].to_f;   /* the doneness, as on the phone; it comes off earlier by carry_f */
			double v = units[0] == 'C' ? round((done_f - 32) * 5 / 9) : done_f;
			snprintf(out[n - 1].right, sizeof out[n - 1].right, "%.0f" DEG, v);
		}
		ADD(PF_ACT_BACK, 0, "Back");
		break;
	}

	case PF_LIST_POWER:
		ADD(PF_ACT_RESTART, 0, "Restart"); DANGER();
		ADD(PF_ACT_POWEROFF, 0, "Shut Down"); DANGER();
		ADD(PF_ACT_BACK, 0, "Back");
		break;

	case PF_LIST_PROBE: {
		/* every probe that can carry a target, with its current reading alongside */
		const cJSON *probes = cJSON_GetObjectItem((cJSON *)status, "probes"), *p;
		const char *units = pf_json_str((cJSON *)status, "units", "F");
		int i = 0;
		cJSON_ArrayForEach(p, probes) {
			const char *role = pf_json_str((cJSON *)p, "role", "");
			/* companions are shown inside their sibling's card, so they carry no target of their own */
			if (strcmp(role, "Food") || !pf_json_bool((cJSON *)p, "enabled", true) || pf_json_bool((cJSON *)p, "companion", false)) { i++; continue; }
			ADD(PF_ACT_PROBE_TARGET, i, pf_json_str((cJSON *)p, "name", "Probe"));
			if (n > 0) {
				const cJSON *tv = cJSON_GetObjectItem((cJSON *)p, "temp");
				double target = pf_json_num((cJSON *)p, "target", 0);
				if (target > 0) snprintf(out[n - 1].right, sizeof out[n - 1].right, "%.0f" DEG "%c", target, units[0]);
				else if (cJSON_IsNumber(tv)) snprintf(out[n - 1].right, sizeof out[n - 1].right, "%.0f" DEG, tv->valuedouble);
			}
			i++;
		}
		if (n == 0) ADD(PF_ACT_NONE, 0, "No food probes");
		ADD(PF_ACT_BACK, 0, "Back");
		break;
	}

	case PF_LIST_BT: {
		pf_bt_device devs[PF_BT_DEV_MAX];
		int nd = pf_bt_devices(status, devs, PF_BT_DEV_MAX);
		ADD(PF_ACT_LIST, PF_LIST_BTKIND, "Connect");
		if (nd > 0) {
			ADD(PF_ACT_LIST, PF_LIST_BTEDIT, "Edit");
			ADD(PF_ACT_LIST, PF_LIST_BTDEL, "Delete"); DANGER();
		}
		ADD(PF_ACT_BACK, 0, "Back");
		break;
	}

	case PF_LIST_BTKIND:
		for (int i = 0; i < PF_BT_KIND_COUNT; i++) ADD(PF_ACT_BT_SCAN, i, PF_BT_KINDS[i].label);
		ADD(PF_ACT_BACK, 0, "Back");
		break;

	case PF_LIST_BTEDIT: case PF_LIST_BTDEL: {
		pf_bt_device devs[PF_BT_DEV_MAX];
		int nd = pf_bt_devices(status, devs, PF_BT_DEV_MAX);
		bool del = list == PF_LIST_BTDEL;
		for (int i = 0; i < nd; i++) {
			ADD(del ? PF_ACT_BT_DELETE : PF_ACT_BT_TOGGLE, i, devs[i].name);
			if (n > 0) {
				if (del) out[n - 1].danger = true;
				else snprintf(out[n - 1].right, sizeof out[n - 1].right, "%s", devs[i].enabled ? "On" : "Off");
			}
		}
		if (nd == 0) ADD(PF_ACT_NONE, 0, "None paired");
		ADD(PF_ACT_BACK, 0, "Back");
		break;
	}

	default: {  /* PF_LIST_ROOT: full-screen grill menu ordered by everyday frequency */
		bool recipe = pf_json_bool((cJSON *)status, "recipe.active", false);
		bool timer_on = pf_json_bool((cJSON *)status, "timer.running", false);
		const char *units = pf_json_str((cJSON *)status, "units", "F");
		if (recipe) {
			if (pf_json_bool((cJSON *)status, "recipe.waiting", false)) ADD(PF_ACT_RECIPE_NEXT, 0, "Continue");
			else ADD(PF_ACT_RECIPE_SKIP, 0, "Skip Forward");
			ADD(PF_ACT_RECIPE_BACK, 0, "Skip Back");
			ADD(PF_ACT_RECIPE_EXIT, 0, "Exit Recipe"); DANGER();
			ADD(PF_ACT_END_COOK, 0, "Shutdown");
			ADD(PF_ACT_STOP_GRILL, 0, "Emergency Stop"); DANGER();
		} else if (!strcmp(mode, "Error")) {
			ADD(PF_ACT_CLEAR_ERROR, 0, "Clear Error"); DANGER();
		} else if (!strcmp(mode, "Monitor")) {
			ADD(PF_ACT_MANUAL, 0, "Control Outputs");
			ADD(PF_ACT_LIST, PF_LIST_STARTUP, "Startup");
			ADD(PF_ACT_LIST, PF_LIST_MODE, "Mode");
			ADD(PF_ACT_LIST, PF_LIST_PROBE, "Probe Targets");
		} else if (!strcmp(mode, "Stop") || !strcmp(mode, "Prime")) {
			ADD(PF_ACT_LIST, PF_LIST_STARTUP, "Startup");
			ADD(PF_ACT_LIST, PF_LIST_MODE, "Mode");
			ADD(PF_ACT_LIST, PF_LIST_PROBE, "Probe Targets");
		} else if (!strcmp(mode, "Shutdown")) {
			ADD(PF_ACT_LIST, PF_LIST_STARTUP, "Startup");
			ADD(PF_ACT_ESTOP, 0, "Emergency Stop"); DANGER();
		} else {   /* Active cook: Startup, Relight, Hold, Smoke, Manual */
			if (!strcmp(mode, "Hold") || !strcmp(mode, "Startup") || !strcmp(mode, "Relight")) {
				ADD(PF_ACT_HOLD, 0, "Hold Temp");
				double sp = pf_json_num((cJSON *)status, "setpoint", 0);
				if (sp > 0) snprintf(out[n - 1].right, sizeof out[n - 1].right, "%.0f" DEG "%c", sp, units[0]);
			} else {
				ADD(PF_ACT_HOLD, 0, "Hold Mode");
			}
			ADD(PF_ACT_LIST, PF_LIST_MODE, "Mode");
			ADD(PF_ACT_LIST, PF_LIST_PROBE, "Probe Targets");
			ADD(PF_ACT_END_COOK, 0, "Shutdown");
			ADD(timer_on ? PF_ACT_TIMER_CANCEL : PF_ACT_TIMER, 0, timer_on ? "Cancel Timer" : "Timer");
		}
		ADD(PF_ACT_LIST, PF_LIST_BT, "Bluetooth Probes");
		ADD(PF_ACT_NETINFO, 0, "Wi-Fi / Network");
		ADD(PF_ACT_LIST, PF_LIST_SETTINGS, "Settings");
		if (!recipe && strcmp(mode, "Stop") && strcmp(mode, "Shutdown") && strcmp(mode, "Error") && strcmp(mode, "Monitor")) {
			ADD(PF_ACT_STOP_GRILL, 0, "Emergency Stop"); DANGER();
		}
		if (!strcmp(mode, "Stop")) ADD(PF_ACT_LIST, PF_LIST_POWER, "Power");
		ADD(PF_ACT_BACK, 0, "Back");
		break;
	}
	}
#undef ADD
#undef DANGER
	for (int i = 0; i < n; i++) out[i].icon = icon_for(out[i].act, out[i].arg);
	return n;
}

/* --------------------------------------------------------------- pieces (Venom v2 style) */

static uint16_t sel_plate(const pf_gfx *g) { return g->th.text; }
static uint16_t sel_ink(const pf_gfx *g) { return g->th.bg; }

static void pf_sel_ring(pf_gfx *g, int x, int y, int w, int h, int r, uint16_t edge, uint16_t fill)
{
	pf_gfx_rrect(g, x, y, w, h, r, edge);
	pf_gfx_rrect(g, x + 1, y + 1, w - 2, h - 2, r > 1 ? r - 1 : r, fill);
}

static void fmt_eta(char *out, size_t n, double secs)
{
	int m = (int)(secs / 60 + 0.5);
	if (m < 1) m = 1;
	if (m > 99 * 60 + 59) m = 99 * 60 + 59;
	if (m >= 60) snprintf(out, n, "%dh%02d", (m / 60) % 100, m % 60); else snprintf(out, n, "%dm", m % 60);
}

/* Small 12x12 fan pinwheel icon for the telemetry bar */
static void draw_fan_mini(pf_gfx *g, int x, int y, uint16_t c)
{
	double cx = x + 6.0, cy = y + 6.0;
	pf_gfx_disc(g, (int)cx, (int)cy, 2, c);
	for (int i = 0; i < 6; i++) {
		double a = i * 1.0472;
		pf_gfx_line(g, cx + 2.0 * cos(a), cy + 2.0 * sin(a), cx + 5.5 * cos(a + 0.35), cy + 5.5 * sin(a + 0.35), 1.6, c);
	}
}

/* Small 12x12 Wi-Fi arcs for the telemetry bar */
static void draw_wifi_mini(pf_gfx *g, int x, int y, uint16_t c)
{
	int cx = x + 6, cy = y + 11;
	pf_gfx_arc(g, cx, cy, 7, 9, 225, 315, c);
	pf_gfx_arc(g, cx, cy, 4, 5, 222, 318, c);
	pf_gfx_disc(g, cx, cy - 1, 1, c);
}

/* Top Venom v2 tab strip: Card 0 = Pit target / mode, Cards 1..N = active food probes.
 * Shared by both the main screen and the target editor so probes stay visible while tuning. */
static void draw_top_tabs(pf_gfx *g, const cJSON *s, const pf_ui_state *ui, int y, int h, int focus)
{
	int W = g->vw;
	const char *mode = pf_json_str((cJSON *)s, "mode", "Stop");
	const char *units = pf_json_str((cJSON *)s, "units", "F");
	bool tuning = pf_json_bool((cJSON *)s, "tuning.running", false) || pf_json_bool((cJSON *)s, "autotune.active", false);
	double sp = pf_json_num((cJSON *)s, "setpoint", 0);
	bool hold_like = !strcmp(mode, "Hold") ||
	                 (!strcmp(mode, "Startup") && !strcmp(pf_json_str((cJSON *)s, "next_mode", ""), "Hold")) ||
	                 !strcmp(mode, "Relight");

	const cJSON *food[3] = { 0 };
	int nf = main_food(s, food, 3);
	int ncards = 1 + (nf > 0 ? nf : 0);
	if (ncards < 3 && W >= 260) {
		/* keep a clean balanced 3-tab grid when 0-2 probes are enabled (or 2 if only 1) */
		ncards = nf == 0 ? 1 : nf + 1;
	}
	int gap = 4, pad = 4;
	int cw = ncards == 1 ? (W - 2 * pad) : (W - 2 * pad - (ncards - 1) * gap) / ncards;

	/* ---- Card 0: Pit Target / Mode ---- */
	{
		int x = pad;
		bool active = strcmp(mode, "Stop") != 0 && strcmp(mode, "Monitor") != 0;
		bool focused = (focus == PF_FOCUS_SETPOINT);
		uint16_t bar_c = tuning ? g->th.info
		               : !strcmp(mode, "Error") ? g->th.danger
		               : !strcmp(mode, "Shutdown") ? g->th.info
		               : active ? g->th.accent : g->th.line;
		uint16_t border = focused ? sel_plate(g) : (focus == PF_FOCUS_MODE) ? bar_c : active ? g->th.text : g->th.line;
		uint16_t fill = focused ? sel_plate(g) : g->th.card;
		pf_sel_ring(g, x, y, cw, h, 6, border, fill);
		/* top accent bar inside card */
		pf_gfx_rrect(g, x + 5, y + 3, cw - 10, 3, 1, focused ? sel_ink(g) : bar_c);

		char lbl[12] = "PIT", val[12] = "OFF";
		uint16_t vc = focused ? sel_ink(g) : bar_c;
		if (tuning) {
			double tsp = pf_json_num((cJSON *)s, "tuning.setpoint", 0);
			if (tsp <= 0) tsp = sp;
			snprintf(lbl, sizeof lbl, "TUNE");
			if (tsp > 0) snprintf(val, sizeof val, "%.0f" DEG, tsp);
			else snprintf(val, sizeof val, "AUTO");
		} else if (hold_like && sp > 0) {
			snprintf(lbl, sizeof lbl, "PIT");
			snprintf(val, sizeof val, "%.0f" DEG, sp);
		} else if (!strcmp(mode, "Smoke")) {
			snprintf(lbl, sizeof lbl, "SMOKE");
			snprintf(val, sizeof val, "P-%d", pf_set_int("cycle_data.PMode", 2) % 100);
		} else if (!strcmp(mode, "Startup") || !strcmp(mode, "Relight")) {
			snprintf(lbl, sizeof lbl, "START");
			snprintf(val, sizeof val, "IGN");
		} else if (!strcmp(mode, "Shutdown")) {
			snprintf(lbl, sizeof lbl, "COOL");
			snprintf(val, sizeof val, "DOWN");
		} else if (!strcmp(mode, "Error")) {
			snprintf(lbl, sizeof lbl, "ERROR");
			snprintf(val, sizeof val, "ERR");
		} else if (!strcmp(mode, "Monitor")) {
			snprintf(lbl, sizeof lbl, "MODE");
			snprintf(val, sizeof val, "MON");
			vc = focused ? sel_ink(g) : g->th.muted;
		} else if (!strcmp(mode, "Manual")) {
			snprintf(lbl, sizeof lbl, "MODE");
			snprintf(val, sizeof val, "MAN");
		} else {
			snprintf(lbl, sizeof lbl, "PIT");
			snprintf(val, sizeof val, "OFF");
			vc = focused ? sel_ink(g) : g->th.muted;
		}

		int lpx = cw >= 86 ? 12 : 10;
		int lw = pf_gfx_text_width(B, lpx, lbl);
		int lx = x + (cw - lw - 7) / 2 + 7;
		if (lx < x + 10) lx = x + 10;
		pf_gfx_disc(g, lx - 5, y + 13, 2, focused ? sel_ink(g) : bar_c);
		pf_gfx_text(g, B, lpx, lx, y + 8, lbl, focused ? sel_ink(g) : g->th.muted);

		int vpx = cw >= 86 ? 25 : 21;
		while (vpx > 15 && pf_gfx_number_width(B, vpx, val) > cw - 8) vpx -= 2;
		pf_gfx_text_center(g, B, vpx, x + cw / 2, y + 23 + (25 - vpx) / 2, val, vc);
	}

	/* ---- Cards 1..N: Food Probes ---- */
	uint16_t pcols[3] = { g->th.info, g->th.warn, g->th.ok };
	for (int i = 0; i < nf; i++) {
		const cJSON *p = food[i];
		int x = pad + (i + 1) * (cw + gap);
		const cJSON *tv = cJSON_GetObjectItem((cJSON *)p, "temp");
		const char *p_alert = pf_json_str((cJSON *)p, "alert", "");
		bool has_alert = p_alert[0] != 0;
		double target = pf_json_num((cJSON *)p, "target", 0);
		bool valid = cJSON_IsNumber(tv), hit = target > 0 && valid && tv->valuedouble >= target;
		bool wireless = pf_json_bool((cJSON *)p, "wireless", false);
		double over = hit ? tv->valuedouble - target : 0, step = units[0] == 'C' ? 3 : 5;
		uint16_t alert_c = has_alert ? ((!strcmp(p_alert, "HIGH") || !strcmp(p_alert, "LOW")) ? g->th.danger : g->th.accent)
		                             : (over >= 2 * step ? g->th.danger : over >= step ? g->th.accent : g->th.ok);
		bool flashing = hit || has_alert;
		bool focused = focus == PF_FOCUS_PROBE0 + i;
		uint16_t dot_c = pcols[i % 3];

		bool filled = focused || (flashing && !ui->blink);
		uint16_t card_fill = focused ? sel_plate(g) : filled ? alert_c : g->th.card;
		uint16_t border = focused ? sel_plate(g) : flashing ? alert_c : g->th.line;
		pf_sel_ring(g, x, y, cw, h, 6, border, card_fill);

		uint16_t fink = focused ? sel_ink(g) : on_fill_text(g, alert_c);
		uint16_t tc = filled ? fink : valid ? g->th.text : g->th.muted;
		uint16_t lc = filled ? fink : g->th.muted;

		/* top accent bar (shows progress toward target when a target is set) */
		int bw = cw - 10;
		if (!filled) {
			if (target > 0 && valid) {
				double lo = units[0] == 'C' ? 15.0 : 60.0;
				double frac = (tv->valuedouble - lo) / (target - lo);
				if (frac < 0.08) frac = 0.08;
				if (frac > 1.0) frac = 1.0;
				pf_gfx_rrect(g, x + 5, y + 3, bw, 3, 1, g->th.card2);
				pf_gfx_rrect(g, x + 5, y + 3, (int)(bw * frac), 3, 1, flashing ? alert_c : dot_c);
			} else {
				pf_gfx_rrect(g, x + 5, y + 3, bw, 3, 1, dot_c);
			}
		} else {
			pf_gfx_rrect(g, x + 5, y + 3, bw, 3, 1, fink);
		}

		char name[12], t[10];
		snprintf(name, sizeof name, "%.8s", pf_json_str((cJSON *)p, "name", "PROBE"));
		upper(name);
		if (cw < 80) {
			if (!strncmp(name, "PROBE ", 6) && name[6]) { char tail[6]; snprintf(tail, sizeof tail, "%.4s", name + 6); snprintf(name, sizeof name, "PRB %s", tail); }
			else name[6] = 0;
		}
		fmt_temp(t, sizeof t, tv);
		if (valid) { size_t len = strlen(t); snprintf(t + len, sizeof t - len, DEG); }

		int lpx = cw >= 86 ? 11 : 9;
		while (lpx > 8 && pf_gfx_text_width(B, lpx, name) > cw - 16) lpx--;
		int lw = pf_gfx_text_width(B, lpx, name);
		int lx = x + (cw - lw - 7) / 2 + 7;
		if (lx < x + 10) lx = x + 10;
		if (wireless && cw >= 80) pf_gfx_bt_rune(g, x + 4, y + 8, filled ? fink : dot_c);
		else pf_gfx_disc(g, lx - 5, y + 13, 2, filled ? fink : dot_c);
		pf_gfx_text(g, B, lpx, lx, y + 8, name, lc);

		int vpx = cw >= 86 ? 25 : 21;
		while (vpx > 15 && pf_gfx_number_width(B, vpx, t) > cw - 8) vpx -= 2;
		pf_gfx_text_center(g, B, vpx, x + cw / 2, y + 23 + (25 - vpx) / 2, t, tc);
	}
}

/* Single-line Venom telemetry strip: Fan | Auger/Ign | Hopper | Wi-Fi */
static void draw_telemetry_bar(pf_gfx *g, const cJSON *s, int y, int focus)
{
	int W = g->vw;
	bool fan_on = pf_json_bool((cJSON *)s, "outputs.fan", false);
	bool auger_on = pf_json_bool((cJSON *)s, "outputs.auger", false);
	bool ign_on = pf_json_bool((cJSON *)s, "outputs.igniter", false);
	int fan_pct = (int)pf_json_num((cJSON *)s, "outputs.fan_pct", 100) % 1000;
	int hop = (int)pf_json_num((cJSON *)s, "hopper_pct", -1);
	const char *ip = pf_json_str((cJSON *)s, "net.ip", "");
	bool wifi_ok = ip[0] != 0;

	char fan_s[16];
	if (fan_on && pf_set_bool("platform.dc_fan", false)) snprintf(fan_s, sizeof fan_s, "FAN %d%%", fan_pct);
	else snprintf(fan_s, sizeof fan_s, fan_on ? "FAN ON" : "FAN OFF");

	char out_s[12];
	uint16_t out_c;
	if (ign_on) { snprintf(out_s, sizeof out_s, "IGN"); out_c = g->th.igniter; }
	else { snprintf(out_s, sizeof out_s, "AUG"); out_c = auger_on ? g->th.auger : g->th.line; }

	char hop_s[16] = "";
	uint16_t hop_c = g->th.text;
	if (hop >= 0) {
		snprintf(hop_s, sizeof hop_s, "HOP %d%%", hop % 1000);
		hop_c = hop <= 10 ? g->th.danger : hop <= 25 ? g->th.warn : g->th.ok;
	}

	int px = W >= 280 ? 13 : 11;
	int lh = pf_gfx_line_height(B, px);
	int w_fan = 15 + pf_gfx_text_width(B, px, fan_s);
	int w_out = 10 + pf_gfx_text_width(B, px, out_s);
	int w_hop = hop >= 0 ? (10 + pf_gfx_text_width(B, px, hop_s)) : 0;
	int w_wifi = 14;
	int sep = 12;
	int total = w_fan + sep + w_out + (w_hop ? sep + w_hop : 0) + sep + w_wifi;
	int x = (W - total) / 2;
	if (x < 6) x = 6;

	/* Fan */
	draw_fan_mini(g, x, y + (lh - 12) / 2, fan_on ? g->th.text : g->th.line);
	pf_gfx_text(g, B, px, x + 15, y, fan_s, fan_on ? g->th.text : g->th.muted);
	x += w_fan + sep / 2;
	pf_gfx_rect(g, x, y + 2, 1, lh - 4, g->th.line);
	x += sep / 2;

	/* Auger / Igniter */
	pf_gfx_disc(g, x + 3, y + lh / 2, 3, out_c);
	pf_gfx_text(g, B, px, x + 10, y, out_s, (ign_on || auger_on) ? g->th.text : g->th.muted);
	x += w_out + sep / 2;
	pf_gfx_rect(g, x, y + 2, 1, lh - 4, g->th.line);
	x += sep / 2;

	/* Hopper */
	if (hop >= 0) {
		bool h_foc = focus == PF_FOCUS_HOPPER;
		if (h_foc) pf_gfx_rrect(g, x - 3, y - 2, w_hop + 6, lh + 4, 4, sel_plate(g));
		pf_gfx_disc(g, x + 3, y + lh / 2, 3, h_foc ? sel_ink(g) : hop_c);
		pf_gfx_text(g, B, px, x + 10, y, hop_s, h_foc ? sel_ink(g) : hop <= 25 ? hop_c : g->th.text);
		x += w_hop + sep / 2;
		pf_gfx_rect(g, x, y + 2, 1, lh - 4, g->th.line);
		x += sep / 2;
	}

	/* Wi-Fi */
	draw_wifi_mini(g, x, y + (lh - 12) / 2, wifi_ok ? g->th.ok : g->th.line);
}

/* Plain-English Venom bottom status pill */
static void draw_status_pill(pf_gfx *g, const cJSON *s, int y, int h, int focus)
{
	int W = g->vw;
	const char *mode = pf_json_str((cJSON *)s, "mode", "Stop");
	const char *units = pf_json_str((cJSON *)s, "units", "F");
	double sp = pf_json_num((cJSON *)s, "setpoint", 0);
	bool lid_open = pf_json_bool((cJSON *)s, "lid_open", false);
	bool lid_recov = pf_json_bool((cJSON *)s, "lid_recovering", false);
	bool reached = pf_json_bool((cJSON *)s, "target_reached", false);
	bool tuning = pf_json_bool((cJSON *)s, "tuning.running", false) || pf_json_bool((cJSON *)s, "autotune.active", false);
	bool recipe = pf_json_bool((cJSON *)s, "recipe.active", false);

	char msg[48] = "";
	uint16_t border = g->th.line, tc = g->th.text;
	if (!strcmp(mode, "Error")) {
		snprintf(msg, sizeof msg, "Error: %.20s", pf_json_str((cJSON *)s, "safety.error_code", "FAULT"));
		border = g->th.danger; tc = g->th.danger;
	} else if (lid_open) {
		snprintf(msg, sizeof msg, "Lid open. Holding low.");
		border = g->th.warn; tc = g->th.warn;
	} else if (lid_recov && sp > 0) {
		snprintf(msg, sizeof msg, "Recovering to %.0f" DEG "%c...", sp, units[0]);
		border = g->th.info;
	} else if (tuning) {
		double tsp = pf_json_num((cJSON *)s, "tuning.setpoint", 0);
		if (tsp <= 0) tsp = sp;
		if (tsp > 0) snprintf(msg, sizeof msg, "Auto-tuning at %.0f" DEG "%c...", tsp, units[0]);
		else snprintf(msg, sizeof msg, "Auto-tuning...");
		border = g->th.info;
	} else if (recipe) {
		int step = (int)pf_json_num((cJSON *)s, "recipe.step", 0) + 1;
		int nsteps = (int)pf_json_num((cJSON *)s, "recipe.nsteps", 0);
		if (pf_json_bool((cJSON *)s, "recipe.waiting", false)) {
			snprintf(msg, sizeof msg, "Step %d/%d · Press to continue", step % 100, nsteps % 100);
			border = g->th.accent; tc = g->th.accent;
		} else {
			snprintf(msg, sizeof msg, "Recipe %d/%d · %.10s", step % 100, nsteps % 100, mode);
		}
	} else if (!strcmp(mode, "Hold")) {
		double eta = pf_json_num((cJSON *)s, "setpoint_eta_s", -1);
		if (reached) snprintf(msg, sizeof msg, "Holding at %.0f" DEG "%c.", sp, units[0]);
		else if (eta > 60) {
			char et[12]; fmt_eta(et, sizeof et, eta);
			snprintf(msg, sizeof msg, "Heating to %.0f" DEG "%c (~%s)", sp, units[0], et);
		} else snprintf(msg, sizeof msg, "Heating to %.0f" DEG "%c...", sp, units[0]);
	} else if (!strcmp(mode, "Smoke")) {
		snprintf(msg, sizeof msg, "%s · P-%d", pf_json_bool((cJSON *)s, "s_plus", false) ? "Smoke+" : "Smoke mode", pf_set_int("cycle_data.PMode", 2) % 100);
	} else if (!strcmp(mode, "Startup") || !strcmp(mode, "Relight")) {
		snprintf(msg, sizeof msg, "%s", pf_json_bool((cJSON *)s, "smartstart.proven", false) ? "Fire lit. Warming up..." : "Lighting the fire...");
	} else if (!strcmp(mode, "Shutdown")) {
		snprintf(msg, sizeof msg, "Cooling down...");
	} else if (!strcmp(mode, "Prime")) {
		snprintf(msg, sizeof msg, "Priming firepot...");
	} else if (!strcmp(mode, "Monitor")) {
		snprintf(msg, sizeof msg, "Monitor mode.");
	} else if (!strcmp(mode, "Manual")) {
		snprintf(msg, sizeof msg, "Manual output control.");
	} else {
		snprintf(msg, sizeof msg, "Ready. Press for menu.");
		tc = g->th.muted;
	}

	/* right-side clock: timed countdown, active timer, or cook elapsed */
	char clk[16] = "";
	bool timer_on = pf_json_bool((cJSON *)s, "timer.running", false);
	double remaining = pf_json_num((cJSON *)s, "timers.mode_remaining", 0);
	double cook = pf_json_num((cJSON *)s, "cook_elapsed", 0);
	if (is_timed(mode)) fmt_clock(clk, sizeof clk, remaining);
	else if (timer_on) fmt_clock(clk, sizeof clk, pf_json_num((cJSON *)s, "timer.remaining", 0));
	else if (cook > 0) fmt_clock(clk, sizeof clk, cook);

	pf_sel_ring(g, 6, y, W - 12, h, 7, border, g->th.card);
	int cpx = 14, cw_clk = clk[0] ? pf_gfx_text_width(B, cpx, clk) + 12 : 0;
	if (clk[0]) {
		bool t_foc = focus == PF_FOCUS_TIMER;
		if (t_foc) pf_gfx_rrect(g, W - 12 - cw_clk + 4, y + 4, cw_clk, h - 8, 4, sel_plate(g));
		pf_gfx_text_right(g, B, cpx, W - 14, y + (h - pf_gfx_line_height(B, cpx)) / 2, clk,
		                  t_foc ? sel_ink(g) : timer_on ? g->th.accent : g->th.muted);
	}
	int mpx = 14;
	while (mpx > 11 && pf_gfx_text_width(B, mpx, msg) > W - 28 - cw_clk) mpx--;
	pf_gfx_text(g, B, mpx, 14, y + (h - pf_gfx_line_height(B, mpx)) / 2, msg, tc);
}

static void draw_pit(pf_gfx *g, const cJSON *primary, const char *units, const char *mode, int x, int y, int big, int maxw, bool focused)
{
	(void)units;
	bool stopped = !strcmp(mode, "Stop");
	bool valid = primary && cJSON_IsNumber(cJSON_GetObjectItem((cJSON *)primary, "temp"));
	char v[12];
	fmt_temp(v, sizeof v, valid ? cJSON_GetObjectItem((cJSON *)primary, "temp") : NULL);
	if (valid) { size_t len = strlen(v); snprintf(v + len, sizeof v - len, DEG); }
	uint16_t c = focused ? sel_ink(g) : (!stopped && valid) ? g->th.text : g->th.muted;
	while (big > 44 && pf_gfx_number_width(B, big, v) > maxw) big -= 4;
	pf_gfx_text_center(g, B, big, x + maxw / 2, y, v, c);
}

static void render_main(pf_gfx *g, const cJSON *s, const pf_ui_state *ui)
{
	const char *mode = pf_json_str((cJSON *)s, "mode", "Stop");
	const char *units = pf_json_str((cJSON *)s, "units", "F");
	int W = g->vw, H = g->vh;
	bool landscape = W >= H;
	int f = ui->main_focus;

	const cJSON *probes = cJSON_GetObjectItem((cJSON *)s, "probes"), *primary = NULL, *p;
	cJSON_ArrayForEach(p, probes) {
		if (!strcmp(pf_json_str((cJSON *)p, "role", ""), "Primary")) { primary = p; break; }
	}

	/* 1. Top Venom Tab Strip (Pit Target + Food Probes) */
	int tab_h = landscape ? 52 : 58;
	draw_top_tabs(g, s, ui, 4, tab_h, f);

	/* 2. Center Hero Pit Temperature */
	int pill_h = 34, pill_y = H - pill_h - 4;
	int tel_y = pill_y - 24;
	int hero_top = 4 + tab_h + 4;
	int hero_h = tel_y - hero_top - 4;
	int big = landscape ? 94 : 112;
	while (big > 48 && pf_gfx_line_height(B, big) > hero_h) big -= 4;
	int py = hero_top + (hero_h - pf_gfx_line_height(B, big)) / 2;
	draw_pit(g, primary, units, mode, 6, py, big, W - 12, false);

	/* 3. Clean Telemetry Strip (Fan | Auger/Ign | Hopper | Wi-Fi) */
	draw_telemetry_bar(g, s, tel_y, f);

	/* 4. Plain-English Bottom Status Pill */
	draw_status_pill(g, s, pill_y, pill_h, f);
}

/* --------------------------------------------------------------- menu / set point / message */

/* Sleek Venom header bar shared by menus and secondary screens */
static void chrome(pf_gfx *g, const char *title, const cJSON *s, uint16_t accent)
{
	pf_gfx_rect(g, 0, 0, g->vw, 34, g->th.card);
	pf_gfx_rect(g, 0, 33, g->vw, 1, g->th.line);
	pf_gfx_rrect(g, 6, 8, 4, 18, 2, accent);
	pf_gfx_text(g, B, 20, 16, 6, title, g->th.text);
	if (!s) return;
	const char *mode = pf_json_str((cJSON *)s, "mode", "Stop");
	char up[16];
	snprintf(up, sizeof up, "%.12s", mode);
	upper(up);
	pf_gfx_text_right(g, B, 14, g->vw - 10, 9, up, g->th.muted);
}

static const char *list_title(int list)
{
	switch (list) {
	case PF_LIST_STARTUP:   return "STARTUP";
	case PF_LIST_MODE:      return "MODE";
	case PF_LIST_STOP:      return "FINISH";
	case PF_LIST_TIMER:     return "TIMER";
	case PF_LIST_HOPPER:    return "HOPPER";
	case PF_LIST_PROBE:     return "PROBES";
	case PF_LIST_PROBE_ACT: return "PROBE";
	case PF_LIST_MEAT:      return "SELECT CUT";
	case PF_LIST_DONE:      return "DONENESS";
	case PF_LIST_SETTINGS:  return "SETTINGS";
	case PF_LIST_POWER:     return "POWER";
	case PF_LIST_BT: case PF_LIST_BTKIND: case PF_LIST_BTEDIT: case PF_LIST_BTDEL: return "BLUETOOTH";
	default:                return "MENU";
	}
}

static void render_list(pf_gfx *g, const cJSON *s, const pf_ui_state *ui)
{
	int W = g->vw, H = g->vh;
	pf_menu_item items[PF_MENU_MAX];
	int n = pf_menu_build(s, ui, items, PF_MENU_MAX);
	int list = ui->depth > 0 ? ui->stack[ui->depth - 1].list : PF_LIST_ROOT;
	chrome(g, list_title(list), s, g->th.accent);
	/* A long list scrolls rather than shrinks: the meats are eleven rows, and eleven rows of
	 * 13-pixel type is not a menu anyone reads at arm's length. Six rows at most, the selected one
	 * kept in view, a mark at the edge when there is more above or below. */
	int sel = ui->depth > 0 ? ui->stack[ui->depth - 1].index : 0;
	if (n > 0) sel = ((sel % n) + n) % n;
	int vis = n > 6 ? 6 : (n > 0 ? n : 1);
	int first = sel - vis / 2;
	if (first > n - vis) first = n - vis;
	if (first < 0) first = 0;
	int rowh = (H - 40) / vis;
	if (rowh > 44) rowh = 44;
	int px = rowh - 8 < 24 ? (rowh - 8 < 13 ? 13 : rowh - 8) : 24;
	int y = 38 + ((H - 40) - rowh * vis) / 2;
	/* drawn, not typed: the panel font has no arrow glyphs */
	/* a scroll bar when there is more than fits: the track down the right edge, the thumb sized
	 * and placed by where the window is in the list, so the eye knows how much menu there is */
	int bar_w = n > vis ? 8 : 0;
	if (bar_w) {
		int tx = W - 10, ty0 = 40, th = H - 46;
		pf_gfx_rrect(g, tx, ty0, 4, th, 2, g->th.card2);
		int thumb = th * vis / n; if (thumb < 12) thumb = 12;
		int pos = ty0 + (th - thumb) * first / (n - vis);
		pf_gfx_rrect(g, tx, pos, 4, thumb, 2, g->th.text);
	}
	for (int i = first; i < first + vis && i < n; i++) {
		bool is = i == sel;
		/* Selection has to survive sunlight on a dim panel: a filled block and text chosen for the
		 * fill. A slightly lighter shade of grey disappears completely outdoors. */
		uint16_t rowfill = items[i].danger ? g->th.danger : g->th.accent;
		if (is) pf_gfx_rrect(g, 6, y + 1, W - 12 - bar_w - 2, rowh - 3, 7, rowfill);   /* the fill is the selection; a ring around it read as a stray box */
		int ty = y + (rowh - pf_gfx_line_height(B, px)) / 2;
		uint16_t c = is ? on_fill_text(g, rowfill) : items[i].danger ? g->th.danger : g->th.text;
		int tx = 16;
		if (items[i].icon != PF_ICON_NONE) { draw_icon(g, items[i].icon, 14, y + (rowh - 16) / 2 - 1, c); tx = 40; }
		pf_gfx_text(g, B, px, tx, ty, items[i].label, c);
		if (items[i].right[0]) pf_gfx_text_right(g, B, px - 4 < 12 ? 12 : px - 4, W - 14 - bar_w, ty + 2, items[i].right, is ? c : g->th.muted);
		y += rowh;
	}
}

/* Venom v2 Target Pit / Value Editor: keeps the top tab strip visible, frames the big vivid
 * red-orange target with MIN/MAX bounds, and shows a crisp bottom status/action bar. */
static void render_temp(pf_gfx *g, const cJSON *s, const pf_ui_state *ui)
{
	int W = g->vw, H = g->vh;
	const char *units = pf_json_str((cJSON *)s, "units", "F");
	bool cel = units[0] == 'C';
	int top_h = 52;
	if (s) draw_top_tabs(g, s, ui, 4, top_h, PF_FOCUS_NONE);
	else { chrome(g, ui->temp_title, NULL, g->th.accent); top_h = 34; }

	char v[16], bounds[32] = "", hint[40] = "";
	if (ui->temp_kind == 0) {
		snprintf(v, sizeof v, "%.0f" DEG, ui->temp_value);
		double lo = pf_set_num("safety.min_target", cel ? 70 : 160);
		double hi = pf_set_num("safety.max_target", cel ? 290 : 550);
		snprintf(bounds, sizeof bounds, "MIN %.0f" DEG "  MAX %.0f" DEG, lo, hi);
	} else if (ui->temp_kind == 1) {
		snprintf(v, sizeof v, "%.0fm", ui->temp_value);
		snprintf(bounds, sizeof bounds, "MINUTES");
	} else if (ui->temp_kind == 2) {
		snprintf(v, sizeof v, "P-%.0f", ui->temp_value);
		snprintf(bounds, sizeof bounds, "P0 – P9");
		snprintf(hint, sizeof hint, "Feed %ds, pause %ds",
		         pf_set_int("cycle_data.SmokeOnCycleTime", 15) % 1000,
		         (pf_set_int("cycle_data.SmokeOffCycleTime", 45) + 10 * (int)ui->temp_value) % 10000);
	} else {
		snprintf(v, sizeof v, cel ? "%.1f %s" : "%.2f %s", ui->temp_value, cel ? "cm" : "in");
		snprintf(bounds, sizeof bounds, "THICKNESS");
	}

	int box_y = s ? (4 + top_h + 6) : 40;
	int bot_h = 36, bot_y = H - bot_h - 4;
	int box_h = bot_y - box_y - 6;
	uint16_t frame_c = ui->temp_editing ? g->th.text : g->th.line;
	pf_sel_ring(g, 6, box_y, W - 12, box_h, 8, frame_c, g->th.bg);

	/* Box header: title <<< on left, MIN/MAX on right */
	char title_u[24];
	snprintf(title_u, sizeof title_u, "%.20s", ui->temp_title);
	upper(title_u);
	pf_gfx_text(g, B, 12, 16, box_y + 7, title_u, g->th.text);
	int tw = pf_gfx_text_width(B, 12, title_u);
	if (ui->temp_editing) pf_gfx_text(g, B, 12, 16 + tw + 6, box_y + 7, "<<<", g->th.accent);
	if (bounds[0]) pf_gfx_text_right(g, B, 11, W - 16, box_y + 8, bounds, g->th.muted);

	/* Huge vivid red-orange target number */
	int big = W >= 300 ? 78 : 62;
	while (big > 34 && (pf_gfx_number_width(B, big, v) > W - 32 || pf_gfx_line_height(B, big) > box_h - (hint[0] ? 42 : 24))) big -= 4;
	int ty = box_y + 20 + (box_h - 22 - pf_gfx_line_height(B, big) - (hint[0] ? 16 : 0)) / 2;
	pf_gfx_text_center(g, B, big, W / 2, ty, v, g->th.accent);
	if (hint[0]) pf_gfx_text_center(g, R, 13, W / 2, ty + pf_gfx_line_height(B, big) + 2, hint, g->th.muted);

	/* Bottom bar: instruction pill while editing, or Back / Confirm buttons */
	if (ui->temp_editing) {
		pf_sel_ring(g, 6, bot_y, W - 12, bot_h, 7, g->th.line, g->th.card);
		pf_gfx_text_center(g, B, 13, W / 2, bot_y + (bot_h - pf_gfx_line_height(B, 13)) / 2,
		                   "Turn dial to change · Press to set", g->th.text);
	} else {
		int bw = (W - 18) / 2;
		bool on_back = ui->temp_focus == 2, on_act = ui->temp_focus == 1;
		pf_sel_ring(g, 6, bot_y, bw, bot_h, 7, on_back ? g->th.text : g->th.line, on_back ? g->th.accent : g->th.card);
		pf_gfx_text_center(g, B, 16, 6 + bw / 2, bot_y + (bot_h - pf_gfx_line_height(B, 16)) / 2, "Back", on_back ? g->th.accent_text : g->th.text);
		pf_sel_ring(g, W - 6 - bw, bot_y, bw, bot_h, 7, on_act ? g->th.text : g->th.line, on_act ? g->th.ok : g->th.card);
		pf_gfx_text_center(g, B, 16, W - 6 - bw / 2, bot_y + (bot_h - pf_gfx_line_height(B, 16)) / 2, ui->temp_button, on_act ? on_fill_text(g, g->th.ok) : g->th.text);
	}
}

static void render_confirm(pf_gfx *g, const pf_ui_state *ui)
{
	int W = g->vw, H = g->vh;
	uint16_t accent = ui->confirm_danger ? g->th.danger : g->th.accent;
	chrome(g, ui->confirm_danger ? "CONFIRM" : "CONFIRM", NULL, accent);
	int px = pf_gfx_text_width(B, 22, ui->confirm_text) <= W - 24 ? 22 : 17;
	pf_gfx_text_center(g, B, px, W / 2, 34 + (H - 34 - 46 - pf_gfx_line_height(B, px)) / 2, ui->confirm_text, g->th.text);
	int bw = (W - 18) / 2, by = H - 42;
	bool yes = ui->confirm_focus == 1;
	pf_gfx_rrect(g, 6, by, bw, 36, 7, yes ? g->th.card2 : g->th.accent);
	pf_gfx_text_center(g, B, 18, 6 + bw / 2, by + 8, "Cancel", yes ? g->th.text : g->th.accent_text);
	pf_gfx_rrect(g, W - 6 - bw, by, bw, 36, 7, yes ? accent : g->th.card2);
	pf_gfx_text_center(g, B, 18, W - 6 - bw / 2, by + 8, ui->confirm_yes, yes ? (ui->confirm_danger ? g->th.text : g->th.accent_text) : g->th.text);
}

/* Bluetooth scan results: name, signal bars and whether it is the make being paired. */
static void render_btscan(pf_gfx *g, const pf_ui_state *ui)
{
	int W = g->vw, H = g->vh;
	char title[28];
	snprintf(title, sizeof title, "%.20s", ui->bt_label);
	upper(title);
	chrome(g, title, NULL, g->th.info);
	if (ui->bt_scanning) {
		pf_gfx_text_center(g, B, 20, W / 2, H / 2 - 24, "Scanning...", g->th.text);
		pf_gfx_text_center(g, R, 14, W / 2, H / 2 + 4, "Remove probe from charger", g->th.muted);
		return;
	}
	if (ui->bt_n == 0) {
		pf_gfx_text_center(g, B, 20, W / 2, H / 2 - 24, "None found", g->th.muted);
		pf_gfx_text_center(g, R, 14, W / 2, H / 2 + 4, "Press to rescan", g->th.muted);
		return;
	}
	int rows = ui->bt_n + 1;   /* + Back */
	int rowh = (H - 40) / rows;
	if (rowh > 40) rowh = 40;
	int y = 38;
	int sel = ui->depth > 0 ? ui->stack[ui->depth - 1].index : 0;
	sel = ((sel % rows) + rows) % rows;
	for (int i = 0; i < rows; i++) {
		bool is = i == sel;
		if (is) pf_gfx_rrect(g, 6, y + 1, W - 12, rowh - 3, 7, g->th.accent);
		int ty = y + (rowh - pf_gfx_line_height(B, 18)) / 2;
		uint16_t c = is ? g->th.accent_text : g->th.text;
		if (i < ui->bt_n) {
			pf_gfx_text(g, B, 18, 14, ty, ui->bt[i].name, c);
			pf_gfx_signal(g, W - 14 - 15, y + (rowh - 13) / 2, ui->bt[i].bars, is ? c : g->th.info, g->th.line);
		} else {
			pf_gfx_text(g, B, 18, 14, ty, "Back", c);
		}
		y += rowh;
	}
}

/* Network info: a QR code for the grill's web address, plus the address and Wi-Fi in text. */
static void render_netinfo(pf_gfx *g, const cJSON *s)
{
	int W = g->vw, H = g->vh;
	pf_gfx_rect(g, 0, 0, g->vw, 34, g->th.card2);
	pf_gfx_text(g, B, 22, 10, 5, "NETWORK", g->th.text);
	const char *ip = pf_json_str((cJSON *)s, "net.ip", "");
	const char *ssid = pf_json_str((cJSON *)s, "net.ssid", "");
	int port = (int)pf_json_num((cJSON *)s, "net.port", 80);
	int signal = (int)pf_json_num((cJSON *)s, "net.signal", 0);
	if (!ip[0]) {
		pf_gfx_text_center(g, B, 20, W / 2, H / 2 - 30, "No network", g->th.muted);
		pf_gfx_text_center(g, R, 15, W / 2, H / 2, "Join Wi-Fi via setup hotspot", g->th.muted);
		return;
	}
	char url[80];
	if (port == 80) snprintf(url, sizeof url, "http://%.40s/", ip);
	else snprintf(url, sizeof url, "http://%.40s:%d/", ip, port % 100000);

	pf_qr q;
	int top = 40, bottom = H - 4;
	if (pf_qr_encode(url, &q)) {
		/* quiet zone of four modules, scaled to whatever room the panel has */
		int avail = (bottom - top) - 34;
		int scale = avail / (q.size + 8);
		if (scale < 2) scale = 2;
		int side = (q.size + 8) * scale;
		int ox = (W - side) / 2, oy = top;
		pf_gfx_rect(g, ox, oy, side, side, 0xFFFF);   /* white background: scanners need the quiet zone */
		for (int y = 0; y < q.size; y++)
			for (int x = 0; x < q.size; x++)
				if (q.m[y][x]) pf_gfx_rect(g, ox + (x + 4) * scale, oy + (y + 4) * scale, scale, scale, 0x0000);
		top = oy + side + 6;
	}
	pf_gfx_text_center(g, B, 16, W / 2, top, url, g->th.text);
	if (ssid[0]) {
		char line[64];
		snprintf(line, sizeof line, "%.24s  %d%%", ssid, signal % 1000);
		pf_gfx_text_center(g, R, 13, W / 2, top + 19, line, g->th.muted);
	}
}

/* Start-up: what this is and how to reach it, for three seconds. "PiFire-C" and the version on the
 * left with the address and the network under them, and a QR code for the web app on the right. */
static void render_splash(pf_gfx *g, const cJSON *s)
{
	int W = g->vw, H = g->vh;
	const char *ip = s ? pf_json_str((cJSON *)s, "net.ip", "") : "";
	const char *ssid = s ? pf_json_str((cJSON *)s, "net.ssid", "") : "";
	int port = s ? (int)pf_json_num((cJSON *)s, "net.port", 80) : 80;
	char url[80];
	if (ip[0] && port != 80) snprintf(url, sizeof url, "http://%.40s:%d/", ip, port % 100000);
	else snprintf(url, sizeof url, "http://%.40s/", ip[0] ? ip : "pifire.local");
	/* the code on the right, as tall as the screen allows */
	pf_qr q;
	int qr_side = 0;
	if (pf_qr_encode(url, &q)) {
		int scale = (H - 24) / (q.size + 8);
		if (scale < 2) scale = 2;
		qr_side = (q.size + 8) * scale;
		int ox = W - qr_side - 8, oy = (H - qr_side) / 2;
		pf_gfx_rect(g, ox, oy, qr_side, qr_side, 0xFFFF);
		for (int y = 0; y < q.size; y++)
			for (int x = 0; x < q.size; x++)
				if (q.m[y][x]) pf_gfx_rect(g, ox + (x + 4) * scale, oy + (y + 4) * scale, scale, scale, 0x0000);
	}
	int lw = W - qr_side - 24, x = 12;
	int px = 34;
	while (px > 20 && pf_gfx_text_width(B, px, "PiFire-C") > lw) px -= 2;
	int y = H / 2 - 60;
	pf_gfx_text(g, B, px, x, y, "PiFire-C", g->th.accent);
	y += pf_gfx_line_height(B, px) + 2;
	char ver[40];
	snprintf(ver, sizeof ver, "%.30s", PF_VERSION);
	int vp = 16;
	while (vp > 11 && pf_gfx_text_width(R, vp, ver) > lw) vp--;
	pf_gfx_text(g, R, vp, x, y, ver, g->th.text);
	y += pf_gfx_line_height(R, vp) + 14;
	char line[64];
	snprintf(line, sizeof line, "%.40s", ip[0] ? ip : "Connecting...");
	pf_gfx_text(g, B, 15, x, y, line, g->th.text);
	y += pf_gfx_line_height(B, 15) + 2;
	if (ssid[0]) {
		snprintf(line, sizeof line, "%.26s", ssid);
		pf_gfx_text(g, R, 13, x, y, line, g->th.text);
	}
}

/* Monitor control: the grill screen with the three outputs selectable, plus Exit. One press
 * toggles whatever is highlighted; leaving the screen turns them all off again. */
static void render_manual(pf_gfx *g, const cJSON *s, const pf_ui_state *ui)
{
	static const char *const names[3] = { "AUGER", "FAN", "IGNITER" };
	static const char *const keys[3] = { "outputs.auger", "outputs.fan", "outputs.igniter" };
	int W = g->vw, H = g->vh;
	chrome(g, "CONTROL", NULL, g->th.warn);
	const cJSON *probes = cJSON_GetObjectItem((cJSON *)s, "probes"), *p, *primary = NULL;
	cJSON_ArrayForEach(p, probes) if (!strcmp(pf_json_str((cJSON *)p, "role", ""), "Primary")) { primary = p; break; }

	/* four rows (three outputs and Exit) share whatever is left under the pit temperature */
	int gap = 4, rows = 4;
	int avail = H - 38 - 4;
	int rowh = (avail - 52) / rows - gap;
	if (rowh > 34) rowh = 34;
	if (rowh < 20) rowh = 20;
	int block = rows * (rowh + gap);
	int pit_h = avail - block;
	int big = pit_h > 58 ? 52 : pit_h - 6;
	if (big < 26) big = 26;
	draw_pit(g, primary, pf_json_str((cJSON *)s, "units", "F"), "Monitor", 8, 38, big, W - 16, false);

	int y = H - block - 2;
	for (int i = 0; i < 3; i++) {
		bool on = pf_json_bool((cJSON *)s, keys[i], false);
		bool is = ui->manual_focus == i;
		uint16_t fill = on ? (i == 0 ? g->th.auger : i == 1 ? g->th.fan : g->th.igniter) : g->th.card2;
		if (is) pf_sel_ring(g, 6, y, W - 12, rowh, 6, g->th.text, fill);
		else pf_gfx_rrect(g, 6, y, W - 12, rowh, 6, fill);
		uint16_t tc = on ? g->th.accent_text : is ? g->th.text : g->th.muted;
		int px = rowh >= 30 ? 18 : 15;
		pf_gfx_text(g, B, px, 14, y + (rowh - pf_gfx_line_height(B, px)) / 2, names[i], tc);
		pf_gfx_text_right(g, B, px - 2, W - 14, y + (rowh - pf_gfx_line_height(B, px - 2)) / 2 + 1, on ? "ON" : "OFF", tc);
		y += rowh + gap;
	}
	bool is_exit = ui->manual_focus == 3;
	int px = rowh >= 30 ? 18 : 15;
	pf_gfx_rrect(g, 6, y, W - 12, rowh, 6, is_exit ? g->th.accent : g->th.card2);
	pf_gfx_text_center(g, B, px, W / 2, y + (rowh - pf_gfx_line_height(B, px)) / 2, "Exit", is_exit ? g->th.accent_text : g->th.text);
}

/* The margin editor.
 *
 * Margins exist because a bezel hides the edge of the panel, and how much it hides is something you
 * can only see by looking at it. So the whole drawable area is outlined: turn the knob and the
 * outline moves under the bezel until it sits just inside it. The numbers are there, but they are
 * not the point; the frame is. */
static void render_margins(pf_gfx *g, const pf_ui_state *ui)
{
	static const char *const EDGE[4] = { "Top", "Right", "Bottom", "Left" };
	int W = g->vw, H = g->vh;

	/* the outline of what can be drawn: this is the thing being adjusted */
	pf_gfx_frame(g, 0, 0, W, H, g->th.accent);
	pf_gfx_frame(g, 1, 1, W - 2, H - 2, g->th.accent);

	pf_gfx_text_center(g, B, 17, W / 2, 8, "SCREEN MARGINS", g->th.muted);
	pf_gfx_text_center(g, R, 13, W / 2, 28, "Align frame to bezel edge", g->th.muted);

	/* each edge's number sits against the edge it controls, so there is nothing to decode */
	struct { int x, y; } at[4] = { { W / 2, 46 }, { W - 34, H / 2 - 8 }, { W / 2, H - 46 }, { 22, H / 2 - 8 } };
	for (int e = 0; e < 4; e++) {
		bool sel = ui->margin_focus == e;
		char v[8];
		snprintf(v, sizeof v, "%d", ui->margin[e]);
		int bw = 40, bh = 26, bx = at[e].x - bw / 2, by = at[e].y - 4;
		/* Editing: filled accent, so there is no doubt the knob is changing this one. Merely
		 * selected: a thick accent outline rather than a slightly lighter grey, which on a dim
		 * panel in daylight is indistinguishable from not selected at all. */
		uint16_t tc;
		if (sel && ui->margin_editing) {
			pf_gfx_rrect(g, bx, by, bw, bh, 6, g->th.accent);
			tc = on_fill_text(g, g->th.accent);
		} else if (sel) {
			pf_gfx_rrect(g, bx, by, bw, bh, 6, g->th.card2);
			pf_gfx_frame(g, bx, by, bw, bh, g->th.accent);
			pf_gfx_frame(g, bx + 1, by + 1, bw - 2, bh - 2, g->th.accent);
			tc = g->th.text;
		} else {
			pf_gfx_rrect(g, bx, by, bw, bh, 6, g->th.card2);
			tc = g->th.muted;
		}
		pf_gfx_text_center(g, B, 18, at[e].x, by + 4, v, tc);
		pf_gfx_text_center(g, R, 11, at[e].x, by + bh, EDGE[e], sel ? g->th.text : g->th.muted);
	}

	/* Save and Back, focused after the four edges */
	/* Back on the left, Save on the right: the dismissive action is always the one you reach first
	 * going backwards, and the committing one is always on the right. See docs/design-language.md. */
	static const char *const BTN[2] = { "Back", "Save" };
	for (int b2 = 0; b2 < 2; b2++) {
		bool sel = ui->margin_focus == 4 + b2;
		int bw = 62, bh = 26, bx = W / 2 - 66 + b2 * 70, by = H / 2 - 6;
		if (sel) pf_sel_ring(g, bx, by, bw, bh, 6, on_fill_text(g, g->th.accent), g->th.accent);
		else pf_gfx_rrect(g, bx, by, bw, bh, 6, g->th.card2);
		pf_gfx_text_center(g, B, 14, bx + bw / 2, by + (bh - pf_gfx_line_height(B, 14)) / 2,
		                   BTN[b2], sel ? g->th.accent_text : g->th.text);
	}
	if (ui->margin_dirty) pf_gfx_text_center(g, R, 11, W / 2, H / 2 + 24, "unsaved", g->th.danger);
}

void pf_screens_render(pf_gfx *g, const cJSON *status, const pf_ui_state *ui)
{
	pf_gfx_clear(g, g->th.bg);
	pf_screen scr = pf_nav_screen(ui);
	/* Something is waiting to be seen -- a timer has run out, a probe has arrived -- and the panel
	 * says so with the whole screen: orange, with the word, alternating with the interface once a
	 * second until a press here or a clear on the phone acknowledges it. */
	if (ui->splash) { render_splash(g, status); return; }
	if (ui->attention[0] && ui->blink) {
		pf_gfx_clear(g, g->th.accent);
		/* What to do, as large as it will go, and under it which probe and what it reads now:
		 * "FLIP" over "Brisket 165°". A timer is just its word. */
		char word[32] = "", sub[40] = "";
		const char *nl = strchr(ui->attention, '\n');
		if (nl) {
			snprintf(word, sizeof word, "%.*s", (int)(nl - ui->attention) < 24 ? (int)(nl - ui->attention) : 24, ui->attention);
			snprintf(sub, sizeof sub, "%.30s", nl + 1);
		} else snprintf(word, sizeof word, "%.20s", ui->attention);
		upper(word);
		int px = 56;
		while (px > 24 && pf_gfx_text_width(B, px, word) > g->vw - 24) px -= 4;
		int sp = 30;
		while (sub[0] && sp > 16 && pf_gfx_text_width(B, sp, sub) > g->vw - 24) sp -= 2;
		int hw = pf_gfx_line_height(B, px), hs = sub[0] ? pf_gfx_line_height(B, sp) + 8 : 0;
		int top = g->vh / 2 - (hw + hs) / 2;
		pf_gfx_text_center(g, B, px, g->vw / 2, top, word, g->th.accent_text);
		if (sub[0]) pf_gfx_text_center(g, B, sp, g->vw / 2, top + hw + 8, sub, g->th.accent_text);
		return;
	}
	if (scr == PF_SCR_MESSAGE) {
		int w = g->vw - 24, h = 72;
		pf_gfx_rrect(g, 12, g->vh / 2 - h / 2, w, h, 8, g->th.card2);
		int px = pf_gfx_text_width(B, 20, ui->message) <= w - 24 ? 20 : 15;
		pf_gfx_text_center(g, B, px, g->vw / 2, g->vh / 2 - pf_gfx_line_height(B, px) / 2, ui->message, g->th.text);
		return;
	}
	if (scr == PF_SCR_CONFIRM) { render_confirm(g, ui); return; }
	if (scr == PF_SCR_BTSCAN) { render_btscan(g, ui); return; }
	if (scr == PF_SCR_MARGINS) { render_margins(g, ui); return; }
	if (status) {
		if (scr == PF_SCR_LIST) { render_list(g, status, ui); return; }
		if (scr == PF_SCR_TEMP) { render_temp(g, status, ui); return; }
		if (scr == PF_SCR_NETINFO) { render_netinfo(g, status); return; }
		if (scr == PF_SCR_MANUAL) { render_manual(g, status, ui); return; }
		render_main(g, status, ui);
		return;
	}
	pf_gfx_text_center(g, B, 32, g->vw / 2, g->vh / 2 - 20, "PiFire", g->th.accent);
}

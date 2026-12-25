/* TFT screens, industrial-HMI style: a filled mode banner, big filled status tiles for fan / auger /
 * igniter, the pit temperature large with the set point and the error next to it, food probes below.
 * Everything is bold and high-contrast; nothing is decorative. */
#include "display/screens.h"
#include "display/qr.h"
#include "core/settings.h"
#include "core/util.h"
#include <math.h>
#include <stdio.h>
#include <ctype.h>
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

/* Natural case-insensitive comparison so probes never rearrange and stay in
 * numerical / alphabetical order: P1 < P2 < P10, Probe 1 < Probe 2, Brisket < Pork. */
static int probe_natcmp(const char *a, const char *b)
{
	while (*a && *b) {
		if (isdigit((unsigned char)*a) && isdigit((unsigned char)*b)) {
			unsigned long na = 0, nb = 0;
			while (isdigit((unsigned char)*a)) na = na * 10 + (unsigned long)(*a++ - '0');
			while (isdigit((unsigned char)*b)) nb = nb * 10 + (unsigned long)(*b++ - '0');
			if (na != nb) return na < nb ? -1 : 1;
		} else {
			int ca = tolower((unsigned char)*a++);
			int cb = tolower((unsigned char)*b++);
			if (ca != cb) return ca - cb;
		}
	}
	return (unsigned char)*a - (unsigned char)*b;
}

static int probe_cmp_json(const cJSON *a, const cJSON *b)
{
	int d = probe_natcmp(pf_json_str((cJSON *)a, "name", ""), pf_json_str((cJSON *)b, "name", ""));
	if (d) return d;
	return probe_natcmp(pf_json_str((cJSON *)a, "label", ""), pf_json_str((cJSON *)b, "label", ""));
}

/* the food probes the main screen shows, sorted in stable natural order */
static int main_food(const cJSON *status, const cJSON **food, int max)
{
	const cJSON *probes = cJSON_GetObjectItem((cJSON *)status, "probes"), *p;
	const cJSON *all[16];
	int na = 0;
	cJSON_ArrayForEach(p, probes) {
		if (na >= 16) break;
		const char *role = pf_json_str((cJSON *)p, "role", "");
		if (!strcmp(role, "Primary") || !pf_json_bool((cJSON *)p, "enabled", true)) continue;
		bool is_amb = strcmp(role, "Food") != 0 || pf_json_bool((cJSON *)p, "companion", false);
		bool def_disp = is_amb ? false : pf_json_bool((cJSON *)p, "home", true);
		if (pf_json_bool((cJSON *)p, "display", def_disp)) all[na++] = p;
	}
	for (int i = 1; i < na; i++) {
		const cJSON *k = all[i];
		int j = i - 1;
		while (j >= 0 && probe_cmp_json(all[j], k) > 0) { all[j + 1] = all[j]; j--; }
		all[j + 1] = k;
	}
	int nf = na < max ? na : max;
	for (int i = 0; i < nf; i++) food[i] = all[i];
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
	case PF_ACT_PMODE: return PF_ICON_SLIDERS;
	case PF_ACT_LIST:
		return arg == PF_LIST_STARTUP ? PF_ICON_PLAY : arg == PF_LIST_MODE ? PF_ICON_SLIDERS : arg == PF_LIST_PROBE ? PF_ICON_PROBE : arg == PF_LIST_SETTINGS ? PF_ICON_GEAR
		     : arg == PF_LIST_POWER ? PF_ICON_POWER : arg == PF_LIST_BT || arg == PF_LIST_BTKIND || arg == PF_LIST_BTEDIT || arg == PF_LIST_BTDEL ? PF_ICON_BT
		     : arg == PF_LIST_HOPPER ? PF_ICON_HOPPER : arg == PF_LIST_TIMER ? PF_ICON_TIMER : arg == PF_LIST_STOP ? PF_ICON_FLAG
		     : arg == PF_LIST_MORE ? PF_ICON_SLIDERS : PF_ICON_NONE;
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
		/* every probe that can carry a target, sorted in stable natural order */
		const cJSON *probes = cJSON_GetObjectItem((cJSON *)status, "probes"), *p;
		const char *units = pf_json_str((cJSON *)status, "units", "F");
		const cJSON *plist[16];
		int pidx[16];
		int np = 0, i = 0;
		cJSON_ArrayForEach(p, probes) {
			const char *role = pf_json_str((cJSON *)p, "role", "");
			/* companions are shown inside their sibling's card, so they carry no target of their own */
			if (!strcmp(role, "Food") && pf_json_bool((cJSON *)p, "enabled", true) && !pf_json_bool((cJSON *)p, "companion", false) && np < 16) {
				plist[np] = p;
				pidx[np] = i;
				np++;
			}
			i++;
		}
		for (int a = 1; a < np; a++) {
			const cJSON *kp = plist[a];
			int ki = pidx[a], b = a - 1;
			while (b >= 0 && probe_cmp_json(plist[b], kp) > 0) {
				plist[b + 1] = plist[b];
				pidx[b + 1] = pidx[b];
				b--;
			}
			plist[b + 1] = kp;
			pidx[b + 1] = ki;
		}
		for (int k = 0; k < np; k++) {
			p = plist[k];
			ADD(PF_ACT_PROBE_TARGET, pidx[k], pf_json_str((cJSON *)p, "name", "Probe"));
			if (n > 0) {
				const cJSON *tv = cJSON_GetObjectItem((cJSON *)p, "temp");
				double target = pf_json_num((cJSON *)p, "target", 0);
				if (target > 0) snprintf(out[n - 1].right, sizeof out[n - 1].right, "%.0f" DEG "%c", target, units[0]);
				else if (cJSON_IsNumber(tv)) snprintf(out[n - 1].right, sizeof out[n - 1].right, "%.0f" DEG, tv->valuedouble);
			}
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

	case PF_LIST_MORE: {
		bool timer_on = pf_json_bool((cJSON *)status, "timer.running", false);
		bool active = strcmp(mode, "Stop") && strcmp(mode, "Shutdown") && strcmp(mode, "Error") && strcmp(mode, "Monitor");
		if (active || timer_on)
			ADD(timer_on ? PF_ACT_TIMER_CANCEL : PF_ACT_TIMER, 0, timer_on ? "Cancel Timer" : "Timer");
		ADD(PF_ACT_LIST, PF_LIST_BT, "Bluetooth Probes");
		ADD(PF_ACT_NETINFO, 0, "Wi-Fi / Network");
		ADD(PF_ACT_LIST, PF_LIST_SETTINGS, "Settings");
		if (!strcmp(mode, "Stop")) ADD(PF_ACT_LIST, PF_LIST_POWER, "Power");
		ADD(PF_ACT_BACK, 0, "Back");
		break;
	}

	default: {  /* PF_LIST_ROOT: most likely everyday choices first; secondary items under More */
		bool recipe = pf_json_bool((cJSON *)status, "recipe.active", false);
		const char *units = pf_json_str((cJSON *)status, "units", "F");
		if (recipe) {
			if (pf_json_bool((cJSON *)status, "recipe.waiting", false)) ADD(PF_ACT_RECIPE_NEXT, 0, "Continue");
			else ADD(PF_ACT_RECIPE_SKIP, 0, "Skip Forward");
			ADD(PF_ACT_RECIPE_BACK, 0, "Skip Back");
			ADD(PF_ACT_RECIPE_EXIT, 0, "Exit Recipe"); DANGER();
			ADD(PF_ACT_END_COOK, 0, "Finish Cook");
			ADD(PF_ACT_STOP_GRILL, 0, "Emergency Stop"); DANGER();
		} else if (!strcmp(mode, "Error")) {
			ADD(PF_ACT_CLEAR_ERROR, 0, "Clear Error"); DANGER();
		} else if (!strcmp(mode, "Monitor")) {
			ADD(PF_ACT_MANUAL, 0, "Control Outputs");
			ADD(PF_ACT_LIST, PF_LIST_STARTUP, "Start Cook");
			ADD(PF_ACT_LIST, PF_LIST_MODE, "Change Mode");
			ADD(PF_ACT_LIST, PF_LIST_PROBE, "Set Probe Target");
		} else if (!strcmp(mode, "Stop") || !strcmp(mode, "Prime")) {
			ADD(PF_ACT_LIST, PF_LIST_STARTUP, "Start Grill");
			ADD(PF_ACT_MONITOR, 0, "Monitor");
			if (!strcmp(mode, "Prime")) { ADD(PF_ACT_STOP, 0, "Stop"); DANGER(); }
			ADD(PF_ACT_LIST, PF_LIST_PROBE, "Set Probe Target");
		} else if (!strcmp(mode, "Shutdown")) {
			ADD(PF_ACT_LIST, PF_LIST_STARTUP, "Start Cook");
			ADD(PF_ACT_ESTOP, 0, "Emergency Stop"); DANGER();
		} else {   /* Active cook: Startup, Relight, Hold, Smoke, Manual */
			if (!strcmp(mode, "Smoke")) {
				ADD(PF_ACT_PMODE, 0, "Change P-Mode");
				snprintf(out[n - 1].right, sizeof out[n - 1].right, "P%d", pf_set_int("cycle_data.PMode", 2) % 100);
			} else {
				ADD(PF_ACT_HOLD, 0, "Change Pit Temp");
				if (!strcmp(mode, "Hold") || !strcmp(mode, "Startup") || !strcmp(mode, "Relight")) {
					double sp = pf_json_num((cJSON *)status, "setpoint", 0);
					if (sp > 0) snprintf(out[n - 1].right, sizeof out[n - 1].right, "%.0f" DEG "%c", sp, units[0]);
				}
			}
			ADD(PF_ACT_LIST, PF_LIST_PROBE, "Set Probe Target");
			ADD(PF_ACT_END_COOK, 0, "Finish Cook");
			ADD(PF_ACT_LIST, PF_LIST_MODE, "Change Mode");
			ADD(PF_ACT_STOP_GRILL, 0, "Emergency Stop"); DANGER();
		}
		ADD(PF_ACT_LIST, PF_LIST_MORE, "More");
		ADD(PF_ACT_BACK, 0, "Back");
		break;
	}
	}
#undef ADD
#undef DANGER
	for (int i = 0; i < n; i++) out[i].icon = icon_for(out[i].act, out[i].arg);
	return n;
}

/* --------------------------------------------------------------- pieces */

static void draw_banner(pf_gfx *g, const cJSON *s, const char *mode, bool blink)
{
	int W = g->vw, H = 31;
	int cw = W / 3;
	int x1 = cw, x2 = 2 * cw;
	bool tuning = pf_json_bool((cJSON *)s, "tuning.running", false) || pf_json_bool((cJSON *)s, "autotune.active", false);
	bool recipe = pf_json_bool((cJSON *)s, "recipe.active", false);
	int hop = (int)pf_json_num((cJSON *)s, "hopper_pct", -1);

	/* Unified 3-column top bar aligned with the middle row and bottom probe table:
	 * Col 0 (0..x1): [ F | A | I ]   Col 1 (x1..x2): HOP: 62%   Col 2 (x2..W): Timer */
	pf_gfx_rect(g, 0, H, W, 1, g->th.line);

	/* Column 0: F | A | I split evenly across 0..x1 */
	static const char *const letters[3] = { "F", "A", "I" };
	static const char *const keys[3] = { "outputs.fan", "outputs.auger", "outputs.igniter" };
	uint16_t cols[3] = { g->th.fan, g->th.auger, g->th.igniter };
	for (int k = 0; k < 3; k++) {
		int sx = (k * x1) / 3;
		int sw = ((k + 1) * x1) / 3 - sx;
		bool on = pf_json_bool((cJSON *)s, keys[k], false);
		if (on) pf_gfx_rect(g, sx, 0, sw, H, cols[k]);
		uint16_t tc = on ? on_fill_text(g, cols[k]) : g->th.line;
		pf_gfx_text_center(g, B, 20, sx + sw / 2, (H - pf_gfx_line_height(B, 20)) / 2, letters[k], tc);
		if (k > 0) pf_gfx_rect(g, sx, 0, 1, H, g->th.line);
	}
	pf_gfx_rect(g, x1, 0, 1, H, g->th.line);

	/* Column 1 (x1..x2): Tuning or Hopper % (never overwritten by recipe) */
	int col1_w = x2 - x1;
	int col1_cx = x1 + col1_w / 2;
	if (tuning) {
		pf_gfx_rect(g, x1 + 1, 0, col1_w - 1, H, g->th.info);
		pf_gfx_text_center(g, B, 18, col1_cx, (H - pf_gfx_line_height(B, 18)) / 2, "TUNE", on_fill_text(g, g->th.info));
	} else if (hop >= 0) {
		char hs[20];
		snprintf(hs, sizeof hs, "HOP: %d%%", hop % 1000);
		bool crit = hop <= 10;
		bool low = hop <= 25;
		int px = 19;
		while (px > 12 && pf_gfx_text_width(B, px, hs) > col1_w - 8) px--;
		if (crit && !blink) {
			pf_gfx_rect(g, x1 + 1, 0, col1_w - 1, H, g->th.danger);
			pf_gfx_text_center(g, B, px, col1_cx, (H - pf_gfx_line_height(B, px)) / 2, hs, on_fill_text(g, g->th.danger));
		} else {
			uint16_t hc = crit ? g->th.danger : low ? g->th.accent : g->th.text;
			pf_gfx_text_center(g, B, px, col1_cx, (H - pf_gfx_line_height(B, px)) / 2, hs, hc);
		}
	}
	pf_gfx_rect(g, x2, 0, 1, H, g->th.line);

	/* Column 2 (x2..W): cycles between recipe step (when active) and cook clock / active timer,
	 * using a bold full-height font so it stays easy to read across the patio. */
	int col2_w = W - x2;
	int col2_cx = x2 + col2_w / 2;
	char clk[20] = "";
	bool timer_on = pf_json_bool((cJSON *)s, "timer.running", false);
	double cook = pf_json_num((cJSON *)s, "cook_elapsed", 0);
	bool has_clock = timer_on || (strcmp(mode, "Monitor") && cook > 0);
	bool waiting = recipe && pf_json_bool((cJSON *)s, "recipe.waiting", false);
	bool show_recipe = recipe && (!has_clock || waiting || (((int)(pf_now() / 3.0)) % 2 == 1));
	if (show_recipe) {
		int step = (int)pf_json_num((cJSON *)s, "recipe.step", 0) + 1;
		int n = (int)pf_json_num((cJSON *)s, "recipe.nsteps", 0);
		char up[20];
		if (waiting) snprintf(up, sizeof up, "%d/%d NEXT", step % 100, n % 100);
		else snprintf(up, sizeof up, "STEP %d/%d", step % 100, n % 100);
		int px = 23;
		while (px > 14 && pf_gfx_text_width(B, px, up) > col2_w - 6) px--;
		pf_gfx_text_center(g, B, px, col2_cx, (H - pf_gfx_line_height(B, px)) / 2, up, g->th.text);
	} else if (timer_on) {
		fmt_clock(clk, sizeof clk, pf_json_num((cJSON *)s, "timer.remaining", 0));
		int cpx = 24;
		while (cpx > 15 && pf_gfx_text_width(B, cpx, clk) > col2_w - 6) cpx--;
		pf_gfx_text_center(g, B, cpx, col2_cx, (H - pf_gfx_line_height(B, cpx)) / 2, clk, g->th.text);
	} else if (strcmp(mode, "Monitor") && cook > 0) {
		fmt_clock(clk, sizeof clk, cook);
		int cpx = 24;
		while (cpx > 15 && pf_gfx_text_width(B, cpx, clk) > col2_w - 6) cpx--;
		pf_gfx_text_center(g, B, cpx, col2_cx, (H - pf_gfx_line_height(B, cpx)) / 2, clk, g->th.text);
	}
}

/* What the knob has picked out on the main screen turns over: a solid plate in the text colour with
 * the item's own words in the background colour, white with black on the dark theme.
 *
 * It was a two-pixel ring in the accent, and on this screen that is the colour of the set point
 * inside it and of a probe running over its target: at arm's length the ring was a thin line around
 * something already orange, and which thing it went round was a matter of guessing. A filled block
 * is how the menus have always shown a selection. It cannot be the accent here, because every
 * colour on this screen already says something -- orange the set point and over target, green done,
 * blue the auger -- and inverse video is the one look that no status uses. */
static uint16_t sel_plate(const pf_gfx *g) { return g->th.text; }
static uint16_t sel_ink(const pf_gfx *g) { return g->th.bg; }

/* right-hand data block: set point, error, and one status line */
/* what can be picked out in the block, and where the last main screen drew it */
enum { DB_FOCUS_NONE = 0, DB_FOCUS_SETPOINT, DB_FOCUS_HOPPER };
static int g_hop_h;
static int g_sp_h;   /* the set point, or Smoke's P-mode: whatever a press there changes */

/* Compact 12x16 hourglass countdown glyph drawn beside time-to-setpoint on the ILI9341. */
static void draw_countdown_glyph(pf_gfx *g, int x, int y, uint16_t col)
{
	/* Top & bottom caps */
	pf_gfx_rect(g, x, y, 12, 2, col);
	pf_gfx_rect(g, x, y + 14, 12, 2, col);
	/* Upper funnel */
	pf_gfx_rect(g, x + 1, y + 2, 10, 2, col);
	pf_gfx_rect(g, x + 2, y + 4, 8, 2, col);
	pf_gfx_rect(g, x + 4, y + 6, 4, 2, col);
	/* Pinch & lower funnel */
	pf_gfx_rect(g, x + 5, y + 8, 2, 1, col);
	pf_gfx_rect(g, x + 4, y + 9, 4, 1, col);
	pf_gfx_rect(g, x + 2, y + 10, 8, 2, col);
	pf_gfx_rect(g, x + 1, y + 12, 10, 2, col);
	/* Hollow interior of upper & lower bulbs */
	pf_gfx_rect(g, x + 3, y + 3, 6, 1, g->th.bg);
	pf_gfx_rect(g, x + 4, y + 4, 4, 2, g->th.bg);
	pf_gfx_rect(g, x + 3, y + 12, 6, 2, g->th.bg);
}

static void draw_datablock(pf_gfx *g, const cJSON *s, const cJSON *primary, const char *mode, const char *units, bool blink, unsigned tick, int x, int y, int w, int h, bool compact, int focus)
{
	(void)focus;
	(void)units;
	g_hop_h = 0;
	g_sp_h = 0;

	/* Split the 3rd column into two rows with a 1px horizontal divider:
	 * Top row: Mode (Hold, Smoke, Startup, Finish, Monitor, Manual, Stop)
	 * Bottom row: Setting (225, P-2, 3:07, etc.) */
	int top_h = h / 2;
	int bot_y = y + top_h + 1;
	int bot_h = h - top_h - 1;
	pf_gfx_rect(g, x, y + top_h, w, 1, g->th.line);

	/* One cohesive font scale across every mode */
	int mode_px = compact ? 28 : 32;
	while (mode_px > 16 && (pf_gfx_text_width(B, mode_px, "Monitor") > w - 8 || pf_gfx_text_width(B, mode_px, "Startup") > w - 8)) mode_px--;
	int val_px = compact ? 44 : 52;
	while (val_px > 22 && (pf_gfx_number_width(B, val_px, "8:88") > w - 8 || pf_gfx_line_height(B, val_px) > bot_h - 6)) val_px -= 2;
	int mode_h = pf_gfx_line_height(B, mode_px);

	double sp = pf_json_num((cJSON *)s, "setpoint", 0);
	double remaining = pf_json_num((cJSON *)s, "timers.mode_remaining", 0);
	char mstr[20] = "", vstr[20] = "";
	uint16_t mcol = g->th.text;
	uint16_t vcol = g->th.text;

	bool trans_mode = false;
	bool show_countdown_icon = false;
	uint16_t trans_fill = g->th.accent;
	if (!strcmp(mode, "Hold") && sp > 0) {
		bool reached = pf_json_bool((cJSON *)s, "target_reached", true);
		double sp_eta = pf_json_num((cJSON *)s, "setpoint_eta_s", -1);
		bool show_eta = !reached && sp_eta > 0 && (((tick / 4u) & 1u) != 0);
		if (show_eta) {
			const cJSON *pt = primary ? cJSON_GetObjectItem((cJSON *)primary, "temp") : NULL;
			bool cooling = cJSON_IsNumber(pt) && pt->valuedouble > sp + 1.0;
			snprintf(mstr, sizeof mstr, "%s", cooling ? "Cooling" : "Heating");
			mcol = cooling ? g->th.info : g->th.accent;
			fmt_clock(vstr, sizeof vstr, sp_eta);
			vcol = g->th.text;
			show_countdown_icon = true;
		} else {
			snprintf(mstr, sizeof mstr, "Hold");
			snprintf(vstr, sizeof vstr, "%.0f", sp);
			vcol = g->th.accent;
		}
		g_sp_h = bot_h;
	} else if (!strcmp(mode, "Smoke")) {
		snprintf(mstr, sizeof mstr, "Smoke");
		snprintf(vstr, sizeof vstr, "P-%d", pf_set_int("cycle_data.PMode", 2) % 100);
	} else if (!strcmp(mode, "Startup") || !strcmp(mode, "Relight")) {
		bool proven = pf_json_bool((cJSON *)s, "smart_start.proven", false);
		if (!strcmp(mode, "Relight")) snprintf(mstr, sizeof mstr, "Relight");
		else snprintf(mstr, sizeof mstr, "%s", proven ? "Start 2/2" : "Startup");
		if (remaining > 0) fmt_clock(vstr, sizeof vstr, remaining);
		trans_mode = true;
		trans_fill = g->th.accent;
	} else if (!strcmp(mode, "Shutdown")) {
		snprintf(mstr, sizeof mstr, "Finish");
		if (remaining > 0) fmt_clock(vstr, sizeof vstr, remaining);
		trans_mode = true;
		trans_fill = g->th.info;
	} else if (!strcmp(mode, "Prime")) {
		snprintf(mstr, sizeof mstr, "Prime");
		if (remaining > 0) fmt_clock(vstr, sizeof vstr, remaining);
		trans_mode = true;
		trans_fill = g->th.accent;
	} else if (!strcmp(mode, "Error")) {
		snprintf(mstr, sizeof mstr, "%.10s", pf_json_str((cJSON *)s, "safety.error_code", "ERROR"));
		mcol = g->th.danger;
		snprintf(vstr, sizeof vstr, "MENU");
		vcol = g->th.muted;
	} else if (!strcmp(mode, "Monitor")) {
		snprintf(mstr, sizeof mstr, "Monitor");
	} else if (!strcmp(mode, "Manual")) {
		snprintf(mstr, sizeof mstr, "Manual");
	} else {
		snprintf(mstr, sizeof mstr, "Stop");
	}

	int cx = x + w / 2;
	int mpx = mode_px;
	while (mpx > 12 && pf_gfx_text_width(B, mpx, mstr) > w - 8) mpx--;
	mode_h = pf_gfx_line_height(B, mpx);
	if (trans_mode) {
		/* Flash text only on transition modes (Startup, Relight, Finish, Prime) — keep the box steady. */
		if (!blink) pf_gfx_text_center(g, B, mpx, cx, y + (top_h - mode_h) / 2, mstr, trans_fill);
	} else {
		pf_gfx_text_center(g, B, mpx, cx, y + (top_h - mode_h) / 2, mstr, mcol);
	}

	bool lid_open = pf_json_bool((cJSON *)s, "lid_open", false);
	bool lid_rec = pf_json_bool((cJSON *)s, "lid_recovering", false);
	if (lid_open || lid_rec) {
		uint16_t fill = lid_open ? g->th.danger : g->th.info;
		const char *lbl = lid_open ? "LID OPEN" : "RECOVER";
		int lpx = 18;
		while (lpx > 12 && pf_gfx_text_width(B, lpx, lbl) > w - 8) lpx--;
		int ly = bot_y + (bot_h - pf_gfx_line_height(B, lpx)) / 2;
		if (!blink) {
			pf_gfx_rect(g, x, bot_y, w, bot_h, fill);
			pf_gfx_text_center(g, B, lpx, cx, ly, lbl, on_fill_text(g, fill));
		} else {
			pf_gfx_text_center(g, B, lpx, cx, ly, lbl, fill);
		}
	} else if (vstr[0]) {
		int icon_w = show_countdown_icon ? 16 : 0;
		int vpx = val_px;
		while (vpx > 16 && pf_gfx_text_width(B, vpx, vstr) + icon_w > w - 8) vpx -= 2;
		int vh = pf_gfx_line_height(B, vpx);
		int vy = bot_y + (bot_h - vh) / 2;
		if (show_countdown_icon) {
			int tw = pf_gfx_text_width(B, vpx, vstr);
			int total_w = icon_w + tw;
			int sx = cx - total_w / 2;
			draw_countdown_glyph(g, sx, bot_y + (bot_h - 16) / 2, mcol);
			pf_gfx_text(g, B, vpx, sx + icon_w, vy, vstr, vcol);
		} else {
			pf_gfx_text_center(g, B, vpx, cx, vy, vstr, vcol);
		}
	}
}

static void draw_pit(pf_gfx *g, const cJSON *s, const cJSON *primary, const char *units, const char *mode,
                     int box_x, int box_y, int box_w, int box_h, int big, bool focused)
{
	(void)units;
	bool stopped = !strcmp(mode, "Stop");
	bool valid = primary && cJSON_IsNumber(cJSON_GetObjectItem((cJSON *)primary, "temp"));
	char v[8];
	fmt_temp(v, sizeof v, valid ? cJSON_GetObjectItem((cJSON *)primary, "temp") : NULL);
	if (stopped) { snprintf(v, sizeof v, "0"); valid = false; }
	uint16_t c = focused ? sel_ink(g) : valid ? g->th.text : g->th.muted;

	const cJSON *osc = (!strcmp(mode, "Hold") && s) ? cJSON_GetObjectItem((cJSON *)s, "pit_osc") : NULL;
	bool show_osc = osc && cJSON_IsTrue(cJSON_GetObjectItem((cJSON *)osc, "valid"));
	int osc_px = 18;
	int osc_top = 0, osc_vh = 0;
	if (show_osc) pf_gfx_text_vbounds(B, osc_px, "+0", &osc_top, &osc_vh);

	int maxw = box_w - 12;
	int max_vh = show_osc ? (box_h - 2 * (osc_vh + 6)) : (box_h - 10);
	if (max_vh < 32) max_vh = 32;
	int top_off = 0, vis_h = 0;
	while (big > 40) {
		pf_gfx_text_vbounds(B, big, v, &top_off, &vis_h);
		if (pf_gfx_number_width(B, big, v) <= maxw && vis_h <= max_vh) break;
		big -= 2;
	}
	pf_gfx_text_vbounds(B, big, v, &top_off, &vis_h);
	int y = box_y + (box_h - vis_h) / 2 - top_off;
	pf_gfx_text_center(g, B, big, box_x + box_w / 2, y, v, c);

	if (show_osc) {
		double pval = pf_json_num((cJSON *)osc, "plus", 0);
		double mval = pf_json_num((cJSON *)osc, "minus", 0);
		if (pval < 0) pval = 0;
		if (mval < 0) mval = 0;
		char mstr[16], pstr[16];
		snprintf(mstr, sizeof mstr, "-%.0f", mval);
		snprintf(pstr, sizeof pstr, "+%.0f", pval);
		int oy = box_y + 4 - osc_top;
		pf_gfx_text(g, B, osc_px, box_x + 6, oy, mstr, g->th.text);
		pf_gfx_text_right(g, B, osc_px, box_x + box_w - 6, oy, pstr, g->th.text);
	}
}

/* food probe card: name + Bluetooth signal, big temperature, target and time-to-target.
 * Done probes flash green; 5 °F (3 °C) over the target flash orange; 10 °F (6 °C) over flash red.
 * The flash alternates between a filled card and an outlined card on each display tick. */
static void fmt_eta(char *out, size_t n, double secs)
{
	int m = (int)(secs / 60 + 0.5);
	if (m < 1) m = 1;
	if (m > 99 * 60 + 59) m = 99 * 60 + 59;
	if (m >= 60) snprintf(out, n, "%dh%02d", (m / 60) % 100, m % 60); else snprintf(out, n, "%dm", m % 60);
}

/* A one-pixel outline that follows the same corner as the block it surrounds.
 *
 * Every selection on this panel is a rounded block with an outline around it, and the outline was
 * a square frame: at each corner it stepped outside the shape it was meant to trace. On an orange
 * row against a dark card nobody saw it; on the red Stop row, where the outline is white, it read
 * as a stray box drawn around the word. One shape for all of them, so a selected row looks like a
 * selected row wherever it is. */
static void pf_sel_ring(pf_gfx *g, int x, int y, int w, int h, int r, uint16_t edge, uint16_t fill)
{
	pf_gfx_rrect(g, x, y, w, h, r, edge);
	pf_gfx_rrect(g, x + 1, y + 1, w - 2, h - 2, r > 1 ? r - 1 : r, fill);
}

static void draw_rotate_glyph(pf_gfx *g, int x, int y, uint16_t c)
{
	/* Compact 11x11 counter-clockwise rotate arrow for flip/step indicator */
	pf_gfx_arc(g, x + 5, y + 6, 3, 5, 195, 495, c);
	pf_gfx_line(g, x + 1, y + 2, x + 1, y + 6, 1.5, c);
	pf_gfx_line(g, x + 1, y + 6, x + 5, y + 6, 1.5, c);
}

static void draw_probe_col(pf_gfx *g, const cJSON *p, const char *units, bool blink, unsigned tick, int x, int y, int w, int ch, bool focused)
{
	const cJSON *tv = cJSON_GetObjectItem((cJSON *)p, "temp");
	const char *p_alert = pf_json_str((cJSON *)p, "alert", "");
	bool has_alert = p_alert[0] != 0;
	bool resting = pf_json_bool((cJSON *)p, "resting", false);
	bool rest_done = pf_json_bool((cJSON *)p, "rest_done", false);
	double rest_rem = pf_json_num((cJSON *)p, "rest_remaining_s", -1);
	double target = pf_json_num((cJSON *)p, "target", 0), eta = pf_json_num((cJSON *)p, "eta_s", -1);
	const char *nstep = pf_json_str((cJSON *)p, "next_step", "");
	double nstep_temp = pf_json_num((cJSON *)p, "next_step_temp", 0);
	double eta_step = pf_json_num((cJSON *)p, "eta_step_s", -1);
	bool valid = cJSON_IsNumber(tv), hit = target > 0 && valid && tv->valuedouble >= target;
	bool wireless = pf_json_bool((cJSON *)p, "wireless", false);
	double over = hit ? tv->valuedouble - target : 0, step = units[0] == 'C' ? 3 : 5;
	uint16_t alert = has_alert ? ((!strcmp(p_alert, "HIGH") || !strcmp(p_alert, "LOW")) ? g->th.danger : g->th.accent)
	                           : (over >= 2 * step ? g->th.danger : over >= step ? g->th.accent : g->th.ok);
	bool flashing = hit || has_alert;
	if (focused) alert = sel_plate(g);
	bool filled = focused || (flashing && !blink);
	/* Squared-off uniform table cell */
	if (filled) {
		pf_gfx_rect(g, x, y, w, ch, alert);
	} else {
		pf_gfx_rect(g, x, y, w, ch, g->th.bg);
		if (flashing) {
			pf_gfx_rect(g, x, y, w, ch, alert);
			pf_gfx_rect(g, x + 3, y + 3, w - 6, ch - 6, g->th.bg);
		}
	}
	uint16_t fink = focused ? sel_ink(g) : on_fill_text(g, alert);
	uint16_t tc = filled ? fink : flashing ? alert : valid ? g->th.text : g->th.muted;
	uint16_t mc = filled ? fink : flashing ? alert : g->th.muted;
	uint16_t rune = filled ? fink : g->th.info;
	uint16_t bar_off = filled ? g->th.bg : g->th.line;
	char name[12], t[8], tg[12] = "", et[12] = "";
	snprintf(name, sizeof name, "%.8s", pf_json_str((cJSON *)p, "name", "?"));
	upper(name);
	fmt_temp(t, sizeof t, tv);

	/* 2-second cycle (4 ticks at 2 Hz):
	 *   Top-right: BT+signal <-> battery%
	 *   Bottom-left + Bottom-right: next step (rotate icon + temp + step ETA) <-> final target (temp + final ETA) */
	bool phase = ((tick / 4) & 1) != 0;
	bool has_step = !has_alert && !resting && !hit && nstep[0] && (nstep_temp > 0 || eta_step > 0);
	bool show_step = has_step && (!(target > 0) || !phase);

	if (show_step) {
		if (nstep_temp > 0) snprintf(tg, sizeof tg, "%.0f", nstep_temp);
		else { snprintf(tg, sizeof tg, "%.6s", nstep); upper(tg); }
		if (eta_step > 0) fmt_eta(et, sizeof et, eta_step);
	} else {
		if (target > 0) snprintf(tg, sizeof tg, "%.0f", target);
		if (resting) {
			if (rest_done) snprintf(et, sizeof et, "REST");
			else if (rest_rem > 0) fmt_eta(et, sizeof et, rest_rem);
			else snprintf(et, sizeof et, "REST");
		} else if (has_alert) {
			snprintf(et, sizeof et, "%.8s", p_alert);
			upper(et);
		} else if (target > 0 && !hit && eta > 0) {
			fmt_eta(et, sizeof et, eta);
		}
	}

	int battery = wireless ? (int)pf_json_num((cJSON *)p, "battery", -1) : -2;
	int sig = wireless ? (int)pf_json_num((cJSON *)p, "signal", 0) : 0;
	if (sig < 0) sig = 0;
	if (sig > 4) sig = 4;
	uint16_t tgc = filled ? fink : tc == alert ? alert : g->th.accent;
	uint16_t dim = filled ? fink : has_alert ? alert : g->th.muted;
	uint16_t batc = filled ? fink : battery <= 20 && battery >= 0 ? g->th.danger : g->th.text;
	char bat[6] = "";
	if (battery >= 0) snprintf(bat, sizeof bat, "%d%%", battery % 1000);
	else if (battery == -1) snprintf(bat, sizeof bat, "--");

	bool show_bat_top = valid && wireless && bat[0] && phase;
	int bat_px = w >= 90 ? 16 : 14;
	int right_w = !wireless ? 0 : show_bat_top ? (8 + 2 + pf_gfx_text_width(B, bat_px, bat) + 4) : (8 + 2 + 15 + 3);
	int rot_w = show_step ? 14 : 0;

	if (w >= 90) {
		int nx = x + 5, nw = w - 10 - right_w;
		if (nw < 24) nw = 24;
		int px = 15;
		while (px > 10 && pf_gfx_text_width(B, px, name) > nw) px--;
		pf_gfx_text(g, B, px, nx, y + 4, name, mc);
		if (wireless) {
			if (show_bat_top) {
				int bw = pf_gfx_text_width(B, bat_px, bat);
				int bx = x + w - 4 - bw;
				int bbase = y + 3 + pf_gfx_ascent(B, bat_px);
				pf_gfx_battery(g, bx - 10, bbase - 13, battery, batc, batc);
				pf_gfx_text(g, B, bat_px, bx, y + 3, bat, batc);
			} else {
				int sx = x + w - 4 - 15;
				pf_gfx_bt_rune(g, sx - 2 - 8, y + 5, rune);
				pf_gfx_signal(g, sx, y + 4, sig, rune, bar_off);
			}
		}
		int tsz = 42;
		while (tsz > 22 && pf_gfx_number_width(B, tsz, t) > w - 8) tsz -= 2;
		pf_gfx_text_center(g, B, tsz, x + w / 2, y + 19 + (42 - tsz) / 2, t, tc);
		/* Unified bottom row: ETA + step/target share one font size and baseline. */
		int bot_px = 19;
		if (et[0] && tg[0]) {
			int avail = w - 10;
			while (bot_px > 12) {
				int lw = pf_gfx_text_width(B, bot_px, et);
				int rw = rot_w + pf_gfx_text_width(B, bot_px, tg);
				if (lw + 4 + rw <= avail) break;
				bot_px--;
			}
		}
		int by = y + ch - pf_gfx_line_height(B, bot_px) - 2;
		if (et[0]) pf_gfx_text(g, B, bot_px, x + 5, by, et, dim);
		if (tg[0]) {
			int tw = pf_gfx_text_width(B, bot_px, tg);
			if (show_step) {
				int base = by + pf_gfx_ascent(B, bot_px);
				draw_rotate_glyph(g, x + w - 5 - tw - 14, base - 11, tgc);
			}
			pf_gfx_text_right(g, B, bot_px, x + w - 5, by, tg, tgc);
		}
	} else {   /* narrow (portrait): name left, BT+signal / battery right */
		name[6] = 0;
		int nx = x + 4, nw = w - 8 - right_w;
		if (nw < 20) nw = 20;
		int px = 13;
		while (px > 9 && pf_gfx_text_width(B, px, name) > nw) px--;
		pf_gfx_text(g, B, px, nx, y + 4, name, mc);
		if (wireless) {
			if (show_bat_top) {
				int bw = pf_gfx_text_width(B, bat_px, bat);
				int bx = x + w - 4 - bw;
				int bbase = y + 3 + pf_gfx_ascent(B, bat_px);
				pf_gfx_battery(g, bx - 10, bbase - 13, battery, batc, batc);
				pf_gfx_text(g, B, bat_px, bx, y + 3, bat, batc);
			} else {
				int sx = x + w - 4 - 15;
				pf_gfx_bt_rune(g, sx - 2 - 8, y + 5, rune);
				pf_gfx_signal(g, sx, y + 4, sig, rune, bar_off);
			}
		}
		int tsz = 34;
		while (tsz > 18 && pf_gfx_number_width(B, tsz, t) > w - 8) tsz -= 2;
		pf_gfx_text_center(g, B, tsz, x + w / 2, y + 20 + (34 - tsz) / 2, t, tc);
		int bot_px = 17;
		if (et[0] && tg[0]) {
			int avail = w - 8;
			while (bot_px > 11) {
				int lw = pf_gfx_text_width(B, bot_px, et);
				int rw = rot_w + pf_gfx_text_width(B, bot_px, tg);
				if (lw + 3 + rw <= avail) break;
				bot_px--;
			}
		}
		int by = y + ch - pf_gfx_line_height(B, bot_px) - 2;
		if (et[0]) pf_gfx_text(g, B, bot_px, x + 4, by, et, dim);
		if (tg[0]) {
			int tw = pf_gfx_text_width(B, bot_px, tg);
			if (show_step) {
				int base = by + pf_gfx_ascent(B, bot_px);
				draw_rotate_glyph(g, x + w - 4 - tw - 14, base - 11, tgc);
			}
			pf_gfx_text_right(g, B, bot_px, x + w - 4, by, tg, tgc);
		}
	}
}

static void render_main(pf_gfx *g, const cJSON *s, const pf_ui_state *ui)
{
	const char *mode = pf_json_str((cJSON *)s, "mode", "Stop");
	const char *units = pf_json_str((cJSON *)s, "units", "F");
	int W = g->vw, H = g->vh;
	bool landscape = g->w > g->h;
	draw_banner(g, s, mode, ui->blink);

	const cJSON *probes = cJSON_GetObjectItem((cJSON *)s, "probes");
	const cJSON *primary = NULL, *food[3] = { 0 }, *p;
	cJSON_ArrayForEach(p, probes) {
		if (!strcmp(pf_json_str((cJSON *)p, "role", ""), "Primary")) { primary = p; break; }
	}
	int nf = main_food(s, food, 3);

	/* The main screen is purely a status display: rotating or pressing the encoder opens the menu.
	 * Unified 3-column grid: Col 0+1 = Pit temp, Col 2 = Mode (top) / Setting (bottom). */
	int top = H - 86;
	int mid_top = 32, mid_h = (top - 1) - mid_top;
	int cw = W / 3;
	int x2 = 2 * cw;
	if (landscape) {
		pf_gfx_rect(g, x2, mid_top, 1, mid_h, g->th.line);
		draw_datablock(g, s, primary, mode, units, ui->blink, ui->tick, x2 + 1, mid_top, W - x2 - 1, mid_h, true, DB_FOCUS_NONE);
		draw_pit(g, s, primary, units, mode, 0, mid_top, x2, mid_h, 140, false);
		if (nf == 0) pf_gfx_text(g, R, 16, 8, top + 22, "No food probes enabled", g->th.muted);
	} else {
		draw_pit(g, s, primary, units, mode, 0, mid_top, W, 178 - mid_top, 128, false);
		draw_datablock(g, s, primary, mode, units, ui->blink, ui->tick, 0, 178, W, top - 179, false, DB_FOCUS_NONE);
	}
	/* Squared-off uniform 3-slot probe table along the bottom */
	int table_h = H - top;
	if (nf > 0) {
		pf_gfx_rect(g, 0, top - 1, W, 1, g->th.line);
		for (int i = 0; i < 3; i++) {
			int cx = i * cw;
			int sw = (i == 2) ? (W - cx) : cw;
			if (i < nf) {
				draw_probe_col(g, food[i], units, ui->blink, ui->tick, cx, top, sw, table_h, false);
			}
			if (i > 0) pf_gfx_rect(g, cx, top, 1, table_h, g->th.line);
		}
	}
}

/* --------------------------------------------------------------- menu / set point / message */

/* a title bar shared by every screen that is not the grill itself */
static void chrome(pf_gfx *g, const char *title, const cJSON *s, uint16_t fill)
{
	pf_gfx_rect(g, 0, 0, g->vw, 34, fill);
	uint16_t tc = on_fill_text(g, fill);
	pf_gfx_text(g, B, 22, 10, 5, title, tc);
	if (!s) return;
	const char *mode = pf_json_str((cJSON *)s, "mode", "Stop");
	char up[16];
	snprintf(up, sizeof up, "%.12s", mode);
	upper(up);
	pf_gfx_text_right(g, B, 18, g->vw - 10, 8, up, tc);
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
	case PF_LIST_MORE:      return "MORE";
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
	bool root = list == PF_LIST_ROOT;
	int top_y = root ? 4 : 38;
	if (!root) chrome(g, list_title(list), s, g->th.card2);
	int max_vis = root ? 6 : 5;
	int sel = ui->depth > 0 ? ui->stack[ui->depth - 1].index : 0;
	if (n > 0) sel = ((sel % n) + n) % n;
	int vis = n > max_vis ? max_vis : (n > 0 ? n : 1);
	int first = sel - vis / 2;
	if (first > n - vis) first = n - vis;
	if (first < 0) first = 0;
	int avail_h = H - top_y - 4;
	int rowh = avail_h / vis;
	if (rowh > 46) rowh = 46;
	int px = rowh - 8;
	if (px > 28) px = 28;
	if (px < 16) px = 16;
	int y = top_y + (avail_h - rowh * vis) / 2;
	int bar_w = n > vis ? 8 : 0;
	if (bar_w) {
		int tx = W - 10, ty0 = top_y + 2, th = avail_h - 4;
		pf_gfx_rrect(g, tx, ty0, 4, th, 2, g->th.card2);
		int thumb = th * vis / n; if (thumb < 12) thumb = 12;
		int pos = ty0 + (th - thumb) * first / (n - vis);
		pf_gfx_rrect(g, tx, pos, 4, thumb, 2, g->th.text);
	}
	for (int i = first; i < first + vis && i < n; i++) {
		bool is = i == sel;
		uint16_t rowfill = items[i].danger ? g->th.danger : g->th.accent;
		if (is) pf_gfx_rrect(g, 6, y + 1, W - 12 - bar_w - 2, rowh - 3, 7, rowfill);
		uint16_t c = is ? on_fill_text(g, rowfill) : items[i].danger ? g->th.danger : g->th.text;
		int tx = 14;
		if (items[i].icon != PF_ICON_NONE) { draw_icon(g, items[i].icon, 14, y + (rowh - 16) / 2 - 1, c); tx = 38; }
		int rpx = px - 6 < 14 ? 14 : px - 6;
		int rw = items[i].right[0] ? pf_gfx_text_width(B, rpx, items[i].right) + 8 : 0;
		int max_lw = W - 14 - bar_w - tx - rw;
		int lpx = px;
		while (lpx > 16 && pf_gfx_text_width(B, lpx, items[i].label) > max_lw) lpx--;
		int ty = y + (rowh - pf_gfx_line_height(B, lpx)) / 2;
		pf_gfx_text(g, B, lpx, tx, ty, items[i].label, c);
		if (items[i].right[0]) pf_gfx_text_right(g, B, rpx, W - 14 - bar_w, y + (rowh - pf_gfx_line_height(B, rpx)) / 2, items[i].right, is ? c : g->th.muted);
		y += rowh;
	}
}

/* Temperature selector: minimal, high-contrast red number on pure black with a single subtle hint.
 * Pressing confirms, flashes 3x, and returns straight to the main cooking screen. */
static void render_temp(pf_gfx *g, const cJSON *s, const pf_ui_state *ui)
{
	int W = g->vw, H = g->vh;
	const char *units = pf_json_str((cJSON *)s, "units", "F");
	bool cel = units[0] == 'C';
	chrome(g, ui->temp_title, NULL, g->th.card2);

	char v[20], pause[40] = "", guide[40] = "";
	if (ui->temp_kind == 0) {
		snprintf(v, sizeof v, "%.0f", ui->temp_value);
	} else if (ui->temp_kind == 1) {
		snprintf(v, sizeof v, "%.0f MIN", ui->temp_value);
	} else if (ui->temp_kind == 2) {
		snprintf(v, sizeof v, "P%.0f", ui->temp_value);
		snprintf(pause, sizeof pause, "Feed %ds · Pause %ds",
		         pf_set_int("cycle_data.SmokeOnCycleTime", 15) % 1000,
		         (pf_set_int("cycle_data.SmokeOffCycleTime", 45) + 10 * (int)ui->temp_value) % 10000);
		snprintf(guide, sizeof guide, "Lower = Hotter · Higher = Cooler");
	} else {
		snprintf(v, sizeof v, cel ? "%.1f cm" : "%.2f in", ui->temp_value);
	}

	int top = 34, bot = ui->temp_editing ? (H - 30) : (H - 46);
	int avail = bot - top;
	int extra_h = (pause[0] ? 20 : 0) + (guide[0] ? 18 : 0);

	/* Big crisp orange value directly on pure black (flashes 3x on confirm),
	 * centered within the margin-adjusted visible area (g->ox .. g->ox + g->vw). */
	if (!ui->temp_flash_hide) {
		int big = W >= 300 ? 112 : 84;
		while (big > 40 && (pf_gfx_number_width(B, big, v) > W - 24 || pf_gfx_line_height(B, big) > avail - extra_h - 8)) big -= 4;
		int ty = top + (avail - pf_gfx_line_height(B, big) - extra_h) / 2;
		pf_gfx_text_center(g, B, big, W / 2, ty, v, g->th.accent);
		int sy = ty + pf_gfx_line_height(B, big) + 4;
		if (pause[0]) { pf_gfx_text_center(g, B, 14, W / 2, sy, pause, g->th.text); sy += 18; }
		if (guide[0]) pf_gfx_text_center(g, R, 13, W / 2, sy, guide, g->th.muted);
	}

	if (ui->temp_editing) {
		pf_gfx_text_center(g, R, 13, W / 2, H - 24, "Press to Set", g->th.muted);
	} else {
		int bw = (W - 22) / 2, by = H - 42;
		bool on_back = ui->temp_focus == 2, on_act = ui->temp_focus == 1;
		pf_gfx_rrect(g, 8, by, bw, 36, 7, on_back ? g->th.accent : g->th.card2);
		pf_gfx_text_center(g, B, 17, 8 + bw / 2, by + (36 - pf_gfx_line_height(B, 17)) / 2, "Back", on_back ? g->th.accent_text : g->th.text);
		pf_gfx_rrect(g, W - 8 - bw, by, bw, 36, 7, on_act ? g->th.ok : g->th.card2);
		pf_gfx_text_center(g, B, 17, W - 8 - bw / 2, by + (36 - pf_gfx_line_height(B, 17)) / 2, ui->temp_button, on_act ? on_fill_text(g, g->th.ok) : g->th.text);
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
	draw_pit(g, NULL, primary, pf_json_str((cJSON *)s, "units", "F"), "Monitor", 0, 38, W, pit_h, big, false);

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

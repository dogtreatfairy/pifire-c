import { PF, el, api, cmd, onStatus, fmtTemp, fmtTime, degUnit, fmtDur, dialog, pushScreen, numberDialog, toast, confirmDialog, segmented, selectBox, actionBtn, itemRow, iconBtn, actionBar, patchSettings, screenActions, transferRow } from '../app.js';
import { fmtEta, btIcon, sigBars, battIcon } from './probes.js';
import { icon as lucide, MODE_ICON } from '../icons.js';
/* The same condition cards, rows and picker the notification editor is made of. A step ending is
   the same kind of question -- "when is this true" -- and has to be asked in the same shapes.
   See web/conditions.js and docs/design-language.md. */
import { catalogue, condNode, describeNode, condIcon, OP_SYM, fmtSecs, forDurationField, fmtForDuration, haMenuDialog } from '../conditions.js';
import { pickFoodProbes } from './probes.js';
import { buildDock } from './home.js';

/* Doneness presets, in °F and converted for °C users.
 *
 * `carry` is how far the centre keeps climbing after the meat comes off the heat, so the number to
 * cook to is the target minus the carryover. That is the number the probe alarm is set to, because
 * an alert that fires when the meat is already done is an alert that arrives too late. Carryover
 * grows with thickness, so these are the usual figures for a piece you would cook whole: a steak a
 * few degrees, a whole bird more. Cuts taken to tenderness rather than to a temperature, like
 * brisket and ribs, carry nothing worth naming, because you are pulling them when they feel right
 * and then resting them for an hour anyway. */
/* `to` is the rested doneness (or BBQ tenderness milestone), shown large on each row.
 * `carry` > 0 enables dynamic 1D radial heat-transfer + wet-bulb carryover removal prediction
 * (with USDA FSIS Appendix A pasteurization pull floors on poultry, sausage, and pork);
 * `carry === 0` is a direct on-grill pull target for BBQ collagen-render cuts (Brisket, Pulled Pork,
 * Ribs, Crispy Wings). `thick` is the default full cut thickness in inches for the thickness prompt. */
const PRESETS = {
  Beef: [
    { cut: 'Steak / Strip', name: 'Rare', desc: 'Cool red center', to: 125, carry: 10, restType: 'rest_to', restMin: 5, thick: 1.25, steps: [{ name: 'Flip', temp: 100, duration_s: 120 }] },
    { cut: 'Steak / Strip', name: 'Medium rare', desc: 'Warm red center', to: 135, carry: 10, restType: 'rest_to', restMin: 5, thick: 1.25, steps: [{ name: 'Flip', temp: 110, duration_s: 120 }] },
    { cut: 'Steak / Strip', name: 'Medium', desc: 'Warm pink center', to: 145, carry: 9, restType: 'rest_to', restMin: 5, thick: 1.25, steps: [{ name: 'Flip', temp: 120, duration_s: 120 }] },
    { cut: 'Steak / Strip', name: 'Medium well', desc: 'Slightly pink center', to: 155, carry: 8, restType: 'rest_to', restMin: 5, thick: 1.25, steps: [{ name: 'Flip', temp: 130, duration_s: 120 }] },
    { cut: 'Steak / Strip', name: 'Well done', desc: 'Cooked through', to: 165, carry: 7, restType: 'rest_to', restMin: 5, thick: 1.25, steps: [{ name: 'Flip', temp: 140, duration_s: 120 }] },
    { cut: 'Brisket', name: 'Probe tender', desc: 'Paper-wrap · sliceable & juicy', to: 203, carry: 0, restType: 'remove_at', restMin: 120, restMethod: 'foil', thick: 3.25, steps: [
      { name: 'Spritz', duration_s: 10800 },
      { name: 'Spritz', duration_s: 3600 },
      { name: 'Spritz', duration_s: 3600 },
      { name: 'Paper wrap', temp: 165 },
    ] },
    { cut: 'Prime Rib / Roast', name: 'Rare', desc: 'Deep red center', to: 125, carry: 10, restType: 'rest_to', restMin: 20, thick: 4.0, steps: [] },
    { cut: 'Prime Rib / Roast', name: 'Medium rare', desc: 'Rosy edge-to-edge', to: 133, carry: 10, restType: 'rest_to', restMin: 20, thick: 4.0, steps: [] },
    { cut: 'Prime Rib / Roast', name: 'Medium', desc: 'Warm pink center', to: 142, carry: 9, restType: 'rest_to', restMin: 20, thick: 4.0, steps: [] },
    { cut: 'Beef Ribs', name: 'Probe tender', desc: 'Dino / plate short ribs', to: 203, carry: 0, restType: 'remove_at', restMin: 60, restMethod: 'foil', thick: 2.5, steps: [
      { name: 'Spritz', duration_s: 7200 },
      { name: 'Spritz', duration_s: 3600 },
      { name: 'Paper wrap', temp: 170 },
    ] },
    { cut: 'Burgers', name: 'USDA safe', desc: 'Ground beef · juicy', to: 160, carry: 0, restType: 'remove_at', restMin: 3, thick: 0.75, steps: [['Flip', 115]] },
  ],
  Pork: [
    { cut: 'Chops & Loin', name: 'Medium', desc: 'Juicy blush center (USDA safe)', to: 145, carry: 6, restType: 'rest_to', restMin: 5, thick: 1.25, steps: [['Flip', 115]] },
    { cut: 'Chops & Loin', name: 'Medium well', desc: 'Slightly firm & juicy', to: 155, carry: 6, restType: 'rest_to', restMin: 5, thick: 1.25, steps: [['Flip', 125]] },
    { cut: 'Ribs', name: 'Competition bite', desc: 'Clean bite off the bone', to: 195, carry: 0, restType: 'remove_at', restMin: 15, thick: 1.25, steps: [
      { name: 'Spritz', duration_s: 7200 },
      { name: 'Spritz', duration_s: 2700 },
      { name: 'Wrap', temp: 165 },
      { name: 'Unwrap & glaze', temp: 185 },
    ] },
    { cut: 'Ribs', name: 'Fall-off-bone', desc: 'Ultra tender', to: 203, carry: 0, restType: 'remove_at', restMin: 15, thick: 1.25, steps: [
      { name: 'Spritz', duration_s: 7200 },
      { name: 'Spritz', duration_s: 2700 },
      { name: 'Wrap', temp: 165 },
    ] },
    { cut: 'Shoulder / Butt', name: 'Pulled pork', desc: 'Shred-ready pork butt', to: 203, carry: 0, restType: 'remove_at', restMin: 60, restMethod: 'foil', thick: 4.5, steps: [
      { name: 'Spritz', duration_s: 10800 },
      { name: 'Spritz', duration_s: 3600 },
      { name: 'Wrap', temp: 165 },
    ] },
    { cut: 'Pork Belly', name: 'Burnt ends', desc: 'Rendered & caramelized', to: 200, carry: 0, restType: 'remove_at', restMin: 15, thick: 1.5, steps: [['Glaze & braise', 175]] },
    { cut: 'Sausage / Brats', name: 'Cooked through', desc: 'Snappy & USDA safe', to: 160, carry: 0, restType: 'remove_at', restMin: 5, thick: 1.25, steps: [['Flip', 125]] },
  ],
  Chicken: [
    { cut: 'Breast', name: 'Juicy breast', desc: 'FSIS pasteurized white meat', to: 155, carry: 0, restType: 'remove_at', restMin: 5, thick: 1.25, steps: [['Flip', 125]] },
    { cut: 'Breast', name: 'Classic breast', desc: 'Instant USDA safe white meat', to: 165, carry: 0, restType: 'remove_at', restMin: 5, thick: 1.25, steps: [['Flip', 135]] },
    { cut: 'Thigh', name: 'Tender thigh', desc: 'Juicy rendered dark meat', to: 175, carry: 0, restType: 'remove_at', restMin: 5, thick: 1.0, steps: [['Flip', 140]] },
    { cut: 'Thigh', name: 'Fall-apart thigh', desc: 'Ultra tender dark meat', to: 185, carry: 0, restType: 'remove_at', restMin: 5, thick: 1.0, steps: [['Flip', 145]] },
    { cut: 'Leg / Drumstick', name: 'Juicy drumstick', desc: 'Tender dark meat', to: 175, carry: 0, restType: 'remove_at', restMin: 5, thick: 1.25, steps: [['Flip', 140]] },
    { cut: 'Leg / Drumstick', name: 'Crispy skin leg', desc: 'Rendered bite-through skin', to: 185, carry: 0, restType: 'remove_at', restMin: 5, thick: 1.25, steps: [['Flip', 145]] },
    { cut: 'Wings', name: 'Crispy wings', desc: 'Rendered crispy skin', to: 185, carry: 0, restType: 'remove_at', restMin: 3, thick: 0.75, steps: [['Flip', 145]] },
    { cut: 'Whole / Spatchcock', name: 'Whole bird', desc: 'Probe thickest breast', to: 165, carry: 0, restType: 'remove_at', restMin: 15, thick: 2.5, steps: [['Baste', 140]] },
  ],
  Turkey: [
    { cut: 'Breast', name: 'Juicy breast', desc: 'FSIS pasteurized white meat', to: 155, carry: 0, restType: 'remove_at', restMin: 15, thick: 2.5, steps: [['Baste', 130]] },
    { cut: 'Breast', name: 'Classic breast', desc: 'USDA safe white meat', to: 165, carry: 0, restType: 'remove_at', restMin: 15, thick: 2.5, steps: [['Baste', 140]] },
    { cut: 'Thigh', name: 'Tender thigh', desc: 'Rendered dark meat', to: 175, carry: 0, restType: 'remove_at', restMin: 15, thick: 2.0, steps: [['Baste', 145]] },
    { cut: 'Leg / Drumstick', name: 'Smoked leg', desc: 'Tender theme-park style', to: 180, carry: 0, restType: 'remove_at', restMin: 15, thick: 2.0, steps: [['Baste', 145]] },
    { cut: 'Whole Bird', name: 'Whole turkey', desc: 'Probe deepest breast', to: 165, carry: 0, restType: 'remove_at', restMin: 30, thick: 3.5, steps: [['Baste', 135]] },
  ],
  'Fish & Seafood': [
    { cut: 'Salmon / Trout', name: 'Silky medium-rare', desc: 'Translucent tender center', to: 125, carry: 5, restType: 'rest_to', restMin: 3, thick: 1.0, steps: [] },
    { cut: 'Salmon / Trout', name: 'Medium', desc: 'Moist & gently flaky', to: 135, carry: 5, restType: 'rest_to', restMin: 3, thick: 1.0, steps: [] },
    { cut: 'Salmon / Trout', name: 'Flaky well', desc: 'USDA opaque & flaky', to: 145, carry: 0, restType: 'remove_at', restMin: 3, thick: 1.0, steps: [] },
    { cut: 'Whitefish', name: 'Just flaky', desc: 'Halibut, cod, mahi, snapper', to: 135, carry: 0, restType: 'remove_at', restMin: 3, thick: 1.0, steps: [] },
    { cut: 'Whitefish', name: 'Classic flaky', desc: 'Opaque & firm flakes', to: 145, carry: 0, restType: 'remove_at', restMin: 3, thick: 1.0, steps: [] },
    { cut: 'Tuna / Swordfish', name: 'Seared rare', desc: 'Cool ruby center', to: 115, carry: 5, restType: 'rest_to', restMin: 3, thick: 1.25, steps: [['Flip', 90]] },
    { cut: 'Tuna / Swordfish', name: 'Medium rare', desc: 'Warm pink center', to: 125, carry: 5, restType: 'rest_to', restMin: 3, thick: 1.25, steps: [['Flip', 100]] },
    { cut: 'Tuna / Swordfish', name: 'Medium', desc: 'Firm & juicy steak', to: 135, carry: 5, restType: 'rest_to', restMin: 3, thick: 1.25, steps: [['Flip', 110]] },
  ],
  Lamb: [
    { cut: 'Chops & Rack', name: 'Rare', desc: 'Deep red center', to: 125, carry: 7, restType: 'rest_to', restMin: 5, thick: 1.25, steps: [['Flip', 100]] },
    { cut: 'Chops & Rack', name: 'Medium rare', desc: 'Rosy tender center', to: 135, carry: 7, restType: 'rest_to', restMin: 5, thick: 1.25, steps: [['Flip', 110]] },
    { cut: 'Chops & Rack', name: 'Medium', desc: 'Warm pink center', to: 145, carry: 7, restType: 'rest_to', restMin: 5, thick: 1.25, steps: [['Flip', 120]] },
    { cut: 'Leg of Lamb', name: 'Medium rare', desc: 'Rosy roast center', to: 135, carry: 8, restType: 'rest_to', restMin: 15, thick: 3.5, steps: [] },
    { cut: 'Leg of Lamb', name: 'Medium', desc: 'Warm pink roast', to: 145, carry: 8, restType: 'rest_to', restMin: 15, thick: 3.5, steps: [] },
    { cut: 'Shoulder', name: 'Pulled lamb', desc: 'Shred-ready smoked shoulder', to: 203, carry: 0, restType: 'remove_at', restMin: 45, restMethod: 'foil', thick: 3.5, steps: [
      { name: 'Spritz', duration_s: 7200 },
      { name: 'Wrap', temp: 165 },
    ] },
  ],
  'Venison & Game': [
    { cut: 'Backstrap / Loin', name: 'Rare', desc: 'Lean & ultra tender', to: 125, carry: 6, restType: 'rest_to', restMin: 5, thick: 1.5, steps: [['Flip', 100]] },
    { cut: 'Backstrap / Loin', name: 'Medium rare', desc: 'Warm red center', to: 132, carry: 6, restType: 'rest_to', restMin: 5, thick: 1.5, steps: [['Flip', 105]] },
    { cut: 'Roast', name: 'Medium rare', desc: 'Sliced thin against grain', to: 135, carry: 8, restType: 'rest_to', restMin: 15, thick: 3.0, steps: [] },
  ],
  Duck: [
    { cut: 'Breast', name: 'Medium rare', desc: 'Crispy skin · rosy breast', to: 135, carry: 6, restType: 'rest_to', restMin: 5, thick: 1.0, steps: [['Flip', 105]] },
    { cut: 'Whole / Legs', name: 'Crispy duck', desc: 'Rendered dark meat', to: 170, carry: 0, restType: 'remove_at', restMin: 15, thick: 2.0, steps: [] },
  ],
};
const DONENESS_SWATCH = {
  Rare: '#9E1F28', 'Medium rare': '#C83A3A', Medium: '#D96459', 'Medium well': '#B56E4C', 'Well done': '#7A4E38',
  'Wrap point': '#C46822', 'Probe tender': '#FF7A00', 'Pulled pork': '#FF7A00',
  'Bend test': '#E8681C', 'Fall-off-bone': '#C95414', 'Chops and loin': '#D97C54',
  'Juicy breast': '#D99432', 'Classic breast': '#C97B24', Thighs: '#B8651B', 'Crispy wings': '#A35212',
  Breast: '#D98A32', 'Whole bird': '#C97B24', Salmon: '#F47265', Flaky: '#38BDF8', 'Cooked through': '#B55A3C',
};
const AFTER = [[0, 'Notify Only'], [1, 'Keep Warm'], [2, 'Shutdown']];
const toUser = (f) => (PF.units === 'C' ? Math.round((f - 32) * 5 / 9) : f);
const deltaUser = (f) => (PF.units === 'C' ? Math.round(f * 5 / 9) : f);
const thickUnit = () => (PF.units === 'C' ? 'cm' : 'in');
const toUserThick = (inVal) => (PF.units === 'C' ? Math.round(inVal * 2.54 * 2) / 2 : inVal);
const fmtThick = (v) => (PF.units === 'C' ? `${Number(v.toFixed(1))} cm` : `${Number(v.toFixed(2))}"`);
const alphaCmp = (a, b) => String(a || '').localeCompare(String(b || ''), undefined, { numeric: true, sensitivity: 'base' });
const groupCmp = (a, b) => {
  const an = String(a?.name ?? a ?? ''), bn = String(b?.name ?? b ?? '');
  const ac = an.toLowerCase() === 'custom', bc = bn.toLowerCase() === 'custom';
  if (ac !== bc) return ac ? 1 : -1;
  return alphaCmp(an, bn);
};
const tempCmp = (a, b) => (Number(a?.to || 0) - Number(b?.to || 0)) || alphaCmp(a?.name, b?.name);
const THICK_OPTS_IN = [0.5, 0.75, 1.0, 1.25, 1.5, 2.0, 3.0, 4.5];

/* Shared clipboard for Cut / Copy / Paste across recipes, condition trees, and cook sequences. */
const CLIP = {};
function clipSet(slot, data) {
  const copy = structuredClone(data);
  CLIP[slot] = copy;
  try { sessionStorage.setItem(`pf.clip.${slot}`, JSON.stringify(copy)); } catch {}
}
function clipGet(slot) {
  if (CLIP[slot]) return structuredClone(CLIP[slot]);
  try {
    const raw = sessionStorage.getItem(`pf.clip.${slot}`);
    if (raw) { CLIP[slot] = JSON.parse(raw); return structuredClone(CLIP[slot]); }
  } catch {}
  return null;
}

/* Food Library: persistent grouped meat & cook targets stored in settings.notify.food_library.
 * Automatically seeds from the built-in PRESETS on first use and migrates legacy custom_presets.
 * All temperatures returned by getFoodLibrary() are in the user's active PF.units ('F' or 'C'). */
function inferLegacyMeatCut(gName, itemName) {
  const g = String(gName || '').trim();
  const gl = g.toLowerCase();
  const nl = String(itemName || '').toLowerCase();
  if (gl === 'brisket') return { meat: 'Beef', cut: 'Brisket' };
  if (gl === 'ribs') return { meat: 'Pork', cut: 'Ribs' };
  if (gl === 'sausage') return { meat: 'Pork', cut: 'Sausage' };
  if (gl === 'beef') return { meat: 'Beef', cut: nl.includes('brisket') ? 'Brisket' : 'Steak / Strip' };
  if (gl === 'pork') return { meat: 'Pork', cut: nl.includes('pulled') ? 'Shoulder / Butt' : 'Chops & Loin' };
  if (gl === 'chicken') return { meat: 'Chicken', cut: nl.includes('breast') ? 'Breast' : 'Thighs & Wings' };
  if (gl === 'turkey') return { meat: 'Turkey', cut: nl.includes('whole') ? 'Whole Bird' : 'Breast' };
  if (gl === 'lamb') return { meat: 'Lamb', cut: 'Chops & Rack' };
  if (gl === 'fish') return { meat: 'Fish', cut: 'Fillet' };
  return { meat: g || 'Custom', cut: '' };
}

function sanitizeFoodItem(it, cv) {
  return {
    name: String(it.name || '').trim(),
    desc: it.desc || '',
    to: cv ? cv(it.to) : Math.round(it.to),
    restType: it.restType === 'rest_to' ? 'rest_to' : 'remove_at',
    restMin: Math.max(0, Math.round(it.restMin ?? 5)),
    restMethod: it.restMethod === 'foil' ? 'foil' : 'board',
    thick: it.thick > 0 ? it.thick : 1.25,
    learn: it.learn !== false,
    steps: (it.steps || []).map((st) => {
      const o = { name: st.name || 'Step' };
      const t = st.temp > 0 ? (cv ? cv(st.temp) : Math.round(st.temp)) : 0;
      if (t > 0) o.temp = t;
      if (st.duration_s > 0) o.duration_s = Math.round(st.duration_s);
      if (st.for_s > 0) o.for_s = Math.round(st.for_s);
      if (st.match_all) o.match_all = true;
      return o;
    }),
  };
}

function sanitizeCategoryNode(node, cv) {
  return {
    name: String(node.name || '').trim(),
    categories: (node.categories || [])
      .filter((c) => c && c.name && String(c.name).trim())
      .map((c) => sanitizeCategoryNode(c, cv))
      .sort(groupCmp),
    items: (node.items || [])
      .filter((it) => it && it.name && it.to > 0)
      .map((it) => sanitizeFoodItem(it, cv))
      .sort(tempCmp),
  };
}

function buildDefaultFoodLibrary() {
  const convF = (f) => toUser(f);
  const categories = Object.keys(PRESETS).sort(groupCmp).map((gName) => {
    const byCut = new Map();
    const direct = [];
    for (const d of PRESETS[gName]) {
      const item = sanitizeFoodItem({
        name: d.name,
        desc: d.desc || '',
        to: convF(d.to),
        restType: d.restType === 'rest_to' ? 'rest_to' : 'remove_at',
        restMin: d.restMin ?? 5,
        restMethod: d.restMethod === 'foil' ? 'foil' : 'board',
        thick: d.thick || 1.25,
        steps: (d.steps || []).map((st) => Array.isArray(st)
          ? { name: st[0], temp: convF(st[1]), duration_s: 0, match_all: false }
          : { name: st.name || 'Step', temp: st.temp > 0 ? convF(st.temp) : 0, duration_s: st.duration_s || 0, match_all: !!st.match_all }),
      });
      const cut = String(d.cut || '').trim();
      if (cut) {
        if (!byCut.has(cut)) byCut.set(cut, []);
        byCut.get(cut).push(item);
      } else {
        direct.push(item);
      }
    }
    const subCats = Array.from(byCut.entries())
      .map(([name, items]) => ({ name, categories: [], items: items.sort(tempCmp) }))
      .sort(groupCmp);
    return { name: gName, categories: subCats, items: direct.sort(tempCmp) };
  });
  const legacy = PF.settings?.notify?.custom_presets || [];
  const legItems = legacy.filter((c) => c && c.name && c.target > 0).map((c) => {
    const from = c.units || 'F';
    const cv = (v) => (from === PF.units ? Math.round(v) : from === 'C' ? Math.round(v * 9 / 5 + 32) : Math.round((v - 32) * 5 / 9));
    return sanitizeFoodItem({
      name: c.name,
      desc: '',
      to: cv(c.target),
      restType: c.rest ? 'rest_to' : 'remove_at',
      restMin: 5,
      restMethod: 'board',
      thick: 1.25,
      steps: (c.steps || []).map((x) => ({ name: x.name || 'Step', temp: x.temp > 0 ? cv(x.temp) : 0, duration_s: x.duration_s || 0, match_all: !!x.match_all })),
    });
  });
  if (legItems.length) {
    categories.push({ name: 'Custom', categories: [], items: legItems.sort(tempCmp) });
    categories.sort(groupCmp);
  }
  return { version: 3, units: PF.units, categories, items: [] };
}

function getFoodLibrary() {
  const raw = PF.settings?.notify?.food_library;
  if (!raw) return buildDefaultFoodLibrary();
  const from = raw.units || 'F';
  const cv = (v) => (from === PF.units ? Math.round(v) : from === 'C' ? Math.round(v * 9 / 5 + 32) : Math.round((v - 32) * 5 / 9));

  // v3 native recursive tree
  if ((raw.version || 0) >= 3 && Array.isArray(raw.categories)) {
    return {
      version: 3,
      units: PF.units,
      categories: raw.categories
        .filter((c) => c && c.name && String(c.name).trim())
        .map((c) => sanitizeCategoryNode(c, cv))
        .sort(groupCmp),
      items: (raw.items || [])
        .filter((it) => it && it.name && it.to > 0)
        .map((it) => sanitizeFoodItem(it, cv))
        .sort(tempCmp),
    };
  }

  // Migrate legacy v1 / v2 flat groups -> v3 recursive categories
  if (!Array.isArray(raw.groups) || !raw.groups.length) return buildDefaultFoodLibrary();
  const legacyV1 = (raw.version || 1) < 2;
  const byMeat = new Map();
  for (const g of raw.groups) {
    if (!g || !g.name) continue;
    const rawName = String(g.name).trim();
    const items = (g.items || []).filter((it) => it && it.name && it.to > 0);
    if (!items.length) {
      if (!byMeat.has(rawName)) byMeat.set(rawName, { sub: new Map(), direct: [] });
      continue;
    }
    for (const it of items) {
      let destMeat = rawName;
      let cut = String(it.cut || '').trim();
      if (legacyV1 && !cut) {
        const inf = inferLegacyMeatCut(rawName, it.name);
        destMeat = inf.meat;
        cut = inf.cut;
      }
      if (!byMeat.has(destMeat)) byMeat.set(destMeat, { sub: new Map(), direct: [] });
      const bucket = byMeat.get(destMeat);
      const cleanItem = sanitizeFoodItem(it, cv);
      if (cut && cut.toLowerCase() !== 'general') {
        if (!bucket.sub.has(cut)) bucket.sub.set(cut, []);
        bucket.sub.get(cut).push(cleanItem);
      } else {
        bucket.direct.push(cleanItem);
      }
    }
  }
  const categories = Array.from(byMeat.entries())
    .map(([name, b]) => ({
      name,
      categories: Array.from(b.sub.entries())
        .map(([cn, list]) => ({ name: cn, categories: [], items: list.sort(tempCmp) }))
        .sort(groupCmp),
      items: b.direct.sort(tempCmp),
    }))
    .sort(groupCmp);
  return { version: 3, units: PF.units, categories, items: [] };
}

async function saveFoodLibrary(lib) {
  const clean = {
    version: 3,
    units: PF.units,
    categories: (lib.categories || [])
      .filter((c) => c && c.name && String(c.name).trim())
      .map((c) => sanitizeCategoryNode(c, null))
      .sort(groupCmp),
    items: (lib.items || [])
      .filter((it) => it && it.name && it.to > 0)
      .map((it) => sanitizeFoodItem(it, null))
      .sort(tempCmp),
  };
  try { await patchSettings('notify', { food_library: clean }); }
  catch (e) { toast(e.message, true); throw e; }
}

const pathKey = (path) => (path || []).join(' / ');

function findNodeByPath(lib, path) {
  let node = lib;
  for (const seg of (path || [])) {
    const next = (node.categories || []).find((c) => c.name.toLowerCase() === String(seg).toLowerCase());
    if (!next) return null;
    node = next;
  }
  return node;
}

function ensureCategoryPath(lib, path) {
  let node = lib;
  for (const seg of (path || [])) {
    const clean = String(seg || '').trim();
    if (!clean) continue;
    let next = (node.categories || []).find((c) => c.name.toLowerCase() === clean.toLowerCase());
    if (!next) {
      next = { name: clean, categories: [], items: [] };
      node.categories = node.categories || [];
      node.categories.push(next);
    }
    node = next;
  }
  return node;
}

function collectSubtreeItems(node) {
  const out = [...(node?.items || [])];
  for (const c of (node?.categories || [])) out.push(...collectSubtreeItems(c));
  return out;
}

function listCategoryPaths(node, prefix = []) {
  const out = [];
  for (const c of (node?.categories || [])) {
    const p = [...prefix, c.name];
    out.push(p);
    out.push(...listCategoryPaths(c, p));
  }
  return out;
}

function findItemPathByMeta(lib, meatStr, doneName) {
  const wantMeat = String(meatStr || '').trim().toLowerCase();
  const wantDone = String(doneName || '').trim().toLowerCase();
  if (!wantMeat && !wantDone) return null;
  // Exact path match (e.g. "Beef / Steak / Strip" or "Beef")
  if (wantMeat) {
    const segs = wantMeat.split(/\s*[\/·>]\s*/).filter(Boolean);
    const hit = findNodeByPath(lib, segs);
    if (hit) {
      const item = wantDone ? (hit.items || []).find((x) => x.name.toLowerCase() === wantDone) : hit.items?.[0];
      if (item) return { path: segs, item };
    }
  }
  // Recursive search by doneName under top-level meat or anywhere
  const search = (node, p) => {
    for (const it of (node.items || [])) {
      if (wantDone && it.name.toLowerCase() === wantDone && (!wantMeat || p[0]?.toLowerCase() === wantMeat)) {
        return { path: p, item: it };
      }
    }
    for (const c of (node.categories || [])) {
      const r = search(c, [...p, c.name]);
      if (r) return r;
    }
    return null;
  };
  return search(lib, []);
}

/* Flat map kept for recipe-start probe picker compatibility. */
function foodPresetsMap() {
  const lib = getFoodLibrary();
  const map = {};
  for (const c of lib.categories) {
    const all = collectSubtreeItems(c).sort(tempCmp);
    if (all.length) map[c.name] = all;
  }
  if (lib.items.length) map.Custom = [...(map.Custom || []), ...lib.items].sort(tempCmp);
  return map;
}

/* Shared food target puck used identically in Quick Probe Picker AND Food Library. */
function foodTargetPuck(d, { u, selectable = false, selected = false, onClick, trailing = null } = {}) {
  const isRest = d.restType === 'rest_to';
  const seqTxt = d.steps?.length ? d.steps.map((s) => `${s.name}${s.temp > 0 ? ` ${s.temp}${u}` : ''}`).join(', ') : null;
  const sub = [
    d.desc,
    !selectable && isRest && d.thick ? fmtThick(toUserThick(d.thick)) : null,
    d.restMin > 0 ? `${d.restMin}m rest` : null,
    seqTxt,
  ].filter(Boolean).join(' · ');

  const mainBtn = el('button', {
    type: 'button',
    class: `cg-qpick-row${selected ? ' sel' : ''}`,
    onclick: onClick,
  },
    selectable ? el('span', { class: 'cg-qpick-check' }, selected ? lucide('check', 'ic') : null) : null,
    el('span', { class: 'cg-qpick-main' },
      el('span', { class: 'cg-qpick-name' }, d.name),
      sub ? el('span', { class: 'cg-qpick-sub' }, sub) : null),
    el('span', { class: 'cg-qpick-right' },
      el('span', { class: 'cg-qpick-temp' }, `${Math.round(d.to)}${u}`),
      el('span', { class: `cg-qpick-badge ${isRest ? 'rest' : 'final'}` }, isRest ? 'Rest To' : 'Remove At')));

  if (!trailing) return mainBtn;
  return el('div', { class: 'cg-qpick-wrap' }, mainBtn, el('div', { class: 'cg-qpick-trail' }, trailing));
}

/* Prompts for Cut Thickness (and optional Open Board vs Foil/Cooler resting method) so the 1D
 * radial heat-transfer & wet-bulb model knows exact cut geometry from the very first second. */
export async function promptCutOptions(q, { title, defaultTemp = 0, defaultIn = 1.25, isRest = true, restMin = 5 } = {}) {
  return dialog((close) => {
    const isC = PF.units === 'C';
    const u = degUnit();
    const tu = thickUnit();
    const step = isC ? 0.5 : 0.25;
    const minT = isC ? 1.0 : 0.25;
    const maxT = isC ? 18.0 : 7.0;
    const initVal = q?.thickness > 0 ? q.thickness : toUserThick(defaultIn);
    let targetMode = isRest ? 'rest_to' : 'remove_at';
    let restKind = q?.rest_insulated ? 'foil' : 'board';

    const tempIn = el('input', { type: 'text', inputmode: 'decimal', value: String(Math.round(defaultTemp || (isC ? 57 : 135))), 'aria-label': `Cook temperature (${u})` });
    const restIn = el('input', { type: 'text', inputmode: 'numeric', value: String(restMin ?? 5), 'aria-label': 'Rest time (minutes)' });
    const tv = el('input', { type: 'text', inputmode: 'decimal', value: String(initVal), 'aria-label': `Cut thickness (${tu})` });
    const chipsWrap = el('div', { class: 'presets', style: 'margin:8px 0 4px' });
    const presets = isC
      ? [[1.5, '1.5 cm'], [2.0, '2 cm'], [2.5, '2.5 cm'], [3.0, '3 cm'], [4.0, '4 cm'], [5.0, '5 cm'], [7.5, '7.5 cm'], [11.5, '11.5 cm']]
      : [[0.5, '0.5"'], [0.75, '0.75"'], [1.0, '1"'], [1.25, '1.25"'], [1.5, '1.5"'], [2.0, '2"'], [3.0, '3"'], [4.5, '4.5"']];

    const syncChips = () => {
      const cur = parseFloat(tv.value);
      chipsWrap.querySelectorAll('button').forEach((b) => {
        b.classList.toggle('primary', Math.abs(parseFloat(b.dataset.v) - cur) < 0.04);
      });
    };
    for (const [val, lbl] of presets) {
      chipsWrap.append(el('button', {
        class: 'btn sm', type: 'button', 'data-v': String(val),
        onclick: () => { tv.value = String(val); syncChips(); },
      }, lbl));
    }
    tv.addEventListener('input', syncChips);
    const bump = (dir) => {
      const cur = parseFloat(tv.value) || initVal;
      const next = Math.min(maxT, Math.max(minT, Math.round((cur + dir * step) * 100) / 100));
      tv.value = String(next);
      syncChips();
    };
    syncChips();

    const envField = el('div', { class: 'field', hidden: targetMode !== 'rest_to' },
      el('label', {}, 'Resting Environment'),
      segmented([['board', 'Open Board'], ['foil', 'Foil / Cooler']], restKind, (v) => (restKind = v)),
      el('div', { class: 'help', style: 'margin-top:4px' }, 'Open board vents steam; foil or cooler traps heat and pulls earlier.'));

    return el('form', {
      class: 'sheet',
      onsubmit: (e) => {
        e.preventDefault();
        const tVal = parseFloat(tempIn.value);
        if (Number.isNaN(tVal) || tVal <= 0) { tempIn.focus(); return; }
        const v = parseFloat(tv.value);
        if (Number.isNaN(v) || v <= 0) { tv.focus(); return; }
        const rMin = Math.max(0, Math.round(parseFloat(restIn.value) || 0));
        const useRest = targetMode === 'rest_to';
        close({
          targetTemp: Math.round(tVal),
          isRest: useRest,
          thickness: Math.min(maxT, Math.max(minT, v)),
          rest_min: rMin,
          rest_insulated: useRest && restKind === 'foil',
        });
      },
    },
      el('div', { class: 'sheet-head' },
        el('div', {},
          el('h3', {}, title || 'Cook Target Options'),
          el('div', { class: 'muted', style: 'font-size:12px;margin-top:2px' }, 'Auto-filled from preset — customize any value for this cook.'))),
      el('div', { class: 'cg-ha-grid', style: 'margin-top:4px' },
        el('div', { class: 'field', style: 'border-top:0;padding:0' }, el('label', {}, `Cook Temp (${u})`), tempIn),
        el('div', { class: 'field', style: 'border-top:0;padding:0' }, el('label', {}, 'Rest Time (min)'), restIn)),
      el('div', { class: 'field' },
        el('label', {}, 'Target Type'),
        segmented([['rest_to', 'Rest To'], ['remove_at', 'Remove At']], targetMode, (v) => {
          targetMode = v;
          envField.hidden = targetMode !== 'rest_to';
        })),
      el('div', { class: 'field' },
        el('label', {}, `Cut Thickness (${tu})`),
        el('div', { class: 'num-input', style: 'margin-top:4px' },
          el('button', { class: 'btn', type: 'button', onclick: () => bump(-1) }, '−'),
          tv,
          el('span', { class: 'muted' }, tu),
          el('button', { class: 'btn', type: 'button', onclick: () => bump(+1) }, '+')),
        chipsWrap),
      envField,
      el('div', { class: 'btnrow' },
        el('button', { class: 'btn ghost', type: 'button', onclick: () => close(null) }, 'Cancel'),
        el('button', { class: 'btn primary', type: 'submit' }, 'Set Target')));
  });
}

/* The target picker opens on Custom -- a temperature typed, with whatever step alerts it wants, and
 * the presets saved from it -- and a meat is one tap away. Picking a doneness sets the target to the
 * pull temperature, carries the meat, the doneness and what it rests to, and replaces the probe's
 * step alerts with that doneness's own. */
export async function targetDialog(p) {
  return dialog((close) => {
    let after = p.after || 0;
    let meat = p.meat && PRESETS[p.meat] ? p.meat : 'Custom';
    const u = degUnit();

    const now = p.valid ? `${fmtTemp(p.temp)}${u}` : '\u2014';
    const head = el('div', { class: 'sheet-head' },
      el('div', {}, el('h3', {}, p.name), el('div', { class: 'muted' }, `Now ${now}`)),
      p.target > 0 ? el('div', { class: 'sheet-now' }, `${fmtTemp(p.target)}${u}`, el('small', {}, 'set')) : null);

    const chips = el('div', { class: 'chiprow' });
    const list = el('div', { class: 'donelist' });
    /* the note is the plan on the way; the pull is said once, under the large number */
    const summary = (steps, pull) => steps.length ? steps.map(([n, t]) => `${n} ${t}${u}`).join(' \u00b7 ') : `off at ${pull}${u}`;

    /* the probe's step alerts, edited on the Custom tab and saved as they change */
    const cur = (PF.settings?.notify?.probe_steps?.[p.label] || []).map((x) => ({ ...x }));
    const stepsBox = el('div', { class: 'sheet-foot tsteps' });
    const ask = (title, v) => numberDialog(title, v, { min: 32, max: 400, step: 5 });
    const drawSteps = () => {
      stepsBox.innerHTML = '';
      const inner = el('div', { class: 'ios-list' });
      for (const [i, st] of cur.entries()) {
        inner.append(itemRow({
          icon: 'bell', color: '#bf5af2', title: st.name, value: `${st.temp}${u}`, chevron: false,
          onclick: async () => { const v = await ask(st.name, st.temp); if (v != null) { st.temp = v; await saveProbeSteps(p.label, cur); drawSteps(); } },
          actions: [iconBtn('trash-2', `Remove ${st.name}`, { class: 'danger', onclick: async (e) => { e.stopPropagation(); cur.splice(i, 1); await saveProbeSteps(p.label, cur); drawSteps(); } })],
        }));
      }
      const left = STEP_PRESETS.filter(([n]) => !cur.some((x) => x.name === n));
      stepsBox.append(el('label', {}, 'Step Alerts'), cur.length ? inner : null,
        cur.length >= 4 ? null : el('div', { class: 'chiprow steps' },
          left.map(([n, t]) => el('button', { class: 'chip-btn', type: 'button', onclick: async () => {
            cur.push({ name: n, temp: toUser(t) }); await saveProbeSteps(p.label, cur); drawSteps();
          } }, `+ ${n}`)),
          el('button', { class: 'chip-btn', type: 'button', onclick: async () => {
            const v = await ask('Alert At', toUser(140)); if (v != null) { cur.push({ name: 'Alert', temp: v }); await saveProbeSteps(p.label, cur); drawSteps(); }
          } }, '+ Custom')));
    };

    /* `restTo` set: the daemon works out when it comes off from its 1D heat-transfer model */
    const pick = async (target, m, done, rest, steps, restTo = 0, defaultIn = 1.25) => {
      const opts = await promptCutOptions(p, {
        title: [m, done, `${restTo || target}${u}`].filter(Boolean).join(' · '),
        defaultIn,
        isRest: restTo > 0,
      });
      if (!opts) return;
      cur.length = 0;
      for (const [n, t] of steps) cur.push({ name: n, temp: t });
      await saveProbeSteps(p.label, cur);
      close(restTo
        ? { rest: restTo, after, meat: m, done, ...opts }
        : { target, after, meat: m, done, finish: rest || 0, ...opts });
    };

    /* The one-off target is always first: type a number, add its alerts, Set. Naming it saves it
       to the list below; leaving the name blank uses it once. */
    const showCustom = () => {
      /* Off at: the alert fires at the number. Rest to: the number is what it should read after
         resting, and the daemon calls the take-off from how fast it is climbing, aiming 2 degrees
         over so the rest lands on it. */
      let kind = p.rest > 0 ? 'rest' : 'off';
      const tv = el('input', { type: 'text', inputmode: 'decimal', placeholder: u, 'aria-label': 'Target', value: p.rest > 0 ? String(fmtTemp(p.rest)) : p.target > 0 ? String(fmtTemp(p.target)) : '' });
      const nm = el('input', { type: 'text', placeholder: 'Optional', 'aria-label': 'Name' });
      const read = () => { const v = parseFloat(tv.value); if (Number.isNaN(v) || v <= 0) { tv.focus(); return null; } return v; };
      /* the name labels the probe on its own -- no meat in front of it -- and is only kept in the
         list when Save is pressed; Set Target uses it once */
      const setIt = async () => {
        const v = read(); if (v == null) return;
        const name = nm.value.trim();
        const opts = await promptCutOptions(p, {
          title: [name || 'Custom', `${v}${u}`].join(' · '),
          defaultIn: 1.25,
          isRest: kind === 'rest',
        });
        if (!opts) return;
        close(kind === 'rest'
          ? { rest: v, after, meat: '', done: name, ...opts }
          : { target: v, after, meat: '', done: name, finish: 0, ...opts });
      };
      const saveIt = async () => {
        const v = read(); if (v == null) return;
        const name = nm.value.trim();
        if (!name) { nm.focus(); toast('Name Required', true); return; }
        const all = customPresets().filter((x) => x.name !== name);
        all.push({ name, target: v, rest: kind === 'rest', steps: cur.map((x) => ({ ...x })) });
        await saveCustomPresets(all);
        toast(`Saved ${name}`);
        showMeat('Custom');
      };
      list.append(el('form', { class: 'custom-target', onsubmit: (e) => { e.preventDefault(); setIt(); } },
        segmented([['rest', 'Rest To'], ['off', 'Remove At']], kind, (v) => (kind = v)),
        el('div', { class: 'ct-row' },
          el('label', { class: 'field' }, el('span', {}, `Target (${u})`), tv),
          el('label', { class: 'field' }, el('span', {}, 'Name'), nm)),
        /* dismissive or secondary left, committing right */
        el('div', { class: 'btnrow' },
          el('button', { class: 'btn', type: 'button', onclick: saveIt }, 'Save'),
          el('button', { class: 'btn primary', type: 'submit' }, 'Set Target'))));
      list.append(stepsBox);
      drawSteps();
      const saved = customPresets();
      for (const [i, c] of saved.entries()) {
        const steps = (c.steps || []).map((x) => [x.name, x.temp]);
        list.append(el('div', { class: 'done' },
          el('button', { class: 'done-main', type: 'button', style: 'all:unset;cursor:pointer;flex:1;min-width:0', onclick: () => pick(c.target, '', c.name, 0, steps, c.rest ? c.target : 0) },
            el('div', { class: 'done-name' }, c.name),
            el('div', { class: 'done-note' }, steps.length ? summary(steps, c.target) : c.rest ? 'rest to' : 'off at')),
          el('div', { class: 'done-temps' }, el('div', { class: 'done-pull' }, `${c.target}${u}`), c.rest ? el('div', { class: 'done-final' }, 'rested') : null),
          iconBtn('trash-2', `Remove ${c.name}`, { class: 'danger', onclick: async () => { saved.splice(i, 1); await saveCustomPresets(saved); showMeat('Custom'); } })));
      }
    };

    const showMeat = (m) => {
      meat = m;
      chips.querySelectorAll('button').forEach((b) => b.classList.toggle('on', b.dataset.meat === m));
      list.innerHTML = '';
      if (m === 'Custom') { showCustom(); return; }
      const SWATCH = {
        Rare: '#9E1F28', 'Medium rare': '#C83A3A', Medium: '#D96459', 'Medium well': '#B56E4C', 'Well done': '#7A4E38',
        'Probe tender': '#FF7A00', 'Pulled pork': '#FF7A00', 'Bend test': '#E8681C',
        'Chops and loin': '#D97C54', 'Breast 155': '#D98A32', 'Breast 165': '#C97B24', Thighs: '#B8651B',
        'Whole bird': '#C97B24', Flaky: '#38BDF8', 'Cooked through': '#B55A3C',
      };
      for (const d of PRESETS[m]) {
        const done = toUser(d.to), pull = toUser(d.to - d.carry), coast = d.coast ? toUser(d.to + d.coast) : 0;
        const rest = d.carry > 0 ? done : coast;
        const steps = d.steps.map(([n, t]) => [n, toUser(t)]);
        const sw = SWATCH[d.name] || '#FF7A00';
        list.append(el('button', { class: 'done', type: 'button', onclick: () => pick(pull, m, d.name, rest, steps, d.carry > 0 ? done : 0, d.thick || 1.25) },
          el('span', { class: 'done-swatch', style: `background:radial-gradient(circle at 35% 35%, ${sw}, color-mix(in oklab, ${sw} 45%, #120B08))` }),
          el('div', { class: 'done-main' },
            el('div', { class: 'done-name' }, d.name),
            el('div', { class: 'done-note' }, summary(steps, pull))),
          el('div', { class: 'done-temps' },
            el('div', { class: 'done-pull' }, `${done}${u}`),
            d.carry > 0 ? el('div', { class: 'done-final' }, `off \u2248${pull}${u}`) : coast ? el('div', { class: 'done-final' }, `coasts to ${coast}${u}`) : null)));
      }
    };

    for (const m of ['Custom', ...Object.keys(PRESETS)]) chips.append(el('button', { class: 'chip-btn', type: 'button', 'data-meat': m, onclick: () => showMeat(m) }, m));
    showMeat(meat);

    return el('div', { class: 'sheet' }, head, chips, list,
      el('div', { class: 'sheet-foot' },
        el('label', {}, 'At Target'),
        segmented(AFTER, after, (v) => (after = v))),
      /* dismissive left, committing right: see docs/design-language.md */
      el('div', { class: 'btnrow' },
        el('button', { class: 'btn ghost', type: 'button', onclick: () => close(undefined) }, 'Cancel'),
        p.target > 0 ? el('button', { class: 'btn ghost', type: 'button', onclick: async () => { cur.length = 0; await saveProbeSteps(p.label, cur); close({ target: 0, after: 0 }); } }, 'Clear Target') : null));
  });
}

/* Custom presets: a name, a target and its step alerts, saved from the Custom tab. Kept in the
 * grill's settings (notify.custom_presets), with the unit they were saved in so a unit change
 * converts them rather than reading 60 F as 60 C. */
function customPresets() {
  const raw = PF.settings?.notify?.custom_presets || [];
  const conv = (v, from) => (from === PF.units ? v : from === 'C' ? Math.round(v * 9 / 5 + 32) : Math.round((v - 32) * 5 / 9));
  return raw.filter((c) => c && c.name && c.target > 0).map((c) => ({
    name: c.name, target: conv(c.target, c.units || 'F'), rest: !!c.rest,
    steps: (c.steps || []).map((x) => ({ name: x.name, temp: conv(x.temp, c.units || 'F') })),
  }));
}
async function saveCustomPresets(list) {
  try { await patchSettings('notify', { custom_presets: list.map((c) => ({ ...c, units: PF.units })) }); } catch (e) { toast(e.message, true); }
}

/* The steps on the way to the target: a temperature with a name on it that says something once,
 * when it is crossed. It is what MEATER, Chef iQ and Combustion all give you and what actually
 * gets meat cooked properly -- the target is where it comes off, and a step is what you have to be
 * at the grill for before then. Four is enough for flip, wrap, probe-tender and a spare. */
const STEP_PRESETS = [['Flip', 120], ['Wrap', 165], ['Spritz', 150], ['Probe Tender', 198]];

async function saveProbeSteps(label, steps) {
  const all = { ...(PF.settings?.notify?.probe_steps || {}) };
  if (steps.length) all[label] = steps; else delete all[label];
  try { await patchSettings('notify', { probe_steps: all }); } catch (e) { toast(e.message, true); }
}

async function saveProbeTargetRule(label, ruleId) {
  const all = { ...(PF.settings?.notify?.probe_target_rules || {}) };
  if (ruleId) all[label] = ruleId; else delete all[label];
  try { await patchSettings('notify', { probe_target_rules: all }); } catch (e) { toast(e.message, true); }
}

async function saveProbeTargetActions(label, actions) {
  const all = { ...(PF.settings?.notify?.probe_target_actions || {}) };
  if (Array.isArray(actions) && actions.length) all[label] = actions; else delete all[label];
  try { await patchSettings('notify', { probe_target_actions: all }); } catch (e) { toast(e.message, true); }
}

const TEMPLATE_TOKENS = [
  ['{Probe_Name}', 'Probe 1'],
  ['{Probe_Target}', '125°F'],
  ['{Probe_Temp}', '125°F'],
  ['{Probe_Ambient}', '225°F'],
  ['{Food}', 'Beef · Rare'],
  ['{Pit_Temp}', '225°F'],
];

function previewTemplateText(tpl, ctx = {}) {
  const u = degUnit();
  const map = {
    probe_name: ctx.probe || 'Probe 1',
    probe: ctx.probe || 'Probe 1',
    probe_target: ctx.target ? `${ctx.target}${u}` : (PF.units === 'C' ? '52°C' : '125°F'),
    target: ctx.target ? `${ctx.target}${u}` : (PF.units === 'C' ? '52°C' : '125°F'),
    probe_temp: ctx.temp ? `${ctx.temp}${u}` : (ctx.target ? `${ctx.target}${u}` : (PF.units === 'C' ? '52°C' : '125°F')),
    temp: ctx.temp ? `${ctx.temp}${u}` : (ctx.target ? `${ctx.target}${u}` : (PF.units === 'C' ? '52°C' : '125°F')),
    probe_ambient: PF.units === 'C' ? '107°C' : '225°F',
    ambient: PF.units === 'C' ? '107°C' : '225°F',
    food: ctx.food || 'Beef · Rare',
    pit_temp: PF.units === 'C' ? '107°C' : '225°F',
    grill_temp: PF.units === 'C' ? '107°C' : '225°F',
  };
  return String(tpl || '').replace(/\{([A-Za-z0-9_]+)\}/g, (m, k) => map[k.toLowerCase()] ?? m);
}

/* Unified multi-action "Then do" list builder shared by Recipes and Cooks — identical .ha-card
   layout to Automations, with {Variable} Notification Templates and composable linked rules. */
function renderActionListUI(actions, allRules, onChange, sampleCtx = {}) {
  const wrap = el('div', { class: 'ha-nested-list' });
  const fld = (label, ctrl) => el('div', { class: 'field' }, el('label', {}, label), ctrl);
  const notifs = (allRules || []).filter((x) => x.kind !== 'automation');
  const autos = (allRules || []).filter((x) => x.kind === 'automation');

  const actMeta = (a) => {
    if (a.type === 'display') return { icon: 'monitor', pill: 'Display', title: `Grill Screen: ${a.text || 'Alert'}`, sub: '' };
    if (a.type === 'mode') return { icon: a.mode === 'Stop' ? 'octagon-x' : 'flame', pill: 'Mode', title: a.mode === 'Stop' ? 'Emergency Stop' : `Set Mode: ${a.mode || 'Shutdown'}`, sub: '' };
    if (a.type === 'run_rule') {
      const ref = (allRules || []).find((x) => x.id === a.rule_id);
      const isA = a.rule_kind === 'automation' || ref?.kind === 'automation';
      const refNotify = ref?.actions?.find((x) => x.type === 'notify') || ref;
      const preview = !isA && refNotify?.title
        ? previewTemplateText(`${refNotify.title}${refNotify.body ? ` · ${refNotify.body}` : ''}`, sampleCtx)
        : 'Passes active probe context';
      return { icon: isA ? 'zap' : 'bell', pill: isA ? 'Automation' : 'Notification', title: ref?.name || a.rule_id || 'Select…', sub: preview };
    }
    return { icon: 'zap', pill: 'Action', title: a.type || 'Action', sub: '' };
  };

  actions.forEach((act, idx) => {
    const det = el('details', { class: 'ha-card', open: !!act._open });
    det.addEventListener('toggle', () => { act._open = det.open; });
    const m = actMeta(act);
    const titleEl = el('div', { class: 'ha-card-title' }, m.title);
    const subEl = el('div', { class: 'ha-card-sub' }, m.sub);
    subEl.hidden = !m.sub;
    const syncHead = () => {
      const nm = actMeta(act);
      titleEl.textContent = nm.title;
      subEl.textContent = nm.sub;
      subEl.hidden = !nm.sub;
    };
    const head = el('summary', { class: 'ha-card-head' },
      el('span', { class: 'ha-chev' }, lucide('chevron-down', 'ic')),
      el('span', { class: 'ha-type-ic' }, lucide(m.icon, 'ic')),
      el('div', { class: 'ha-card-titles' },
        el('div', { class: 'ha-title-row' }, el('span', { class: 'ha-entity-pill' }, m.pill), titleEl),
        subEl),
      el('button', {
        type: 'button', class: 'ha-hdr-btn', 'aria-label': 'Action options',
        onclick: (e) => {
          e.preventDefault(); e.stopPropagation();
          haMenuDialog(m.title, [
            { icon: 'chevron-up', label: 'Move Up', disabled: idx === 0, action: () => { const [x] = actions.splice(idx, 1); actions.splice(idx - 1, 0, x); onChange(true); } },
            { icon: 'chevron-down', label: 'Move Down', disabled: idx === actions.length - 1, action: () => { const [x] = actions.splice(idx, 1); actions.splice(idx + 1, 0, x); onChange(true); } },
            { sep: true },
            { icon: 'trash-2', label: 'Delete Action', danger: true, action: () => { actions.splice(idx, 1); onChange(true); } },
          ]);
        },
      }, lucide('ellipsis-vertical', 'ic')));

    const aBody = el('div', { class: 'ha-card-body' });
    if (act.type === 'run_rule') {
      const wantA = act.rule_kind === 'automation';
      const pool = wantA ? autos : notifs;
      const opts = pool.length ? pool.map((x) => [x.id, x.name || x.id]) : [['', wantA ? 'No saved automations' : 'No saved notifications']];
      if (!act.rule_id && opts[0][0]) act.rule_id = opts[0][0];
      const curRef = (allRules || []).find((x) => x.id === act.rule_id);
      const refNotify = curRef?.actions?.find((x) => x.type === 'notify') || curRef;
      const tplLine = !wantA && refNotify?.title
        ? `Template: "${refNotify.title}" → "${previewTemplateText(refNotify.title, sampleCtx)}"`
        : 'Passes active probe context ({Probe_Name}, {Probe_Temp}, {Probe_Ambient}, {Probe_Target}).';
      aBody.append(
        fld('Link Type', segmented([['notification', 'Notification'], ['automation', 'Automation']], wantA ? 'automation' : 'notification', (v) => {
          act.rule_kind = v;
          act.rule_id = '';
          onChange(true);
        })),
        fld(wantA ? 'Automation' : 'Notification Template', selectBox(opts, act.rule_id || opts[0][0], (v) => {
          act.rule_id = v; onChange(true);
        })),
        el('p', { class: 'help', style: 'margin:0' }, tplLine),
        !wantA ? el('a', { href: '#/settings/rules', class: 'help', style: 'color:var(--accent-ink);margin:0' }, 'Edit templates in Settings → Notifications →') : null);
    } else if (act.type === 'display') {
      aBody.append(fld('Grill Screen Text', el('input', {
        type: 'text', value: act.text || '', placeholder: 'e.g. REMOVE MEAT',
        onchange: (e) => { act.text = e.target.value; syncHead(); onChange(false); },
      })));
    } else if (act.type === 'mode') {
      aBody.append(fld('Grill Mode', selectBox([
        ['Shutdown', 'Finish (Shutdown)'],
        ['Hold', 'Hold'],
        ['Smoke', 'Smoke'],
        ['Stop', 'Emergency Stop'],
      ], act.mode || 'Shutdown', (v) => { act.mode = v; syncHead(); onChange(false); })));
    }
    det.append(head, aBody);
    wrap.append(det);
  });

  wrap.append(el('button', {
    type: 'button', class: 'ha-add-pill',
    onclick: () => haMenuDialog('Add Action', [
      { icon: 'bell', label: 'Trigger Notification Template', sub: 'Link a Notification from Settings → Notifications', action: () => {
        actions.push({ type: 'run_rule', rule_kind: 'notification', rule_id: notifs[0]?.id || '', _open: true });
        onChange(true);
      } },
      { icon: 'zap', label: 'Trigger Linked Automation', sub: 'Run an Automation from Settings → Automations', action: () => {
        actions.push({ type: 'run_rule', rule_kind: 'automation', rule_id: autos[0]?.id || '', _open: true });
        onChange(true);
      } },
      { icon: 'monitor', label: 'Display on Grill Screen', sub: 'Flash text on the ILI9341 screen', action: () => {
        actions.push({ type: 'display', text: 'READY', _open: true });
        onChange(true);
      } },
      { icon: 'flame', label: 'Set Grill Mode', sub: 'Switch grill mode (e.g. Finish / Shutdown)', action: () => {
        actions.push({ type: 'mode', mode: 'Shutdown', _open: true });
        onChange(true);
      } },
    ]),
  }, lucide('plus', 'ic'), el('span', {}, 'Add action')));
  return wrap;
}

/* Full-width SVG probe history + prediction chart for the Probe Detail screen. */
function probeDetailChart(q, histPts) {
  const box = el('div', { class: 'cg-pview-chart' });
  const u = degUnit();
  const isPit = q.role === 'Primary';
  const st = PF.status || {};
  const holdLike = st.mode === 'Hold' || st.mode === 'Relight' || (st.mode === 'Startup' && st.next_mode === 'Hold');
  const goal = isPit ? (holdLike && st.setpoint > 0 ? st.setpoint : 0) : (q.target > 0 ? q.target : 0);
  const has = goal > 0;
  const eta = !has ? 0 : isPit ? (st.setpoint_eta_s > 0 ? st.setpoint_eta_s : 0) : (q.eta_s > 0 ? q.eta_s : 0);
  const etaMin = eta > 0 ? Math.max(1, Math.round(eta / 60)) : 0;
  const readyAt = etaMin > 0 ? fmtTime(Math.round(Date.now() / 60000) * 60 + etaMin * 60) : '';
  const statusStr = !q.valid ? 'No reading'
    : !has ? (isPit ? `${st.mode || 'Ready'} · 60m` : 'Live · 60m')
    : !isPit && q.temp >= goal ? 'Target reached'
    : isPit && Math.abs(q.temp - goal) <= (PF.units === 'C' ? 4 : 7) ? 'At setpoint'
    : etaMin > 0 ? `~${fmtEta(etaMin * 60)} · ${readyAt}`
    : isPit ? `Holding ${fmtTemp(goal)}${u}` : 'Estimating ETA…';
  box.append(el('div', { class: 'cg-pview-chart-hdr' },
    el('span', {}, has ? `${isPit ? 'CHAMBER' : 'CHART & PREDICTION'} · ${isPit ? 'SETPOINT' : 'GOAL'} ${fmtTemp(goal)}${u}` : 'TEMPERATURE HISTORY'),
    el('strong', {}, statusStr)));

  const svgWrap = el('div', {});
  box.append(svgWrap);

  const nowTs = Date.now() / 1000;
  const hist = histPts.length ? histPts : (q.valid ? [{ t: nowTs - 300, v: q.temp }, { t: nowTs, v: q.temp }] : []);
  if (!hist.length) {
    svgWrap.append(el('div', { class: 'muted', style: 'padding:34px 0;text-align:center;font-size:12px' }, 'Waiting for probe reading…'));
    return box;
  }
  const fut = [];
  if (has && eta > 0 && q.valid && q.temp < goal) {
    const steps = 10;
    for (let i = 0; i <= steps; i++) {
      const f = i / steps;
      const eased = 1 - Math.pow(1 - f, 1.35);
      fut.push({ t: nowTs + eta * f, v: q.temp + (goal - q.temp) * eased });
    }
  }
  const allT = [...hist.map((p) => p.t), ...fut.map((p) => p.t)];
  const allV = [...hist.map((p) => p.v), ...fut.map((p) => p.v), ...(has ? [goal] : [])];
  const minT = Math.min(...allT), maxT = Math.max(...allT, minT + 60);
  const rawMinV = Math.min(...allV), rawMaxV = Math.max(...allV);
  const minV = Math.floor((rawMinV - 10) / 10) * 10;
  const maxV = Math.ceil((rawMaxV + 10) / 10) * 10;
  const spanV = Math.max(20, maxV - minV);
  const midV = Math.round((minV + maxV) / 2);
  const yTicks = [minV, midV, maxV];
  const xTicks = [minT, (minT + maxT) / 2, maxT];
  const endPt = fut.length ? fut[fut.length - 1] : null;
  const lineCol = isPit ? '#FF7A00' : '#38BDF8';

  const paintSvg = () => {
    const wide = window.innerWidth >= 768;
    const W = Math.max(260, Math.round(svgWrap.clientWidth || box.clientWidth) || 340);
    const H = wide ? 204 : 132;
    const padL = wide ? 38 : 32, padR = wide ? 44 : 36, padT = wide ? 16 : 12, padB = wide ? 24 : 20;
    const fs = wide ? 10.5 : 9;
    const X = (ts) => padL + ((ts - minT) / (maxT - minT)) * (W - padL - padR);
    const Y = (v) => padT + (1 - (v - minV) / spanV) * (H - padT - padB);
    const pathOf = (arr) => arr.map((p, i) => `${i ? 'L' : 'M'}${X(p.t).toFixed(1)},${Y(p.v).toFixed(1)}`).join(' ');
    const xNow = X(hist[hist.length - 1].t).toFixed(1);
    const yNow = Y(hist[hist.length - 1].v).toFixed(1);
    const yGoal = has ? Y(goal).toFixed(1) : null;
    const area = `${pathOf(hist)} L${xNow},${H - padB} L${X(hist[0].t).toFixed(1)},${H - padB} Z`;

    svgWrap.innerHTML = `<svg viewBox="0 0 ${W} ${H}" aria-label="Probe temperature chart">
      <defs><linearGradient id="prbGrad" x1="0" y1="0" x2="0" y2="1">
        <stop offset="0%" stop-color="${lineCol}" stop-opacity="0.22"/>
        <stop offset="100%" stop-color="${lineCol}" stop-opacity="0"/>
      </linearGradient></defs>
      ${yTicks.map((v) => `<line x1="${padL}" y1="${Y(v).toFixed(1)}" x2="${W - padR}" y2="${Y(v).toFixed(1)}" stroke="rgba(255,255,255,0.06)" stroke-width="1"/>
        <text x="${padL - 6}" y="${(Y(v) + 3.5).toFixed(1)}" text-anchor="end" fill="#8F8882" font-size="${fs}">${v}°</text>`).join('')}
      ${xTicks.map((ts) => `<text x="${X(ts).toFixed(1)}" y="${H - 5}" text-anchor="middle" fill="#8F8882" font-size="${fs}">${fmtTime(ts)}</text>`).join('')}
      ${yGoal != null ? `<line x1="${padL}" y1="${yGoal}" x2="${W - padR}" y2="${yGoal}" stroke="rgba(255,122,0,0.45)" stroke-dasharray="4 3" stroke-width="1.2"/>
        <text x="${W - padR + 5}" y="${(Number(yGoal) + 3.5).toFixed(1)}" fill="#FF8A1F" font-size="${fs + 0.5}" font-weight="700">${fmtTemp(goal)}°</text>` : ''}
      ${fut.length ? `<line x1="${xNow}" y1="${padT}" x2="${xNow}" y2="${H - padB}" stroke="rgba(255,122,0,0.3)" stroke-dasharray="3 3" stroke-width="1"/>` : ''}
      <path d="${area}" fill="url(#prbGrad)"/>
      <path d="${pathOf(hist)}" fill="none" stroke="${lineCol}" stroke-width="${wide ? 2.2 : 2}" stroke-linecap="round" stroke-linejoin="round"/>
      ${fut.length ? `<path d="${pathOf(fut)}" fill="none" stroke="#FF7A00" stroke-width="${wide ? 2.2 : 2}" stroke-dasharray="5 3" stroke-linecap="round"/>` : ''}
      <circle cx="${xNow}" cy="${yNow}" r="${wide ? 4.2 : 3.8}" fill="${lineCol}" stroke="#181513" stroke-width="1.5"/>
      ${endPt ? `<circle cx="${X(endPt.t).toFixed(1)}" cy="${Y(endPt.v).toFixed(1)}" r="${wide ? 4.6 : 4.2}" fill="#FF7A00" stroke="#181513" stroke-width="1.5"/>` : ''}
    </svg>`;
  };
  paintSvg();
  let lastW = 0;
  const ro = new ResizeObserver(() => {
    if (!box.isConnected) { ro.disconnect(); return; }
    const w = Math.round(svgWrap.clientWidth || box.clientWidth);
    if (w > 0 && Math.abs(w - lastW) > 4) { lastW = w; paintSvg(); }
  });
  ro.observe(box);
  box._ro = ro;
  return box;
}

/* Dedicated full-screen Probe Detail & Target view: opens on any probe tap.
   Always shows the probe's live temperature, its chart & prediction curve,
   and asks / lets you pick a culinary or custom target right underneath. */
export function probeSheet(label, { returnOnSet = false } = {}) {
  const getQ = () => PF.status?.probes?.find((x) => x.label === label);
  const backLabel = document.documentElement.dataset.page === 'probes' ? 'Probes' : 'Home';

  return pushScreen((close) => {
    const root = el('div', { class: 'cg-pview' });
    let histPts = [];
    const initQ = getQ();
    const isC0 = PF.units === 'C';
    const thickOptsIn = THICK_OPTS_IN;
    const lib0 = getFoodLibrary();
    const matched0 = initQ?.target > 0 ? findItemPathByMeta(lib0, initQ.meat, initQ.done) : null;
    let navPath = matched0 ? [...matched0.path] : (initQ?.target > 0 ? ['__custom__'] : []);
    let selItem = matched0?.item || null;
    let formTemp = isC0 ? 52 : 125;
    let formType = 'rest_to';
    let formThickIn = 1.0;
    let formRestMin = 5;
    let formRestMethod = initQ?.rest_insulated ? 'foil' : 'board';
    let formCustomLabel = initQ?.done || '';
    let formSteps = [];
    let after = initQ?.after || 0;
    let showPicker = !(initQ?.target > 0);

    const normalizeStep = (st) => {
      const hasT = (st.temp || 0) > 0;
      const hasD = (st.duration_s || 0) > 0;
      const trig = hasT && hasD ? (st.match_all ? 'and' : 'or') : hasD ? 'timer' : 'temp';
      return {
        name: st.name || 'Flip',
        trig,
        temp: hasT ? Math.round(st.temp) : toUser(100),
        mins: hasD ? Math.max(1, Math.round(st.duration_s / 60)) : 2,
        for_s: Math.max(0, Math.round(Number(st.for_s) || 0)),
        _open: false,
      };
    };

    const loadItemIntoForm = (d) => {
      selItem = d || null;
      if (!d) return;
      formTemp = Math.round(d.to);
      formType = d.restType === 'rest_to' ? 'rest_to' : 'remove_at';
      formThickIn = d.thick || 1.25;
      formRestMin = d.restMin ?? 5;
      formRestMethod = d.restMethod === 'foil' ? 'foil' : 'board';
      formSteps = (d.steps || []).map((st) => normalizeStep(st));
    };

    if (selItem) {
      loadItemIntoForm(selItem);
    }
    if (initQ?.target > 0) {
      formTemp = Math.round(initQ.rest > 0 ? initQ.rest : initQ.target);
      formType = initQ.rest > 0 ? 'rest_to' : 'remove_at';
      if (initQ.thickness > 0) formThickIn = isC0 ? Math.round((initQ.thickness / 2.54) * 4) / 4 : initQ.thickness;
      if (initQ.rest_min >= 0) formRestMin = initQ.rest_min;
    }
    const savedSteps = PF.settings?.notify?.probe_steps?.[label];
    if (initQ?.target > 0 && Array.isArray(savedSteps)) {
      formSteps = savedSteps.map(normalizeStep);
    }

    const loadHist = () => api('/history?minutes=60').then((h) => {
      const t = h?.t || [], arr = h?.probes?.[label]?.temp || [];
      const pts = [];
      for (let i = 0; i < t.length; i++) if (arr[i] != null) pts.push({ t: t[i], v: arr[i] });
      histPts = pts;
      drawChart();
    }).catch(() => {});

    const headTempNum = el('span', {}, '—');
    const headTempUnit = el('small', {}, degUnit());
    const headSub = el('div', { class: 'cg-pview-sub' });
    const chartSlot = el('div', { class: 'cg-pview-chart-slot' });
    const bodySlot = el('div', { class: 'cg-pview-body' });

    const drawHeader = (q) => {
      const u = degUnit();
      const hit = q.target > 0 && q.valid && q.temp >= q.target;
      headTempNum.textContent = q.valid ? fmtTemp(q.temp) : '—';
      headTempUnit.textContent = q.valid ? u : '';
      const st = PF.status || {};
      const isPit = q.role === 'Primary';
      const subBits = [
        q.wireless ? sigBars(q.signal || 0, q.rssi ? `${q.rssi} dBm` : 'no link') : null,
        q.wireless ? battIcon(q.battery) : null,
        isPit
          ? el('span', { style: 'color:var(--accent-ink);font-weight:600' },
              st.mode === 'Hold' ? `Hold ${fmtTemp(st.setpoint)}${u}` : (st.mode || 'Ready'))
          : q.target > 0
            ? (() => {
                const pMin = !hit && q.eta_s > 0 ? Math.max(1, Math.round(q.eta_s / 60)) : 0;
                const pReady = pMin > 0 ? fmtTime(Math.round(Date.now() / 60000) * 60 + pMin * 60) : '';
                return el('span', { style: 'color:var(--accent-ink);font-weight:600' },
                  [q.meat, q.done, `${fmtTemp(q.target)}${u}`].filter(Boolean).join(' · ')
                  + (hit ? ' · Reached' : pMin > 0 ? ` · ~${fmtEta(pMin * 60)} · ${pReady}` : ''));
              })()
            : el('span', {}, q.valid ? 'No target set' : 'Disconnected'),
      ].filter(Boolean);
      headSub.replaceChildren(...subBits);
    };

    const drawChart = () => {
      const q = getQ();
      if (!q) return;
      chartSlot.firstElementChild?._ro?.disconnect?.();
      chartSlot.replaceChildren(probeDetailChart(q, histPts));
    };

    const applyPreset = async (q, pull, meat, done, rest, steps, restTo = 0, defaultIn = 1.25, restMin = 5) => {
      const defTemp = restTo || pull;
      const opts = await promptCutOptions(q, {
        title: [meat, done || 'Custom'].filter(Boolean).join(' · '),
        defaultTemp: defTemp,
        defaultIn,
        isRest: restTo > 0,
        restMin,
      });
      if (!opts) return;
      const curSteps = steps.map(([n, t]) => ({ name: n, temp: t }));
      await saveProbeSteps(q.label, curSteps);
      await cmd({
        cmd: 'target', label: q.label,
        thickness: opts.thickness,
        rest_insulated: opts.rest_insulated,
        rest_min: opts.rest_min,
        ...(opts.isRest
          ? { rest: opts.targetTemp, after, meat, done }
          : { target: opts.targetTemp, after, meat, done, finish: 0 }),
      });
      toast(`${q.name} → ${done || `${opts.targetTemp}${degUnit()}`}`);
      if (returnOnSet) { close(); return; }
      showPicker = false;
      setTimeout(() => { drawBody(); drawChart(); }, 250);
    };

    const drawBody = () => {
      const q = getQ();
      if (!q) return;
      const u = degUnit();
      bodySlot.innerHTML = '';

      const appendProbeSettings = () => {
        const pmap = PF.settings?.probe_settings?.probe_map;
        const pinfo = pmap?.probe_info?.find((x) => x.label === q.label);
        if (!pinfo) return;
        const isFoodDef = (pinfo.type || 'Food') === 'Food' && !/ambient/i.test(pinfo.port || '');
        const saveProbeMap = async (msg = 'Probe settings saved') => {
          try {
            await patchSettings('probe_settings', {
              probe_map: { probe_devices: pmap.probe_devices || [], probe_info: pmap.probe_info },
            });
            toast(msg);
            drawBody();
          } catch (err) { toast(err.message, true); }
        };
        const visRow = (title, sub, key, checked) => el('label', { class: 'toggle', style: 'padding:10px 14px;border-bottom:1px solid var(--line)' },
          el('div', {}, el('div', { style: 'font-weight:600' }, title), el('div', { class: 'help' }, sub)),
          el('span', { class: 'switch' },
            el('input', { type: 'checkbox', checked, onchange: (e) => { pinfo[key] = e.target.checked; saveProbeMap('Visibility saved'); } }),
            el('span')));
        const roleSeg = segmented([
          ['Food', 'Food'],
          ['Primary', 'Pit'],
          ['Aux', 'Ambient'],
        ], pinfo.type || 'Food', (v) => {
          if (pinfo.type === 'Primary' && v !== 'Primary' && pmap.probe_info.filter((x) => x.type === 'Primary' && x.enabled !== false).length <= 1) {
            toast('At least one enabled Pit probe is required', true);
            drawBody();
            return;
          }
          pinfo.type = v;
          saveProbeMap('Probe type saved');
        });
        const settingsRows = [
          el('div', { class: 'field', style: 'padding:10px 14px;border-bottom:1px solid var(--line)' },
            el('label', {}, 'Probe Type'),
            roleSeg),
        ];
        if ((pinfo.type || 'Food') === 'Primary') {
          const curCombine = PF.settings?.globals?.pit_combine || 'avg';
          settingsRows.push(el('div', { class: 'field', style: 'padding:10px 14px;border-bottom:1px solid var(--line)' },
            el('label', {}, 'Pit Control Mode'),
            el('div', { class: 'help' }, 'When multiple Pit probes are enabled, control temperature off the average, highest, or lowest reading.'),
            segmented([
              ['avg', 'Average'],
              ['max', 'Highest'],
              ['min', 'Lowest'],
            ], curCombine, async (v) => {
              try { await patchSettings('globals', { pit_combine: v }); toast('Pit control mode saved'); }
              catch (err) { toast(err.message, true); }
            })));
        }
        settingsRows.push(
          visRow('Show on Home Screen', 'Display on the Home dashboard', 'show_on_home',
            typeof pinfo.show_on_home === 'boolean' ? pinfo.show_on_home : isFoodDef),
          visRow('Show on Grill Screen', 'Display on the physical & emulated grill screen', 'show_on_display',
            typeof pinfo.show_on_display === 'boolean' ? pinfo.show_on_display : (isFoodDef ? pinfo.show_on_home !== false : false)),
          visRow('Show on Probes Screen', 'Display on the Probes tab', 'show_on_probes',
            pinfo.show_on_probes !== false));
        bodySlot.append(el('div', { class: 'ios-group' },
          el('h2', {}, 'Probe Settings'),
          el('div', { class: 'ios-list' }, ...settingsRows)));
      };

      if (q.role === 'Primary') {
        const st = PF.status || {};
        const mode = st.mode || 'Stop';
        const isC = PF.units === 'C';
        const rng = { min: PF.settings?.safety?.min_target ?? (isC ? 71 : 160), max: PF.settings?.safety?.max_target ?? (isC ? 288 : 550) };
        const pitPresets = isC ? [80, 107, 120, 135, 150, 175, 205, 230, 260] : [180, 225, 250, 275, 300, 350, 400, 450, 500];
        const holdLike = mode === 'Hold' || ((mode === 'Startup' || mode === 'Relight') && st.next_mode === 'Hold');
        const curSp = st.setpoint > 0 ? st.setpoint : (PF.settings?.startup?.start_to_mode?.primary_setpoint || (isC ? 110 : 225));
        const applySp = (v) => {
          const clamped = Math.min(rng.max, Math.max(rng.min, v));
          cmd({ cmd: 'setpoint', setpoint: clamped });
          toast(`Setpoint ${clamped}${u}`);
          setTimeout(() => { drawBody(); drawChart(); }, 250);
        };

        // Contextual status notice with consistent minutes-only ETA + arrival clock
        const modeRem = Math.max(0, Math.round(st.timers?.mode_remaining || 0));
        const etaSec = holdLike && st.setpoint_eta_s > 0 ? Math.round(st.setpoint_eta_s) : 0;
        const etaMin = etaSec > 0 ? Math.max(1, Math.round(etaSec / 60)) : 0;
        const etaLbl = etaSec <= 0 ? '' : etaSec < 60 ? '< 1 min' : etaMin >= 60 ? `~${Math.floor(etaMin / 60)}h ${etaMin % 60}m` : `~${etaMin} min`;
        const readyAt = etaMin > 0 ? fmtTime(Math.round(Date.now() / 60000) * 60 + etaMin * 60) : '';
        if (mode === 'Startup' || mode === 'Relight') {
          const etaTxt = etaMin > 0 ? ` · ${etaLbl} (Est. ${readyAt})` : '';
          const stageLbl = mode === 'Relight' ? 'Relighting' : (st.smart_start?.proven ? 'Startup 2/2 · Heating' : 'Starting up');
          bodySlot.append(el('div', { class: 'cg-pview-prompt' },
            el('div', {}, el('strong', {}, `${stageLbl}${modeRem > 0 ? ` · ${fmtDur(modeRem)}` : '…'}`),
              el('div', {}, el('span', {}, `${st.smart_start?.proven ? 'Fire lit · climbing to temp' : 'Igniting pellets'}${etaTxt}`)))));
        } else if (mode === 'Hold' && etaMin > 0 && q.valid && curSp - q.temp > (isC ? 3 : 5)) {
          bodySlot.append(el('div', { class: 'cg-pview-prompt' },
            el('div', {}, el('strong', {}, `Heating to ${fmtTemp(curSp)}${u} · ${etaLbl}`),
              el('div', {}, el('span', {}, `Estimated ready around ${readyAt}`)))));
        } else if (mode === 'Shutdown') {
          bodySlot.append(el('div', { class: 'cg-pview-prompt' },
            el('div', {}, el('strong', {}, `Shutting down${modeRem > 0 ? ` · ${fmtDur(modeRem)}` : '…'}`),
              el('div', {}, el('span', {}, 'Fan running to cool the fire pot')))));
        } else if (mode === 'Error' && st.safety?.error_msg) {
          bodySlot.append(el('div', { class: 'cg-pview-prompt' },
            el('div', {}, el('strong', {}, st.safety.error_code || 'Error'), el('div', {}, el('span', {}, st.safety.error_msg)))));
        }

        // Hold Setpoint Picker: ONLY shown when in Hold (or Startup/Relight heading to Hold)
        if (holdLike) {
          bodySlot.append(el('div', { class: 'card tight' },
            el('div', { class: 'row between', style: 'margin-bottom:10px' },
              el('div', { class: 'cg-chamber-kicker', style: 'margin:0' }, 'HOLD SET POINT'),
              el('div', { class: 'cg-sp-stepper' },
                el('button', { type: 'button', onclick: () => applySp(curSp - 5) }, '−5'),
                el('button', { type: 'button', class: 'cg-sp-val', onclick: async () => {
                  const v = await numberDialog('Hold Temperature', curSp, { presets: pitPresets, ...rng });
                  if (v) applySp(v);
                } }, `${fmtTemp(curSp)}${u}`),
                el('button', { type: 'button', onclick: () => applySp(curSp + 5) }, '+5'))),
            el('div', { class: 'presets pad', style: 'margin:0' }, ...pitPresets.map((v) =>
              el('button', { class: `btn sm${Math.round(curSp) === v ? ' primary' : ''}`, type: 'button', onclick: () => applySp(v) }, `${v}°`)))));
        }

        appendProbeSettings();

        // Exact same bottom action dock as the main Cook page for full UI consistency
        const pitDock = el('div', { class: 'cg-dock cg-pview-dock' }, ...buildDock(st));
        bodySlot.append(pitDock);
        return;
      }

      if (q.alert) {
        bodySlot.append(el('div', { class: 'cg-alert-ack' },
          el('span', {}, `${q.alert} · ${q.valid ? `${fmtTemp(q.temp)}${u}` : ''}`),
          el('button', { type: 'button', onclick: async () => {
            try { await api('/alarms/ack', { body: { all: true } }); toast('Alert acknowledged'); } catch {}
            setTimeout(drawBody, 250);
          } }, 'Acknowledge')));
      }

      if (q.resting) {
        const rem = q.rest_remaining_s > 0 ? fmtDur(q.rest_remaining_s) : '';
        const restHead = q.rest_done ? 'Rest Complete' : rem ? `Resting · ${rem} left` : 'Resting off heat';
        const restSub = [
          q.rest_peak > 0 ? `Peak ${fmtTemp(q.rest_peak)}${u}` : null,
          q.rest > 0 ? `Target ${fmtTemp(q.rest)}${u}` : null,
        ].filter(Boolean).join(' · ') || 'Monitoring carryover';
        bodySlot.append(el('div', { class: 'cg-pview-prompt', style: 'border-color:var(--ok)' },
          el('div', {},
            el('strong', { style: 'color:var(--ok-ink)' }, restHead),
            el('div', {}, el('span', {}, restSub))),
          el('button', { class: 'btn sm primary', type: 'button', onclick: async () => {
            await cmd({ cmd: 'probe_rest', label: q.label, start: false });
            toast('Rest ended');
            setTimeout(drawBody, 250);
          } }, 'Finish Rest')));
      }

      const has = q.target > 0;
      if (!has) showPicker = true;
      const limitsVal = q.limit_high > 0 || q.limit_low > 0
        ? [q.limit_low > 0 ? `Lo ${fmtTemp(q.limit_low)}${u}` : null, q.limit_high > 0 ? `Hi ${fmtTemp(q.limit_high)}${u}` : null].filter(Boolean).join(' · ')
        : 'Off';

      if (has && !showPicker) {
        const cutBits = [
          q.rest > 0 ? `Pull ≈ ${fmtTemp(q.target)}${u} · rests to ${fmtTemp(q.rest)}${u}` : `Remove at ${fmtTemp(q.target)}${u}`,
          q.thickness > 0 ? `${fmtThick(q.thickness)} cut` : null,
          q.rest_min > 0 ? `${q.rest_min}m rest` : null,
          q.rest > 0 && q.rest_insulated ? 'Foil / cooler' : null,
        ].filter(Boolean).join(' · ');

        const activeList = el('div', { class: 'ios-list' },
          itemRow({
            icon: 'crosshair', color: '#FF7A00',
            title: [q.meat, q.done].filter(Boolean).join(' · ') || 'Custom Target',
            meta: cutBits,
            value: `${fmtTemp(q.rest || q.target)}${u}`,
            onclick: () => { showPicker = true; drawBody(); },
          }),
          !q.resting ? itemRow({
            icon: 'timer', color: '#34C759',
            title: 'Removed From Heat',
            meta: 'Start rest timer & carryover tracking',
            onclick: async () => {
              await cmd({ cmd: 'probe_rest', label: q.label, start: true });
              toast(`${q.name} resting`);
              setTimeout(drawBody, 250);
            },
          }) : null,
          itemRow({
            icon: 'trash-2', color: '#FF453A',
            title: 'Clear Target',
            chevron: false,
            onclick: async () => {
              await saveProbeSteps(q.label, []);
              await cmd({ cmd: 'target', label: q.label, target: 0, after: 0 });
              q.target = 0; q.rest = 0; q.meat = ''; q.done = ''; q.steps = [];
              navPath = [];
              selItem = null;
              showPicker = true;
              toast('Target cleared');
              drawBody();
              drawChart();
              setTimeout(() => { drawBody(); drawChart(); }, 250);
            },
          }));
        bodySlot.append(el('div', { class: 'ios-group' }, el('h2', {}, 'Active Target'), activeList));

        if (q.steps?.length) {
          const stepList = el('div', { class: 'ios-list' }, ...q.steps.map((st) => itemRow({
            icon: st.done ? 'circle-check' : 'bell',
            color: st.done ? '#34C759' : '#bf5af2',
            title: st.name,
            value: `${st.temp}${u}`,
            chevron: false,
          })));
          bodySlot.append(el('div', { class: 'ios-group' }, el('h2', {}, 'Step Alerts'), stepList));
        }
      }

      // Quick Cook Target Workflow: recursive drill-down through Food categories to any depth
      if (showPicker) {
        const lib = getFoodLibrary();
        const isCustomMode = navPath[0] === '__custom__';
        let curNode = isCustomMode ? null : findNodeByPath(lib, navPath);
        if (!isCustomMode && !curNode) { navPath = []; curNode = lib; }

        const childCats = isCustomMode ? [] : (curNode.categories || []).filter((c) => c.name.toLowerCase() !== 'custom');
        const customNode = lib.categories.find((c) => c.name.toLowerCase() === 'custom');
        const customSaved = customNode ? collectSubtreeItems(customNode).sort(tempCmp) : [];
        const directItems = isCustomMode ? customSaved : (curNode.items || []);

        // Auto-select first target when landing on a leaf category (targets only, no child categories)
        if (!isCustomMode && !childCats.length && directItems.length && (!selItem || !directItems.some((x) => x.name === selItem.name))) {
          loadItemIntoForm(directItems[0]);
        }

        const catMeta = (cat) => {
          const subs = cat.categories || [];
          const all = collectSubtreeItems(cat);
          if (subs.length > 1) {
            return subs.map((c) => c.name).slice(0, 2).join(', ') + (subs.length > 2 ? ` +${subs.length - 2}` : '');
          }
          const temps = all.map((x) => Math.round(x.to)).filter((x) => x > 0);
          if (temps.length > 1) return `${Math.min(...temps)}–${Math.max(...temps)}${u}`;
          if (temps.length === 1) return `${temps[0]}${u}`;
          return `${all.length} target`;
        };

        const drillInto = (nextPath) => {
          // If a category has only 1 child category and 0 direct targets, step straight through it
          let p = [...nextPath];
          let n = findNodeByPath(lib, p);
          while (n && (n.categories || []).length === 1 && !(n.items || []).length) {
            p.push(n.categories[0].name);
            n = n.categories[0];
          }
          navPath = p;
          if (n && !(n.categories || []).length && (n.items || []).length) {
            loadItemIntoForm(n.items[0]);
          } else {
            selItem = null;
          }
          drawBody();
        };

        const stepBack = () => {
          if (isCustomMode) { navPath = []; selItem = null; drawBody(); return; }
          let p = navPath.slice(0, -1);
          // Mirror the single-child auto-skip on back navigation
          while (p.length > 0) {
            const n = findNodeByPath(lib, p);
            if (n && (n.categories || []).length === 1 && !(n.items || []).length) p = p.slice(0, -1);
            else break;
          }
          navPath = p;
          selItem = null;
          drawBody();
        };

        const topHeader = navPath.length === 0
          ? el('div', { class: 'cg-wf-head' },
              el('h2', { style: 'margin:0' }, 'Select Food'),
              el('span', { class: 'cg-wf-step' }, 'Category'))
          : el('div', { class: 'cg-wf-bar' },
              el('button', { type: 'button', class: 'cg-wf-back', onclick: stepBack },
                lucide('chevron-left', 'ic'),
                el('span', {}, navPath.length > 1 ? navPath[navPath.length - 2] : 'Food')),
              el('span', { class: 'cg-wf-meat' }, isCustomMode ? 'Custom' : navPath.join(' · ')),
              el('span', { class: 'cg-wf-step' }, ''));

        const topParts = [topHeader];

        // Subcategory grid (at root or any nested category with subcategories)
        if (!isCustomMode && (childCats.length > 0 || navPath.length === 0)) {
          const grid = el('div', { class: 'cg-meat-grid' });
          for (const c of childCats) {
            grid.append(el('button', {
              type: 'button',
              class: 'cg-meat-card',
              onclick: () => drillInto([...navPath, c.name]),
            },
              el('span', { class: 'cg-meat-card-main' },
                el('span', { class: 'cg-meat-card-name' }, c.name),
                el('span', { class: 'cg-meat-card-meta' }, catMeta(c))),
              lucide('chevron-right', 'ic cg-meat-card-chev')));
          }
          if (navPath.length === 0) {
            grid.append(el('button', {
              type: 'button',
              class: 'cg-meat-card custom',
              onclick: () => {
                navPath = ['__custom__'];
                selItem = null;
                drawBody();
              },
            },
              el('span', { class: 'cg-meat-card-main' },
                el('span', { class: 'cg-meat-card-name' }, 'Custom'),
                el('span', { class: 'cg-meat-card-meta' }, customSaved.length ? `${customSaved.length} saved · any temp` : 'Set any temperature')),
              lucide('chevron-right', 'ic cg-meat-card-chev')));
          }
          topParts.push(grid);
        }

        const showTargetControls = isCustomMode || !!selItem || (!childCats.length && directItems.length > 0);

        const tempIn = el('input', {
          type: 'text', inputmode: 'decimal', value: String(Math.round(formTemp || toUser(135))),
          'aria-label': `Cook Temperature (${u})`,
          onchange: (e) => { const v = parseFloat(e.target.value); if (v > 0) formTemp = Math.round(v); },
        });
        const restMinIn = el('input', {
          type: 'text', inputmode: 'numeric', value: String(formRestMin ?? 5),
          'aria-label': 'Rest Time (minutes)',
          onchange: (e) => { formRestMin = Math.max(0, Math.round(parseFloat(e.target.value) || 0)); },
        });

        // Direct cook targets at this level (using the exact same foodTargetPuck as the Library)
        if (directItems.length > 0 || isCustomMode) {
          const pickList = el('div', { class: 'ios-list cg-qpick-list', style: childCats.length ? 'margin-top:10px' : '' });
          for (const d of directItems) {
            pickList.append(foodTargetPuck(d, {
              u,
              selectable: true,
              selected: selItem?.name === d.name,
              onClick: () => {
                loadItemIntoForm(d);
                if (isCustomMode) formCustomLabel = d.name;
                drawBody();
              },
            }));
          }
          if (isCustomMode) {
            const lblIn = el('input', {
              type: 'text', value: formCustomLabel, placeholder: 'Optional label (e.g. Tri-tip)',
              onchange: (e) => { formCustomLabel = e.target.value; },
            });
            pickList.append(el('div', { class: 'cg-set-card', style: 'border:0;background:transparent' },
              el('div', { class: 'field' },
                el('label', {}, 'Target Type'),
                segmented([['rest_to', 'Rest To'], ['remove_at', 'Remove At']], formType, (v) => { formType = v; drawBody(); })),
              el('div', { class: 'field' },
                el('label', {}, `Target Temperature (${u})`),
                el('div', { class: 'num-input' },
                  el('button', { class: 'btn', type: 'button', onclick: () => { formTemp = Math.max(32, (parseFloat(tempIn.value) || formTemp) - 5); tempIn.value = String(formTemp); } }, '−'),
                  tempIn,
                  el('span', { class: 'muted' }, u),
                  el('button', { class: 'btn', type: 'button', onclick: () => { formTemp = (parseFloat(tempIn.value) || formTemp) + 5; tempIn.value = String(formTemp); } }, '+'))),
              el('div', { class: 'field' }, el('label', {}, 'Label'), lblIn)));
          }
          topParts.push(pickList);
        }

        if (!showTargetControls) {
          bodySlot.append(...[
            el('div', { class: 'ios-group' }, ...topParts),
            has ? el('div', { class: 'btnrow', style: 'margin-bottom:14px' },
              el('button', { class: 'btn ghost', type: 'button', onclick: () => { showPicker = false; drawBody(); } }, 'Cancel')) : null,
          ].filter(Boolean));
        } else {
          const closestThick = thickOptsIn.reduce((a, b) => Math.abs(b - formThickIn) < Math.abs(a - formThickIn) ? b : a, thickOptsIn[0]);
          const thickSel = selectBox(
            thickOptsIn.map((iv) => [String(iv), fmtThick(toUserThick(iv))]),
            String(closestThick),
            (v) => { formThickIn = Number(v); });

          const thickCard = formType === 'rest_to' ? el('div', { class: 'card tight cg-set-card' },
            el('div', { class: 'field' }, el('label', {}, 'Cut Thickness'), thickSel)) : null;

          const stepTitle = (st) => {
            const cond = st.trig === 'timer' ? `after ${st.mins} min`
              : st.trig === 'or' ? `${st.mins} min or ${st.temp}${u}`
              : st.trig === 'and' ? `${st.mins} min and ${st.temp}${u}`
              : `at ${st.temp}${u}`;
            const hold = st.for_s > 0 ? ` · ${fmtForDuration(st.for_s)}` : '';
            return `${st.name || 'Step'} · ${cond}${hold}`;
          };
          const seqList = el('div', { class: 'ha-nested-list' });
          formSteps.forEach((st, si) => {
            const sDet = el('details', { class: 'ha-card', open: !!st._open });
            sDet.addEventListener('toggle', () => { st._open = sDet.open; });
            const sTitleEl = el('div', { class: 'ha-card-title' }, stepTitle(st));
            const sHead = el('summary', { class: 'ha-card-head' },
              el('span', { class: 'ha-chev' }, lucide('chevron-down', 'ic')),
              el('span', { class: 'ha-type-ic' }, lucide('rotate-ccw', 'ic')),
              el('div', { class: 'ha-card-titles' }, sTitleEl),
              el('button', {
                type: 'button', class: 'ha-hdr-btn', 'aria-label': 'Step actions',
                onclick: (e) => {
                  e.preventDefault(); e.stopPropagation();
                  const seqClip = clipGet('seq');
                  dialog((dc) => el('div', { class: 'ha-menu-sheet' },
                    el('div', { class: 'ha-menu-title' }, stepTitle(st)),
                    el('div', { class: 'ha-menu-list' },
                      seqClip ? el('button', { type: 'button', class: 'ha-menu-item', onclick: () => { dc(); seqClip._open = true; formSteps.splice(si, 0, seqClip); drawBody(); } }, lucide('clipboard', 'ic ha-menu-ic'), el('span', { class: 'ha-menu-lbl' }, 'Paste Above')) : null,
                      seqClip ? el('button', { type: 'button', class: 'ha-menu-item', onclick: () => { dc(); seqClip._open = true; formSteps.splice(si + 1, 0, seqClip); drawBody(); } }, lucide('clipboard', 'ic ha-menu-ic'), el('span', { class: 'ha-menu-lbl' }, 'Paste Below')) : null,
                      seqClip ? el('div', { class: 'ha-menu-sep' }) : null,
                      el('button', { type: 'button', class: 'ha-menu-item', onclick: () => { dc(); clipSet('seq', st); toast('Step copied'); } }, lucide('copy', 'ic ha-menu-ic'), el('span', { class: 'ha-menu-lbl' }, 'Copy Step')),
                      el('button', { type: 'button', class: 'ha-menu-item', onclick: () => { dc(); clipSet('seq', st); formSteps.splice(si, 1); drawBody(); toast('Step cut'); } }, lucide('scissors', 'ic ha-menu-ic'), el('span', { class: 'ha-menu-lbl' }, 'Cut Step')),
                      el('div', { class: 'ha-menu-sep' }),
                      el('button', { type: 'button', class: 'ha-menu-item danger', onclick: () => { dc(); formSteps.splice(si, 1); drawBody(); } }, lucide('trash-2', 'ic ha-menu-ic'), el('span', { class: 'ha-menu-lbl' }, 'Delete Step'))),
                    el('button', { class: 'btn ghost block', type: 'button', style: 'margin-top:8px', onclick: () => dc() }, 'Cancel')));
                },
              }, lucide('ellipsis-vertical', 'ic')));
            const hasT = st.trig !== 'timer';
            const hasD = st.trig !== 'temp';
            const setTrig = (tOn, dOn, all = st.trig === 'and') => {
              if (!tOn && !dOn) { toast('Enable at least one condition'); return; }
              st.trig = tOn && dOn ? (all ? 'and' : 'or') : tOn ? 'temp' : 'timer';
              drawBody();
            };
            const sBody = el('div', { class: 'ha-card-body' },
              el('div', { class: 'field' }, el('label', {}, 'Action'), el('input', { type: 'text', value: st.name, onchange: (e) => { st.name = e.target.value.trim() || 'Step'; sTitleEl.textContent = stepTitle(st); } })),
              el('div', { class: 'field' }, el('label', {}, 'Conditions'),
                el('div', { class: 'chips' },
                  el('button', { type: 'button', class: `chip ${hasT ? 'on' : ''}`, onclick: () => setTrig(!hasT, hasD) }, 'Internal Temp'),
                  el('button', { type: 'button', class: `chip ${hasD ? 'on' : ''}`, onclick: () => setTrig(hasT, !hasD) }, 'Timer'))));
            if (hasT && hasD) {
              sBody.append(el('div', { class: 'field' }, el('label', {}, 'Match'),
                segmented([['or', 'OR (Any)'], ['and', 'AND (All)']], st.trig === 'and' ? 'and' : 'or', (v) => setTrig(true, true, v === 'and'))));
            }
            if (hasT) sBody.append(el('div', { class: 'field' }, el('label', {}, `Internal Temperature (${u})`), el('input', { type: 'text', inputmode: 'decimal', value: String(st.temp), onchange: (e) => { st.temp = Math.max(32, Math.round(parseFloat(e.target.value) || st.temp)); sTitleEl.textContent = stepTitle(st); } })));
            if (hasD) sBody.append(el('div', { class: 'field' }, el('label', {}, 'Duration (min)'), el('input', { type: 'text', inputmode: 'numeric', value: String(st.mins), onchange: (e) => { st.mins = Math.max(1, Math.round(parseFloat(e.target.value) || 1)); sTitleEl.textContent = stepTitle(st); } })));
            sBody.append(forDurationField(st, 'for_s', () => { sTitleEl.textContent = stepTitle(st); }, { label: 'Hold For' }));
            sDet.append(sHead, sBody);
            seqList.append(sDet);
          });
          if (formSteps.length < 6) {
            const seqClip = clipGet('seq');
            seqList.append(el('div', { style: 'display:flex;gap:8px;flex-wrap:wrap' },
              el('button', { type: 'button', class: 'ha-add-pill', onclick: () => { formSteps.push({ name: 'Flip', trig: 'or', temp: Math.max(toUser(85), Math.round(formTemp - deltaUser(35))), mins: 2, _open: true }); drawBody(); } }, lucide('plus', 'ic'), el('span', {}, 'Add step')),
              seqClip ? el('button', { type: 'button', class: 'ha-add-pill', onclick: () => { seqClip._open = true; formSteps.push(seqClip); drawBody(); } }, lucide('clipboard', 'ic'), el('span', {}, `Paste (${seqClip.name || 'Step'})`)) : null));
          }

          const customFold = el('details', { class: 'ha-card' },
            el('summary', { class: 'ha-card-head' },
              el('span', { class: 'ha-chev' }, lucide('chevron-down', 'ic')),
              el('span', { class: 'ha-type-ic' }, lucide('sliders-horizontal', 'ic')),
              el('div', { class: 'ha-card-titles' },
                el('div', { class: 'ha-card-title' }, 'Edit Details'),
                el('div', { class: 'ha-card-sub' }, `${formType === 'rest_to' ? 'Rest To' : 'Remove At'} ${formTemp}${u} · ${formRestMin}m rest${formSteps.length ? ` · ${formSteps.length} step${formSteps.length === 1 ? '' : 's'}` : ''}`))),
            el('div', { class: 'ha-card-body' },
              !isCustomMode ? el('div', { class: 'field' }, el('label', {}, 'Target Type'), segmented([['rest_to', 'Rest To'], ['remove_at', 'Remove At']], formType, (v) => { formType = v; drawBody(); })) : null,
              !isCustomMode ? el('div', { class: 'field' }, el('label', {}, `Target Temperature (${u})`),
                el('div', { class: 'num-input' },
                  el('button', { class: 'btn', type: 'button', onclick: () => { formTemp = Math.max(32, (parseFloat(tempIn.value) || formTemp) - 5); tempIn.value = String(formTemp); } }, '−'),
                  tempIn, el('span', { class: 'muted' }, u),
                  el('button', { class: 'btn', type: 'button', onclick: () => { formTemp = (parseFloat(tempIn.value) || formTemp) + 5; tempIn.value = String(formTemp); } }, '+')) ) : null,
              el('div', { class: 'field' }, el('label', {}, 'Rest Time (min)'),
                el('div', { class: 'num-input' },
                  el('button', { class: 'btn', type: 'button', onclick: () => { formRestMin = Math.max(0, (parseFloat(restMinIn.value) || 0) - 5); restMinIn.value = String(formRestMin); } }, '−'),
                  restMinIn, el('span', { class: 'muted' }, 'min'),
                  el('button', { class: 'btn', type: 'button', onclick: () => { formRestMin = (parseFloat(restMinIn.value) || 0) + 5; restMinIn.value = String(formRestMin); } }, '+'))),
              formType === 'rest_to' ? el('div', { class: 'field' }, el('label', {}, 'Resting Method'), segmented([['board', 'Open Board'], ['foil', 'Foil / Cooler']], formRestMethod, (v) => { formRestMethod = v; })) : null,
              el('div', { class: 'field' }, el('label', {}, 'When Target Is Reached'), segmented(AFTER, after, (v) => (after = v))),
              el('div', { class: 'field' }, el('label', {}, 'Cook Sequence'), seqList)));

          const commitTarget = async () => {
            const tVal = parseFloat(tempIn.value);
            if (Number.isNaN(tVal) || tVal <= 0) { tempIn.focus(); return; }
            const rMin = Math.max(0, Math.round(parseFloat(restMinIn.value) || 0));
            formTemp = Math.round(tVal);
            formRestMin = rMin;
            const isRest = formType === 'rest_to';
            const steps = formSteps.map((st) => {
              const out = { name: st.name || 'Step' };
              if (st.trig === 'temp' || st.trig === 'or' || st.trig === 'and') out.temp = Math.round(st.temp || 0);
              if (st.trig === 'timer' || st.trig === 'or' || st.trig === 'and') out.duration_s = Math.max(60, Math.round((st.mins || 1) * 60));
              if (st.for_s > 0) out.for_s = Math.round(st.for_s);
              if (st.trig === 'and') out.match_all = true;
              if (st.rule_id) out.rule_id = st.rule_id;
              if (Array.isArray(st.actions) && st.actions.length) out.actions = st.actions.map(({ _open, ...rest }) => rest);
              return out;
            }).filter((x) => (x.temp || 0) > 0 || (x.duration_s || 0) > 0);
            await saveProbeSteps(q.label, steps);
            await saveProbeTargetRule(q.label, (!isCustomMode && selItem?.targetRuleId) ? selItem.targetRuleId : '');
            await saveProbeTargetActions(q.label, (!isCustomMode && Array.isArray(selItem?.targetActions)) ? selItem.targetActions : []);
            const meatName = !isCustomMode && navPath.length ? navPath[0] : '';
            const doneName = !isCustomMode && selItem ? selItem.name : formCustomLabel.trim();
            await cmd({
              cmd: 'target', label: q.label,
              thickness: toUserThick(formThickIn),
              rest_insulated: isRest && formRestMethod === 'foil',
              rest_min: formRestMin,
              ...(isRest
                ? { rest: formTemp, after, meat: meatName, done: doneName }
                : { target: formTemp, after, meat: meatName, done: doneName, finish: 0 }),
            });
            toast(`${q.name} → ${doneName || `${formTemp}${u}`}`);
            if (returnOnSet) { close(); return; }
            showPicker = false;
            setTimeout(() => { drawBody(); drawChart(); }, 250);
          };

          bodySlot.append(...[
            el('div', { class: 'ios-group' }, ...topParts),
            thickCard ? el('div', { class: 'ios-group' }, thickCard) : null,
            el('div', { class: 'ios-group' }, customFold),
            el('div', { class: 'btnrow', style: 'margin-bottom:14px' },
              has ? el('button', { class: 'btn ghost', type: 'button', onclick: () => { showPicker = false; drawBody(); } }, 'Cancel') : null,
              el('button', { class: 'btn primary', type: 'button', onclick: commitTarget }, 'Set Target')),
          ].filter(Boolean));
        }
      }

      // Alarms section (always Settings-style; supports both Food and companion Ambient alarms)
      const ambQ = q.ambient_label ? (PF.status?.probes || []).find((x) => x.label === q.ambient_label) : null;
      const fmtLimits = (p) => (p && (p.limit_high > 0 || p.limit_low > 0)
        ? [p.limit_low > 0 ? `Lo ${fmtTemp(p.limit_low)}${u}` : null, p.limit_high > 0 ? `Hi ${fmtTemp(p.limit_high)}${u}` : null].filter(Boolean).join(' · ')
        : 'Off');
      const alarmRows = [
        itemRow({
          icon: 'bell', color: '#FF9F0A',
          title: ambQ ? 'Food High / Low Alarms' : 'High / Low Alarms',
          meta: ambQ ? 'Alert if food temperature leaves range' : 'Alert if temperature leaves range',
          value: fmtLimits(q),
          onclick: async () => {
            const r = await limitsDialog(q, ambQ ? `${q.name} · Food Alarms` : null);
            if (r) { await cmd({ cmd: 'limits', label: q.label, ...r }); toast('Food alarms saved'); setTimeout(drawBody, 250); }
          },
        }),
      ];
      if (ambQ) {
        alarmRows.push(itemRow({
          icon: 'flame', color: '#38BDF8',
          title: 'Ambient High / Low Alarms',
          meta: ambQ.valid ? `Current ambient ${fmtTemp(ambQ.temp)}${u}` : 'Alert if ambient temperature leaves range',
          value: fmtLimits(ambQ),
          onclick: async () => {
            const r = await limitsDialog(ambQ, `${q.name} · Ambient Alarms`);
            if (r) { await cmd({ cmd: 'limits', label: ambQ.label, ...r }); toast('Ambient alarms saved'); setTimeout(drawBody, 250); }
          },
        }));
      }
      bodySlot.append(el('div', { class: 'ios-group' },
        el('h2', {}, 'Alarms'),
        el('div', { class: 'ios-list' }, ...alarmRows)));

      appendProbeSettings();
    };

    const head = el('div', { class: 'cg-pview-head' },
      el('div', { style: 'min-width:0' },
        el('div', { class: 'cg-pview-name' }, initQ?.wireless ? btIcon() : null, el('span', {}, initQ?.name || label)),
        headSub),
      el('div', { class: 'cg-pview-temp' }, headTempNum, headTempUnit));

    if (initQ?.role === 'Primary') root.append(head, chartSlot, bodySlot);
    else root.append(head, bodySlot, chartSlot);

    let lastStateKey = '';
    const stateKey = (q) => {
      const st = PF.status || {};
      const m = st.mode || '';
      const rem = (m === 'Startup' || m === 'Relight' || m === 'Shutdown') ? Math.round(st.timers?.mode_remaining || 0) : 0;
      const etaMin = (m === 'Startup' || m === 'Hold') && st.setpoint_eta_s > 0 ? Math.max(1, Math.round(st.setpoint_eta_s / 60)) : 0;
      const ambQ = q?.ambient_label ? (st.probes || []).find((x) => x.label === q.ambient_label) : null;
      return q?.role === 'Primary'
        ? `${m}|${st.next_mode}|${st.setpoint}|${st.s_plus}|${st.smartstart?.proven}|${rem}|${etaMin}`
        : `${q?.alert || ''}|${q?.target || 0}|${q?.rest || 0}|${q?.thickness || 0}|${q?.rest_insulated ? 1 : 0}|${q?.limit_high || 0}|${q?.limit_low || 0}|${ambQ?.limit_high || 0}|${ambQ?.limit_low || 0}`;
    };
    if (initQ) { lastStateKey = stateKey(initQ); drawHeader(initQ); drawChart(); drawBody(); }
    loadHist();

    const off = onStatus(() => {
      const q = getQ();
      if (!q) return;
      drawHeader(q);
      const k = stateKey(q);
      if (k !== lastStateKey) { lastStateKey = k; drawBody(); drawChart(); }
    });
    const histTimer = setInterval(loadHist, 15000);
    // Clean up listeners when screen is removed
    const mo = new MutationObserver(() => {
      if (!document.body.contains(root)) {
        chartSlot.firstElementChild?._ro?.disconnect?.();
        off(); clearInterval(histTimer); mo.disconnect();
      }
    });
    mo.observe(document.body, { childList: true, subtree: true });

    return root;
  }, { title: getQ()?.name || label, back: backLabel });
}

/* Tapping ANY probe opens the Probe Detail & Target screen with its chart and target picker. */
export async function openProbe(label, opts = {}) {
  const q = PF.status?.probes?.find((x) => x.label === label);
  if (!q) return;
  return probeSheet(label, opts);
}

export async function limitsDialog(p, titleOverride = null) {
  return dialog((close) => {
    const hi = el('input', { type: 'text', inputmode: 'decimal', value: p.limit_high || '', placeholder: 'off' });
    const lo = el('input', { type: 'text', inputmode: 'decimal', value: p.limit_low || '', placeholder: 'off' });
    return el('form', { onsubmit: (e) => { e.preventDefault(); close({ high: parseFloat(hi.value) || 0, low: parseFloat(lo.value) || 0 }); } },
      el('h3', {}, titleOverride || `${p.name} Alarms`),
      el('p', { class: 'help' }, 'Alert outside this range. Blank disables.'),
      el('div', { class: 'field inline' }, el('label', {}, `Alarm above (${degUnit()})`), hi),
      el('div', { class: 'field inline' }, el('label', {}, `Alarm below (${degUnit()})`), lo),
      el('div', { class: 'btnrow' }, actionBtn('cancel', 'Cancel', { onclick: () => close(undefined) }), actionBtn('save', 'Save', { type: 'submit' })));
  });
}

export async function timerDialog() {
  return dialog((close) => {
    let after = 0;
    const mins = el('input', { type: 'text', inputmode: 'numeric', value: 30, 'aria-label': 'Minutes' });
    return el('form', { onsubmit: (e) => { e.preventDefault(); const m = parseFloat(mins.value); if (m > 0) close({ seconds: Math.round(m * 60), after }); } },
      el('h3', {}, 'Set Timer'),
      el('div', { class: 'num-input' }, el('button', { class: 'btn', type: 'button', onclick: () => (mins.value = Math.max(1, (parseFloat(mins.value) || 0) - 5)) }, '−'), mins, el('span', { class: 'muted' }, 'min'), el('button', { class: 'btn', type: 'button', onclick: () => (mins.value = (parseFloat(mins.value) || 0) + 5) }, '+')),
      el('div', { class: 'presets' }, [10, 15, 30, 45, 60, 90, 120].map((m) => el('button', { class: 'btn sm', type: 'button', onclick: () => (mins.value = m) }, `${m} min`))),
      el('div', { class: 'field' }, el('label', {}, 'At Timer End'), segmented(AFTER, after, (v) => (after = v))),
      el('div', { class: 'btnrow' }, el('button', { class: 'btn ghost', type: 'button', onclick: () => close(undefined) }, 'Cancel'), el('button', { class: 'btn primary', type: 'submit' }, 'Start')));
  });
}

const MODES = [['Startup', 'Startup'], ['Smoke', 'Smoke'], ['Hold', 'Hold'], ['Shutdown', 'Finish']];
/* A step's ending, as a condition tree of exactly the kind a notification is built from.
 *
 * The daemon publishes a "step" domain in the same catalogue -- time in the step, the hottest and
 * the coolest food probe, the same probes rested, whether you confirmed, whether the lid was
 * opened -- so the rows, the operators and the AND / OR / NOT are the ones already learned next
 * door, and "for ten minutes" means there what it means here.
 *
 * This replaced a bespoke set of segmented controls that asked the same question in a different
 * visual language, which is the one thing this interface is not allowed to do. */
const blankEnds = () => ({ op: 'all', conditions: [] });

/* How a step carries on once its conditions are met. These are the two things only a person can
   do, and they are asked for here as one plain choice rather than as rows in the condition list:
   "after the lid opens, or I confirm" is how a cook says it, and a row reading "Lid Opened is on"
   is not. Underneath they are the prompt and lid facts the daemon already evaluates. */
const CARRY = [
  ['auto', 'Proceed to Next Step'],
  ['prompt', 'Pause for Confirmation'],
  ['lid_or', 'Pause Until Lid Open or Confirm'],
  ['lid_and', 'Pause Until Lid Open, Then Confirm'],
];
const HANDOVER = new Set(['prompt', 'lid', 'probe_heat']);
const HANDOVER_META = [
  ['prompt', 'Manual Confirm', 'hand'],
  ['lid', 'Lid Open', 'door-open'],
  ['probe_heat', 'Probe on Heat (+10°F / 30s)', 'thermometer'],
];

function normalizeCarry(c) {
  if (!c || c === 'auto') return null;
  if (typeof c === 'string') {
    if (c === 'prompt') return { op: 'any', traits: ['prompt'] };
    if (c === 'lid_or') return { op: 'any', traits: ['prompt', 'lid'] };
    if (c === 'lid_and') return { op: 'all', traits: ['prompt', 'lid'] };
    if (HANDOVER.has(c)) return { op: 'any', traits: [c] };
    return null;
  }
  const traits = [...new Set((c.traits || []).filter((t) => HANDOVER.has(t)))];
  if (!traits.length) return null;
  return { op: c.op === 'all' ? 'all' : 'any', traits };
}

function carryLabel(c, short = false) {
  const n = normalizeCarry(c);
  if (!n) return '';
  const names = n.traits.map((t) => {
    if (t === 'prompt') return short ? 'Manual' : 'Manual Confirm';
    if (t === 'lid') return 'Lid Open';
    if (t === 'probe_heat') return short ? 'Probe on Heat' : 'Probe on Heat (+10°F / 30s)';
    return t;
  });
  if (names.length === 1) return names[0];
  const joiner = n.op === 'all' ? ' + ' : ' or ';
  return names.join(joiner);
}

/* A step's ending is stored as one condition tree, because that is what the daemon evaluates. The
   editor shows it as two things: the list of conditions, joined by AND or OR, and how it carries
   on. Splitting is what makes the built-in ribs step read as "3 h or 160 F, then wait for the lid
   or me" instead of a nest of groups. */
function isHandNode(n) {
  if (!n) return false;
  if (n.trait && HANDOVER.has(n.trait)) return true;
  return Array.isArray(n.conditions) && n.conditions.length > 0 && n.conditions.every((k) => k.trait && HANDOVER.has(k.trait));
}

function splitEnding(tree) {
  const out = { when: { op: 'all', conditions: [] }, carry: 'auto' };
  if (!tree) return out;
  const detectCarry = (h) => {
    if (!h) return 'auto';
    if (h.trait && HANDOVER.has(h.trait)) return { op: 'any', traits: [h.trait] };
    const traits = [...new Set((h.conditions || []).map((k) => k.trait).filter((t) => HANDOVER.has(t)))];
    if (!traits.length) return 'auto';
    return { op: h.op === 'all' ? 'all' : 'any', traits };
  };
  if (isHandNode(tree)) {
    out.carry = detectCarry(tree);
    return out;
  }
  if (Array.isArray(tree.conditions) && tree.op !== 'any') {
    const handNodes = tree.conditions.filter(isHandNode);
    const rest = tree.conditions.filter((k) => !isHandNode(k));
    if (handNodes.length) {
      out.carry = detectCarry(handNodes[0]);
      if (rest.length === 1) {
        out.when = Array.isArray(rest[0].conditions) ? rest[0] : { op: 'all', conditions: [rest[0]] };
      } else {
        out.when = { op: 'all', conditions: rest };
      }
      return out;
    }
  }
  out.when = Array.isArray(tree.conditions) ? tree : { op: 'all', conditions: [tree] };
  return out;
}
function joinEnding(when, carry) {
  const terms = when.conditions || [];
  const norm = normalizeCarry(carry);
  const hand = !norm ? null
    : norm.traits.length === 1
      ? { trait: norm.traits[0], op: 'is_on' }
      : { op: norm.op, conditions: norm.traits.map((t) => ({ trait: t, op: 'is_on' })) };
  const list = terms.length ? (terms.length === 1 ? terms[0] : { op: when.op || 'all', conditions: terms }) : null;
  if (list && hand) return { op: 'all', conditions: [list, hand] };
  if (hand) return hand;
  return { op: when.op || 'all', conditions: terms };
}


/* One line saying what a step does, for the row in the list and for the header of the card when it
   is folded shut -- the same rule the notification editor follows: a card you cannot read without
   opening it is a card that has to be opened. The ending is described by the shared code, so a
   step and a notification say the same condition in the same words. */
/* A term of an ending in the words a cook uses -- "for 3 h", "160°F probe", "205°F probe,
   rested" -- rather than the generic "Hottest Food Probe is at or above 160". The generic form is
   right for a notification about anything; a recipe is about the meat and the clock. */
/* Each thing that can end a stage, as a mark and a few words: a stopwatch for time on the clock,
   a thermometer for a probe, an hourglass for time still to run, a battery. The mark is the one
   every condition of that kind wears, from conditions.js, so the rail and the rule editor agree. */
function endingTerm(n) {
  const u = degUnit();
  const v = n.value;
  if (n.trait === 'elapsed') return ['timer', fmtSecs(v)];
  if (n.trait === 'pit_temp') return ['flame', `Pit ${v}${u}`];
  if (n.trait === 'pit_within') return ['flame', `Pit ±${v}${u} of setpoint`];
  if (n.trait === 'pit_diff') return ['flame', `Pit ${v >= 0 ? `+${v}` : v}${u} from setpoint`];
  if (n.trait === 'all_probes_done') return ['circle-check', 'All probes at target'];
  if (n.trait === 'any_probe_done') return ['circle-check', 'First probe at target'];
  if (n.trait === 'food_max') return ['thermometer', `Probe ${v}${u}`];
  if (n.trait === 'food_min') return ['thermometer', `All probes ${v}${u}`];
  if (n.trait === 'food_avg') return ['thermometer', `Average probe ${v}${u}`];
  if (n.trait === 'food_rested') return ['thermometer', `Rest to ${v}${u}`];
  if (n.trait === 'food_eta') return ['hourglass', `${fmtSecs(v)} remaining`];
  if (n.trait === 'food_battery') return ['battery', `Battery ${OP_SYM[n.op] || n.op} ${v}%`];
  if (n.trait === 'probe_heat') return ['thermometer', 'Probe on heat (+10°F / 30s)'];
  return [condIcon(n, 'step'), describeNode(n, 'step', false)];
}
const inl = (name) => lucide(name, 'ic inl');
/* the terms joined by "or" / "and", as nodes for a title or a row */
function endingNodes(when) {
  const out = [];
  const terms = (when?.conditions || []).map(endingTerm);
  terms.forEach(([ic, text], i) => {
    if (i) out.push(when?.op === 'any' ? ' or ' : ' and ');
    out.push(inl(ic), text);
  });
  return out;
}
const CARRY_SAID = { prompt: 'requires confirmation', lid_or: 'wait for lid or confirm', lid_and: 'wait for lid, then confirm' };
function stepHead(s) {
  if (s.mode === 'Startup') return 'Startup' + (s.setpoint ? ` to ${s.setpoint}` : '');
  if (s.mode === 'Shutdown') return 'Finish';
  if (s.mode === 'Stop') return 'Stop';
  return `${s.mode}${s.setpoint ? ` ${s.setpoint}` : ''}`;
}
/* the card's title on the rail: the mode and set point, then what ends it, with the marks */
function stepTitleNodes(s) {
  const head = stepHead(s);
  if (s.mode !== 'Hold' && s.mode !== 'Smoke') return [head];
  const nodes = endingNodes(splitEnding(s.ends).when);
  return nodes.length ? [head, ' ', ...nodes] : [head];
}
/* What happens at the end of a stage, for the lines between it and the next: the message, and who
   it waits for. Each is an event on the rail with its own mark -- what is said, the cook's hand,
   the lid. */
function handoverEvents(s) {
  const c = normalizeCarry(splitEnding(s.ends).carry);
  const out = [];
  if (s.message) out.push({ icons: ['message-square'], text: s.message, cls: 'msg' });
  if (c) {
    const ic = c.traits.includes('probe_heat') ? 'thermometer'
      : (c.traits.length === 1 && c.traits[0] === 'lid') ? 'door-open' : 'hand';
    out.push({ icons: [ic], text: `Wait for ${carryLabel(c)}`, cls: 'wait' });
  }
  return out;
}

/* What is wrong with the shape of a recipe, mirroring pf_recipe_shape_warnings in
   src/features/recipe.c -- the two must agree. A recipe lights the grill before it cooks and puts
   it out when it is done; neither is enforced outright, because a recipe of nothing but Shutdown
   is a cool-down and must not gain a step that lights the grill, and one that hands back a hot
   grill on purpose is a real thing the runner already asks about when it gets there. */
const COOKING = ['Startup', 'Smoke', 'Hold'];
function shapeIssues(steps) {
  const out = [];
  if (!steps.length) return out;
  const startCount = steps.filter((s) => s.mode === 'Startup').length;
  if ((steps.some((s) => COOKING.includes(s.mode)) && steps[0].mode !== 'Startup') || startCount > 1) {
    out.push({
      code: 'no_startup',
      text: startCount > 1 ? 'Duplicate Startup step.' : 'No Startup step at beginning.',
      fix: startCount > 1 ? 'Fix Startup' : 'Add Startup',
      apply: () => {
        const existing = steps.find((s) => s.mode === 'Startup') || { mode: 'Startup' };
        for (let i = steps.length - 1; i >= 0; i--) if (steps[i].mode === 'Startup') steps.splice(i, 1);
        steps.unshift(existing);
      },
    });
  }
  if (steps[steps.length - 1].mode !== 'Shutdown') {
    out.push({ code: 'no_shutdown', text: 'No Finish step. Grill stays lit.',
      fix: 'Add Finish', apply: () => steps.push({ mode: 'Shutdown' }) });
  }
  return out;
}

const blankStep = () => ({ mode: 'Hold', setpoint: PF.units === 'C' ? 110 : 225, ends: blankEnds(), message: '' });

/* The editor is a pushed screen with a pinned action bar, and each step is a fold -- the same two
   shapes the notification editor uses. It was a dialog full of <fieldset>s with arrow buttons,
   which is the one screen in the app that looked like a form someone had bolted on. */
const STAGE_MODES = [['Smoke', 'Smoke'], ['Hold', 'Hold'], ['Shutdown', 'Finish']];

const defaultLeaf = (group = 'probe') => {
  const isC = PF.units === 'C';
  return {
    kind: group,
    scope: group === 'probe' ? 'first' : 'all',
    metric: group === 'probe' ? 'temp' : 'target',
    mins: 15,
    temp: group === 'pit' ? (isC ? 205 : 400) : (isC ? 74 : 165),
  };
};

/* Recursively parse a daemon condition tree into a composable AND/OR UI tree. */
function parseCondTree(n) {
  const isC = PF.units === 'C';
  if (!n) return { kind: 'manual', scope: 'all', metric: 'target', mins: 15, temp: isC ? 190 : 400, for_s: 0 };
  const fs = Math.max(0, Math.round(Number(n.for_s) || 0));
  if (Array.isArray(n.conditions)) {
    const kids = n.conditions.map(parseCondTree);
    if (!kids.length) return { kind: 'manual', scope: 'all', metric: 'target', mins: 15, temp: isC ? 190 : 400, for_s: fs };
    if (kids.length === 1) {
      if (fs > 0 && !kids[0].for_s) kids[0].for_s = fs;
      return kids[0];
    }
    return { kind: n.op === 'any' ? 'or' : 'and', children: kids, for_s: fs };
  }
  if (n.trait === 'prompt') return { kind: 'manual', scope: 'all', metric: 'target', mins: 15, temp: isC ? 190 : 400, for_s: fs };
  if (n.trait === 'lid') return { kind: 'lid', scope: 'all', metric: 'target', mins: 15, temp: isC ? 190 : 400, for_s: fs };
  if (n.trait === 'probe_heat') return {
    kind: 'probe_heat',
    rise: n.value > 0 ? Math.round(n.value) : (isC ? 6 : 10),
    window_s: n.window_s > 0 ? Math.round(n.window_s) : 30,
    for_s: fs,
  };
  if (n.trait === 'all_probes_done') return { kind: 'probe', scope: 'all', metric: 'target', mins: 15, temp: isC ? 52 : 125, for_s: fs };
  if (n.trait === 'any_probe_done') return { kind: 'probe', scope: 'first', metric: 'target', mins: 15, temp: isC ? 52 : 125, for_s: fs };
  if (n.trait === 'pit_temp' && n.op === '>=') return { kind: 'pit', pitMode: 'custom', offset: isC ? 5 : 10, scope: 'all', metric: 'temp', mins: 15, temp: Math.round(n.value || 0), for_s: fs };
  if (n.trait === 'pit_within' && n.op === '<=') return { kind: 'pit', pitMode: 'within', offset: Math.max(1, Math.round(Math.abs(n.value || (isC ? 5 : 10)))), scope: 'all', metric: 'temp', mins: 15, temp: isC ? 205 : 400, for_s: fs };
  if (n.trait === 'pit_diff' && n.op === '>=') {
    const v = Math.round(n.value || 0);
    return { kind: 'pit', pitMode: v < 0 ? 'below' : 'above', offset: Math.max(0, Math.abs(v)), scope: 'all', metric: 'temp', mins: 15, temp: isC ? 205 : 400, for_s: fs };
  }
  if (n.trait === 'elapsed' && n.op === '>=') return { kind: 'timer', scope: 'all', metric: 'temp', duration_s: Math.max(1, Math.round(n.value || 60)), mins: Math.max(1, Math.round((n.value || 60) / 60)), temp: isC ? 74 : 165, for_s: fs };
  if (n.trait === 'food_max' && n.op === '>=') return { kind: 'probe', scope: 'first', metric: 'temp', mins: 15, temp: Math.round(n.value || 0), for_s: fs };
  if (n.trait === 'food_min' && n.op === '>=') return { kind: 'probe', scope: 'all', metric: 'temp', mins: 15, temp: Math.round(n.value || 0), for_s: fs };
  if (n.trait === 'food_avg' && n.op === '>=') return { kind: 'probe', scope: 'avg', metric: 'temp', mins: 15, temp: Math.round(n.value || 0), for_s: fs };
  if (n.trait === 'food_rested' && n.op === '>=') return { kind: 'probe', scope: 'first', metric: 'rested', mins: 15, temp: Math.round(n.value || 0), for_s: fs };
  return { kind: 'raw', raw: n, for_s: fs };
}

function buildCondTree(node, isRoot = true) {
  if (!node) return isRoot ? { op: 'all', conditions: [] } : null;
  if (node.kind === 'raw') {
    const raw = { ...node.raw };
    if (node.for_s > 0) raw.for_s = Math.round(node.for_s);
    else delete raw.for_s;
    return isRoot ? { op: 'all', conditions: [raw] } : raw;
  }
  if (node.kind === 'and' || node.kind === 'or') {
    const kids = (node.children || []).map((k) => buildCondTree(k, false)).filter(Boolean);
    const grp = { op: node.kind === 'or' ? 'any' : 'all', conditions: kids };
    if (node.for_s > 0) grp.for_s = Math.round(node.for_s);
    return grp;
  }
  if (node.kind === 'manual') {
    const leaf = { trait: 'prompt', op: 'is_on' };
    return isRoot ? { op: 'all', conditions: [leaf] } : leaf;
  }
  if (node.kind === 'lid') {
    const leaf = { trait: 'lid', op: 'is_on' };
    return isRoot ? { op: 'all', conditions: [leaf] } : leaf;
  }
  if (node.kind === 'probe_heat') {
    const isC = PF.units === 'C';
    const leaf = {
      trait: 'probe_heat',
      op: 'is_on',
      value: Math.max(1, Math.round(node.rise || (isC ? 6 : 10))),
      window_s: Math.max(5, Math.min(120, Math.round(node.window_s || 30))),
    };
    return isRoot ? { op: 'all', conditions: [leaf] } : leaf;
  }
  let leaf = null;
  if (node.kind === 'pit') {
    const pm = node.pitMode || 'custom';
    const off = Math.max(0, Math.round(Math.abs(node.offset ?? (PF.units === 'C' ? 5 : 10))));
    if (pm === 'within') leaf = { trait: 'pit_within', op: '<=', value: off };
    else if (pm === 'below') leaf = { trait: 'pit_diff', op: '>=', value: -off };
    else if (pm === 'above') leaf = { trait: 'pit_diff', op: '>=', value: off };
    else leaf = { trait: 'pit_temp', op: '>=', value: node.temp || 0 };
  } else if (node.kind === 'timer') {
    const secs = node.duration_s > 0 ? Math.round(node.duration_s) : Math.max(1, node.mins || 1) * 60;
    leaf = { trait: 'elapsed', op: '>=', value: secs };
  } else if (node.kind === 'probe') {
    if (node.metric === 'target') leaf = { trait: node.scope === 'first' ? 'any_probe_done' : 'all_probes_done', op: 'is_on' };
    else if (node.metric === 'rested') leaf = { trait: 'food_rested', op: '>=', value: node.temp || 0 };
    else leaf = { trait: node.scope === 'first' ? 'food_max' : node.scope === 'avg' ? 'food_avg' : 'food_min', op: '>=', value: node.temp || 0 };
  }
  if (!leaf) return isRoot ? { op: 'all', conditions: [] } : null;
  if (node.for_s > 0) leaf.for_s = Math.round(node.for_s);
  return isRoot ? { op: 'all', conditions: [leaf] } : leaf;
}

function describeCondTree(node, nested = false) {
  const u = degUnit();
  if (!node) return 'Manual confirmation';
  const hold = node.for_s > 0 ? ` ${fmtForDuration(node.for_s)}` : '';
  if (node.kind === 'raw') return `${endingTerm(node.raw)[1]}${hold}`;
  if (node.kind === 'and' || node.kind === 'or') {
    const parts = (node.children || []).map((k) => describeCondTree(k, true)).filter(Boolean);
    if (!parts.length) return `${node.kind.toUpperCase()}${hold}`;
    const s = parts.join(node.kind === 'or' ? ' or ' : ' and ');
    return `${nested && parts.length > 1 ? `(${s})` : s}${hold}`;
  }
  if (node.kind === 'manual') return 'Manual confirmation';
  if (node.kind === 'lid') return 'Lid opened';
  if (node.kind === 'probe_heat') {
    const isC = PF.units === 'C';
    const rise = Math.max(1, Math.round(node.rise || (isC ? 6 : 10)));
    const win = Math.max(5, Math.min(120, Math.round(node.window_s || 30)));
    return `Probe on heat (+${rise}${u} / ${win}s)`;
  }
  if (node.kind === 'pit') {
    const pm = node.pitMode || 'custom';
    const off = Math.max(0, Math.round(Math.abs(node.offset ?? (PF.units === 'C' ? 5 : 10))));
    if (pm === 'within') return `Pit within ±${off}${u} of setpoint${hold}`;
    if (pm === 'below') return `Pit within −${off}${u} of setpoint${hold}`;
    if (pm === 'above') return `Pit +${off}${u} above setpoint${hold}`;
    return `Pit reaches ${node.temp || 0}${u}${hold}`;
  }
  if (node.kind === 'timer') {
    const secs = node.duration_s > 0 ? node.duration_s : Math.max(1, node.mins || 1) * 60;
    return `Wait ${fmtForDuration(secs).replace(/^for /, '')}`;
  }
  if (node.kind === 'probe') {
    const isAll = node.scope === 'all';
    const isAvg = node.scope === 'avg';
    const who = isAll ? 'All connected food probes' : isAvg ? 'Average food probe' : 'Any connected food probe';
    const verb = isAll ? 'reach' : 'reaches';
    if (node.metric === 'target') return `${who} ${verb} target${hold}`;
    if (node.metric === 'rested') return `${who} ${isAll ? 'rest' : 'rests'} to ${node.temp || 0}${u}${hold}`;
    return `${who} ${verb} ${node.temp || 0}${u}${hold}`;
  }
  return `Condition${hold}`;
}

function describeTriggerPills(tr, carry) {
  const whenPill = describeCondTree(tr, false);
  const thenPill = CARRY.find(([v]) => v === carry)?.[1] || 'Proceed to Next Step';
  return { whenPill, thenPill };
}

const PROBE_SCOPES = [
  ['first', 'Any Connected Food Probe'],
  ['all', 'All Connected Food Probes'],
  ['avg', 'Average Food Probe'],
];

const MODE_ONLY = [['Smoke', 'Smoke'], ['Hold', 'Hold'], ['Shutdown', 'Finish']];
const CARRY_SHORT = {
  auto: 'Alert & auto-advance',
  prompt: 'Pause until confirmed',
  lid_or: 'Pause until lid open or confirmed',
  lid_and: 'Pause until lid open, then confirmed',
};

/* Convert daemon recipe steps <-> flat atomic building blocks (every step auto-advances except 'pause'):
 *   - { block: 'startup' }
 *   - { block: 'mode', mode: 'Hold'|'Smoke'|'Shutdown', setpoint, s_plus, message }
 *   - { block: 'cond', node: { kind: 'and'|'or'|'probe'|'pit'|'timer'|'manual'|'raw', ... } }
 *   - { block: 'alert', message, lead_min, lead_message }
 *   - { block: 'pause', carry: 'prompt'|'lid_or'|'lid_and', message, lead_min, lead_message }
 */
function stepsToBlocks(steps) {
  const blocks = [];
  let prev = null;
  for (const s of (steps || [])) {
    if (s.mode === 'Startup') {
      blocks.push({ block: 'startup' });
      continue;
    }
    if (s.mode === 'Shutdown' || s.mode === 'Stop') {
      blocks.push({ block: 'mode', mode: 'Shutdown', setpoint: 0, s_plus: false, message: s.message || '' });
      prev = null;
      continue;
    }
    const mode = s.mode === 'Smoke' ? 'Smoke' : 'Hold';
    const sp = mode === 'Hold' ? (s.setpoint || (PF.units === 'C' ? 110 : 225)) : 0;
    const spPlus = !!s.s_plus;
    const isWaitTempStep = mode === 'Hold' && !!s.wait_temp;
    const sameMode = prev && prev.mode === mode && prev.setpoint === sp && prev.s_plus === spPlus && !isWaitTempStep;
    if (!sameMode) {
      blocks.push({ block: 'mode', mode, setpoint: sp, s_plus: spPlus, wait_temp: isWaitTempStep, message: '' });
      prev = { mode, setpoint: sp, s_plus: spPlus };
    }
    if (isWaitTempStep) continue;
    const hasEnds = s.ends && (s.ends.trait || (Array.isArray(s.ends.conditions) && s.ends.conditions.length > 0));
    if (hasEnds) {
      blocks.push({
        block: 'cond',
        node: parseCondTree(s.ends),
        message: s.message || '',
        lead_min: s.lead_min || 0,
        lead_message: s.lead_message || '',
        rule_id: s.rule_id || '',
        actions: Array.isArray(s.actions) ? structuredClone(s.actions) : (s.rule_id ? [{ type: 'run_rule', rule_id: s.rule_id }] : []),
      });
    } else if (s.rule_id || (Array.isArray(s.actions) && s.actions.length)) {
      blocks.push({
        block: 'rule',
        rule_id: s.rule_id || '',
        actions: Array.isArray(s.actions) ? structuredClone(s.actions) : (s.rule_id ? [{ type: 'run_rule', rule_id: s.rule_id }] : []),
        message: s.message || '',
      });
    } else if (s.message || s.lead_min || s.lead_message) {
      blocks.push({
        block: 'alert',
        message: s.message || '',
        lead_min: s.lead_min || 0,
        lead_message: s.lead_message || '',
      });
    }
  }
  return blocks;
}

function blocksToSteps(blocks) {
  const out = [];
  let cur = { mode: 'Hold', setpoint: PF.units === 'C' ? 110 : 225, s_plus: false };
  let pendingMode = null;

  const flushPending = () => {
    if (!pendingMode) return;
    out.push({
      mode: pendingMode.mode,
      setpoint: pendingMode.mode === 'Hold' ? pendingMode.setpoint : 0,
      s_plus: !!pendingMode.s_plus,
      ends: blankEnds(),
      message: '',
    });
    pendingMode = null;
  };

  for (let i = 0; i < blocks.length; i++) {
    const b = blocks[i];
    if (b.block === 'startup') {
      flushPending();
      out.push({ mode: 'Startup' });
    } else if (b.block === 'mode') {
      flushPending();
      if (b.mode === 'Shutdown' || b.mode === 'Stop') {
        const st = { mode: 'Shutdown' };
        if (b.message) st.message = b.message;
        out.push(st);
      } else {
        cur = { mode: b.mode === 'Smoke' ? 'Smoke' : 'Hold', setpoint: b.mode === 'Hold' ? (b.setpoint || 0) : 0, s_plus: !!b.s_plus };
        if (cur.mode === 'Hold' && b.wait_temp) {
          out.push({
            mode: 'Hold',
            setpoint: cur.setpoint,
            s_plus: cur.s_plus,
            wait_temp: true,
            ends: { op: 'all', conditions: [{ trait: 'pit_within', op: '<=', value: PF.units === 'C' ? 5 : 10 }] },
            message: '',
          });
          pendingMode = null;
        } else {
          pendingMode = cur;
        }
      }
    } else if (b.block === 'cond') {
      const m = pendingMode || cur;
      pendingMode = null;
      const when = buildCondTree(b.node, true);
      let msg = b.message || '', leadMin = b.lead_min || 0, leadMsg = b.lead_message || '';
      if (blocks[i + 1]?.block === 'alert') {
        const p = blocks[++i];
        msg = p.message || msg;
        leadMin = p.lead_min || leadMin;
        leadMsg = p.lead_message || leadMsg;
      }
      const st = {
        mode: m.mode,
        setpoint: m.mode === 'Hold' ? m.setpoint : 0,
        s_plus: !!m.s_plus,
        ends: when,
        message: msg,
      };
      if (leadMin) st.lead_min = leadMin;
      if (leadMsg) st.lead_message = leadMsg;
      const cleanActs = (b.actions || []).map(({ _open, ...rest }) => rest);
      if (cleanActs.length) st.actions = cleanActs;
      else if (b.rule_id) st.rule_id = b.rule_id;
      out.push(st);
    } else if (b.block === 'rule') {
      const m = pendingMode || cur;
      pendingMode = null;
      const cleanActs = (b.actions || []).map(({ _open, ...rest }) => rest);
      const st = {
        mode: m.mode,
        setpoint: m.mode === 'Hold' ? m.setpoint : 0,
        s_plus: !!m.s_plus,
        ends: blankEnds(),
        message: b.message || '',
        ...(cleanActs.length ? { actions: cleanActs } : b.rule_id ? { rule_id: b.rule_id } : {}),
      };
      out.push(st);
    } else if (b.block === 'pause' || b.block === 'alert') {
      const m = pendingMode || cur;
      pendingMode = null;
      const st = {
        mode: m.mode,
        setpoint: m.mode === 'Hold' ? m.setpoint : 0,
        s_plus: !!m.s_plus,
        ends: joinEnding({ op: 'all', conditions: [] }, b.block === 'pause' ? (b.carry || 'prompt') : 'auto'),
        message: b.message || '',
      };
      if (b.lead_min) st.lead_min = b.lead_min;
      if (b.lead_message) st.lead_message = b.lead_message;
      out.push(st);
    }
  }
  flushPending();
  return out;
}

function recipeEditor(rec0, isNew) {
  const rec = structuredClone(rec0);
  rec.steps ||= [];
  rec.units = PF.units;   /* the numbers on screen are in the unit shown, and are stored as such */
  const blocks = stepsToBlocks(rec.steps);

  return pushScreen((close) => {
    const wrap = el('div', { class: 'sheet' });
    let ready = false;
    let allRules = [];
    const syncAll = () => { rec.steps = blocksToSteps(blocks); };
    const touched = () => { syncAll(); if (ready) wrap.dispatchEvent(new CustomEvent('pf-dirty', { bubbles: true })); };
    const body = el('div');
    let openIdx = isNew ? Math.min(1, blocks.length - 1) : -1;
    const spPresets = PF.units === 'C' ? [80, 107, 120, 135, 150, 175, 205, 230, 260] : [180, 225, 250, 275, 300, 350, 400, 450, 500];
    api('/rules').then((d) => { allRules = d?.rules || []; draw(); }).catch(() => {});

    const condIconName = (node) => {
      if (!node) return 'hand';
      if (node.kind === 'and') return 'ampersand';
      if (node.kind === 'or') return 'logic-or';
      if (node.kind === 'probe') return 'thermometer';
      if (node.kind === 'probe_heat') return 'thermometer';
      if (node.kind === 'pit') return 'flame';
      if (node.kind === 'timer') return 'timer';
      if (node.kind === 'lid') return 'door-open';
      if (node.kind === 'manual') return 'hand';
      return 'sliders-horizontal';
    };

    const condPill = (node) => (node?.kind === 'probe' ? 'Food Probes'
      : node?.kind === 'probe_heat' ? 'Any Connected Food Probe'
      : node?.kind === 'pit' ? 'Pit'
      : node?.kind === 'timer' ? 'Timer'
      : node?.kind === 'lid' ? 'Lid'
      : node?.kind === 'and' ? 'AND'
      : node?.kind === 'or' ? 'OR'
      : node?.kind === 'manual' ? 'Confirm'
      : 'When');

    const condTitleText = (node) => {
      if (!node) return 'Manual confirmation';
      if (node.kind === 'and' || node.kind === 'or') {
        const kids = (node.children || []).map((k) => describeCondTree(k, true)).filter(Boolean);
        const hold = node.for_s > 0 ? ` ${fmtForDuration(node.for_s)}` : '';
        if (!kids.length) return 'No conditions yet';
        return `${kids.join(node.kind === 'or' ? ' or ' : ' and ')}${hold}`;
      }
      if (node.kind === 'timer') return `Wait ${fmtSecs(Math.max(1, node.mins || 1) * 60)}`;
      if (node.kind === 'pit') return describeCondTree(node, false);
      if (node.kind === 'manual') return 'Manual confirmation';
      return describeCondTree(node, false);
    };

    const blockMeta = (b) => {
      if (b.block === 'startup') return { icon: 'flame', pill: 'Mode', main: 'Startup', sub: 'Ignite grill if cold' };
      if (b.block === 'mode') {
        if (b.mode === 'Shutdown') return { icon: 'flag-checkered', pill: 'Mode', main: 'Finish', sub: b.message || 'Shut down grill' };
        const main = b.mode === 'Hold' ? `Hold ${b.setpoint || 0}${degUnit()}` : 'Smoke';
        const advLbl = b.mode === 'Hold' ? (b.wait_temp ? 'Wait for setpoint' : 'Advance immediately') : 'Set grill mode';
        return { icon: b.mode === 'Smoke' ? 'cloud' : 'crosshair', pill: 'Mode', main, sub: b.s_plus ? `${advLbl} · Smoke+` : advLbl };
      }
      if (b.block === 'cond') {
        return { icon: condIconName(b.node), pill: condPill(b.node), main: condTitleText(b.node), sub: b.message ? `"${b.message}"` : '' };
      }
      if (b.block === 'rule') {
        const ref = allRules.find((x) => x.id === b.rule_id);
        const isAutoRef = ref?.kind === 'automation';
        return { icon: isAutoRef ? 'zap' : 'bell', pill: isAutoRef ? 'Automation' : 'Notify', main: `Trigger: ${ref?.name || b.rule_id || 'Select rule'}`, sub: 'Auto-advances after triggering' };
      }
      if (b.block === 'alert') {
        return { icon: 'bell', pill: 'Notify', main: 'Send alert', sub: b.message ? `"${b.message}" · Auto-advances` : 'Alert user · Auto-advances' };
      }
      const normC = normalizeCarry(b.carry) || { op: 'any', traits: ['prompt'] };
      const ic = normC.traits.includes('probe_heat') ? 'thermometer'
        : (normC.traits.length === 1 && normC.traits[0] === 'lid') ? 'door-open' : 'hand';
      const subBits = [b.message ? `"${b.message}"` : null].filter(Boolean);
      return { icon: ic, pill: 'Wait', main: `Wait: ${carryLabel(normC, true)}`, sub: subBits.join(' · ') };
    };

    /* Unified Home Assistant–style vertical icon+label menu dialog (shared with Automations & Notifications). */
    const openActionMenu = (title, items) => haMenuDialog(title, items);

    const makeConditionNode = (kind, refBlockIdx) => {
      const isC = PF.units === 'C';
      if (kind === 'and') return { kind: 'and', children: [defaultLeaf('pit'), defaultLeaf('probe')] };
      if (kind === 'or') return { kind: 'or', children: [defaultLeaf('timer'), defaultLeaf('probe')] };
      if (kind === 'probe') return { kind: 'probe', scope: 'all', metric: 'target', mins: 15, temp: isC ? 52 : 125 };
      if (kind === 'pit') {
        const prevMode = blocks.slice(0, refBlockIdx).reverse().find((x) => x.block === 'mode' && x.mode === 'Hold');
        return { kind: 'pit', scope: 'all', metric: 'temp', mins: 15, temp: prevMode?.setpoint > 0 ? Math.round(prevMode.setpoint) : (isC ? 205 : 400) };
      }
      if (kind === 'timer') return { kind: 'timer', scope: 'all', metric: 'temp', mins: 15, temp: isC ? 74 : 165 };
      if (kind === 'lid') return { kind: 'lid', scope: 'all', metric: 'target', mins: 15, temp: isC ? 190 : 400 };
      if (kind === 'probe_heat') return { kind: 'probe_heat', rise: isC ? 6 : 10, window_s: 30 };
      return { kind: 'manual', scope: 'all', metric: 'target', mins: 15, temp: isC ? 190 : 400 };
    };

    /* One unified condition picker used at every nesting depth (AND / OR always first). */
    const conditionMenuItems = (refBlockIdx, onPick) => [
      { icon: 'ampersand', label: 'And', action: () => onPick(makeConditionNode('and', refBlockIdx)) },
      { icon: 'logic-or', label: 'Or', action: () => onPick(makeConditionNode('or', refBlockIdx)) },
      { sep: true },
      { icon: 'thermometer', label: 'Food Probe', action: () => onPick(makeConditionNode('probe', refBlockIdx)) },
      { icon: 'thermometer', label: 'Probe on Heat (+10°F / 30s)', action: () => onPick(makeConditionNode('probe_heat', refBlockIdx)) },
      { icon: 'flame', label: 'Pit Temperature', action: () => onPick(makeConditionNode('pit', refBlockIdx)) },
      { icon: 'timer', label: 'Timer', action: () => onPick(makeConditionNode('timer', refBlockIdx)) },
      { icon: 'door-open', label: 'Lid Open', action: () => onPick(makeConditionNode('lid', refBlockIdx)) },
      { icon: 'hand', label: 'Manual Confirmation', action: () => onPick(makeConditionNode('manual', refBlockIdx)) },
    ];

    const pickConditionMenu = (title, refBlockIdx, onPick) => {
      const clip = clipGet('cond');
      const clipNode = clip ? (clip.block === 'cond' ? clip.node : !clip.block ? clip : null) : null;
      openActionMenu(title, [
        clipNode ? { icon: 'clipboard', label: `Paste (${condTitleText(clipNode)})`, action: () => onPick(clipNode) } : null,
        clipNode ? { sep: true } : null,
        ...conditionMenuItems(refBlockIdx, onPick),
      ]);
    };

    const addStepDialog = (insertAt = null) => {
      const isC = PF.units === 'C';
      const defaultAt = () => {
        const last = blocks[blocks.length - 1];
        return last && last.block === 'mode' && last.mode === 'Shutdown' ? blocks.length - 1 : blocks.length;
      };
      const at = insertAt == null ? defaultAt() : Math.max(0, Math.min(blocks.length, insertAt));
      const insert = (blk) => {
        blocks.splice(at, 0, blk);
        openIdx = at;
        touched(); draw();
      };
      const clip = clipGet('cond');
      const clipBlock = clip ? (clip.block ? clip : { block: 'cond', node: clip }) : null;
      openActionMenu('Add Step', [
        clipBlock ? { icon: 'clipboard', label: `Paste (${blockMeta(clipBlock).main})`, action: () => insert(clipBlock) } : null,
        clipBlock ? { sep: true } : null,
        ...conditionMenuItems(at, (node) => insert({ block: 'cond', node, message: '', lead_min: 0, lead_message: '' })),
        { sep: true },
        { icon: 'sliders-horizontal', label: 'Grill Mode', action: () => insert({ block: 'mode', mode: 'Hold', setpoint: isC ? 110 : 225, s_plus: false, message: '' }) },
        { icon: 'zap', label: 'Trigger Notification / Automation', action: () => insert({ block: 'rule', rule_id: allRules[0]?.id || '', message: '' }) },
        { icon: 'bell', label: 'Send Alert', action: () => insert({ block: 'alert', message: '', lead_min: 0, lead_message: '' }) },
      ]);
    };

    const blockCard = (b, i, redraw, onDragStart) => {
      const isStart = b.block === 'startup';
      const isFinish = b.block === 'mode' && b.mode === 'Shutdown';
      const canUp = !isStart && !isFinish && i > 0 && blocks[i - 1].block !== 'startup';
      const canDown = !isStart && !isFinish && i < blocks.length - 1 && !(blocks[i + 1].block === 'mode' && blocks[i + 1].mode === 'Shutdown');
      const det = el('details', { class: 'ha-card cg-tl-card', open: i === openIdx });
      const chevIcon = el('span', { class: 'ha-chev' }, lucide('chevron-down', 'ic'));
      const typeIconWrap = el('span', { class: 'ha-type-ic' });
      const titleMain = el('div', { class: 'ha-card-title' });
      const titleSub = el('div', { class: 'ha-card-sub' });
      const pillEl = el('span', { class: 'ha-entity-pill' });
      const retitle = () => {
        const { icon: icName, pill, main, sub } = blockMeta(b);
        typeIconWrap.replaceChildren(lucide(icName, 'ic'));
        pillEl.textContent = pill || '';
        pillEl.hidden = !pill;
        titleMain.textContent = main;
        titleSub.textContent = sub || '';
        titleSub.hidden = !sub;
      };
      const changed = () => { touched(); retitle(); };

      const move = (dir) => {
        const j = i + dir;
        if (j < 0 || j >= blocks.length) return;
        const [moved] = blocks.splice(i, 1);
        blocks.splice(j, 0, moved);
        openIdx = det.open ? j : -1;
        touched(); redraw();
      };

      const dragHandle = (!isStart && !isFinish) ? el('button', {
        type: 'button',
        class: 'ha-hdr-btn ha-drag-handle',
        'aria-label': 'Reorder step',
        title: 'Drag to reorder',
        onclick: (e) => { e.preventDefault(); e.stopPropagation(); },
        onpointerdown: (e) => { e.preventDefault(); e.stopPropagation(); onDragStart?.(e, i); },
      }, lucide('equal', 'ic')) : null;

      const menuBtn = el('button', {
        type: 'button',
        class: 'ha-hdr-btn',
        'aria-label': 'Step actions',
        onclick: (e) => {
          e.preventDefault();
          e.stopPropagation();
          const items = [];
          const clip = clipGet('cond');
          const clipBlock = clip ? (clip.block ? clip : { block: 'cond', node: clip }) : null;
          if (!isStart) items.push({ icon: 'plus', label: 'Insert Step Above', action: () => addStepDialog(i) });
          if (!isFinish) items.push({ icon: 'plus', label: 'Insert Step Below', action: () => addStepDialog(i + 1) });
          if (clipBlock) {
            if (!isStart) items.push({ icon: 'clipboard', label: 'Paste Above', action: () => { blocks.splice(i, 0, clipBlock); openIdx = i; touched(); redraw(); } });
            if (!isFinish) items.push({ icon: 'clipboard', label: 'Paste Below', action: () => { blocks.splice(i + 1, 0, clipBlock); openIdx = i + 1; touched(); redraw(); } });
          }
          if (!isStart) {
            items.push({ sep: true });
            items.push({ icon: 'copy', label: 'Copy Step', action: () => { clipSet('cond', b); toast('Step copied'); } });
            items.push({ icon: 'scissors', label: 'Cut Step', action: () => { clipSet('cond', b); blocks.splice(i, 1); openIdx = -1; touched(); redraw(); toast('Step cut'); } });
          }
          if (!isStart && !isFinish) {
            items.push({ sep: true });
            items.push({ icon: 'chevron-up', label: 'Move Up', disabled: !canUp, action: () => move(-1) });
            items.push({ icon: 'chevron-down', label: 'Move Down', disabled: !canDown, action: () => move(1) });
          }
          if (!isStart) {
            items.push({ sep: true });
            items.push({ icon: 'trash-2', label: 'Delete Step', danger: true, action: () => { blocks.splice(i, 1); openIdx = -1; touched(); redraw(); } });
          }
          openActionMenu(blockMeta(b).main, items);
        },
      }, lucide('ellipsis-vertical', 'ic'));

      const head = el('summary', { class: 'ha-card-head' },
        chevIcon,
        typeIconWrap,
        el('div', { class: 'ha-card-titles' },
          el('div', { class: 'ha-title-row' }, pillEl, titleMain),
          titleSub),
        dragHandle,
        menuBtn);
      const inner = el('div', { class: 'ha-card-body' });
      det.append(head, inner);

      const field = (label, node, help) => el('div', { class: 'field' },
        el('label', {}, label), help ? el('div', { class: 'help' }, help) : null, node);
      const num = (get, set, extra = {}) => el('input', {
        type: 'text', inputmode: 'decimal', value: get() || '', ...extra,
        onchange: (e) => { set(parseFloat(e.target.value) || 0); changed(); } });

      const drawInner = () => {
        inner.innerHTML = '';
        if (isStart) {
          inner.append(el('p', { class: 'help', style: 'margin:0' }, 'Automatically ignites the grill if starting from cold (skipped if already lit).'));
        } else if (b.block === 'mode') {
          inner.append(field('Mode', segmented(MODE_ONLY, b.mode, (v) => { b.mode = v; changed(); drawInner(); })));
          if (b.mode === 'Hold') {
            const syncChips = () => {
              for (const btn of chips.children) btn.classList.toggle('on', Number(b.setpoint) === Number(btn.textContent));
            };
            const spInput = num(() => b.setpoint, (v) => { b.setpoint = v; syncChips(); });
            const chips = el('div', { class: 'cg-rec-presets' }, ...spPresets.map((v) =>
              el('button', {
                type: 'button',
                class: `cg-sr-btn${Number(b.setpoint) === v ? ' on' : ''}`,
                onclick: () => { b.setpoint = v; spInput.value = String(v); syncChips(); changed(); },
              }, String(v))));
            inner.append(field(`Pit Setpoint (${degUnit()})`, el('div', { style: 'display:flex;flex-direction:column;gap:8px' }, spInput, chips)));
            inner.append(field('Step Advance', segmented([
              ['immediate', 'Immediate'],
              ['reached', 'Wait for Temp'],
            ], b.wait_temp ? 'reached' : 'immediate', (v) => {
              b.wait_temp = v === 'reached';
              changed();
              drawInner();
            }), b.wait_temp
              ? 'Waits until the pit reaches the selected Hold temperature before advancing.'
              : 'Sets the Hold temperature and advances immediately to the next step.'));
          }
          if (b.mode === 'Hold' || b.mode === 'Smoke') {
            inner.append(el('label', { class: 'toggle' },
              el('div', {}, el('div', {}, 'Smoke+')),
              el('span', { class: 'switch' }, el('input', { type: 'checkbox', checked: !!b.s_plus,
                onchange: (e) => { b.s_plus = e.target.checked; changed(); } }), el('span'))));
          } else {
            inner.append(
              el('p', { class: 'help', style: 'margin:0' }, 'Begins the grill shutdown cool-down cycle.'),
              field('Completion Alert', el('input', { type: 'text', value: b.message || '', placeholder: 'Optional notification when cook finishes',
                onchange: (e) => { b.message = e.target.value; changed(); } })));
          }
        } else if (b.block === 'cond') {
          /* Single recursive renderer used identically for top-level AND nested condition nodes.
             Groups use the standard AND (All) | OR (Any) segmented toggle; leaf cards show only
             their own parameters (no legacy Condition Type dropdown). */
          const renderCondBody = (node, container) => {
            if (node.kind === 'and' || node.kind === 'or') {
              node.children ||= [defaultLeaf('probe'), defaultLeaf('timer')];
              container.append(field('Match Mode', segmented([['and', 'AND (All)'], ['or', 'OR (Any)']], node.kind, (v) => {
                node.kind = v;
                changed(); drawInner();
              })));
              const list = el('div', { class: 'ha-nested-list' });
              node.children.forEach((child, ci) => {
                const cDet = el('details', { class: 'ha-card', open: !!child._open });
                cDet.addEventListener('toggle', () => { child._open = cDet.open; });
                const cMenuBtn = el('button', {
                  type: 'button',
                  class: 'ha-hdr-btn',
                  'aria-label': 'Condition actions',
                  onclick: (e) => {
                    e.preventDefault();
                    e.stopPropagation();
                    const clip = clipGet('cond');
                    const clipNode = clip ? (clip.block === 'cond' ? clip.node : !clip.block ? clip : null) : null;
                    openActionMenu(condTitleText(child), [
                      { icon: 'plus', label: 'Insert Condition Above', action: () => pickConditionMenu('Insert Condition Above', i, (n) => { n._open = true; node.children.splice(ci, 0, n); changed(); drawInner(); }) },
                      { icon: 'plus', label: 'Insert Condition Below', action: () => pickConditionMenu('Insert Condition Below', i, (n) => { n._open = true; node.children.splice(ci + 1, 0, n); changed(); drawInner(); }) },
                      clipNode ? { icon: 'clipboard', label: 'Paste Above', action: () => { clipNode._open = true; node.children.splice(ci, 0, clipNode); changed(); drawInner(); } } : null,
                      clipNode ? { icon: 'clipboard', label: 'Paste Below', action: () => { clipNode._open = true; node.children.splice(ci + 1, 0, clipNode); changed(); drawInner(); } } : null,
                      { sep: true },
                      { icon: 'copy', label: 'Copy Condition', action: () => { clipSet('cond', child); toast('Condition copied'); } },
                      { icon: 'scissors', label: 'Cut Condition', disabled: node.children.length <= 1, action: () => { clipSet('cond', child); node.children.splice(ci, 1); changed(); drawInner(); toast('Condition cut'); } },
                      { sep: true },
                      { icon: 'chevron-up', label: 'Move Up', disabled: ci === 0, action: () => { const [m] = node.children.splice(ci, 1); node.children.splice(ci - 1, 0, m); changed(); drawInner(); } },
                      { icon: 'chevron-down', label: 'Move Down', disabled: ci === node.children.length - 1, action: () => { const [m] = node.children.splice(ci, 1); node.children.splice(ci + 1, 0, m); changed(); drawInner(); } },
                      { sep: true },
                      { icon: 'trash-2', label: 'Delete Condition', danger: true, disabled: node.children.length <= 1, action: () => { node.children.splice(ci, 1); changed(); drawInner(); } },
                    ]);
                  },
                }, lucide('ellipsis-vertical', 'ic'));

                const cHead = el('summary', { class: 'ha-card-head' },
                  el('span', { class: 'ha-chev' }, lucide('chevron-down', 'ic')),
                  el('span', { class: 'ha-type-ic' }, lucide(condIconName(child), 'ic')),
                  el('div', { class: 'ha-card-titles' },
                    el('div', { class: 'ha-title-row' },
                      el('span', { class: 'ha-entity-pill' }, condPill(child)),
                      el('div', { class: 'ha-card-title' }, condTitleText(child)))),
                  cMenuBtn);
                const cBody = el('div', { class: 'ha-card-body' });
                renderCondBody(child, cBody);
                cDet.append(cHead, cBody);
                list.append(cDet);
              });

              list.append(el('button', {
                type: 'button',
                class: 'ha-add-pill',
                onclick: () => pickConditionMenu(`Add to ${node.kind === 'or' ? 'OR' : 'AND'}`, i, (child) => {
                  child._open = true;
                  node.children.push(child);
                  changed(); drawInner();
                }),
              }, lucide('plus', 'ic'), el('span', {}, 'Add condition')));
              container.append(list);
            } else if (node.kind === 'probe') {
              const metricOpts = node.scope === 'avg'
                ? [['temp', 'Internal Temp']]
                : node.scope === 'all'
                  ? [['target', 'Probe Target'], ['temp', 'Internal Temp']]
                  : [['target', 'Probe Target'], ['temp', 'Internal Temp'], ['rested', 'Rest To Temp']];
              if (!metricOpts.some(([v]) => v === node.metric)) node.metric = metricOpts[0][0];
              container.append(el('div', { class: 'cg-ha-grid' },
                field('Probes', selectBox(PROBE_SCOPES, node.scope || 'first', (sc) => {
                  node.scope = sc;
                  if (sc === 'avg' && node.metric !== 'temp') node.metric = 'temp';
                  if (sc === 'all' && node.metric === 'rested') node.metric = 'target';
                  changed(); drawInner();
                })),
                field('Trigger', selectBox(metricOpts, node.metric, (v) => {
                  node.metric = v; changed(); drawInner();
                }))));
              if (node.metric === 'target') {
                const note = node.scope === 'all'
                  ? 'Uses each probe\'s configured Rest To or Remove At target; auto-advances when the last probe finishes.'
                  : 'Uses each probe\'s configured Rest To or Remove At target; auto-advances on the first probe to finish.';
                container.append(el('p', { class: 'help', style: 'margin:0' }, note));
              } else if (node.metric === 'rested') {
                container.append(field(`Rest To Temperature (${degUnit()})`,
                  num(() => node.temp, (v) => { node.temp = Math.round(v); }, { placeholder: 'e.g. 125' }),
                  'Triggers early when predicted carryover reaches this temperature.'));
              } else {
                container.append(field(`Internal Temperature (${degUnit()})`,
                  num(() => node.temp, (v) => { node.temp = Math.round(v); }, { placeholder: 'e.g. 165' })));
              }
            } else if (node.kind === 'pit') {
              const pm = node.pitMode || 'custom';
              const isRel = pm !== 'custom';
              container.append(field('Reference', segmented([['custom', 'Custom Temp'], ['setpoint', 'Current Setpoint']], isRel ? 'setpoint' : 'custom', (v) => {
                if (v === 'custom') node.pitMode = 'custom';
                else { node.pitMode = pm === 'custom' ? 'within' : pm; if (node.offset == null) node.offset = PF.units === 'C' ? 5 : 10; }
                changed(); drawInner();
              })));
              if (!isRel) {
                container.append(field(`Pit Temperature (${degUnit()})`,
                  num(() => node.temp, (v) => { node.temp = Math.round(v); }, { placeholder: 'e.g. 400' })));
              } else {
                container.append(el('div', { class: 'cg-ha-grid' },
                  field('Direction', selectBox([
                    ['within', 'Within ±'],
                    ['below', 'Below (−)'],
                    ['above', 'Above (+)'],
                  ], pm, (v) => { node.pitMode = v; changed(); drawInner(); })),
                  field(`Offset (${degUnit()})`, num(() => node.offset ?? (PF.units === 'C' ? 5 : 10), (v) => { node.offset = Math.max(0, Math.round(Math.abs(v))); }, { placeholder: 'e.g. 10' }))));
                const helpTxt = pm === 'within'
                  ? 'Advances when pit temp is within ± this offset of the active setpoint.'
                  : pm === 'below'
                    ? 'Advances when pit temp climbs within this offset below the active setpoint.'
                    : 'Advances when pit temp reaches this offset above the active setpoint.';
                container.append(el('p', { class: 'help', style: 'margin:0' }, helpTxt));
              }
            } else if (node.kind === 'timer') {
              if (!node.duration_s) node.duration_s = Math.max(1, node.mins || 15) * 60;
              container.append(forDurationField(node, 'duration_s', () => {
                node.mins = Math.max(1, Math.round((node.duration_s || 60) / 60));
                changed(); drawInner();
              }, { label: 'Duration' }));
            } else if (node.kind === 'manual') {
              container.append(el('p', { class: 'help', style: 'margin:0' }, 'Triggers when you tap Continue.'));
            } else if (node.kind === 'lid') {
              container.append(el('p', { class: 'help', style: 'margin:0' }, 'Triggers when the grill lid is opened.'));
            } else if (node.kind === 'probe_heat') {
              const isC = PF.units === 'C';
              if (!(node.rise > 0)) node.rise = isC ? 6 : 10;
              if (!(node.window_s > 0)) node.window_s = 30;
              container.append(
                el('div', { class: 'cg-ha-grid' },
                  field(`Rise (+${degUnit()})`, num(() => node.rise, (v) => { node.rise = Math.max(1, Math.round(v || (isC ? 6 : 10))); }, { placeholder: isC ? '6' : '10' })),
                  field('Window (sec)', num(() => node.window_s, (v) => { node.window_s = Math.max(5, Math.min(120, Math.round(v || 30))); }, { placeholder: '30' }))),
                el('p', { class: 'help', style: 'margin:0' }, `Triggers when the paired ambient sensor of any connected food probe selected for this cook rises +${node.rise}${degUnit()} within ${node.window_s} seconds.`));
            } else if (node.kind === 'raw') {
              container.append(el('div', { class: 'field' }, el('label', {}, 'Custom Condition'),
                condNode(node.raw, 'step', changed, null, 0, { flat: true })));
            }
            if (node.kind !== 'timer' && node.kind !== 'manual' && node.kind !== 'lid' && node.kind !== 'probe_heat') {
              container.append(forDurationField(node, 'for_s', () => { changed(); drawInner(); }, {
                label: node.kind === 'and' || node.kind === 'or' ? 'Group Held For' : 'For',
              }));
            }
          };

          renderCondBody(b.node, inner);
          b.actions ||= [];
          inner.append(
            el('details', { class: 'fold cg-ha-sub' }, el('summary', {}, el('span', {}, `Then Do · Actions & Warning${b.actions.length ? ` (${b.actions.length})` : ''}`)),
              el('div', { class: 'cg-ha-sub-body' },
                renderActionListUI(b.actions, allRules, (redrawIt) => { changed(); if (redrawIt) drawInner(); }, {
                  defaultTitle: '{Grill_Name}: Step Complete',
                  defaultBody: b.message || 'Ready for next recipe step.',
                }),
                field('Prompt / Alert Message', el('input', {
                  type: 'text', value: b.message || '', placeholder: 'e.g., Put ribs on / Wrap ribs in foil',
                  onchange: (e) => { b.message = e.target.value; changed(); },
                })),
                field('Warning Minutes Before', num(() => b.lead_min, (v) => (b.lead_min = v), { placeholder: '0' })),
                field('Warning Message', el('input', { type: 'text', value: b.lead_message || '', placeholder: 'e.g., Prep foil or tray',
                  onchange: (e) => { b.lead_message = e.target.value; changed(); } })))));
        } else if (b.block === 'rule') {
          b.actions ||= [];
          inner.append(
            renderActionListUI(b.actions, allRules, (redrawIt) => { changed(); if (redrawIt) drawInner(); }, {
              defaultTitle: '{Grill_Name}: Recipe Alert',
              defaultBody: '',
            }));
        } else if (b.block === 'alert') {
          inner.append(
            field('Alert Message', el('input', {
              type: 'text', value: b.message || '', placeholder: 'e.g., Grill is preheated / Ready to sear',
              onchange: (e) => { b.message = e.target.value; changed(); },
            }), 'Sends this notification and automatically advances to the next step.'));
        } else if (b.block === 'pause') {
          const curC = normalizeCarry(b.carry) || { op: 'any', traits: ['prompt'] };
          b.carry = curC;
          const toggleTrait = (tr) => {
            const set = new Set(curC.traits);
            if (set.has(tr)) {
              if (set.size <= 1) { toast('Select at least one trigger'); return; }
              set.delete(tr);
            } else {
              set.add(tr);
            }
            curC.traits = HANDOVER_META.map(([k]) => k).filter((k) => set.has(k));
            b.carry = { op: curC.op, traits: [...curC.traits] };
            changed();
            drawInner();
          };
          const chipRow = el('div', { class: 'chips', style: 'display:flex;flex-wrap:wrap;gap:6px' },
            ...HANDOVER_META.map(([tr, lbl, ic]) => {
              const on = curC.traits.includes(tr);
              return el('button', {
                type: 'button',
                class: `btn sm${on ? ' primary' : ''}`,
                'aria-pressed': on ? 'true' : 'false',
                onclick: () => toggleTrait(tr),
              }, lucide(ic, 'ic'), el('span', {}, lbl));
            }));
          const waitHelp = curC.traits.length > 1
            ? (curC.op === 'all'
              ? `All selected events must occur: ${carryLabel(curC)}.`
              : `Advances as soon as any selected event occurs: ${carryLabel(curC)}.`)
            : `Pauses the recipe until ${carryLabel(curC)}.`;
          inner.append(
            field('Continue On', chipRow, waitHelp),
            curC.traits.length > 1
              ? field('Match', segmented([['any', 'Any (OR)'], ['all', 'All (AND)']], curC.op, (v) => {
                curC.op = v;
                b.carry = { op: v, traits: [...curC.traits] };
                changed();
                drawInner();
              }))
              : null,
            field('Prompt Message', el('input', {
              type: 'text', value: b.message || '', placeholder: 'e.g., Put ribs on / Wrap ribs in foil',
              onchange: (e) => { b.message = e.target.value; changed(); },
            })),
            el('details', { class: 'fold cg-ha-sub' }, el('summary', {}, el('span', {}, 'Pre-Step Warning')),
              el('div', { class: 'cg-ha-sub-body' },
                field('Minutes Before', num(() => b.lead_min, (v) => (b.lead_min = v), { placeholder: '0' })),
                field('Warning Message', el('input', { type: 'text', value: b.lead_message || '', placeholder: 'e.g., Prep foil or tray',
                  onchange: (e) => { b.lead_message = e.target.value; changed(); } })))));
        }
        retitle();
      };
      drawInner();
      return det;
    };

    const draw = () => {
      syncAll();
      body.innerHTML = '';
      body.append(
        el('div', { class: 'field' }, el('label', {}, 'Name'),
          el('input', { type: 'text', value: rec.name || '', placeholder: 'e.g. 3 Steaks Sear & Rest',
            onchange: (e) => { rec.name = e.target.value; touched(); } })),
        el('div', { class: 'field' }, el('label', {}, 'Description'),
          el('input', { type: 'text', value: rec.description || '', placeholder: 'Optional',
            onchange: (e) => { rec.description = e.target.value; touched(); } })));
      const stepsWrap = el('div', { class: 'cg-tl-wrap' });
      for (const iss of shapeIssues(rec.steps)) {
        stepsWrap.append(el('div', { class: 'notice warn', style: 'margin-bottom:10px' },
          el('span', { class: 'grow' }, iss.text),
          el('button', { class: 'btn xs ghost', type: 'button',
            onclick: () => {
              iss.apply();
              blocks.splice(0, blocks.length, ...stepsToBlocks(rec.steps));
              touched(); draw();
            } }, iss.fix)));
      }
      const tl = el('div', { class: 'cg-ha-flow' });

      /* Pointer drag-to-reorder on the `=` handle (works on both touch & desktop):
       * lifts a floating ghost card under the pointer, turns the source row into a dashed
       * insertion slot, and physically displaces sibling steps with live step numbers. */
      const startDrag = (ev, fromIdx) => {
        const minIdx = blocks[0]?.block === 'startup' ? 1 : 0;
        const last = blocks[blocks.length - 1];
        const maxIdx = last && last.block === 'mode' && last.mode === 'Shutdown' ? blocks.length - 2 : blocks.length - 1;
        if (fromIdx < minIdx || fromIdx > maxIdx) return;

        ev.preventDefault();
        const srcRow = tl.children[fromIdx];
        if (!srcRow) return;
        const srcCard = srcRow.querySelector('.ha-card');
        const rect = (srcCard || srcRow).getBoundingClientRect();
        const grabOffsetY = ev.clientY - rect.top;

        // Floating ghost card that follows the pointer
        const ghost = (srcCard || srcRow).cloneNode(true);
        ghost.classList.add('ha-drag-ghost');
        ghost.style.left = `${Math.round(rect.left)}px`;
        ghost.style.top = `${Math.round(rect.top)}px`;
        ghost.style.width = `${Math.round(rect.width)}px`;
        document.body.append(ghost);

        // Turn the source row into a live drop placeholder
        srcRow.classList.add('ha-dragging');
        const slotHint = el('div', { class: 'ha-drag-slot-label' }, `Drop as Step ${fromIdx + 1}`);
        srcRow.append(slotHint);

        let curIdx = fromIdx;
        const renumber = () => {
          Array.from(tl.children).forEach((row, idx) => {
            const node = row.querySelector('.cg-ha-node');
            if (node) node.textContent = String(idx + 1);
            row.classList.toggle('last', idx === tl.children.length - 1);
          });
          slotHint.textContent = `Drop as Step ${curIdx + 1}`;
        };

        document.body.classList.add('ha-is-dragging');

        const onMove = (e) => {
          e.preventDefault();
          const y = e.clientY;
          ghost.style.top = `${Math.round(y - grabOffsetY)}px`;

          const children = Array.from(tl.children);
          let nextIdx = curIdx;
          for (let k = minIdx; k <= maxIdx; k++) {
            const row = children[k];
            if (!row || row === srcRow) continue;
            const r = row.getBoundingClientRect();
            const mid = r.top + r.height / 2;
            if (k < curIdx && y < mid) { nextIdx = k; break; }
            if (k > curIdx && y > mid) { nextIdx = k; }
          }
          if (nextIdx !== curIdx) {
            if (nextIdx < curIdx) {
              tl.insertBefore(srcRow, children[nextIdx]);
            } else {
              tl.insertBefore(srcRow, children[nextIdx].nextSibling);
            }
            curIdx = nextIdx;
            renumber();
          }
        };

        const onUp = () => {
          window.removeEventListener('pointermove', onMove);
          window.removeEventListener('pointerup', onUp);
          window.removeEventListener('pointercancel', onUp);
          document.body.classList.remove('ha-is-dragging');
          ghost.remove();
          slotHint.remove();
          srcRow.classList.remove('ha-dragging');
          if (curIdx !== fromIdx) {
            const [moved] = blocks.splice(fromIdx, 1);
            blocks.splice(curIdx, 0, moved);
            openIdx = openIdx === fromIdx ? curIdx : -1;
            touched();
          }
          draw();
        };

        window.addEventListener('pointermove', onMove, { passive: false });
        window.addEventListener('pointerup', onUp);
        window.addEventListener('pointercancel', onUp);
      };

      blocks.forEach((b, i) => {
        const isLast = i === blocks.length - 1;
        tl.append(el('div', { class: `cg-ha-step${isLast ? ' last' : ''}` },
          el('div', { class: 'cg-ha-rail', 'aria-hidden': 'true' },
            el('span', { class: 'cg-ha-node' }, String(i + 1)),
            !isLast ? el('span', { class: 'cg-ha-line' }) : null),
          blockCard(b, i, draw, startDrag)));
      });
      stepsWrap.append(tl);
      if (!blocks.length) stepsWrap.append(el('div', { class: 'muted', style: 'padding:6px 2px' }, 'No Steps'));
      stepsWrap.append(el('div', { class: 'cg-tl-add' },
        el('button', { type: 'button', class: 'ha-add-pill', onclick: () => addStepDialog(null) }, lucide('plus', 'ic'), el('span', {}, 'Add step'))));
      body.append(stepsWrap);
    };
    draw();

    const dismiss = async () => {
      if (snapshot() !== base &&
          !await confirmDialog('Discard Changes?', rec.name || '', 'Discard', true)) return;
      close(undefined);
    };
    wrap.append(el('div', { class: 'sheet-body' }, body),
      screenActions({
        onDelete: isNew ? null : async () => {
          if (await confirmDialog('Delete Recipe?', rec0.name || '', 'Delete', true)) close('delete');
        },
        deleteTitle: 'Delete Recipe',
        onCancel: dismiss,
        onSave: async () => {
          syncAll();
          if (!rec.name?.trim()) { toast('Name Required', true); return; }
          const issues = shapeIssues(rec.steps);
          const needStart = issues.find((i) => i.code === 'no_startup');
          if (needStart) { needStart.apply(); }
          for (const st of rec.steps) { delete st._e; delete st._tr; delete st._alertOn; }
          if (issues.some((i) => i.code === 'no_shutdown')
              && !await confirmDialog('No Finish Step',
                   'Grill stays lit at recipe end. Shutdown is prompted.',
                   'Save Anyway')) { draw(); return; }
          close(rec);
        },
        dirty: isNew,
      }));
    const snapshot = () => { syncAll(); const c = structuredClone(rec); for (const st of c.steps) { delete st._e; delete st._tr; delete st._alertOn; } return JSON.stringify(c); };
    let base = snapshot();
    setTimeout(() => { ready = true; base = snapshot(); }, 0);
    return wrap;
  }, { title: isNew ? 'New Recipe' : rec0.name, back: 'Library' });
}

/* The recipe's step group -- back, the step count, forward -- the same on Home's control bar
   and on the run card. Forward flashes while the recipe waits on the cook and asks in the step's
   own words; moving by hand in either direction always asks first. */
let activeStepPop = null;
function closeStepPop() {
  if (!activeStepPop) return;
  activeStepPop.scrim.remove();
  activeStepPop.pop.remove();
  document.removeEventListener('keydown', activeStepPop.onKey);
  activeStepPop = null;
}

function isColdStartupStep(rc) {
  const s = PF.status;
  const pit = s?.probes?.find((p) => p.role === 'Primary');
  const minOp = PF.settings?.safety?.min_target ?? (PF.units === 'C' ? 71 : 160);
  const isSu = rc.step_mode === 'Startup' || s?.mode === 'Startup' || s?.mode === 'Relight';
  return isSu && !(pit && pit.valid && pit.temp >= minOp);
}

function openStepPicker(anchor, rc, rec) {
  if (activeStepPop?.anchor === anchor) { closeStepPop(); return; }
  closeStepPop();
  const steps = rec?.steps || [];
  const stepIx = rc.step ?? 0;
  const scrim = el('div', { class: 'cg-pop-scrim', onclick: closeStepPop });
  const list = el('div', { class: 'cg-step-list' });
  steps.forEach((st, i) => {
    const isNow = i === stepIx;
    const isDone = i < stepIx;
    const row = el('button', {
      type: 'button',
      class: `cg-step-opt${isNow ? ' now' : isDone ? ' done' : ''}`,
      onclick: async () => {
        closeStepPop();
        if (isNow) return;
        if (i > stepIx && isColdStartupStep(rc)) {
          if (await confirmDialog('Skip Startup?', 'Grill is not at operating temperature. Confirm skip startup?', 'Skip Startup', true)) {
            cmd({ cmd: 'recipe', op: 'goto', step: i });
          }
        } else if (await confirmDialog(`Jump to Step ${i + 1}?`, `Switch recipe to step ${i + 1} of ${steps.length}.`, 'Go to Step')) {
          cmd({ cmd: 'recipe', op: 'goto', step: i });
        }
      },
    },
      el('span', { class: 'cg-step-num' }, String(i + 1)),
      el('span', { class: 'cg-step-ic' }, lucide(isDone ? 'check' : (MODE_ICON[st.mode] || 'crosshair'), 'ic')),
      el('span', { class: 'cg-step-txt' }, ...stepTitleNodes(st)),
      isNow ? el('span', { class: 'cg-step-cur' }, 'Now') : null);
    list.append(row);
  });
  const pop = el('div', { class: 'cg-step-pop', role: 'dialog', 'aria-label': 'Select Recipe Step' },
    el('div', { class: 'cg-pop-lbl', style: 'padding:2px 4px 6px' }, `${rc.name || 'Recipe'} · Steps`),
    list);
  const onKey = (e) => { if (e.key === 'Escape') closeStepPop(); };
  document.addEventListener('keydown', onKey);
  document.body.append(scrim, pop);
  const r = anchor.getBoundingClientRect();
  const popW = Math.min(340, window.innerWidth - 24);
  pop.style.width = `${popW}px`;
  const left = Math.max(12, Math.min(window.innerWidth - popW - 12, Math.round(r.right - popW)));
  pop.style.left = `${left}px`;
  pop.style.top = `${Math.round(r.bottom + 8)}px`;
  requestAnimationFrame(() => pop.classList.add('in'));
  activeStepPop = { anchor, scrim, pop, onKey };
}

export function stepControls(rc, rec = null) {
  const stepIx = rc.step ?? 0;
  const stopEvt = (fn) => (e) => { e.preventDefault(); e.stopPropagation(); fn?.(e); };
  const btn = (ic, label, opts) => el('button', {
    type: 'button', class: `cb accent ${opts.cls || ''}`, disabled: !!opts.disabled, 'aria-label': label,
    onclick: stopEvt(opts.onclick),
  }, lucide(ic));
  const midBtn = el('button', {
    type: 'button', class: 'cb cb-step-pick', 'aria-label': 'Select recipe step', title: 'Select step',
    onclick: stopEvt((e) => openStepPicker(e.currentTarget, rc, rec)),
  }, el('span', {}, `${stepIx + 1}/${rc.nsteps}`), lucide('chevron-down', 'ic cg-step-chev'));
  return el('div', { class: 'cbar mini', onclick: (e) => e.stopPropagation() }, el('div', { class: 'cgroup steps' },
    btn('chevron-left', 'Previous Step', { disabled: stepIx === 0, onclick: async () => {
      if (await confirmDialog('Previous Step?', `Restarts step ${stepIx}.`, 'Back')) cmd({ cmd: 'recipe', op: 'back' });
    } }),
    midBtn,
    btn('chevron-right', rc.waiting ? 'Continue' : 'Next Step', { cls: rc.waiting ? 'flash' : '', onclick: async () => {
      if (rc.waiting) {
        if (rc.needs_lid) { toast('Open Lid to Continue'); return; }
        if (await confirmDialog('Next Step?', rc.message || 'Step complete.', 'Continue')) cmd({ cmd: 'recipe', op: 'next' });
      } else if (isColdStartupStep(rc)) {
        if (await confirmDialog('Skip Startup?', 'Grill is not at operating temperature. Confirm skip startup?', 'Skip Startup', true)) cmd({ cmd: 'recipe', op: 'skip' });
      } else if (await confirmDialog('Skip Step?', `Ends step ${stepIx + 1}, starts step ${stepIx + 2}.`, 'Skip')) {
        cmd({ cmd: 'recipe', op: 'skip' });
      }
    } })));
}

export function renderCook(view) {
  let runOpen = false;
  const runCard = el('details', { class: 'ha-card run-card', hidden: true });
  runCard.addEventListener('toggle', () => { runOpen = runCard.open; });
  let activeTab = 'recipes';
  try { activeTab = sessionStorage.getItem('pf.lib.tab') || 'recipes'; } catch {}
  const showRecipes = PF.settings?.globals?.show_recipes !== false;
  if (!showRecipes) activeTab = 'food';

  const tabBar = showRecipes ? el('div', { class: 'cg-lib-tabs' }) : null;
  const recipeGrid = el('div', { class: 'cg-rec-grid' });
  const recipeHdrCount = el('span', { class: 'muted' }, '');
  const recipeSection = el('div', { class: 'cg-recipe-sec' },
    el('div', { class: 'cg-sec-hdr', style: 'margin-bottom:8px' }, el('span', {}, 'Recipes'), recipeHdrCount),
    recipeGrid);
  const foodWrap = el('div', { class: 'cg-food-lib' });
  const foodHdrCount = el('span', { class: 'muted' }, '');
  const foodSection = el('div', { class: 'cg-food-sec' },
    el('div', { class: 'cg-sec-hdr', style: 'margin-bottom:8px' }, el('span', {}, 'Food Targets'), foodHdrCount),
    foodWrap);
  const cookDock = el('div', { class: 'cg-dock' });
  const page = el('div', { class: 'cg-cook-page' }, runCard, tabBar, recipeSection, foodSection, cookDock);
  view.append(page);

  const openGroups = new Set();

  const openFoodLearningHistory = ({ meat = '', done = '' } = {}) => pushScreen((close) => {
    const wrap = el('div', { class: 'sheet' });
    const body = el('div', { class: 'sheet-body' });
    const clearBtn = el('button', { class: 'btn danger block', type: 'button', hidden: true }, lucide('trash-2', 'ic btn-ic'), el('span', {}, 'Clear Learning History'));
    const foot = el('div', { class: 'cg-dock', style: 'position:static;margin-top:8px' }, clearBtn);
    const u = degUnit();
    const qs = new URLSearchParams();
    if (meat) qs.set('meat', meat);
    if (done) qs.set('done', done);

    const loadHist = async () => {
      body.innerHTML = '';
      body.append(el('p', { class: 'help', style: 'padding:12px 4px' }, 'Loading learning history…'));
      let res;
      try { res = await api('/food-learning' + (qs.toString() ? `?${qs.toString()}` : '')); }
      catch (e) { body.innerHTML = ''; body.append(el('p', { class: 'help' }, e.message || 'Unavailable')); return; }
      const entries = res?.entries || [];
      body.innerHTML = '';
      clearBtn.hidden = !entries.length;
      if (!entries.length) {
        body.append(el('div', { class: 'card cg-rec-empty' },
          lucide('brain', 'ic'),
          el('strong', {}, 'No Learned Cooks Yet'),
          el('p', { class: 'help' }, 'Complete a Rest To cook and remove the meat to record carryover data and improve future predictions.')));
        return;
      }
      for (const e of entries) {
        const dt = e.ts ? new Date(e.ts * 1000).toLocaleDateString([], { month: 'short', day: 'numeric', hour: 'numeric', minute: '2-digit' }) : '';
        const meta = [
          e.thickness > 0 ? fmtThick(e.thickness) : null,
          e.rest_insulated ? 'Foil / Cooler' : 'Open Board',
          e.probe || null,
          dt,
        ].filter(Boolean).join(' · ');
        const carryDelta = e.actual_carry != null ? `+${e.actual_carry}°` : '—';
        const predDelta = e.predicted_carry != null ? `+${e.predicted_carry}° pred` : '';
        body.append(el('div', { class: 'card tight' },
          el('div', { class: 'row between', style: 'margin-bottom:6px;gap:8px' },
            el('div', { style: 'min-width:0' },
              el('strong', {}, [e.meat, e.done].filter(Boolean).join(' · ')),
              el('div', { class: 'help' }, meta)),
            iconBtn('trash-2', 'Remove Cook', {
              class: 'danger',
              onclick: async () => {
                if (!await confirmDialog('Remove Cook?', 'Removes this cook and recalculates carryover predictions.', 'Remove', true)) return;
                try { await api(`/food-learning/${e.id}/delete`, { body: {} }); toast('Cook removed'); loadHist(); }
                catch (err) { toast(err.message, true); }
              },
            })),
          el('div', { class: 'kv' },
            el('div', {}, 'Removed At'), el('div', {}, `${e.pull_temp}${u}`),
            el('div', {}, 'Rest Peak'), el('div', {}, `${e.rest_peak}${u} (${carryDelta}${predDelta ? ` · ${predDelta}` : ''})`),
            el('div', {}, 'Grill Setpoint'), el('div', {}, e.setpoint > 0 ? `${e.setpoint}${u}` : '—'),
            el('div', {}, 'Ambient Temp'), el('div', {}, e.ambient > 0 ? `${e.ambient}${u}` : '—'),
            el('div', {}, 'Cook Time'), el('div', {}, e.cook_time_s > 0 ? fmtEta(Math.max(60, Math.round(e.cook_time_s / 60) * 60)) : '—'),
            el('div', {}, 'Rest Time'), el('div', {}, e.rest_time_s > 0 ? fmtEta(Math.max(60, Math.round(e.rest_time_s / 60) * 60)) : '—'))));
      }
    };

    clearBtn.onclick = async () => {
      const scopeLbl = [meat, done].filter(Boolean).join(' · ') || 'all foods';
      if (!await confirmDialog('Clear Learning History?', `Removes all learned cooks for ${scopeLbl} and resets carryover calibration.`, 'Clear', true)) return;
      try { await api('/food-learning/clear', { body: { meat, done } }); toast('Learning history cleared'); loadHist(); }
      catch (err) { toast(err.message, true); }
    };

    loadHist();
    const xfer = el('div', { style: 'margin-bottom:10px' }, transferRow({
      what: 'food learning history',
      filename: 'pifire-food-learning',
      fetchDoc: () => api('/food-learning/export'),
      importDoc: async (doc) => {
        const r = await api('/food-learning/import', { body: doc });
        toast(`Imported ${r.imported || 0} food cook${r.imported === 1 ? '' : 's'}`);
        loadHist();
      },
      confirmText: 'Merges saved food carryover history into this grill and updates Rest To predictions.',
    }));
    wrap.append(xfer, body, foot);
    return wrap;
  }, { title: [meat, done].filter(Boolean).join(' · ') || 'Food Learning History', back: 'Library' });

  const promptGroupName = (title, initial = '') => dialog((close) => {
    const inp = el('input', { type: 'text', value: initial, placeholder: 'e.g. Beef, Steak, NY Strip', 'aria-label': 'Category Name' });
    setTimeout(() => { inp.focus(); inp.select(); }, 40);
    return el('form', { onsubmit: (e) => { e.preventDefault(); const v = inp.value.trim(); if (v) close(v); else inp.focus(); } },
      el('h3', {}, title),
      el('div', { class: 'field', style: 'border-top:0;padding-top:4px' }, el('label', {}, 'Category Name'), inp),
      el('div', { class: 'btnrow' },
        el('button', { class: 'btn ghost', type: 'button', onclick: () => close(null) }, 'Cancel'),
        el('button', { class: 'btn primary', type: 'submit' }, 'Save')));
  });

  const editFoodItem = async (initPath = [], itemIdx = -1, seedItem = null) => {
    const lib = getFoodLibrary();
    const isNew = itemIdx < 0;
    const origPath = Array.isArray(initPath) ? initPath.filter(Boolean) : (initPath ? [initPath] : []);
    const node0 = findNodeByPath(lib, origPath) || lib;
    const orig = seedItem
      ? { ...structuredClone(seedItem), name: seedItem.name ? `${seedItem.name} (Copy)` : '' }
      : (!isNew && node0?.items?.[itemIdx]) ? structuredClone(node0.items[itemIdx]) : {
      name: '',
      desc: '',
      to: toUser(135),
      restType: 'rest_to',
      restMin: 5,
      restMethod: 'board',
      thick: 1.25,
      steps: [],
    };
    let selPath = [...origPath];
    const u = degUnit();
    const draft = {
      name: orig.name || '',
      desc: orig.desc || '',
      to: Math.round(orig.to || toUser(135)),
      restType: orig.restType === 'rest_to' ? 'rest_to' : 'remove_at',
      restMin: Math.max(0, Math.round(orig.restMin ?? 5)),
      restMethod: orig.restMethod === 'foil' ? 'foil' : 'board',
      thick: orig.thick > 0 ? orig.thick : 1.25,
      learn: orig.learn !== false,
      targetRuleId: orig.targetRuleId || '',
      targetActions: Array.isArray(orig.targetActions) && orig.targetActions.length
        ? structuredClone(orig.targetActions)
        : [{ type: 'run_rule', rule_kind: 'notification', rule_id: orig.targetRuleId || 'probe-target' }],
      steps: (orig.steps || []).map((st) => {
        const hasT = (st.temp || 0) > 0;
        const hasD = (st.duration_s || 0) > 0;
        return {
          name: st.name || 'Flip',
          trig: hasT && hasD ? (st.match_all ? 'and' : 'or') : hasD ? 'timer' : 'temp',
          temp: hasT ? Math.round(st.temp) : toUser(100),
          mins: hasD ? Math.max(1, Math.round(st.duration_s / 60)) : 2,
          for_s: Math.max(0, Math.round(Number(st.for_s) || 0)),
          rule_id: st.rule_id || '',
          actions: Array.isArray(st.actions) ? structuredClone(st.actions) : (st.rule_id ? [{ type: 'run_rule', rule_id: st.rule_id }] : []),
          _open: false,
        };
      }),
    };

    let cookRules = [];
    const res = await pushScreen((close) => {
      const wrap = el('div', { class: 'sheet' });
      const body = el('div', { class: 'sheet-body' });
      api('/rules').then((d) => { cookRules = d?.rules || []; draw(); }).catch(() => {});

      const draw = () => {
        body.innerHTML = '';
        const allPaths = listCategoryPaths(lib);
        const curKey = pathKey(selPath);
        if (curKey && !allPaths.some((p) => pathKey(p) === curKey)) allPaths.push(selPath);
        const pathOpts = [
          ['', 'Top Level (No Category)'],
          ...allPaths.map((p) => [pathKey(p), pathKey(p)]),
          ['__new__', '+ New Category…'],
        ];

        const catSel = selectBox(
          pathOpts,
          curKey,
          async (v) => {
            if (v === '__new__') {
              const nm = await promptGroupName(selPath.length ? `New Subcategory in ${pathKey(selPath)}` : 'New Food Category');
              if (nm) {
                const nextPath = [...selPath, nm];
                ensureCategoryPath(lib, nextPath);
                selPath = nextPath;
              }
              draw();
            } else {
              selPath = v ? v.split(' / ') : [];
              draw();
            }
          });

        const nameIn = el('input', { type: 'text', value: draft.name, placeholder: 'e.g. Medium Rare, Juicy Breast', onchange: (e) => { draft.name = e.target.value; } });
        const descIn = el('input', { type: 'text', value: draft.desc, placeholder: 'Optional description', onchange: (e) => { draft.desc = e.target.value; } });

        const idCard = el('div', { class: 'card tight cg-set-card' },
          el('div', { class: 'field' }, el('label', {}, 'Category'), catSel),
          el('div', { class: 'field' }, el('label', {}, 'Target Name'), nameIn),
          el('div', { class: 'field' }, el('label', {}, 'Description'), descIn));

        const tempIn = el('input', {
          type: 'text', inputmode: 'decimal', value: String(draft.to),
          onchange: (e) => { const v = parseFloat(e.target.value); if (v > 0) draft.to = Math.round(v); },
        });
        const restMinIn = el('input', {
          type: 'text', inputmode: 'numeric', value: String(draft.restMin),
          onchange: (e) => { draft.restMin = Math.max(0, Math.round(parseFloat(e.target.value) || 0)); },
        });
        const closestThick = THICK_OPTS_IN.reduce((a, b) => Math.abs(b - draft.thick) < Math.abs(a - draft.thick) ? b : a, THICK_OPTS_IN[0]);
        const thickSel = selectBox(
          THICK_OPTS_IN.map((iv) => [String(iv), fmtThick(toUserThick(iv))]),
          String(closestThick),
          (v) => { draft.thick = Number(v); });

        const cookCard = el('div', { class: 'card tight cg-set-card' },
          el('div', { class: 'field' },
            el('label', {}, 'Target Type'),
            segmented([['rest_to', 'Rest To'], ['remove_at', 'Remove At']], draft.restType, (v) => { draft.restType = v; draw(); }),
            el('div', { class: 'help' }, draft.restType === 'rest_to'
              ? 'Alerts early so carryover finishes at your target temperature.'
              : 'Alerts when internal temperature reaches this exact value.')),
          el('div', { class: 'field' },
            el('label', {}, `Target Temperature (${u})`),
            el('div', { class: 'num-input' },
              el('button', { class: 'btn', type: 'button', onclick: () => { draft.to = Math.max(32, (parseFloat(tempIn.value) || draft.to) - 5); tempIn.value = String(draft.to); } }, '−'),
              tempIn,
              el('span', { class: 'muted' }, u),
              el('button', { class: 'btn', type: 'button', onclick: () => { draft.to = (parseFloat(tempIn.value) || draft.to) + 5; tempIn.value = String(draft.to); } }, '+'))),
          draft.restType === 'rest_to' ? el('div', { class: 'field' }, el('label', {}, 'Cut Thickness'), thickSel) : null);

        const restCard = el('div', { class: 'card tight cg-set-card' },
          el('div', { class: 'field' },
            el('label', {}, 'Rest Time (min)'),
            el('div', { class: 'num-input' },
              el('button', { class: 'btn', type: 'button', onclick: () => { draft.restMin = Math.max(0, (parseFloat(restMinIn.value) || 0) - 5); restMinIn.value = String(draft.restMin); } }, '−'),
              restMinIn,
              el('span', { class: 'muted' }, 'min'),
              el('button', { class: 'btn', type: 'button', onclick: () => { draft.restMin = (parseFloat(restMinIn.value) || 0) + 5; restMinIn.value = String(draft.restMin); } }, '+'))),
          draft.restType === 'rest_to' ? el('div', { class: 'field' },
            el('label', {}, 'Resting Method'),
            segmented([['board', 'Open Board'], ['foil', 'Foil / Cooler']], draft.restMethod, (v) => { draft.restMethod = v; })) : null);

        const stepTitle = (st) => {
          const cond = st.trig === 'timer' ? `after ${st.mins} min`
            : st.trig === 'or' ? `${st.mins} min or ${st.temp}${u}`
            : st.trig === 'and' ? `${st.mins} min and ${st.temp}${u}`
            : `at ${st.temp}${u}`;
          const hold = st.for_s > 0 ? ` · ${fmtForDuration(st.for_s)}` : '';
          return `${st.name || 'Step'} · ${cond}${hold}`;
        };
        const seqList = el('div', { class: 'ha-nested-list' });
        draft.steps.forEach((st, si) => {
          const sDet = el('details', { class: 'ha-card', open: !!st._open });
          sDet.addEventListener('toggle', () => { st._open = sDet.open; });
          const sTitleEl = el('div', { class: 'ha-card-title' }, stepTitle(st));
          const sHead = el('summary', { class: 'ha-card-head' },
            el('span', { class: 'ha-chev' }, lucide('chevron-down', 'ic')),
            el('span', { class: 'ha-type-ic' }, lucide('rotate-ccw', 'ic')),
            el('div', { class: 'ha-card-titles' },
              el('div', { class: 'ha-title-row' },
                el('span', { class: 'ha-entity-pill' }, 'Linked Probe'),
                sTitleEl),
              el('div', { class: 'ha-card-sub' }, 'Alerts connected devices & grill screen')),
            el('button', {
              type: 'button', class: 'ha-hdr-btn', 'aria-label': 'Step actions',
              onclick: (e) => {
                e.preventDefault(); e.stopPropagation();
                const seqClip = clipGet('seq');
                haMenuDialog(`Linked Probe · ${stepTitle(st)}`, [
                  seqClip ? { icon: 'clipboard', label: 'Paste Above', action: () => { seqClip._open = true; draft.steps.splice(si, 0, seqClip); draw(); } } : null,
                  seqClip ? { icon: 'clipboard', label: 'Paste Below', action: () => { seqClip._open = true; draft.steps.splice(si + 1, 0, seqClip); draw(); } } : null,
                  seqClip ? { sep: true } : null,
                  { icon: 'copy', label: 'Copy Step', action: () => { clipSet('seq', st); toast('Step copied'); } },
                  { icon: 'scissors', label: 'Cut Step', action: () => { clipSet('seq', st); draft.steps.splice(si, 1); draw(); toast('Step cut'); } },
                  { sep: true },
                  { icon: 'chevron-up', label: 'Move Up', disabled: si === 0, action: () => { const [m] = draft.steps.splice(si, 1); draft.steps.splice(si - 1, 0, m); draw(); } },
                  { icon: 'chevron-down', label: 'Move Down', disabled: si === draft.steps.length - 1, action: () => { const [m] = draft.steps.splice(si, 1); draft.steps.splice(si + 1, 0, m); draw(); } },
                  { sep: true },
                  { icon: 'trash-2', label: 'Delete Step', danger: true, action: () => { draft.steps.splice(si, 1); draw(); } },
                ]);
              },
            }, lucide('ellipsis-vertical', 'ic')));
          const hasT = st.trig !== 'timer';
          const hasD = st.trig !== 'temp';
          const setTrig = (tOn, dOn, all = st.trig === 'and') => {
            if (!tOn && !dOn) { toast('Enable at least one condition'); return; }
            st.trig = tOn && dOn ? (all ? 'and' : 'or') : tOn ? 'temp' : 'timer';
            draw();
          };
          const sBody = el('div', { class: 'ha-card-body' },
            el('div', { class: 'field' }, el('label', {}, 'Action'), el('input', { type: 'text', value: st.name, placeholder: 'e.g. Flip, Wrap, Spritz', onchange: (e) => { st.name = e.target.value.trim() || 'Step'; sTitleEl.textContent = stepTitle(st); } })),
            el('div', { class: 'field' }, el('label', {}, 'Conditions'),
              el('div', { class: 'chips' },
                el('button', { type: 'button', class: `chip ${hasT ? 'on' : ''}`, onclick: () => setTrig(!hasT, hasD) }, 'Internal Temp'),
                el('button', { type: 'button', class: `chip ${hasD ? 'on' : ''}`, onclick: () => setTrig(hasT, !hasD) }, 'Timer'))));
          if (hasT && hasD) {
            sBody.append(el('div', { class: 'field' }, el('label', {}, 'Match'),
              segmented([['or', 'OR (Any)'], ['and', 'AND (All)']], st.trig === 'and' ? 'and' : 'or', (v) => setTrig(true, true, v === 'and'))));
          }
          if (hasT) {
            sBody.append(el('div', { class: 'field' }, el('label', {}, `Internal Temperature (${u})`), el('input', {
              type: 'text', inputmode: 'decimal', value: String(st.temp),
              onchange: (e) => { st.temp = Math.max(32, Math.round(parseFloat(e.target.value) || st.temp)); sTitleEl.textContent = stepTitle(st); },
            })));
          }
          if (hasD) {
            sBody.append(el('div', { class: 'field' }, el('label', {}, 'Duration (min)'), el('input', {
              type: 'text', inputmode: 'numeric', value: String(st.mins),
              onchange: (e) => { st.mins = Math.max(1, Math.round(parseFloat(e.target.value) || 1)); sTitleEl.textContent = stepTitle(st); },
            })));
          }
          st.actions ||= [];
          sBody.append(
            forDurationField(st, 'for_s', () => { sTitleEl.textContent = stepTitle(st); }, { label: 'Hold For' }),
            el('div', { class: 'field' },
              el('label', {}, 'Then Do (Notifications & Automations)'),
              renderActionListUI(st.actions, cookRules, (redrawIt) => { if (redrawIt) draw(); }, {
                target: st.temp || draft.to,
                food: `${selPath[0] || 'Food'} · ${draft.name || 'Target'}`,
                defaultTitle: `{Probe_Name}: ${st.name || 'Step'}`,
                defaultBody: '{Probe_Name} is at {Probe_Temp}',
              })));
          sDet.append(sHead, sBody);
          seqList.append(sDet);
        });
        if (draft.steps.length < 6) {
          const seqClip = clipGet('seq');
          seqList.append(el('div', { style: 'display:flex;gap:8px;flex-wrap:wrap' },
            el('button', {
              type: 'button', class: 'ha-add-pill',
              onclick: () => {
                draft.steps.push({ name: 'Flip', trig: 'or', temp: Math.max(toUser(85), Math.round(draft.to - deltaUser(35))), mins: 2, actions: [], _open: true });
                draw();
              },
            }, lucide('plus', 'ic'), el('span', {}, 'Add step')),
            seqClip ? el('button', {
              type: 'button', class: 'ha-add-pill',
              onclick: () => { seqClip._open = true; draft.steps.push(seqClip); draw(); },
            }, lucide('clipboard', 'ic'), el('span', {}, `Paste (${seqClip.name || 'Step'})`)) : null));
        }
        // Final target card — composable Then Do list linking to Notification Templates & Automations
        draft.targetActions ||= [];
        const firstTgtAct = draft.targetActions[0];
        const firstRef = firstTgtAct?.type === 'run_rule' ? cookRules.find((x) => x.id === firstTgtAct.rule_id) : null;
        const tgtSummary = draft.targetActions.length === 1 && firstRef
          ? firstRef.name
          : `${draft.targetActions.length} action${draft.targetActions.length === 1 ? '' : 's'}`;
        const tgtDet = el('details', { class: 'ha-card', open: !!draft._tgtOpen });
        tgtDet.addEventListener('toggle', () => { draft._tgtOpen = tgtDet.open; });
        tgtDet.append(
          el('summary', { class: 'ha-card-head' },
            el('span', { class: 'ha-chev' }, lucide('chevron-down', 'ic')),
            el('span', { class: 'ha-type-ic' }, lucide('bell', 'ic')),
            el('div', { class: 'ha-card-titles' },
              el('div', { class: 'ha-title-row' },
                el('span', { class: 'ha-entity-pill' }, draft.restType === 'rest_to' ? 'Rest To' : 'Remove At'),
                el('div', { class: 'ha-card-title' }, `${Math.round(draft.to)}${u} · ${tgtSummary}`)),
              el('div', { class: 'ha-card-sub' }, `${draft.targetActions.length} action${draft.targetActions.length === 1 ? '' : 's'} · passes active probe context`))),
          el('div', { class: 'ha-card-body' },
            renderActionListUI(draft.targetActions, cookRules, (redrawIt) => { if (redrawIt) draw(); }, {
              target: Math.round(draft.to),
              food: `${selPath[0] || 'Food'} · ${draft.name || 'Target'}`,
              defaultTitle: 'Remove {Probe_Name} from heat!',
              defaultBody: '{Probe_Name} has reached {Probe_Target}',
            })));
        seqList.append(tgtDet);

        const learnCard = el('div', { class: 'card tight cg-set-card' },
          el('label', { class: 'toggle' },
            el('div', {},
              el('div', {}, 'Learn From Cooks'),
              el('div', { class: 'help' }, 'Improve Rest To predictions using actual carryover from completed cooks.')),
            el('span', { class: 'switch' }, el('input', {
              type: 'checkbox', checked: draft.learn !== false,
              onchange: (e) => { draft.learn = e.target.checked; },
            }), el('span'))));

        body.append(
          el('div', { class: 'ios-group' }, el('h2', {}, 'Identity'), idCard),
          el('div', { class: 'ios-group' }, el('h2', {}, 'Cook Settings'), cookCard),
          el('div', { class: 'ios-group' }, el('h2', {}, 'Resting'), restCard),
          el('div', { class: 'ios-group' }, el('h2', {}, 'Cook Sequence'), seqList),
          el('div', { class: 'ios-group' }, el('h2', {}, 'Learning'),
            learnCard,
            !isNew ? el('div', { class: 'ios-list', style: 'margin-top:8px' }, itemRow({
              icon: 'brain', color: '#38BDF8',
              title: 'Learning History',
              meta: 'View or remove past cooks for this target',
              onclick: () => openFoodLearningHistory({ meat: selPath[0] || '', done: orig.name }),
            })) : null));
      };
      draw();

      wrap.append(body, screenActions({
        onDelete: isNew ? null : async () => {
          if (await confirmDialog('Delete Food Target?', orig.name, 'Delete', true)) close('delete');
        },
        deleteTitle: 'Delete Target',
        onCancel: () => close(null),
        onSave: () => {
          if (!draft.name.trim()) { toast('Name Required', true); return; }
          if (!(draft.to > 0)) { toast('Valid Temperature Required', true); return; }
          close({
            path: selPath,
            item: {
              name: draft.name.trim(),
              desc: draft.desc.trim(),
              to: Math.round(draft.to),
              restType: draft.restType,
              restMin: Math.max(0, Math.round(draft.restMin)),
              restMethod: draft.restMethod,
              thick: draft.thick,
              learn: draft.learn !== false,
              ...(draft.targetActions?.length ? { targetActions: draft.targetActions.map(({ _open, ...rest }) => rest) } : {}),
              steps: draft.steps.map((st) => {
                const o = { name: st.name || 'Step' };
                if (st.trig !== 'timer') o.temp = Math.round(st.temp || 0);
                if (st.trig !== 'temp') o.duration_s = Math.max(60, Math.round((st.mins || 1) * 60));
                if (st.for_s > 0) o.for_s = Math.round(st.for_s);
                if (st.trig === 'and') o.match_all = true;
                if (Array.isArray(st.actions) && st.actions.length) o.actions = st.actions.map(({ _open, ...rest }) => rest);
                return o;
              }).filter((x) => (x.temp || 0) > 0 || (x.duration_s || 0) > 0),
            },
          });
        },
        dirty: true,
      }));
      return wrap;
    }, { title: isNew ? 'New Food Target' : orig.name, back: 'Library' });

    if (!res) return;
    if (res === 'delete' && node0) {
      node0.items.splice(itemIdx, 1);
      await saveFoodLibrary(lib);
      toast(`Deleted ${orig.name}`);
      renderFoodLibrary();
      return;
    }
    if (!isNew && node0) node0.items.splice(itemIdx, 1);
    const dest = ensureCategoryPath(lib, res.path);
    dest.items = dest.items || [];
    dest.items.push(res.item);
    for (let k = 1; k <= res.path.length; k++) openGroups.add(pathKey(res.path.slice(0, k)));
    await saveFoodLibrary(lib);
    toast(`Saved ${res.item.name}`);
    renderFoodLibrary();
  };

  const addCategoryAt = async (parentPath = []) => {
    const title = parentPath.length ? `New Subcategory in ${parentPath[parentPath.length - 1]}` : 'New Food Category';
    const nm = await promptGroupName(title);
    if (!nm) return;
    const lib = getFoodLibrary();
    const parent = findNodeByPath(lib, parentPath) || lib;
    parent.categories = parent.categories || [];
    if (!parent.categories.some((c) => c.name.toLowerCase() === nm.toLowerCase())) {
      parent.categories.push({ name: nm, categories: [], items: [] });
      await saveFoodLibrary(lib);
    }
    for (let k = 1; k <= parentPath.length; k++) openGroups.add(pathKey(parentPath.slice(0, k)));
    openGroups.add(pathKey([...parentPath, nm]));
    toast(`Added ${nm}`);
    renderFoodLibrary();
  };

  const renderFoodLibrary = () => {
    const lib = getFoodLibrary();
    const u = degUnit();
    const total = collectSubtreeItems(lib).length;
    foodHdrCount.textContent = `${lib.categories.length} categories · ${total} targets`;
    foodWrap.innerHTML = '';

    const globalLearnOn = PF.settings?.notify?.food_learning_enabled !== false;
    foodWrap.append(el('div', { class: 'card tight cg-set-card', style: 'margin-bottom:2px' },
      el('label', { class: 'toggle' },
        el('div', {},
          el('div', {}, 'Learn From Food Cooks'),
          el('div', { class: 'help' }, 'Record carryover, ambient, and cook time to refine Rest To predictions.')),
        el('span', { class: 'switch' }, el('input', {
          type: 'checkbox', checked: globalLearnOn,
          onchange: async (e) => {
            try { await patchSettings('notify', { food_learning_enabled: e.target.checked }); toast(e.target.checked ? 'Food learning enabled' : 'Food learning paused'); }
            catch (err) { toast(err.message, true); }
          },
        }), el('span'))),
      el('div', { class: 'field', style: 'padding:0;border-top:1px solid var(--line)' },
        itemRow({
          icon: 'brain', color: '#38BDF8',
          title: 'Learning History',
          meta: 'Inspect, remove, or clear learned cooks',
          onclick: () => openFoodLearningHistory(),
        })),
      el('div', { class: 'field', style: 'padding:0;border-top:1px solid var(--line)' },
        itemRow({
          icon: 'rotate-ccw', color: '#8E8E93',
          title: 'Restore Default Foods',
          meta: 'Reset built-in meats, cuts, and pitmaster presets',
          onclick: async () => {
            if (!await confirmDialog('Restore Default Foods?', 'Replaces the Food Library with the built-in pitmaster presets (your Learning History is preserved).', 'Restore', true)) return;
            await saveFoodLibrary(buildDefaultFoodLibrary());
            toast('Default food presets restored');
            renderFoodLibrary();
          },
        }))));

    if (!lib.categories.length && !lib.items.length) {
      foodWrap.append(el('div', { class: 'card cg-rec-empty' },
        lucide('thermometer', 'ic'),
        el('strong', {}, 'No Food Targets Yet'),
        el('p', { class: 'help' }, 'Add a category like Beef or a direct cook target to get started.')));
      return;
    }

    const renderTargetList = (items, ownerPath) => {
      const list = el('div', { class: 'ios-list cg-qpick-list' });
      items.forEach((it, idx) => {
        list.append(foodTargetPuck(it, {
          u,
          selectable: false,
          onClick: () => editFoodItem(ownerPath, idx),
          trailing: iconBtn('copy', `Duplicate ${it.name}`, {
            onclick: (e) => { e.stopPropagation(); editFoodItem(ownerPath, -1, it); },
          }),
        }));
      });
      return list;
    };

    const renderCategoryCard = (cat, path) => {
      const pk = pathKey(path);
      const det = el('details', { class: 'ha-card cg-food-grp', open: openGroups.has(pk) });
      det.addEventListener('toggle', () => {
        if (det.open) openGroups.add(pk);
        else openGroups.delete(pk);
      });

      const subCount = (cat.categories || []).length;
      const totTargets = collectSubtreeItems(cat).length;
      const subSummary = [
        subCount > 0 ? `${subCount} ${subCount === 1 ? 'category' : 'categories'}` : null,
        `${totTargets} ${totTargets === 1 ? 'target' : 'targets'}`,
      ].filter(Boolean).join(' · ');

      const menuBtn = el('button', {
        type: 'button', class: 'ha-hdr-btn', 'aria-label': `${cat.name} actions`,
        onclick: (e) => {
          e.preventDefault(); e.stopPropagation();
          haMenuDialog(cat.name, [
            { icon: 'folder', label: 'Add Subcategory', action: () => addCategoryAt(path) },
            { icon: 'plus', label: 'Add Cook Target', action: () => editFoodItem(path, -1) },
            { icon: 'pencil', label: 'Rename Category', action: async () => {
              const nm = await promptGroupName('Rename Category', cat.name);
              if (!nm || nm === cat.name) return;
              const curLib = getFoodLibrary();
              const node = findNodeByPath(curLib, path);
              if (node) {
                node.name = nm;
                openGroups.delete(pk);
                openGroups.add(pathKey([...path.slice(0, -1), nm]));
                await saveFoodLibrary(curLib);
                toast(`Renamed to ${nm}`);
                renderFoodLibrary();
              }
            } },
            { sep: true },
            { icon: 'trash-2', label: 'Delete Category', danger: true, action: async () => {
              if (!await confirmDialog(`Delete ${cat.name}?`, `Removes ${totTargets} cook target${totTargets === 1 ? '' : 's'} inside this category.`, 'Delete', true)) return;
              const curLib = getFoodLibrary();
              const parent = findNodeByPath(curLib, path.slice(0, -1)) || curLib;
              parent.categories = (parent.categories || []).filter((x) => x.name !== cat.name);
              openGroups.delete(pk);
              await saveFoodLibrary(curLib);
              toast(`Deleted ${cat.name}`);
              renderFoodLibrary();
            } },
          ]);
        },
      }, lucide('ellipsis-vertical', 'ic'));

      const head = el('summary', { class: 'ha-card-head' },
        el('span', { class: 'ha-chev' }, lucide('chevron-down', 'ic')),
        el('span', { class: 'ha-type-ic' }, lucide(subCount > 0 ? 'folder' : 'thermometer', 'ic')),
        el('div', { class: 'ha-card-titles' },
          el('div', { class: 'ha-card-title' }, cat.name),
          el('div', { class: 'ha-card-sub' }, subSummary)),
        menuBtn);

      const children = [];
      if (cat.items?.length) children.push(renderTargetList(cat.items, path));
      if (cat.categories?.length) {
        const nested = el('div', { class: 'ha-nested-list' },
          ...cat.categories.map((sub) => renderCategoryCard(sub, [...path, sub.name])));
        children.push(nested);
      }
      if (!children.length) {
        children.push(el('p', { class: 'help', style: 'margin:0' }, 'No subcategories or cook targets yet.'));
      }
      children.push(el('div', { class: 'cg-cat-actions' },
        el('button', { type: 'button', class: 'ha-add-pill', onclick: () => addCategoryAt(path) }, lucide('folder', 'ic'), el('span', {}, 'Add category')),
        el('button', { type: 'button', class: 'ha-add-pill', onclick: () => editFoodItem(path, -1) }, lucide('plus', 'ic'), el('span', {}, 'Add target'))));

      det.append(head, el('div', { class: 'ha-card-body' }, ...children));
      return det;
    };

    if (lib.items.length) {
      foodWrap.append(renderTargetList(lib.items, []));
    }
    for (const cat of lib.categories) {
      foodWrap.append(renderCategoryCard(cat, [cat.name]));
    }
  };

  const syncLibraryTab = () => {
    const isFood = activeTab === 'food';
    recipeSection.hidden = isFood || !showRecipes;
    foodSection.hidden = !isFood;
    cookDock.innerHTML = '';
    if (isFood) {
      renderFoodLibrary();
      cookDock.append(
        el('button', {
          class: 'btn cg-sec-btn', type: 'button',
          onclick: () => addCategoryAt([]),
        }, lucide('folder', 'ic btn-ic'), el('span', {}, 'Add Category')),
        el('button', {
          class: 'btn primary cg-main-cta', type: 'button',
          onclick: () => editFoodItem([], -1),
        }, lucide('plus', 'ic btn-ic'), el('span', {}, 'Add Target')));
    } else if (showRecipes) {
      cookDock.append(
        el('button', { class: 'btn cg-sec-btn', type: 'button', onclick: importRecipes }, lucide('upload', 'ic btn-ic'), el('span', {}, 'Import')),
        el('button', { class: 'btn primary cg-main-cta', type: 'button', onclick: () => edit({ name: '', description: '', steps: [{ mode: 'Startup' }, blankStep(), { mode: 'Shutdown' }] }, true) }, lucide('plus', 'ic btn-ic'), el('span', {}, 'Add Recipe')));
    }
  };

  if (tabBar) {
    tabBar.append(segmented([['recipes', 'Recipes'], ['food', 'Food']], activeTab, (v) => {
      activeTab = v;
      try { sessionStorage.setItem('pf.lib.tab', v); } catch {}
      syncLibraryTab();
    }));
  }

  const saveRecipe = async (r) => {
    try { await api('/recipes', { body: r }); } catch (e) { toast(e.message, true); }
    loadRecipes();
  };
  const edit = async (r, isNew) => {
    await catalogue();
    const out = await recipeEditor(r, isNew);
    if (out === 'delete') { await api(`/recipes/${r.id}/delete`, { body: {} }).catch(() => {}); loadRecipes(); }
    else if (out) await saveRecipe(out);
  };

  const run = async (r) => {
    if (PF.status?.recipe?.active) {
      toast('Stop the active recipe before starting another', true);
      return;
    }
    const natCmp = (a, b) => String(a || '').localeCompare(String(b || ''), undefined, { numeric: true, sensitivity: 'base' });
    const food = (PF.status?.probes || [])
      .filter((p) => p.role === 'Food' && p.enabled && !p.companion)
      .sort((a, b) => natCmp(a.name, b.name) || natCmp(a.label, b.label));

    if (!food.length) {
      await cmd({ cmd: 'probes_in_use', labels: [] });
      cmd({ cmd: 'recipe', op: 'start', id: r.id });
      return;
    }

    const fMap = foodPresetsMap();
    const meatNames = Object.keys(fMap);
    const thickOptsIn = THICK_OPTS_IN;
    const cfg = food.map((p) => {
      const hasMeat = p.meat && fMap[p.meat];
      const defMeat = hasMeat ? p.meat : (p.target > 0 ? 'Custom' : (meatNames[0] || 'Custom'));
      const presetList = fMap[defMeat] || [];
      const matched = hasMeat ? (presetList.find((x) => x.name === p.done) || presetList[0]) : presetList[0];
      const defThickIn = p.thickness > 0 ? (PF.units === 'C' ? Math.round((p.thickness / 2.54) * 4) / 4 : p.thickness) : (matched?.thick || 1.0);
      return {
        probe: p,
        use: p.in_use || p.valid,
        meat: p.target > 0 || p.valid ? defMeat : 'None',
        done: matched ? matched.name : '',
        restType: matched ? matched.restType : (p.rest > 0 ? 'rest_to' : 'remove_at'),
        restMin: p.rest_min > 0 ? p.rest_min : (matched?.restMin ?? 5),
        customTemp: p.rest > 0 ? Math.round(p.rest) : (p.target > 0 ? Math.round(p.target) : toUser(135)),
        thickIn: defThickIn,
      };
    });

    const result = await pushScreen((close) => {
      const list = el('div', { class: 'cg-run-probes' });
      const draw = () => {
        list.innerHTML = '';
        for (const item of cfg) {
          const p = item.probe;
          const card = el('div', { class: `card tight cg-run-probe${item.use ? ' on' : ''}` });
          const sw = el('input', {
            type: 'checkbox', checked: item.use,
            onchange: (e) => { item.use = e.target.checked; draw(); },
          });
          card.append(el('label', { class: 'toggle', style: 'padding:2px 0' },
            el('div', {},
              el('strong', {}, p.name),
              el('div', { class: 'help' }, p.valid ? `${fmtTemp(p.temp)}${degUnit()} connected` : 'Not connected')),
            el('span', { class: 'switch' }, sw, el('span'))));

          if (item.use) {
            const meatOpts = [['None', 'No Target'], ...meatNames.map((m) => [m, m]), ['Custom', 'Custom Temp']];
            const meatSel = selectBox(meatOpts, item.meat, (v) => {
              item.meat = v;
              const pl = fMap[item.meat];
              if (pl?.length) {
                item.done = pl[0].name;
                item.thickIn = pl[0].thick || 1.0;
                item.restType = pl[0].restType || 'remove_at';
                item.restMin = pl[0].restMin ?? 5;
              }
              draw();
            });

            const row = el('div', { class: 'cg-run-probe-fields' },
              el('div', { class: 'field' }, el('label', {}, 'Food Group'), meatSel));

            if (fMap[item.meat]) {
              const pl = fMap[item.meat];
              const curP = pl.find((x) => x.name === item.done) || pl[0];
              item.done = curP.name;
              const doneSel = selectBox(
                pl.map((d) => [d.name, `${d.name} (${Math.round(d.to)}${degUnit()})`]),
                item.done,
                (v) => {
                  item.done = v;
                  const chosen = pl.find((x) => x.name === item.done);
                  if (chosen) {
                    item.thickIn = chosen.thick || 1.0;
                    item.restType = chosen.restType || 'remove_at';
                    item.restMin = chosen.restMin ?? 5;
                  }
                  draw();
                });
              row.append(el('div', { class: 'field' }, el('label', {}, 'Cook Target'), doneSel));

              const typeSel = selectBox(
                [['rest_to', 'Rest To'], ['remove_at', 'Remove At']],
                item.restType || 'remove_at',
                (v) => { item.restType = v; draw(); });
              row.append(el('div', { class: 'field' }, el('label', {}, 'Target Type'), typeSel));

              const rMinIn = el('input', {
                type: 'text', inputmode: 'numeric', value: String(item.restMin ?? 5),
                onchange: (e) => { item.restMin = Math.max(0, Math.round(parseFloat(e.target.value) || 0)); },
              });
              row.append(el('div', { class: 'field' }, el('label', {}, 'Rest Time (min)'), rMinIn));

              if (item.restType === 'rest_to') {
                const closestThick = thickOptsIn.reduce((a, b) => Math.abs(b - item.thickIn) < Math.abs(a - item.thickIn) ? b : a, thickOptsIn[0]);
                const thSel = selectBox(
                  thickOptsIn.map((iv) => [String(iv), fmtThick(toUserThick(iv))]),
                  String(closestThick),
                  (v) => { item.thickIn = Number(v); });
                row.append(el('div', { class: 'field' }, el('label', {}, 'Cut Thickness'), thSel));
              }
            } else if (item.meat === 'Custom') {
              const tIn = el('input', {
                type: 'text', inputmode: 'decimal', value: String(item.customTemp),
                onchange: (e) => { item.customTemp = Math.round(parseFloat(e.target.value) || 0); },
              });
              row.append(el('div', { class: 'field' }, el('label', {}, `Target Temperature (${degUnit()})`), tIn));
              const typeSel = selectBox(
                [['rest_to', 'Rest To'], ['remove_at', 'Remove At']],
                item.restType || 'remove_at',
                (v) => { item.restType = v; });
              row.append(el('div', { class: 'field' }, el('label', {}, 'Target Type'), typeSel));
              const rMinIn = el('input', {
                type: 'text', inputmode: 'numeric', value: String(item.restMin ?? 5),
                onchange: (e) => { item.restMin = Math.max(0, Math.round(parseFloat(e.target.value) || 0)); },
              });
              row.append(el('div', { class: 'field' }, el('label', {}, 'Rest Time (min)'), rMinIn));
            }
            card.append(row);
          }
          list.append(card);
        }
      };
      draw();
      return el('div', { class: 'sheet' },
        el('div', { class: 'sheet-head' },
          el('div', {},
            el('h3', {}, `Start ${r.name}`),
            el('div', { class: 'help' }, 'Select probes for this cook and set each meat & cook temp.'))),
        el('div', { class: 'sheet-body' }, list),
        screenActions({
          onCancel: () => close(undefined),
          onSave: () => close(cfg),
          saveLabel: 'Start Recipe',
          dirty: true,
        }));
    }, { title: `Run ${r.name}`, back: 'Library' });

    if (!result) return;
    const selected = result.filter((x) => x.use);
    await cmd({ cmd: 'probes_in_use', labels: selected.map((x) => x.probe.label) });
    for (const item of selected) {
      if (item.meat === 'None') continue;
      if (fMap[item.meat]) {
        const d = fMap[item.meat].find((x) => x.name === item.done) || fMap[item.meat][0];
        const tempU = Math.round(d.to);
        const isRest = item.restType === 'rest_to';
        await saveProbeSteps(item.probe.label, d.steps || []);
        await cmd({
          cmd: 'target', label: item.probe.label,
          thickness: toUserThick(item.thickIn || d.thick || 1.0),
          rest_insulated: isRest && d.restMethod === 'foil',
          rest_min: item.restMin ?? d.restMin ?? 0,
          ...(isRest ? { rest: tempU, after: 0, meat: item.meat, done: d.name }
                     : { target: tempU, after: 0, meat: item.meat, done: d.name, finish: 0 }),
        });
      } else if (item.meat === 'Custom' && item.customTemp > 0) {
        const isRest = item.restType === 'rest_to';
        await cmd({
          cmd: 'target', label: item.probe.label,
          rest_min: item.restMin ?? 0,
          ...(isRest ? { rest: item.customTemp, after: 0, meat: 'Custom', done: '' }
                     : { target: item.customTemp, after: 0, meat: 'Custom', done: '', finish: 0 }),
        });
      }
    }
    cmd({ cmd: 'recipe', op: 'start', id: r.id });
    toast(`Started ${r.name}`);
  };

  /* Build readable stage pills for a recipe card */
  const stagePills = (r) => {
    const stages = (r.steps || []).filter((s) => s.mode === 'Hold' || s.mode === 'Smoke');
    if (!stages.length) return [el('span', { class: 'cg-rec-pill muted' }, 'No cooking stages')];
    return stages.map((s) => {
      const ends = endingNodes(splitEnding(s.ends).when);
      return el('span', { class: `cg-rec-pill${s.mode === 'Hold' ? ' hold' : ' smoke'}` },
        lucide(MODE_ICON[s.mode] || 'crosshair', 'ic'),
        el('strong', {}, s.mode === 'Hold' && s.setpoint ? `${s.setpoint}` : s.mode),
        ...(ends.length ? [el('span', { class: 'cg-rec-pill-end' }, ...ends)] : []));
    });
  };

  const recipesById = new Map();
  let lastRecipeList = [];
  let fetching = null;
  const fetchRecipes = () => fetching || (fetching = api('/recipes').then((list) => {
    lastRecipeList = list;
    recipesById.clear(); for (const r of list) recipesById.set(r.id, r);
    renderRecipeCards();
    update(PF.status);
  }).catch(() => {}).finally(() => { fetching = null; }));

  const renderRecipeCards = () => {
    const activeId = PF.status?.recipe?.active ? PF.status.recipe.id : null;
    const anyActive = !!PF.status?.recipe?.active;
    recipeGrid.innerHTML = '';
    recipeHdrCount.textContent = lastRecipeList.length ? `${lastRecipeList.length} saved` : '';
    if (!lastRecipeList.length) {
      recipeGrid.append(el('div', { class: 'card cg-rec-empty' },
        lucide('book-open', 'ic'),
        el('strong', {}, 'No Recipes Yet'),
        el('p', { class: 'help' }, 'Build a multi-stage cook or import a recipe file.')));
      return;
    }
    for (const r of lastRecipeList) {
      const isRunning = activeId != null && activeId === r.id;
      const nStages = (r.steps || []).filter((s) => s.mode === 'Hold' || s.mode === 'Smoke').length;
      recipeGrid.append(el('div', { class: `cg-rec-card${isRunning ? ' running' : ''}` },
        el('div', { class: 'cg-rec-head' },
          el('div', { class: 'cg-rec-title-wrap', onclick: () => edit(r, false) },
            el('div', { class: 'cg-rec-name' }, r.name || 'Untitled Recipe'),
            r.description ? el('div', { class: 'cg-rec-desc' }, r.description) : null),
          isRunning
            ? el('span', { class: 'cg-rec-badge running' }, 'Running')
            : el('span', { class: 'cg-rec-badge' }, `${nStages} ${nStages === 1 ? 'stage' : 'stages'}`)),
        el('div', { class: 'cg-rec-flow', onclick: () => edit(r, false) }, ...stagePills(r)),
        el('div', { class: 'cg-rec-foot' },
          el('div', { class: 'cg-rec-tools' },
            el('button', { class: 'btn sm ghost', type: 'button', onclick: () => edit(r, false) }, lucide('pencil', 'ic btn-ic'), 'Edit'),
            el('button', { class: 'btn sm ghost', type: 'button', 'aria-label': `Share ${r.name}`, onclick: () => shareRecipe(r) }, lucide('share', 'ic btn-ic'), 'Share')),
          el('button', {
            class: `btn sm ${isRunning ? 'ghost' : 'primary'}`,
            type: 'button',
            disabled: anyActive,
            onclick: () => run(r),
          }, lucide('play', 'ic btn-ic'), isRunning ? 'Active' : 'Run'))));
    }
  };

  const loadRecipes = () => api('/recipes').then((list) => {
    lastRecipeList = list;
    recipesById.clear(); for (const r of list) recipesById.set(r.id, r);
    renderRecipeCards();
  }).catch(() => {});

  const shareRecipe = async (r) => {
    const doc = { app: 'pifire-c', kind: 'recipes', format: 1, created: Date.now() / 1000, recipes: [{ ...r, id: undefined }] };
    const name = `${(r.name || 'recipe').replace(/[^\w-]+/g, '-').toLowerCase()}.pifire-recipe.json`;
    const blob = new Blob([JSON.stringify(doc, null, 2)], { type: 'application/json' });
    try {
      const file = new File([blob], name, { type: 'application/json' });
      if (navigator.canShare?.({ files: [file] })) { await navigator.share({ files: [file], title: r.name }); return; }
    } catch (e) { if (e?.name === 'AbortError') return; }
    const url = URL.createObjectURL(blob);
    const a = el('a', { href: url, download: name });
    document.body.append(a); a.click(); a.remove();
    setTimeout(() => URL.revokeObjectURL(url), 10000);
    toast('Recipe File Saved');
  };
  const importRecipes = () => {
    const f = el('input', { type: 'file', accept: 'application/json,.json' });
    f.onchange = async () => {
      const file = f.files?.[0];
      if (!file) return;
      let doc;
      try { doc = JSON.parse(await file.text()); } catch { toast(`${file.name}: not a recipe file`, true); return; }
      const n = Array.isArray(doc) ? doc.length : (doc.recipes || []).length;
      if (!await confirmDialog(`Import ${n === 1 ? '1 Recipe' : `${n} Recipes`}?`, 'Recipes with matching names are replaced.', 'Import')) return;
      try { const r = await api('/recipes/import', { body: doc }); toast(`Imported ${r.imported} recipe${r.imported === 1 ? '' : 's'}${r.replaced ? `, ${r.replaced} replaced` : ''}`); loadRecipes(); }
      catch (e) { toast(e.message || 'No recipes in file', true); }
    };
    f.click();
  };
  syncLibraryTab();
  if (showRecipes) loadRecipes();

  let lastActiveState = '';
  const update = (s) => {
    if (!s) return;
    const rc = s.recipe;
    const activeKey = `${!!rc.active}|${rc.id ?? ''}`;
    if (activeKey !== lastActiveState) {
      lastActiveState = activeKey;
      renderRecipeCards();
    }
    runCard.hidden = !rc.active;
    if (rc.active) {
      const rec = recipesById.get(rc.id);
      if (!rec) { fetchRecipes(); }
      const stepIx = rc.step ?? 0;
      const flags = rc.flags || [];
      const rail = el('div', { class: 'run-rail' });
      const setFlag = (i, f) => cmd({ cmd: 'recipe', op: 'flag', step: i, flag: flags[i] === f ? 'none' : f });
      const wantsPrompt = (st) => JSON.stringify(st.ends || '').includes('"prompt"');
      for (const [i, st] of (rec?.steps || []).entries()) {
        const state = i < stepIx ? 'rr-done' : i === stepIx ? 'rr-now' : 'rr-todo';
        const title = el('span', { class: 'rr-title' }, ...stepTitleNodes(st));
        if (state === 'rr-now') {
          let said = '';
          if (rc.waiting) said = rc.needs_lid ? 'open lid' : 'Continue?';
          else if (st.mode === 'Hold' && rc.at_temp === false) said = `heating${rc.remaining_s >= 0 ? ` \u00b7 ~${fmtDur(rc.remaining_s)}` : ''}`;
          else if (rc.clock_s >= 0) said = `${fmtDur(rc.clock_s)} left${rc.remaining_s >= 0 && rc.remaining_s < rc.clock_s - 30 ? ` \u00b7 ~${fmtDur(rc.remaining_s)} by probe` : ''}`;
          else if (rc.remaining_s >= 0) said = `~${fmtDur(rc.remaining_s)} by probe`;
          if (said) title.append(el('span', { class: 'rr-state' }, ` \u00b7 ${said}`));
        }
        const acts = el('span', { class: 'rr-acts' });
        if (state !== 'rr-done') {
          acts.append(iconBtn('pause', 'Pause at Step End', { class: flags[i] === 'hold' ? 'on' : '', onclick: () => setFlag(i, 'hold') }));
          if (state === 'rr-todo') acts.append(iconBtn('chevrons-right', 'Skip Step', { class: flags[i] === 'skip' ? 'on' : '', onclick: () => setFlag(i, 'skip') }));
          if (wantsPrompt(st)) acts.append(iconBtn('circle-check', 'Auto Continue', { class: flags[i] === 'auto' ? 'on' : '', onclick: () => setFlag(i, 'auto') }));
        }
        rail.append(el('div', { class: `rr-step ${state}${flags[i] ? ` rr-${flags[i]}` : ''}` },
          el('span', { class: 'rr-glyph' }, lucide(state === 'rr-done' ? 'check' : flags[i] === 'skip' ? 'chevrons-right' : (MODE_ICON[st.mode] || 'crosshair'))),
          title, acts));
      }
      const curStep = (rec?.steps || [])[stepIx];
      const curNowRow = rail.querySelector('.rr-step.rr-now');
      const previewRow = curNowRow ? curNowRow.cloneNode(true) : null;
      if (previewRow) {
        previewRow.querySelector('.rr-acts')?.remove();
        previewRow.classList.add('rr-preview');
      }

      const head = el('summary', { class: 'ha-card-head run-card-head' },
        el('div', { class: 'run-head-top' },
          el('span', { class: 'ha-chev' }, lucide('chevron-down', 'ic')),
          el('div', { class: 'ha-card-titles' },
            el('div', { class: 'ha-card-title run-head-title' },
              rc.waiting ? el('span', { class: 'run-wait-dot', title: 'Action needed' }) : null,
              rc.name)),
          stepControls(rc, rec)),
        previewRow);

      const cardBody = el('div', { class: 'ha-card-body run-card-body' }, ...[
        rail,
        rc.waiting && rc.message ? el('div', { class: 'notice warn' }, el('span', {}, rc.message)) : null,
        rc.waiting && rc.needs_lid
          ? el('div', { class: 'help' }, 'Open the lid, then confirm.')
          : rc.waiting
            ? el('button', { class: 'btn primary block', type: 'button', onclick: () => cmd({ cmd: 'recipe', op: 'next' }) }, 'Continue')
            : null,
        el('div', { class: 'form-actions' },
          el('button', { class: 'btn sm danger', type: 'button', onclick: async () => {
            if (await confirmDialog('Stop Recipe?', 'Grill stays in the current step mode.', 'Stop Recipe', true)) cmd({ cmd: 'recipe', op: 'stop' });
          } }, 'Stop Recipe'))].filter(Boolean));

      runCard.open = runOpen;
      runCard.replaceChildren(head, cardBody);
    }
  };
  update(PF.status);
  return onStatus(update);
}

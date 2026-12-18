import { PF, el, api, cmd, onStatus, fmtTemp, fmtTime, degUnit, fmtDur, dialog, pushScreen, numberDialog, toast, confirmDialog, segmented, actionBtn, itemRow, iconBtn, actionBar, patchSettings, screenActions } from '../app.js';
import { fmtEta, btIcon, sigBars, battIcon } from './probes.js';
import { icon as lucide, MODE_ICON } from '../icons.js';
/* The same condition cards, rows and picker the notification editor is made of. A step ending is
   the same kind of question -- "when is this true" -- and has to be asked in the same shapes.
   See web/conditions.js and docs/design-language.md. */
import { catalogue, condNode, describeNode, condIcon, OP_SYM, fmtSecs } from '../conditions.js';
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
    { name: 'Rare', desc: 'Cool red center', to: 125, carry: 10, thick: 1.0, steps: [['Flip', 100]] },
    { name: 'Medium rare', desc: 'Warm red center', to: 135, carry: 10, thick: 1.25, steps: [['Flip', 110]] },
    { name: 'Medium', desc: 'Warm pink center', to: 145, carry: 9, thick: 1.25, steps: [['Flip', 120]] },
    { name: 'Medium well', desc: 'Slightly pink center', to: 155, carry: 8, thick: 1.25, steps: [['Flip', 130]] },
    { name: 'Well done', desc: 'Cooked through', to: 165, carry: 7, thick: 1.25, steps: [['Flip', 140]] },
  ],
  Brisket: [
    { name: 'Wrap point', desc: 'Bark set · stall', to: 165, carry: 0, thick: 3.25, steps: [['Spritz', 150]] },
    { name: 'Probe tender', desc: 'Sliceable & juicy', to: 203, carry: 0, thick: 3.25, steps: [['Spritz', 150], ['Wrap', 165]] },
  ],
  Pork: [
    { name: 'Chops and loin', desc: 'Juicy blush center', to: 145, carry: 6, thick: 1.25, steps: [['Flip', 120]] },
    { name: 'Pulled pork', desc: 'Shred-ready shoulder', to: 203, carry: 0, thick: 4.5, steps: [['Spritz', 150], ['Wrap', 165]] },
  ],
  Ribs: [
    { name: 'Bend test', desc: 'Clean bite off the bone', to: 195, carry: 0, thick: 1.25, steps: [['Spritz', 150], ['Wrap', 165], ['Unwrap', 185]] },
    { name: 'Fall-off-bone', desc: 'Ultra tender', to: 203, carry: 0, thick: 1.25, steps: [['Spritz', 150], ['Wrap', 165]] },
  ],
  Chicken: [
    { name: 'Juicy breast', desc: 'Pasteurized juicy rest', to: 155, carry: 4, thick: 1.25, steps: [['Flip', 135]] },
    { name: 'Classic breast', desc: 'USDA safe white meat', to: 165, carry: 5, thick: 1.25, steps: [['Flip', 145]] },
    { name: 'Thighs', desc: 'Tender dark meat', to: 175, carry: 5, thick: 1.0, steps: [['Flip', 155]] },
    { name: 'Crispy wings', desc: 'Rendered skin', to: 185, carry: 0, thick: 0.75, steps: [['Flip', 155]] },
  ],
  Turkey: [
    { name: 'Breast', desc: 'Juicy white meat', to: 160, carry: 6, thick: 2.5, steps: [['Baste', 140]] },
    { name: 'Whole bird', desc: 'Dark & white done', to: 165, carry: 8, thick: 3.0, steps: [['Baste', 145]] },
  ],
  Lamb: [
    { name: 'Medium rare', desc: 'Rosy tender center', to: 135, carry: 7, thick: 1.25, steps: [['Flip', 110]] },
    { name: 'Medium', desc: 'Warm pink center', to: 145, carry: 7, thick: 1.25, steps: [['Flip', 120]] },
  ],
  Fish: [
    { name: 'Salmon', desc: 'Silky medium-rare', to: 125, carry: 6, thick: 1.0, steps: [] },
    { name: 'Flaky', desc: 'Opaque & flaky', to: 145, carry: 5, thick: 1.0, steps: [] },
  ],
  Sausage: [
    { name: 'Cooked through', desc: 'Juicy & safe', to: 160, carry: 6, thick: 1.25, steps: [['Flip', 140]] },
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

/* Prompts for Cut Thickness (and optional Open Board vs Foil/Cooler resting method) so the 1D
 * radial heat-transfer & wet-bulb model knows exact cut geometry from the very first second. */
export async function promptCutOptions(q, { title, defaultIn = 1.25, isRest = true } = {}) {
  return dialog((close) => {
    const isC = PF.units === 'C';
    const tu = thickUnit();
    const step = isC ? 0.5 : 0.25;
    const minT = isC ? 1.0 : 0.25;
    const maxT = isC ? 18.0 : 7.0;
    const initVal = q?.thickness > 0 ? q.thickness : toUserThick(defaultIn);
    let restKind = q?.rest_insulated ? 'foil' : 'board';

    const st = PF.status || {};
    const pitP = (st.probes || []).find((x) => x.role === 'Primary' && x.valid);
    const holdLike = st.mode === 'Hold' || ((st.mode === 'Startup' || st.mode === 'Relight') && st.next_mode === 'Hold');
    const sp = holdLike && st.setpoint > 0 ? st.setpoint : 0;
    const amb = q?.ambient?.valid ? q.ambient.temp : 0;
    const effCook = Math.max(sp, pitP ? pitP.temp : 0, amb || 0);
    const searThresh = isC ? 177 : 350;
    const heatNote = effCook >= searThresh
      ? `Sear heat (>${searThresh}${degUnit()}) · Steep outer gradient & larger carryover`
      : effCook > 0
        ? `Pit ~${Math.round(effCook)}${degUnit()} · Dynamic 1D heat & wet-bulb model`
        : 'Dynamic 1D heat & wet-bulb carryover model';

    const tv = el('input', { type: 'text', inputmode: 'decimal', value: String(initVal), 'aria-label': `Cut thickness (${tu})` });
    const chipsWrap = el('div', { class: 'presets', style: 'margin:8px 0 4px' });
    const presets = isC
      ? [[1.5, '1.5 cm'], [2.0, '2 cm'], [2.5, '2.5 cm'], [3.0, '3 cm'], [4.0, '4 cm'], [5.0, '5 cm'], [7.5, '7.5 cm'], [11.5, '11.5 cm']]
      : [[0.5, '0.5" Thin'], [0.75, '0.75" Flank'], [1.0, '1"'], [1.25, '1.25"'], [1.5, '1.5"'], [2.0, '2"'], [3.0, '3" Roast'], [4.5, '4.5" Large']];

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

    return el('form', {
      class: 'sheet',
      onsubmit: (e) => {
        e.preventDefault();
        const v = parseFloat(tv.value);
        if (Number.isNaN(v) || v <= 0) { tv.focus(); return; }
        close({ thickness: Math.min(maxT, Math.max(minT, v)), rest_insulated: isRest && restKind === 'foil' });
      },
    },
      el('div', { class: 'sheet-head' },
        el('div', {},
          el('h3', {}, title || 'Cut Thickness'),
          el('div', { class: 'muted', style: 'font-size:12px;margin-top:2px' }, heatNote))),
      el('div', { class: 'field', style: 'border-top:0;padding-top:4px' },
        el('label', {}, `Cut Thickness (${tu})`),
        el('div', { class: 'num-input', style: 'margin-top:6px' },
          el('button', { class: 'btn', type: 'button', onclick: () => bump(-1) }, '−'),
          tv,
          el('span', { class: 'muted' }, tu),
          el('button', { class: 'btn', type: 'button', onclick: () => bump(+1) }, '+')),
        chipsWrap),
      isRest ? el('div', { class: 'field' },
        el('label', {}, 'Resting Environment'),
        segmented([['board', 'Open Board'], ['foil', 'Foil / Cooler']], restKind, (v) => (restKind = v)),
        el('div', { class: 'help', style: 'margin-top:6px' }, 'Open board vents steam; foil or cooler traps heat and pulls earlier.')) : null,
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
        segmented([['off', 'Off at'], ['rest', 'Rest to']], kind, (v) => (kind = v)),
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
export function probeSheet(label) {
  const getQ = () => PF.status?.probes?.find((x) => x.label === label);
  const backLabel = document.documentElement.dataset.page === 'probes' ? 'Probes' : 'Cook';

  return pushScreen((close) => {
    const root = el('div', { class: 'cg-pview' });
    let histPts = [];
    const initQ = getQ();
    let selMeat = (initQ?.meat && PRESETS[initQ.meat]) ? initQ.meat : 'Beef';
    let after = initQ?.after || 0;
    let showPicker = !(initQ?.target > 0);
    let customKind = initQ?.rest > 0 ? 'rest' : 'off';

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

    const applyPreset = async (q, pull, meat, done, rest, steps, restTo = 0, defaultIn = 1.25) => {
      const opts = await promptCutOptions(q, {
        title: [meat, done || 'Custom', `${restTo || pull}${degUnit()}`].filter(Boolean).join(' · '),
        defaultIn,
        isRest: restTo > 0,
      });
      if (!opts) return;
      const curSteps = steps.map(([n, t]) => ({ name: n, temp: t }));
      await saveProbeSteps(q.label, curSteps);
      await cmd({
        cmd: 'target', label: q.label,
        ...opts,
        ...(restTo ? { rest: restTo, after, meat, done } : { target: pull, after, meat, done, finish: rest || 0 }),
      });
      toast(`${q.name} → ${done || `${pull}${degUnit()}`}`);
      showPicker = false;
      setTimeout(() => { drawBody(); drawChart(); }, 250);
    };

    const drawBody = () => {
      const q = getQ();
      if (!q) return;
      const u = degUnit();
      bodySlot.innerHTML = '';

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
          bodySlot.append(el('div', { class: 'cg-pview-prompt' },
            el('div', {}, el('strong', {}, `${mode === 'Relight' ? 'Relighting' : 'Starting up'}${modeRem > 0 ? ` · ${fmtDur(modeRem)}` : '…'}`),
              el('div', {}, el('span', {}, `${st.smartstart?.proven ? 'Fire lit · warming up' : 'Starting up'}${etaTxt}`)))));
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

      const has = q.target > 0;
      if (!has) {
        bodySlot.append(el('div', { class: 'cg-pview-prompt' },
          el('div', {}, el('strong', {}, 'Set a target for this probe?'), el('div', {}, el('span', {}, 'Pick a cut and doneness below to track progress & ETA.')))));
      } else {
        const cutBits = [
          q.rest > 0 ? `Pull at ${fmtTemp(q.target)}${u}, rests to ${fmtTemp(q.rest)}${u}` : `Alert at ${fmtTemp(q.target)}${u}`,
          q.thickness > 0 ? `${fmtThick(q.thickness)} cut` : null,
          q.rest > 0 && q.rest_insulated ? 'Foil/cooler' : null,
        ].filter(Boolean).join(' · ');
        bodySlot.append(el('div', { class: 'cg-pview-prompt' },
          el('div', {},
            el('strong', {}, `${[q.meat, q.done].filter(Boolean).join(' · ') || 'Target'} · ${fmtTemp(q.target)}${u}`),
            el('div', {}, el('span', {}, cutBits))),
          el('div', { style: 'display:flex;gap:6px;flex:none' },
            el('button', { class: 'btn sm', type: 'button', onclick: () => { showPicker = !showPicker; drawBody(); } }, showPicker ? 'Hide' : 'Change'),
            iconBtn('trash-2', 'Clear Target', { class: 'danger', onclick: async () => {
              await saveProbeSteps(q.label, []);
              await cmd({ cmd: 'target', label: q.label, target: 0, after: 0 });
              toast('Target cleared');
              showPicker = true;
              setTimeout(() => { drawBody(); drawChart(); }, 250);
            } }))));
      }

      // Active steps summary
      if (q.steps?.length && !showPicker) {
        const kv = el('div', { class: 'card tight' },
          el('div', { class: 'cg-chamber-kicker', style: 'margin-bottom:6px' }, 'STEP ALERTS'),
          el('div', { class: 'kv' }, ...q.steps.flatMap((st) => [
            el('div', {}, st.done ? '✓ ' + st.name : st.name),
            el('div', { style: 'font-weight:600' }, `${st.temp}${u}`)])));
        bodySlot.append(kv);
      }

      // Target Picker (inline!)
      if (showPicker) {
        const tabs = el('div', { class: 'cg-meat-tabs' });
        const list = el('div', { class: 'cg-target-list' });
        const categories = [...Object.keys(PRESETS), 'Custom'];

        const paintCategory = (m) => {
          selMeat = m;
          tabs.querySelectorAll('button').forEach((b) => b.classList.toggle('on', b.dataset.m === m));
          list.innerHTML = '';
          if (m === 'Custom') {
            const tv = el('input', { type: 'text', inputmode: 'decimal', placeholder: u, value: q.rest > 0 ? fmtTemp(q.rest) : q.target > 0 ? fmtTemp(q.target) : String(toUser(165)) });
            const nm = el('input', { type: 'text', placeholder: 'Optional label (e.g. Tri-tip)' });
            const commitCustom = () => {
              const v = parseFloat(tv.value);
              if (Number.isNaN(v) || v <= 0) { tv.focus(); return; }
              const name = nm.value.trim();
              applyPreset(q, v, '', name, 0, [], customKind === 'rest' ? v : 0);
            };
            list.append(el('form', { class: 'custom-target', onsubmit: (e) => { e.preventDefault(); commitCustom(); } },
              segmented([['off', 'Off at'], ['rest', 'Rest to']], customKind, (v) => (customKind = v)),
              el('div', { class: 'num-input' },
                el('button', { class: 'btn', type: 'button', onclick: () => (tv.value = Math.max(32, (parseFloat(tv.value) || 0) - 5)) }, '−'),
                tv, el('span', { class: 'muted' }, u),
                el('button', { class: 'btn', type: 'button', onclick: () => (tv.value = (parseFloat(tv.value) || 0) + 5) }, '+')),
              el('div', { class: 'field', style: 'border-top:0;padding:4px 0 0' }, nm),
              el('button', { class: 'btn primary block', type: 'submit' }, 'Set Custom Target')));
            return;
          }
          for (const d of PRESETS[m]) {
            const done = toUser(d.to), pull = toUser(d.to - d.carry), coast = d.coast ? toUser(d.to + d.coast) : 0;
            const rest = d.carry > 0 ? done : coast;
            const steps = d.steps.map(([n, t]) => [n, toUser(t)]);
            const sw = DONENESS_SWATCH[d.name] || '#FF7A00';
            const isSel = q.meat === m && q.done === d.name;
            const sub = [d.desc, steps.length ? steps.map(([n, t]) => `${n} ${t}°`).join(' · ') : null].filter(Boolean).join(' · ');
            list.append(el('button', {
              class: `cg-target-card${isSel ? ' selected' : ''}`, type: 'button',
              onclick: () => applyPreset(q, pull, m, d.name, rest, steps, d.carry > 0 ? done : 0, d.thick || 1.25),
            },
              el('span', { class: 'done-swatch', style: `background:radial-gradient(circle at 35% 35%, ${sw}, color-mix(in oklab, ${sw} 45%, #120B08))` }),
              el('div', { class: 'done-main' },
                el('div', { class: 'done-name' }, d.name),
                el('div', { class: 'done-note' }, sub)),
              el('div', { class: 'done-temps' },
                el('div', { class: 'done-pull' }, `${done}${u}`),
                d.carry > 0 ? el('div', { class: 'done-final' }, `pull ≈${pull}${u}`) : coast ? el('div', { class: 'done-final' }, `coasts ${coast}${u}`) : null)));
          }
        };

        for (const m of categories) {
          tabs.append(el('button', { class: 'cg-meat-tab', type: 'button', 'data-m': m, onclick: () => paintCategory(m) }, m));
        }
        paintCategory(selMeat);

        const afterRow = el('div', { class: 'sheet-foot' },
          el('label', {}, 'When Target Is Reached'),
          segmented(AFTER, after, (v) => (after = v)));

        bodySlot.append(tabs, list, afterRow);
      }

      // High / Low Limit Alarms for this food probe
      bodySlot.append(el('button', { class: 'btn block', type: 'button', onclick: async () => {
        const r = await limitsDialog(q);
        if (r) { await cmd({ cmd: 'limits', label: q.label, ...r }); toast('Alarms saved'); setTimeout(drawBody, 250); }
      } }, lucide('bell', 'ic btn-ic'), el('span', {}, q.limit_high > 0 || q.limit_low > 0 ? 'Edit High / Low Alarms' : 'High / Low Alarms')));
    };

    const head = el('div', { class: 'cg-pview-head' },
      el('div', { style: 'min-width:0' },
        el('div', { class: 'cg-pview-name' }, initQ?.wireless ? btIcon() : null, el('span', {}, initQ?.name || label)),
        headSub),
      el('div', { class: 'cg-pview-temp' }, headTempNum, headTempUnit));

    root.append(head, chartSlot, bodySlot);

    let lastStateKey = '';
    const stateKey = (q) => {
      const st = PF.status || {};
      const m = st.mode || '';
      const rem = (m === 'Startup' || m === 'Relight' || m === 'Shutdown') ? Math.round(st.timers?.mode_remaining || 0) : 0;
      const etaMin = (m === 'Startup' || m === 'Hold') && st.setpoint_eta_s > 0 ? Math.max(1, Math.round(st.setpoint_eta_s / 60)) : 0;
      return q?.role === 'Primary'
        ? `${m}|${st.next_mode}|${st.setpoint}|${st.s_plus}|${st.smartstart?.proven}|${rem}|${etaMin}`
        : `${q?.alert || ''}|${q?.target || 0}|${q?.rest || 0}|${q?.thickness || 0}|${q?.rest_insulated ? 1 : 0}`;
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
export async function openProbe(label) {
  const q = PF.status?.probes?.find((x) => x.label === label);
  if (!q) return;
  return probeSheet(label);
}

export async function limitsDialog(p) {
  return dialog((close) => {
    const hi = el('input', { type: 'text', inputmode: 'decimal', value: p.limit_high || '', placeholder: 'off' });
    const lo = el('input', { type: 'text', inputmode: 'decimal', value: p.limit_low || '', placeholder: 'off' });
    return el('form', { onsubmit: (e) => { e.preventDefault(); close({ high: parseFloat(hi.value) || 0, low: parseFloat(lo.value) || 0 }); } },
      el('h3', {}, `${p.name} Alarms`),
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
  ['auto', 'Immediately'],
  ['prompt', 'On Confirm'],
  ['lid_or', 'On Lid Open or Confirm'],
  ['lid_and', 'On Lid Open, Then Confirm'],
];
const HANDOVER = new Set(['prompt', 'lid']);

/* A step's ending is stored as one condition tree, because that is what the daemon evaluates. The
   editor shows it as two things: the list of conditions, joined by AND or OR, and how it carries
   on. Splitting is what makes the built-in ribs step read as "3 h or 160 F, then wait for the lid
   or me" instead of a nest of groups. */
function splitEnding(tree) {
  const out = { when: { op: 'all', conditions: [] }, carry: 'auto' };
  if (!tree) return out;
  const leaves = (n, acc) => { if (Array.isArray(n?.conditions)) n.conditions.forEach((k) => leaves(k, acc)); else if (n?.trait) acc.push(n); return acc; };
  const hand = leaves(tree, []).filter((n) => HANDOVER.has(n.trait));
  const hasPrompt = hand.some((n) => n.trait === 'prompt'), hasLid = hand.some((n) => n.trait === 'lid');
  /* the group holding the handover, if it is a group, says how the two join */
  const findHandGroup = (n) => Array.isArray(n?.conditions) && n.conditions.length && n.conditions.every((k) => k.trait && HANDOVER.has(k.trait)) ? n
    : Array.isArray(n?.conditions) ? n.conditions.map(findHandGroup).find(Boolean) : null;
  const hg = findHandGroup(tree);
  out.carry = hasLid && hasPrompt ? (hg?.op === 'all' ? 'lid_and' : 'lid_or') : hasPrompt || hasLid ? 'prompt' : 'auto';
  /* everything else is the list; if it was a group of its own, keep its AND / OR */
  const rest = Array.isArray(tree.conditions) ? tree.conditions.filter((k) => !(k.trait && HANDOVER.has(k.trait)) && k !== hg) : (tree.trait && !HANDOVER.has(tree.trait) ? [tree] : []);
  if (rest.length === 1 && Array.isArray(rest[0].conditions)) out.when = { op: rest[0].op === 'any' ? 'any' : 'all', conditions: leaves(rest[0], []).filter((n) => !HANDOVER.has(n.trait)) };
  else out.when = { op: tree.op === 'any' ? 'any' : 'all', conditions: rest.flatMap((k) => leaves(k, [])).filter((n) => !HANDOVER.has(n.trait)) };
  return out;
}
function joinEnding(when, carry) {
  const terms = when.conditions || [];
  const hand = carry === 'prompt' ? { trait: 'prompt', op: 'is_on' }
    : carry === 'lid_or' || carry === 'lid_and'
      ? { op: carry === 'lid_and' ? 'all' : 'any', conditions: [{ trait: 'prompt', op: 'is_on' }, { trait: 'lid', op: 'is_on' }] }
      : null;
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
  if (n.trait === 'pit_temp') return ['flame', `pit ${v}${u}`];
  if (n.trait === 'all_probes_done') return ['circle-check', 'all probes reach target'];
  if (n.trait === 'any_probe_done') return ['circle-check', 'first probe reaches target'];
  if (n.trait === 'food_max') return ['thermometer', `${v}${u} probe`];
  if (n.trait === 'food_min') return ['thermometer', `all probes ${v}${u}`];
  if (n.trait === 'food_avg') return ['thermometer', `probes average ${v}${u}`];
  if (n.trait === 'food_rested') return ['thermometer', `${v}${u} probe, rested`];
  if (n.trait === 'food_eta') return ['hourglass', `probe within ${fmtSecs(v)} of target`];
  if (n.trait === 'food_battery') return ['battery', `probe battery ${OP_SYM[n.op] || n.op} ${v}%`];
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
const CARRY_SAID = { prompt: 'awaits confirm', lid_or: 'awaits confirm or lid', lid_and: 'awaits lid, then confirm' };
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
  const c = splitEnding(s.ends).carry;
  const out = [];
  if (s.message) out.push({ icons: ['message-square'], text: s.message, cls: 'msg' });
  if (c === 'prompt') out.push({ icons: ['hand'], text: 'Await Confirm', cls: 'wait' });
  if (c === 'lid_or') out.push({ icons: ['hand'], text: 'Await Confirm or Lid', cls: 'wait' });
  if (c === 'lid_and') out.push({ icons: ['door-open'], text: 'Await Lid, Then Confirm', cls: 'wait' });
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
const STAGE_MODES = [['Hold', 'Hold'], ['Smoke', 'Smoke'], ['Shutdown', 'Finish']];

/* Parse a step's `when` condition tree into a plain-English trigger preset for easy editing. */
function detectTrigger(when) {
  const conds = when?.conditions || [];
  if (!conds.length) return { kind: 'manual', mins: 4, temp: PF.units === 'C' ? 190 : 400 };
  if (conds.length === 1) {
    const c = conds[0];
    if (c.trait === 'all_probes_done') return { kind: 'all_done', mins: 4, temp: PF.units === 'C' ? 52 : 125 };
    if (c.trait === 'any_probe_done') return { kind: 'any_done', mins: 4, temp: PF.units === 'C' ? 52 : 125 };
    if (c.trait === 'pit_temp' && c.op === '>=') return { kind: 'pit_temp', mins: 4, temp: Math.round(c.value || 0) };
    if (c.trait === 'elapsed' && c.op === '>=') return { kind: 'time', mins: Math.max(1, Math.round((c.value || 60) / 60)), temp: PF.units === 'C' ? 74 : 165 };
    if (c.trait === 'food_max' && c.op === '>=') return { kind: 'probe_any', mins: 4, temp: Math.round(c.value || 0) };
    if (c.trait === 'food_min' && c.op === '>=') return { kind: 'probe_all', mins: 4, temp: Math.round(c.value || 0) };
    if (c.trait === 'food_rested' && c.op === '>=') return { kind: 'probe_rested', mins: 4, temp: Math.round(c.value || 0) };
  }
  if (conds.length === 2 && when.op === 'any') {
    const elC = conds.find((c) => c.trait === 'elapsed' && c.op === '>=');
    const prC = conds.find((c) => c.trait === 'food_max' && c.op === '>=');
    if (elC && prC) return { kind: 'time_or_probe', mins: Math.max(1, Math.round((elC.value || 60) / 60)), temp: Math.round(prC.value || 0) };
  }
  return { kind: 'custom', mins: 4, temp: PF.units === 'C' ? 74 : 165 };
}

function buildWhenFromTrigger(tr) {
  switch (tr.kind) {
    case 'all_done': return { op: 'all', conditions: [{ trait: 'all_probes_done', op: 'is_on' }] };
    case 'any_done': return { op: 'all', conditions: [{ trait: 'any_probe_done', op: 'is_on' }] };
    case 'pit_temp': return { op: 'all', conditions: [{ trait: 'pit_temp', op: '>=', value: tr.temp }] };
    case 'time': return { op: 'all', conditions: [{ trait: 'elapsed', op: '>=', value: Math.max(1, tr.mins) * 60 }] };
    case 'probe_any': return { op: 'all', conditions: [{ trait: 'food_max', op: '>=', value: tr.temp }] };
    case 'probe_all': return { op: 'all', conditions: [{ trait: 'food_min', op: '>=', value: tr.temp }] };
    case 'probe_rested': return { op: 'all', conditions: [{ trait: 'food_rested', op: '>=', value: tr.temp }] };
    case 'time_or_probe': return { op: 'any', conditions: [{ trait: 'elapsed', op: '>=', value: Math.max(1, tr.mins) * 60 }, { trait: 'food_max', op: '>=', value: tr.temp }] };
    default: return { op: 'all', conditions: [] };
  }
}

const TRIGGER_KINDS = [
  ['pit_temp', 'When pit reaches temperature'],
  ['time', 'After X minutes'],
  ['probe_any', 'When any probe reaches temp'],
  ['probe_all', 'When all probes reach temp'],
  ['time_or_probe', 'After X minutes OR probe temp'],
  ['all_done', 'When all selected probes hit their cook targets'],
  ['any_done', 'When first probe hits its cook target'],
  ['probe_rested', 'When probe predicted rest hits temp'],
  ['manual', 'Manual (wait for me to continue)'],
];

function recipeEditor(rec0, isNew) {
  const rec = structuredClone(rec0);
  rec.steps ||= [];
  rec.units = PF.units;   /* the numbers on screen are in the unit shown, and are stored as such */

  return pushScreen((close) => {
    const wrap = el('div', { class: 'sheet' });
    let ready = false;
    const touched = () => { if (ready) wrap.dispatchEvent(new CustomEvent('pf-dirty', { bubbles: true })); };
    const body = el('div');
    let openIdx = isNew ? 1 : -1;
    const spPresets = PF.units === 'C' ? [80, 107, 120, 135, 150, 175, 205, 230, 260] : [180, 225, 250, 275, 300, 350, 400, 450, 500];

    const stepCard = (s, i, redraw, glyphNode) => {
      const isStart = s.mode === 'Startup';
      const isEnd = s.mode === 'Shutdown' || s.mode === 'Stop';
      const canUp = !isStart && !isEnd && i > 0 && rec.steps[i - 1].mode !== 'Startup';
      const canDown = !isStart && !isEnd && i < rec.steps.length - 1 && rec.steps[i + 1].mode !== 'Shutdown' && rec.steps[i + 1].mode !== 'Stop';
      const det = el('details', { class: 'fold cond-card', open: i === openIdx });
      const title = el('span', { class: 'cc-title' });
      const move = (dir) => (e) => {
        e.preventDefault(); e.stopPropagation();
        const j = i + dir;
        if (j < 0 || j >= rec.steps.length) return;
        const [item] = rec.steps.splice(i, 1);
        rec.steps.splice(j, 0, item);
        openIdx = det.open ? j : -1;
        touched(); redraw();
      };
      const acts = el('span', { class: 'cc-step-acts' });
      if (!isStart && !isEnd) {
        acts.append(
          iconBtn('chevron-up', 'Move Step Up', { disabled: !canUp, onclick: move(-1) }),
          iconBtn('chevron-down', 'Move Step Down', { disabled: !canDown, onclick: move(1) }));
      }
      if (!isStart) {
        acts.append(iconBtn('trash-2', 'Remove Step', { class: 'danger cc-del',
          onclick: (e) => { e.preventDefault(); e.stopPropagation(); rec.steps.splice(i, 1); openIdx = -1; touched(); redraw(); } }));
      }
      const head = el('summary', { class: 'cc-head' },
        el('span', { class: 'cc-glyph' }, glyphNode), title, acts);
      const inner = el('div', { class: 'cc-body' });
      det.append(head, inner);
      const retitle = () => { title.replaceChildren(...stepTitleNodes(s)); if (!title.childNodes.length) title.textContent = 'New Step'; };
      const changed = () => { touched(); retitle(); };

      const field = (label, node, help) => el('div', { class: 'field' },
        el('label', {}, label), help ? el('div', { class: 'help' }, help) : null, node);
      const num = (get, set, extra = {}) => el('input', {
        type: 'text', inputmode: 'decimal', value: get() || '', ...extra,
        onchange: (e) => { set(parseFloat(e.target.value) || 0); changed(); } });

      const draw = () => {
        inner.innerHTML = '';
        if (isStart) {
          inner.append(el('p', { class: 'help', style: 'margin:0' }, 'Automatically ignites the grill if starting from cold (skipped if already lit).'));
          retitle();
          return;
        }
        inner.append(field('Mode', segmented(STAGE_MODES, s.mode, (v) => { s.mode = v; changed(); draw(); })));
        if (s.mode === 'Hold') {
          const spInput = num(() => s.setpoint, (v) => (s.setpoint = v));
          const chips = el('div', { class: 'cg-rec-presets' }, ...spPresets.map((v) =>
            el('button', {
              type: 'button',
              class: `cg-sr-btn${Number(s.setpoint) === v ? ' on' : ''}`,
              onclick: () => { s.setpoint = v; spInput.value = String(v); changed(); draw(); },
            }, String(v))));
          inner.append(field(`Pit Setpoint (${degUnit()})`, el('div', { style: 'display:flex;flex-direction:column;gap:8px' }, spInput, chips)));
        }
        if (s.mode === 'Hold' || s.mode === 'Smoke') {
          inner.append(el('label', { class: 'toggle' },
            el('div', {}, el('div', {}, 'Smoke+')),
            el('span', { class: 'switch' }, el('input', { type: 'checkbox', checked: !!s.s_plus,
              onchange: (e) => { s.s_plus = e.target.checked; changed(); } }), el('span'))));

          s._e ||= splitEnding(s.ends);
          s._tr ||= detectTrigger(s._e.when);
          const sync = () => {
            if (s._tr.kind !== 'custom') s._e.when = buildWhenFromTrigger(s._tr);
            s.ends = joinEnding(s._e.when, s._e.carry);
            changed();
          };

          const trigOpts = s._tr.kind === 'custom' ? [...TRIGGER_KINDS, ['custom', 'Custom condition tree']] : TRIGGER_KINDS;
          const trigSel = el('select', {
            onchange: (e) => {
              const k = e.target.value;
              s._tr.kind = k;
              if (k === 'pit_temp' && s.setpoint > 0) s._tr.temp = Math.round(s.setpoint);
              if (k === 'manual' && s._e.carry === 'auto') s._e.carry = 'prompt';
              sync(); draw();
            },
          }, trigOpts.map(([v, l]) => el('option', { value: v, selected: s._tr.kind === v }, l)));
          inner.append(field('Advance When', trigSel));

          if (s._tr.kind === 'time' || s._tr.kind === 'time_or_probe') {
            inner.append(field('Duration (minutes)', num(() => s._tr.mins, (v) => { s._tr.mins = Math.max(1, Math.round(v)); sync(); }, { placeholder: 'e.g. 4' })));
          }
          if (['pit_temp', 'probe_any', 'probe_all', 'probe_rested', 'time_or_probe'].includes(s._tr.kind)) {
            const lbl = s._tr.kind === 'pit_temp' ? `Pit Temperature (${degUnit()})` : `Probe Temperature (${degUnit()})`;
            inner.append(field(lbl, num(() => s._tr.temp, (v) => { s._tr.temp = Math.round(v); sync(); }, { placeholder: 'e.g. 125' })));
          }
          if (s._tr.kind === 'all_done') {
            inner.append(el('p', { class: 'help', style: 'margin:-4px 0 8px' }, 'Each selected probe alerts individually when its predicted rest hits its target. Advances automatically when the last probe finishes.'));
          }
          if (s._tr.kind === 'custom') {
            inner.append(el('div', { class: 'field' }, el('label', {}, 'Custom Conditions'),
              condNode(s._e.when, 'step', sync, null, 0, { flat: true, exclude: ['prompt', 'lid'] })));
          }

          inner.append(field('Then', el('select', { onchange: (e) => { s._e.carry = e.target.value; sync(); } },
            CARRY.map(([v, l]) => el('option', { value: v, selected: s._e.carry === v }, l)))));
        }
        inner.append(field('Alert Message', el('input', { type: 'text', value: s.message || '', placeholder: 'e.g. Put steaks on / Flip steaks',
          onchange: (e) => { s.message = e.target.value; changed(); } }), 'Notification shown when this stage completes'));
        inner.append(el('details', { class: 'fold' }, el('summary', {}, el('span', {}, 'Advance Warning')),
          el('div', { class: 'card tight' },
            field('Minutes Before', num(() => s.lead_min, (v) => (s.lead_min = v), { placeholder: '0' })),
            field('Warning', el('input', { type: 'text', value: s.lead_message || '', placeholder: 'e.g. Prep foil',
              onchange: (e) => { s.lead_message = e.target.value; changed(); } })))));
        retitle();
      };
      draw();
      return det;
    };

    const addStageDialog = () => {
      const isC = PF.units === 'C';
      const insert = (stepObj) => {
        const last = rec.steps[rec.steps.length - 1];
        const at = last && (last.mode === 'Shutdown' || last.mode === 'Stop') ? rec.steps.length - 1 : rec.steps.length;
        rec.steps.splice(at, 0, stepObj);
        openIdx = at;
        touched(); draw();
      };
      dialog((close) => el('div', {},
        el('h3', {}, 'Add Stage'),
        el('p', { class: 'help' }, 'Pick a stage template — you can adjust temperatures, timers, and alerts right after.'),
        el('div', { class: 'opts' },
          el('button', { class: 'btn', type: 'button', onclick: () => {
            close();
            const t = isC ? 205 : 400;
            insert({ mode: 'Hold', setpoint: t, ends: joinEnding({ op: 'all', conditions: [{ trait: 'pit_temp', op: '>=', value: t }] }, 'prompt'), message: 'Grill preheated — put food on and confirm' });
          } }, 'Preheat & Wait for Confirm'),
          el('button', { class: 'btn', type: 'button', onclick: () => {
            close();
            const t = isC ? 205 : 400;
            insert({ mode: 'Hold', setpoint: t, ends: joinEnding({ op: 'all', conditions: [{ trait: 'elapsed', op: '>=', value: 240 }] }, 'prompt'), message: 'Flip food and confirm' });
          } }, 'Timed / Flip Stage (Alert & Wait)'),
          el('button', { class: 'btn primary', type: 'button', onclick: () => {
            close();
            const t = isC ? 205 : 400;
            insert({ mode: 'Hold', setpoint: t, ends: joinEnding({ op: 'all', conditions: [{ trait: 'all_probes_done', op: 'is_on' }] }, 'auto'), message: 'All probes reached target' });
          } }, 'Cook Until All Probes Hit Target'),
          el('button', { class: 'btn', type: 'button', onclick: () => {
            close();
            insert({ mode: 'Smoke', ends: joinEnding({ op: 'all', conditions: [{ trait: 'elapsed', op: '>=', value: 3600 }] }, 'auto'), message: '' });
          } }, 'Smoke Stage'),
          el('button', { class: 'btn', type: 'button', onclick: () => {
            close();
            const t = isC ? 66 : 150;
            insert({ mode: 'Hold', setpoint: t, ends: joinEnding({ op: 'all', conditions: [] }, 'prompt'), message: 'Keeping warm' });
          } }, 'Keep Warm'),
          el('button', { class: 'btn', type: 'button', onclick: () => {
            close();
            insert(blankStep());
          } }, 'Custom Hold Stage')),
        el('button', { class: 'btn ghost block', type: 'button', onclick: () => close() }, 'Cancel')));
    };

    const draw = () => {
      body.innerHTML = '';
      body.append(
        el('div', { class: 'field' }, el('label', {}, 'Name'),
          el('input', { type: 'text', value: rec.name || '', placeholder: 'e.g. 3 Steaks Sear & Rest',
            onchange: (e) => { rec.name = e.target.value; touched(); } })),
        el('div', { class: 'field' }, el('label', {}, 'Description'),
          el('input', { type: 'text', value: rec.description || '', placeholder: 'Optional',
            onchange: (e) => { rec.description = e.target.value; touched(); } })));
      const steps = el('div', { class: 'card tight' }, el('div', { class: 'field' }, el('label', {}, 'Stages')));
      for (const iss of shapeIssues(rec.steps)) {
        steps.append(el('div', { class: 'notice warn' },
          el('span', { class: 'grow' }, iss.text),
          el('button', { class: 'btn xs ghost', type: 'button',
            onclick: () => { iss.apply(); touched(); draw(); } }, iss.fix)));
      }
      const tl = el('div', { class: 'tl' });
      rec.steps.forEach((s, i) => {
        const cooks = s.mode === 'Hold' || s.mode === 'Smoke';
        tl.append(el('div', { class: `tl-item${cooks ? '' : ' tl-end'}` }, stepCard(s, i, draw, lucide(MODE_ICON[s.mode] || 'crosshair'))));
        if (cooks) for (const ev of handoverEvents(s)) {
          tl.append(el('div', { class: 'tl-hand' }, el('span', { class: `tl-flag ${ev.cls}` }, ev.icons.map((n) => lucide(n))), el('span', {}, ev.text)));
        }
      });
      steps.append(tl);
      if (!rec.steps.length) steps.append(el('div', { class: 'muted', style: 'padding:6px 2px' }, 'No Stages'));
      steps.append(el('div', { class: 'cc-add' }, actionBtn('add', 'Add Stage', { onclick: addStageDialog })));
      body.append(steps);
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
          if (!rec.name?.trim()) { toast('Name Required', true); return; }
          const issues = shapeIssues(rec.steps);
          const needStart = issues.find((i) => i.code === 'no_startup');
          if (needStart) { needStart.apply(); }
          for (const st of rec.steps) { delete st._e; delete st._tr; }
          if (issues.some((i) => i.code === 'no_shutdown')
              && !await confirmDialog('No Finish Step',
                   'Grill stays lit at recipe end. Shutdown is prompted.',
                   'Save Anyway')) { draw(); return; }
          close(rec);
        },
        dirty: isNew,
      }));
    const snapshot = () => { const c = structuredClone(rec); for (const st of c.steps) { delete st._e; delete st._tr; } return JSON.stringify(c); };
    let base = snapshot();
    setTimeout(() => { ready = true; base = snapshot(); }, 0);
    return wrap;
  }, { title: isNew ? 'New Recipe' : rec0.name, back: 'Recipe' });
}

/* The recipe's step group -- back, the step count, forward -- the same on Home's control bar
   and on the run card. Forward flashes while the recipe waits on the cook and asks in the step's
   own words; moving by hand in either direction always asks first. */
export function stepControls(rc) {
  const stepIx = rc.step ?? 0;
  const btn = (ic, label, opts) => el('button', { class: `cb accent ${opts.cls || ''}`, disabled: !!opts.disabled, 'aria-label': label, onclick: opts.onclick }, lucide(ic));
  return el('div', { class: 'cbar mini' }, el('div', { class: 'cgroup steps' },
    btn('chevron-left', 'Previous Step', { disabled: stepIx === 0, onclick: async () => {
      if (await confirmDialog('Previous Step?', `Restarts step ${stepIx}.`, 'Back')) cmd({ cmd: 'recipe', op: 'back' });
    } }),
    el('span', { class: 'cb-label', title: rc.name }, `${stepIx + 1}/${rc.nsteps}`),
    btn('chevron-right', rc.waiting ? 'Continue' : 'Next Step', { cls: rc.waiting ? 'flash' : '', onclick: async () => {
      if (rc.waiting) {
        if (rc.needs_lid) { toast('Open Lid to Continue'); return; }
        if (await confirmDialog('Next Step?', rc.message || 'Step complete.', 'Continue')) cmd({ cmd: 'recipe', op: 'next' });
      } else if (await confirmDialog('Skip Step?', `Ends step ${stepIx + 1}, starts step ${stepIx + 2}.`, 'Skip')) cmd({ cmd: 'recipe', op: 'skip' });
    } })));
}

export function renderCook(view) {
  const runCard = el('div', { class: 'card run-card', hidden: true });
  const recipeGrid = el('div', { class: 'cg-rec-grid' });
  const showRecipes = PF.settings?.globals?.show_recipes !== false;
  const recipeHdrCount = el('span', { class: 'muted' }, '');
  const recipeSection = el('div', { hidden: !showRecipes, class: 'cg-recipe-sec' },
    el('div', { class: 'cg-sec-hdr', style: 'margin-bottom:8px' }, el('span', {}, 'Recipes'), recipeHdrCount),
    recipeGrid);
  const cookDock = showRecipes ? el('div', { class: 'cg-dock' }) : null;
  const page = el('div', { class: 'cg-cook-page' }, runCard, recipeSection, cookDock);
  view.append(page);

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

    const meatNames = Object.keys(PRESETS);
    const thickOptsIn = [0.5, 0.75, 1.0, 1.25, 1.5, 2.0, 3.0, 4.0];
    const cfg = food.map((p) => {
      const hasMeat = p.meat && PRESETS[p.meat];
      const defMeat = hasMeat ? p.meat : (p.target > 0 ? 'Custom' : 'Beef');
      const presetList = PRESETS[defMeat] || [];
      const matched = hasMeat ? (presetList.find((x) => x.name === p.done) || presetList[0]) : presetList[0];
      const defThickIn = p.thickness > 0 ? Math.round((p.thickness / 25.4) * 4) / 4 : (matched?.thick || 1.0);
      return {
        probe: p,
        use: p.in_use || p.valid,
        meat: p.target > 0 || p.valid ? defMeat : 'None',
        done: matched ? matched.name : '',
        customTemp: p.target > 0 ? Math.round(p.target) : toUser(135),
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
            const meatSel = el('select', {
              onchange: (e) => {
                item.meat = e.target.value;
                const pl = PRESETS[item.meat];
                if (pl?.length) {
                  item.done = pl[0].name;
                  item.thickIn = pl[0].thick || 1.0;
                }
                draw();
              },
            },
              el('option', { value: 'None', selected: item.meat === 'None' }, 'No Target'),
              ...meatNames.map((m) => el('option', { value: m, selected: item.meat === m }, m)),
              el('option', { value: 'Custom', selected: item.meat === 'Custom' }, 'Custom Temp'));

            const row = el('div', { class: 'cg-run-probe-fields' },
              el('div', { class: 'field' }, el('label', {}, 'Meat'), meatSel));

            if (PRESETS[item.meat]) {
              const pl = PRESETS[item.meat];
              const curP = pl.find((x) => x.name === item.done) || pl[0];
              item.done = curP.name;
              const doneSel = el('select', {
                onchange: (e) => {
                  item.done = e.target.value;
                  const chosen = pl.find((x) => x.name === item.done);
                  if (chosen) item.thickIn = chosen.thick || 1.0;
                  draw();
                },
              }, pl.map((d) => el('option', { value: d.name, selected: d.name === item.done }, `${d.name} (${toUser(d.to)}${degUnit()})`)));
              row.append(el('div', { class: 'field' }, el('label', {}, 'Doneness'), doneSel));

              if (curP.carry > 0) {
                const thSel = el('select', {
                  onchange: (e) => { item.thickIn = Number(e.target.value); },
                }, thickOptsIn.map((iv) => el('option', { value: String(iv), selected: Math.abs(iv - item.thickIn) < 0.13 }, fmtThick(toUserThick(iv)))));
                row.append(el('div', { class: 'field' }, el('label', {}, 'Thickness'), thSel));
              }
            } else if (item.meat === 'Custom') {
              const tIn = el('input', {
                type: 'text', inputmode: 'decimal', value: String(item.customTemp),
                onchange: (e) => { item.customTemp = Math.round(parseFloat(e.target.value) || 0); },
              });
              row.append(el('div', { class: 'field' }, el('label', {}, `Target (${degUnit()})`), tIn));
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
    }, { title: `Run ${r.name}`, back: 'Recipe' });

    if (!result) return;
    const selected = result.filter((x) => x.use);
    await cmd({ cmd: 'probes_in_use', labels: selected.map((x) => x.probe.label) });
    for (const item of selected) {
      if (item.meat === 'None') continue;
      if (PRESETS[item.meat]) {
        const d = PRESETS[item.meat].find((x) => x.name === item.done) || PRESETS[item.meat][0];
        const tempU = toUser(d.to);
        const thickMm = Math.round((item.thickIn || d.thick || 1.0) * 25.4);
        await cmd({
          cmd: 'target', label: item.probe.label,
          thickness: thickMm, rest_insulated: false,
          ...(d.carry > 0 ? { rest: tempU, after: 0, meat: item.meat, done: d.name }
                          : { target: tempU, after: 0, meat: item.meat, done: d.name, finish: 0 }),
        });
      } else if (item.meat === 'Custom' && item.customTemp > 0) {
        await cmd({ cmd: 'target', label: item.probe.label, target: item.customTemp, after: 0, meat: 'Custom', done: '', finish: 0 });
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
  if (showRecipes && cookDock) {
    cookDock.append(
      el('button', { class: 'btn cg-sec-btn', type: 'button', onclick: importRecipes }, lucide('upload', 'ic btn-ic'), el('span', {}, 'Import')),
      el('button', { class: 'btn primary cg-main-cta', type: 'button', onclick: () => edit({ name: '', description: '', steps: [{ mode: 'Startup' }, blankStep(), { mode: 'Shutdown' }] }, true) }, lucide('plus', 'ic btn-ic'), el('span', {}, 'Add Recipe')));
    loadRecipes();
  }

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
      runCard.replaceChildren(...[
        el('div', { class: 'row between' },
          el('div', { style: 'min-width:0' },
            el('div', { class: 'run-name' }, rc.name),
            el('div', { class: 'help' }, `Step ${stepIx + 1} of ${rc.nsteps}`)),
          stepControls(rc)),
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
    }
  };
  update(PF.status);
  return onStatus(update);
}

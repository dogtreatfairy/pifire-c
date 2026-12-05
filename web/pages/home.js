import { PF, el, api, cmd, onStatus, fmtTemp, degUnit, fmtDur, tuneLive, numberDialog, dialog, confirmDialog, patchSettings, toast } from '../app.js';
import { stepControls, openProbe } from './cook.js';
import { btIcon, sigBars, fmtEta, battIcon } from './probes.js';
import { icon as lucide, MODE_ICON } from '../icons.js';

// Home: Cyber Grills-inspired zero-scroll mobile control deck.
// Grill identity strip, Pit Chamber hero readout + goal, 4 tactile hardware tiles,
// compact multi-column probe sensor grid (all probes visible without scrolling),
// and pinned bottom primary action dock.

const presetsF = [180, 225, 250, 275, 300, 350, 400, 450, 500];
const presetsC = [80, 107, 120, 135, 150, 175, 205, 230, 260];
const presets = () => (PF.units === 'C' ? presetsC : presetsF);
const spRange = () => ({ min: PF.settings?.safety?.min_target ?? (PF.units === 'C' ? 71 : 160), max: PF.settings?.safety?.max_target ?? (PF.units === 'C' ? 288 : 550) });
const gaugeMax = () => (PF.units === 'C' ? 320 : 600);

const holdAt = async (s, change, force = false) => {
  const v = await numberDialog('Hold Temperature', s.setpoint || PF.settings?.startup?.start_to_mode?.primary_setpoint || (PF.units === 'C' ? 107 : 225), { presets: presets(), ...spRange() });
  if (!v) return;
  if (change) cmd({ cmd: 'setpoint', setpoint: v }); else cmd({ cmd: 'mode', mode: 'Hold', setpoint: v, force });
};

async function startGrill() {
  const st = PF.settings?.startup?.start_to_mode || {};
  const def = st.primary_setpoint || 225;
  const ask = st.ask !== false;
  if (!ask) {
    if (st.after_startup_mode === 'Hold') cmd({ cmd: 'mode', mode: 'Hold', setpoint: def });
    else cmd({ cmd: 'mode', mode: 'Smoke' });
    return;
  }
  const choice = await dialog((close) => el('div', {},
    el('h3', {}, 'Start Cooking'),
    el('p', { class: 'muted' }, 'Ignites the grill, then enters the selected mode.'),
    el('div', { class: 'btnrow' },
      el('button', { class: 'btn ghost', type: 'button', onclick: () => close(undefined) }, 'Cancel'),
      el('button', { class: `btn ${st.after_startup_mode === 'Hold' ? '' : 'primary'}`, type: 'button', onclick: () => close('Smoke') }, lucide(MODE_ICON.Smoke, 'ic btn-ic'), ' Smoke'),
      el('button', { class: `btn ${st.after_startup_mode === 'Hold' ? 'primary' : ''}`, type: 'button', onclick: () => close('Hold') }, lucide(MODE_ICON.Hold, 'ic btn-ic'), ' Hold'))));
  if (!choice) return;
  if (choice === 'Smoke') { cmd({ cmd: 'mode', mode: 'Smoke' }); return; }
  const v = await numberDialog('Hold Temperature', def, { presets: presets(), ...spRange() });
  if (v) cmd({ cmd: 'mode', mode: 'Hold', setpoint: v });
}

function primeMenu() {
  return dialog((close) => el('div', {}, el('h3', {}, 'Prime Auger'),
    el('p', { class: 'help' }, 'Refills the auger after the hopper runs empty.'),
    el('div', { class: 'opts' },
      ...[10, 15, 20, 25].map((g) => el('button', { class: 'btn', type: 'button', onclick: () => { close(); cmd({ cmd: 'prime', amount: g, next: '' }); } }, `Prime ${g} g`)),
      el('button', { class: 'btn primary', type: 'button', onclick: async () => { close(); const g = await numberDialog('Prime Amount', 10, { min: 1, max: 100, step: 5, unit: ' g', presets: [5, 10, 20, 30] }); if (g) cmd({ cmd: 'prime', amount: g, next: 'Startup' }); } }, 'Prime & Start')),
    el('button', { class: 'btn ghost block', type: 'button', onclick: () => close() }, 'Cancel')));
}

function smokeMenu(s) {
  const cur = PF.settings?.cycle_data?.PMode ?? 2;
  return dialog((close) => el('div', {}, el('h3', {}, s.s_plus ? 'Smoke+' : 'Smoke'),
    el('button', { class: 'btn block', type: 'button', style: 'margin-bottom:12px', onclick: async () => { close(); const to = !s.s_plus; if (await confirmDialog(to ? 'Switch to Smoke+?' : 'Switch to Smoke?', to ? 'Fan cycles on and off for more smoke.' : 'Fan runs continuously.', to ? 'Smoke+' : 'Smoke')) cmd({ cmd: 'smoke_plus', enabled: to }); } }, s.s_plus ? 'Switch to Smoke' : 'Switch to Smoke+'),
    el('div', { class: 'help' }, `P-Mode · Current ${cur} · Higher: less feed, more smoke`),
    el('div', { class: 'presets pad' }, ...[1, 2, 3, 4, 5, 6, 7, 8, 9, 0].map((n) => el('button', { class: `btn ${n === cur ? 'primary' : ''}`, type: 'button', style: n === 0 ? 'grid-column:2' : null, onclick: async () => { close(); try { await patchSettings('cycle_data', { PMode: n }); toast(`P-Mode ${n}`); } catch (e) { toast(e.message, true); } } }, String(n)))),
    el('button', { class: 'btn ghost block', type: 'button', onclick: () => close() }, 'Cancel')));
}

const shutdown = (s) => dialog((close) => el('div', {}, el('h3', {}, 'Stop Cooking?'),
  el('p', { class: 'muted' }, `End Cook runs the fan for ${fmtDur(s.timers.shutdown_duration)} to cool the pot. Emergency Stop cuts all outputs immediately.`),
  el('div', { class: 'btnrow' },
    el('button', { class: 'btn ghost', type: 'button', onclick: () => close() }, 'Keep Cooking'),
    el('button', { class: 'btn primary', type: 'button', onclick: () => { close(); cmd({ cmd: 'mode', mode: 'Shutdown' }); } }, lucide(MODE_ICON.Shutdown, 'ic btn-ic'), ' End Cook')),
  el('button', { class: 'btn danger block', type: 'button', style: 'margin-top:10px', onclick: () => { close(); cmd({ cmd: 'stop' }); } }, lucide(MODE_ICON.Stop, 'ic btn-ic'), ' Emergency Stop')));

const stopGrill = (s) => (s.mode === 'Error' ? cmd({ cmd: 'stop' }) : confirmDialog('Stop Grill?', 'All outputs off immediately.', 'Stop', true).then((ok) => ok && cmd({ cmd: 'stop' })));

const setText = (node, text) => { if (node.textContent !== text) node.textContent = text; };

function probeCard(label) {
  const c = {};
  c.bt = el('span', { class: 'pc-bt' });
  c.name = el('span', { class: 'cg-pname-t' });
  c.links = el('span', { class: 'cg-plinks' });
  c.tempVal = el('span');
  c.tempUnit = el('small');
  c.eta = el('span', { class: 'cg-peta' });
  c.barFill = el('i');
  c.bar = el('div', { class: 'cg-pbar' }, c.barFill);
  c.goal = el('span', { class: 'cg-pgoal' });
  c.step = el('span', { class: 'cg-pstep' });
  c.root = el('button', { class: 'cg-pcard', type: 'button', onclick: () => openProbe(label) },
    el('div', { class: 'cg-pcard-head' },
      el('span', { class: 'cg-pname' }, c.bt, c.name),
      c.links),
    el('div', { class: 'cg-ptemp-row' },
      el('span', { class: 'cg-ptemp' }, c.tempVal, c.tempUnit),
      c.eta),
    c.bar,
    el('div', { class: 'cg-pfoot' }, c.goal, c.step));
  return c;
}

function updateProbeCard(c, p) {
  const hit = p.target > 0 && p.valid && p.temp >= p.target;
  const step = PF.units === 'C' ? 3 : 5;
  const over = hit ? p.temp - p.target : 0;
  const level = !hit ? '' : over >= 2 * step ? 'hit-way' : over >= step ? 'hit-over' : 'hit-done';
  const has = p.target > 0;
  const cls = `cg-pcard${p.valid ? '' : ' invalid'}${has ? ' has-target' : ''}${hit ? ` hit ${level}` : ''}${p.alert ? ' alert' : ''}`;
  if (c.root.className !== cls) c.root.className = cls;

  setText(c.name, p.name);
  const lk = p.wireless ? `${p.valid ? p.signal ?? 0 : -1}|${p.battery ?? ''}` : '';
  if (c.links.dataset.k !== lk) {
    c.links.dataset.k = lk;
    c.bt.replaceChildren(...(p.wireless ? [btIcon()] : []));
    c.links.replaceChildren(...(p.wireless ? [sigBars(p.valid ? Math.max(0, Math.min(4, p.signal ?? 0)) : 0), battIcon(p.battery)].filter(Boolean) : []));
  }
  setText(c.tempVal, p.valid ? fmtTemp(p.temp) : '—');
  setText(c.tempUnit, p.valid ? degUnit() : '');

  const etaText = !has ? '' : hit ? 'Done' : p.eta_s > 0 ? fmtEta(p.eta_s).replace('< 1 min', '<1m').replace(' min', 'm') : '';
  setText(c.eta, etaText);
  c.eta.hidden = !etaText;

  c.bar.hidden = !has;
  if (has) {
    const base = PF.units === 'C' ? 15 : 55;
    const pct = p.valid ? Math.max(4, Math.min(100, ((p.temp - base) / Math.max(1, p.target - base)) * 100)) : 0;
    c.barFill.style.width = `${pct.toFixed(1)}%`;
  }

  const goalText = has ? `Goal ${fmtTemp(p.target)}°` : (p.valid ? 'Set target' : 'Disconnected');
  setText(c.goal, goalText);
  c.goal.classList.toggle('muted', !has);

  let stepText = '';
  if (p.alert) stepText = p.alert;
  else if (p.resting) stepText = `Rest ${fmtTemp(p.rest_peak)}°`;
  else if (p.next_step) stepText = p.next_step;
  else if (has && p.done) stepText = p.done;
  setText(c.step, stepText);
  c.step.hidden = !stepText;
}

const byName = (a, b) => a.name.localeCompare(b.name, undefined, { numeric: true, sensitivity: 'base' });
const inUse = (p) => p.target > 0 || (p.in_use && p.valid);
function orderProbes(food) {
  if (PF.settings?.globals?.probe_priority === false) return food;
  const rank = (p) => (p.alert ? 0 : inUse(p) ? 1 : 2);
  return [...food].sort((a, b) => rank(a) - rank(b) || byName(a, b));
}

function renderProbeGrid(grid, cards, s) {
  const food = orderProbes(s.probes.filter((p) => p.role === 'Food' && p.enabled && p.home !== false && !p.companion));
  const seen = new Set();
  for (const p of food) {
    let c = cards.get(p.label);
    if (!c) { c = probeCard(p.label); cards.set(p.label, c); }
    updateProbeCard(c, p);
    seen.add(p.label);
  }
  for (const [label, c] of cards) if (!seen.has(label)) { c.root.remove(); cards.delete(label); }
  const want = food.map((p) => cards.get(p.label).root);
  if (want.length !== grid.children.length || want.some((n, i) => grid.children[i] !== n)) grid.replaceChildren(...want);
  const cols = food.length === 1 ? 'cols-1' : (food.length === 3 || food.length >= 5) ? 'cols-3' : '';
  grid.className = `cg-probe-grid ${cols}`.trim();
  grid.hidden = !food.length;
}

function buildDock(s) {
  const u = degUnit();
  const pm = PF.settings?.cycle_data?.PMode ?? 2;
  const btn = (cls, ic, label, onclick, opts = {}) => el('button', {
    class: `btn ${cls}`, type: 'button', disabled: !!opts.disabled, 'aria-label': opts.aria || label, onclick,
  }, ic ? lucide(ic, 'ic btn-ic') : null, label ? el('span', {}, label) : null);

  switch (s.mode) {
    case 'Stop':
    case 'Monitor':
      return [
        btn('cg-sec-btn', 'chevrons-right', '', primeMenu, { aria: 'Prime Auger' }),
        btn(`cg-sec-btn ${s.mode === 'Monitor' ? 'primary' : ''}`, 'glasses', '', () => cmd({ cmd: 'mode', mode: s.mode === 'Monitor' ? 'Stop' : 'Monitor' }), { aria: 'Monitor Mode' }),
        btn('primary cg-main-cta', 'play', 'Start Cooking', startGrill),
      ];
    case 'Startup':
    case 'Relight':
      return [
        btn('danger cg-sec-btn', MODE_ICON.Shutdown, '', () => shutdown(s), { aria: 'End Cook' }),
        btn('cg-sec-btn', MODE_ICON.Smoke, 'Smoke', () => confirmDialog('Skip to Smoke?', 'Ends startup. Confirm the fire is lit.', 'Smoke').then((ok) => ok && cmd({ cmd: 'mode', mode: 'Smoke', force: true }))),
        btn('primary cg-main-cta', MODE_ICON.Hold, s.next_mode === 'Hold' && s.setpoint > 0 ? `Hold ${fmtTemp(s.setpoint)}${u}` : 'Skip to Hold',
          () => s.next_mode === 'Hold' ? holdAt(s, true) : confirmDialog('Skip to Hold?', 'Ends startup. Confirm the fire is lit.', 'Hold').then((ok) => ok && holdAt(s, false, true))),
      ];
    case 'Prime':
      return [
        btn('danger cg-sec-btn', MODE_ICON.Shutdown, 'Stop', () => shutdown(s)),
        btn('primary cg-main-cta', 'chevrons-right', `Priming ${s.timers.prime_amount} g…`, null, { disabled: true }),
      ];
    case 'Smoke':
      return [
        btn('danger cg-sec-btn', MODE_ICON.Shutdown, '', () => shutdown(s), { aria: 'End Cook' }),
        btn('cg-sec-btn', MODE_ICON.Smoke, s.s_plus ? 'Smoke+' : `P${pm}`, () => smokeMenu(s)),
        btn('primary cg-main-cta', MODE_ICON.Hold, 'Set Hold Temp', () => holdAt(s, false)),
      ];
    case 'Hold':
      return [
        btn('danger cg-sec-btn', MODE_ICON.Shutdown, '', () => shutdown(s), { aria: 'End Cook' }),
        btn('cg-sec-btn', MODE_ICON.Smoke, 'Smoke', () => cmd({ cmd: 'mode', mode: 'Smoke' })),
        btn('primary cg-main-cta', MODE_ICON.Hold, `Target ${fmtTemp(s.setpoint)}${u}`, () => holdAt(s, true)),
      ];
    case 'Shutdown':
      return [
        btn('danger cg-sec-btn', MODE_ICON.Stop, 'Stop Now', () => stopGrill(s)),
        btn('cg-main-cta', MODE_ICON.Shutdown, 'Cooling Down…', null, { disabled: true }),
      ];
    case 'Manual':
      return [
        btn('danger cg-sec-btn', MODE_ICON.Stop, 'Stop', () => stopGrill(s)),
        btn('primary cg-main-cta', 'wrench', 'Manual Outputs', () => { location.hash = '#/more/manual'; }),
      ];
    case 'Error':
      return [btn('danger cg-main-cta', MODE_ICON.Stop, 'Clear Error & Stop', () => stopGrill(s))];
    default:
      return [];
  }
}

export function renderHome(view) {
  const grillName = el('div', { class: 'cg-grill-name' }, PF.settings?.globals?.grill_name || 'PiFire Grill');
  const grillSub = el('div', { class: 'cg-grill-sub' }, 'Ready to cook');
  const connPill = el('span', { class: 'cg-conn-pill' }, 'Connected');
  const grillCard = el('div', { class: 'cg-grill-card' },
    el('span', { class: 'cg-grill-mark' }, lucide('barrel')),
    el('div', { class: 'cg-grill-info' }, grillName, grillSub),
    connPill);

  // Pit Chamber Hero
  const pitLabel = el('div', { class: 'cg-chamber-kicker' }, 'GRILL CHAMBER');
  const pitTempNum = el('span', {}, '—');
  const pitTempUnit = el('small', {}, degUnit());
  const pitTempWrap = el('div', { class: 'cg-chamber-temp' }, pitTempNum, pitTempUnit);
  const goalBtn = el('button', { class: 'cg-goal-btn', type: 'button' }, lucide(MODE_ICON.Hold, 'ic'), el('span', {}, 'Set Temp'));
  const pitMeta = el('div', { class: 'cg-chamber-meta' }, '');
  const heatFill = el('div', { class: 'cg-heat-fill', style: 'width:0%' });
  const chamberCard = el('div', { class: 'cg-chamber' },
    el('div', { class: 'cg-chamber-top' },
      el('div', {}, pitLabel, pitTempWrap),
      el('div', { class: 'cg-chamber-goal' }, goalBtn, pitMeta)),
    el('div', { class: 'cg-heat-track' }, heatFill));

  // 4 Tactile Hardware / Status Tiles
  const makeTile = (ic, label, key) => {
    const val = el('span', { class: 'cg-tile-val' }, 'Off');
    const tile = el('button', { class: 'cg-tile', type: 'button', 'data-k': key },
      lucide(ic, 'ic'),
      el('span', { class: 'cg-tile-lbl' }, label),
      val);
    return { tile, val };
  };
  const tFan = makeTile('fan', 'Fan', 'fan');
  const tAug = makeTile('chevrons-right', 'Auger', 'auger');
  const tIgn = makeTile('flame', 'Igniter', 'igniter');
  const tHop = makeTile('package', 'Hopper', 'hopper');
  const tilesRow = el('div', { class: 'cg-tiles' }, tFan.tile, tAug.tile, tIgn.tile, tHop.tile);

  // Optional DC fan slider when in Monitor mode
  const fanSliderWrap = el('div', { class: 'card tight', hidden: true });

  // Active Recipe / Auto-Tuning Strip
  const statusStrip = el('div', { class: 'cg-status-strip', hidden: true });

  // Probes Grid
  const probesHdr = el('div', { class: 'cg-sec-hdr' },
    el('span', {}, 'Food Probes'),
    el('a', { href: '#/history' }, 'Predictions →'));
  const probeGrid = el('div', { class: 'cg-probe-grid' });
  const cards = new Map();

  // Pinned Bottom Action Dock
  const dock = el('div', { class: 'cg-dock' });

  const root = el('div', { class: 'cg-home' },
    grillCard, chamberCard, tilesRow, fanSliderWrap, statusStrip, probesHdr, probeGrid, dock);
  view.append(root);

  let pelletBrand = '';
  api('/pellets').then((p) => { pelletBrand = p.current?.brand || ''; }).catch(() => {});

  let lastDockKey = '';
  let lastFanSliderKey = '';
  const update = (s) => {
    if (!s) return;
    const primary = s.probes.find((p) => p.role === 'Primary');
    const stopped = s.mode === 'Stop';
    const u = degUnit();

    setText(grillName, PF.settings?.globals?.grill_name || 'PiFire Grill');
    connPill.classList.toggle('off', !PF.connected);
    setText(connPill, PF.connected ? 'Connected' : 'Offline');

    // Subtitle: live state + elapsed
    const bits = [];
    switch (s.mode) {
      case 'Hold': bits.push(`Holding ${fmtTemp(s.setpoint)}${u}`); break;
      case 'Startup': case 'Relight': bits.push(s.next_mode === 'Hold' && s.setpoint > 0 ? `Igniting → ${fmtTemp(s.setpoint)}${u}` : 'Igniting → Smoke'); break;
      case 'Smoke': bits.push(s.s_plus ? 'Smoke+' : `Smoke · P${PF.settings?.cycle_data?.PMode ?? 2}`); break;
      case 'Shutdown': bits.push('Cooling down'); break;
      case 'Prime': bits.push(`Priming ${s.timers.prime_amount} g`); break;
      case 'Error': bits.push(s.safety.error_code.replace(/_/g, ' ')); break;
      case 'Manual': bits.push('Manual outputs'); break;
      case 'Monitor': bits.push('Monitor · tap tiles to test'); break;
      default: bits.push('Ready to cook'); break;
    }
    if (s.cook_elapsed > 0) bits.push(fmtDur(s.cook_elapsed));
    if (s.mode === 'Hold' && s.lid_open) bits.push('Lid open');
    setText(grillSub, bits.join(' · '));

    // Pit Chamber Hero
    const t = stopped ? 0 : primary?.valid ? primary.temp : null;
    setText(pitLabel, (primary?.name || 'GRILL CHAMBER').toUpperCase());
    setText(pitTempNum, t == null ? '—' : fmtTemp(t));
    setText(pitTempUnit, degUnit());
    pitTempWrap.classList.toggle('muted', stopped || t == null);

    const holdLike = s.mode === 'Hold' || s.mode === 'Relight' || (s.mode === 'Startup' && s.next_mode === 'Hold');
    goalBtn.classList.toggle('active', holdLike && s.setpoint > 0);
    setText(goalBtn.lastChild, holdLike && s.setpoint > 0 ? `Goal ${fmtTemp(s.setpoint)}${u}` : 'Set Temp');
    goalBtn.onclick = () => holdAt(s, holdLike);

    let metaText = '';
    if (holdLike && s.setpoint_eta_s > 0 && t != null && s.setpoint - t > (PF.units === 'C' ? 3 : 5)) {
      metaText = `≈ ${s.setpoint_eta_s >= 3600 ? `${(s.setpoint_eta_s / 3600).toFixed(1)} h` : `${Math.max(1, Math.round(s.setpoint_eta_s / 60))} min`} to ${fmtTemp(s.setpoint)}°`;
    } else if ((s.mode === 'Startup' || s.mode === 'Relight') && s.smartstart?.active) {
      metaText = s.smartstart.proven ? 'Ignition proven' : 'Proving ignition';
    } else if (s.heating?.active) {
      metaText = s.heating.text;
    } else if (s.mode === 'Hold' && t != null && s.setpoint > 0) {
      const diff = Math.round(t - s.setpoint);
      metaText = Math.abs(diff) <= (PF.units === 'C' ? 3 : 5) ? 'At target' : `${diff > 0 ? '+' : ''}${diff}${u}`;
    }
    setText(pitMeta, metaText);

    // Heat progress bar
    const denom = holdLike && s.setpoint > 0 ? s.setpoint : gaugeMax();
    const frac = t == null ? 0 : Math.min(100, Math.max(0, (t / Math.max(1, denom)) * 100));
    heatFill.style.width = `${frac.toFixed(1)}%`;
    let band = '';
    if (s.mode === 'Hold' && t != null && s.setpoint > 0) {
      const e = t - s.setpoint, tight = PF.units === 'C' ? 4 : 7, wide = PF.units === 'C' ? 8 : 15;
      band = Math.abs(e) <= tight ? 'ok' : Math.abs(e) <= wide ? '' : e < 0 ? 'cold' : 'hot';
    }
    heatFill.className = `cg-heat-fill ${band}`.trim();

    // Hardware Tiles (interactive in Monitor mode)
    const mon = s.mode === 'Monitor';
    const fanOn = !!s.outputs.fan;
    const augOn = !!s.outputs.auger;
    const ignOn = !!s.outputs.igniter;

    tFan.tile.className = `cg-tile${fanOn ? ' on ok' : ''}`;
    setText(tFan.val, fanOn ? (PF.settings?.platform?.dc_fan ? `${s.outputs.fan_pct}%` : 'On') : 'Off');
    tFan.tile.onclick = mon ? () => cmd({ cmd: 'manual', output: 'fan', on: !fanOn }) : null;

    tAug.tile.className = `cg-tile${augOn ? ' on info' : ''}`;
    setText(tAug.val, augOn ? 'Feed' : 'Off');
    tAug.tile.onclick = mon ? () => cmd({ cmd: 'manual', output: 'auger', on: !augOn }) : null;

    tIgn.tile.className = `cg-tile${ignOn ? ' on' : ''}`;
    setText(tIgn.val, ignOn ? 'Lit' : 'Off');
    tIgn.tile.onclick = mon ? () => cmd({ cmd: 'manual', output: 'igniter', on: !ignOn }) : null;

    if (s.hopper_pct >= 0) {
      const low = s.hopper_pct <= 20, crit = s.hopper_pct <= 10;
      tHop.tile.className = `cg-tile${crit ? ' crit' : low ? ' low' : ''}`;
      setText(tHop.val, `${s.hopper_pct}%`);
      tHop.tile.title = pelletBrand ? `Hopper · ${pelletBrand}` : 'Hopper';
      tHop.tile.onclick = () => { location.hash = '#/settings/pellets'; };
    } else {
      tHop.tile.className = 'cg-tile';
      setText(tHop.val, `P${PF.settings?.cycle_data?.PMode ?? 2}`);
      tHop.tile.onclick = () => smokeMenu(s);
    }

    // DC fan speed slider when in Monitor mode and fan is on
    const showSlider = mon && PF.settings?.platform?.dc_fan && fanOn;
    fanSliderWrap.hidden = !showSlider;
    if (showSlider) {
      const fk = String(s.outputs.fan_pct);
      if (fk !== lastFanSliderKey) {
        lastFanSliderKey = fk;
        const pct = el('span', { class: 'fanpct' }, `${s.outputs.fan_pct}%`);
        const sl = el('input', { type: 'range', min: 10, max: 100, step: 5, value: s.outputs.fan_pct || 100,
          oninput: (e) => (pct.textContent = `${e.target.value}%`),
          onchange: (e) => cmd({ cmd: 'manual', output: 'pwm', pct: Number(e.target.value) }) });
        fanSliderWrap.replaceChildren(el('div', { class: 'fanrow', style: 'border-top:0;padding:2px 0' }, el('span', { class: 'muted' }, 'Fan Speed'), sl, pct));
      }
    } else lastFanSliderKey = '';

    // Active Recipe or Auto-Tuning Strip
    const rc = s.recipe;
    const tn = s.tuning;
    if (rc?.active) {
      statusStrip.hidden = false;
      statusStrip.replaceChildren(
        el('div', { class: 'cg-st-l' }, lucide('book-open', 'ic'), el('span', {}, `${rc.name} · Step ${(rc.step ?? 0) + 1}/${rc.nsteps}${rc.waiting ? ' · Continue?' : ''}`)),
        stepControls(rc).firstChild);
    } else if (tn?.running) {
      statusStrip.hidden = false;
      const [phase, det] = tuneLive(tn);
      statusStrip.replaceChildren(
        el('div', { class: 'cg-st-l' }, lucide('activity', 'ic'), el('span', {}, phase || 'Auto Tuning')),
        el('span', { class: 'muted' }, det || `${tn.setpoint}${u} · ${tn.step}/${tn.steps}`));
    } else {
      statusStrip.hidden = true;
    }

    // Food Probes Grid
    renderProbeGrid(probeGrid, cards, s);
    probesHdr.hidden = probeGrid.hidden;

    // Pinned Bottom Action Dock
    const pm = PF.settings?.cycle_data?.PMode ?? 2;
    const dk = `${s.mode}|${s.next_mode}|${s.s_plus}|${s.setpoint}|${pm}|${s.timers?.prime_amount}`;
    if (dk !== lastDockKey) {
      lastDockKey = dk;
      dock.replaceChildren(...buildDock(s));
    }
  };

  update(PF.status);
  return onStatus(update);
}

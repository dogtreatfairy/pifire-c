import { PF, el, api, cmd, onStatus, fmtTemp, fmtTime, degUnit, fmtDur, tuneLive, numberDialog, dialog, confirmDialog, patchSettings, toast, segmented } from '../app.js';
import { stepControls, openProbe, timerDialog } from './cook.js';
import { btIcon, sigBars, fmtEta, battIcon } from './probes.js';
import { icon as lucide, MODE_ICON } from '../icons.js';

// Cook (main tab): Zero-scroll precision grill control deck.
// Pit Chamber readout + interactive setpoint stepper & future-setpoint rail + live pit sparkline,
// 4 matte hardware tiles, multi-column food probe grid, and pinned bottom action dock.

const presetsF = [180, 225, 250, 275, 300, 350, 400, 450, 500];
const presetsC = [80, 107, 120, 135, 150, 175, 205, 230, 260];
const presets = () => (PF.units === 'C' ? presetsC : presetsF);
const spRange = () => ({ min: PF.settings?.safety?.min_target ?? (PF.units === 'C' ? 71 : 160), max: PF.settings?.safety?.max_target ?? (PF.units === 'C' ? 288 : 550) });

let activeHoldPop = null;
function closeHoldPop() {
  if (!activeHoldPop) return;
  activeHoldPop.scrim.remove();
  activeHoldPop.pop.remove();
  document.removeEventListener('keydown', activeHoldPop.onKey);
  activeHoldPop = null;
}

const holdAt = async (s, change, force = false, initial = null, anchor = null) => {
  const u = degUnit();
  const def = Math.round(initial ?? (s.setpoint > 0 ? s.setpoint : null) ?? PF.settings?.startup?.start_to_mode?.primary_setpoint ?? (PF.units === 'C' ? 107 : 225));
  const { min, max } = spRange();
  const commit = (n) => {
    if (!(n >= min && n <= max)) { toast(`Enter ${min}–${max}${u}`, true); return false; }
    if (change) cmd({ cmd: 'setpoint', setpoint: n });
    else cmd({ cmd: 'mode', mode: 'Hold', setpoint: n, force });
    return true;
  };

  if (anchor && anchor.getBoundingClientRect) {
    if (activeHoldPop?.anchor === anchor) { closeHoldPop(); return; }
    closeHoldPop();
    const scrim = el('div', { class: 'cg-pop-scrim', onclick: closeHoldPop });
    const inp = el('input', {
      type: 'text', inputmode: 'decimal', class: 'cg-hold-in sm',
      value: String(def), 'aria-label': `Hold Temperature (${u})`,
      onfocus: (e) => e.target.select(),
      onkeydown: (e) => {
        if (e.key === 'Enter' && commit(Math.round(parseFloat(inp.value) || 0))) closeHoldPop();
      },
    });
    const setBtn = el('button', {
      type: 'button', class: 'btn primary cg-hold-set',
      onclick: () => { if (commit(Math.round(parseFloat(inp.value) || 0))) closeHoldPop(); },
    }, 'Set');
    const grid = el('div', { class: 'cg-temp-grid' }, ...presets().map((t) => el('button', {
      type: 'button',
      class: `btn cg-temp-cell${t === def ? ' active' : ''}`,
      onclick: () => { if (commit(t)) closeHoldPop(); },
    }, `${t}${u}`)));
    const arrow = el('span', { class: 'cg-pop-arrow', 'aria-hidden': 'true' });
    const pop = el('div', { class: 'cg-hold-pop', role: 'dialog', 'aria-label': 'Hold Temperature' },
      el('div', { class: 'cg-hold-top' },
        el('div', { class: 'cg-hold-in-wrap' }, inp, el('span', { class: 'cg-hold-unit' }, u)),
        setBtn),
      grid,
      arrow);
    const onKey = (e) => { if (e.key === 'Escape') closeHoldPop(); };
    document.addEventListener('keydown', onKey);
    document.body.append(scrim, pop);
    const r = anchor.getBoundingClientRect();
    const popW = Math.min(288, window.innerWidth - 24);
    pop.style.width = `${popW}px`;
    const cx = r.left + r.width / 2;
    const left = Math.max(12, Math.min(window.innerWidth - popW - 12, Math.round(cx - popW / 2)));
    pop.style.left = `${left}px`;
    pop.style.bottom = `${Math.round(window.innerHeight - r.top + 10)}px`;
    arrow.style.left = `${Math.max(18, Math.min(popW - 18, Math.round(cx - left)))}px`;
    requestAnimationFrame(() => pop.classList.add('in'));
    activeHoldPop = { anchor, scrim, pop, onKey };
    return;
  }

  const v = await dialog((close) => {
    const inp = el('input', {
      type: 'text', inputmode: 'decimal', class: 'cg-hold-in',
      value: String(def), 'aria-label': `Hold Temperature (${u})`,
      onfocus: (e) => e.target.select(),
      onkeydown: (e) => {
        if (e.key === 'Enter') {
          const n = Math.round(parseFloat(inp.value) || 0);
          if (n >= min && n <= max) close(n);
          else toast(`Enter ${min}–${max}${u}`, true);
        }
      },
    });
    const grid = el('div', { class: 'cg-temp-grid' }, ...presets().map((t) => el('button', {
      type: 'button',
      class: `btn cg-temp-cell${t === def ? ' active' : ''}`,
      onclick: () => close(t),
    }, `${t}${u}`)));
    return el('div', { class: 'cg-hold-pad' },
      el('h3', {}, 'Hold Temperature'),
      el('div', { class: 'cg-hold-in-wrap' }, inp, el('span', { class: 'cg-hold-unit' }, u)),
      grid,
      el('div', { class: 'btnrow', style: 'margin-top:12px' },
        el('button', { class: 'btn ghost', type: 'button', onclick: () => close(null) }, 'Cancel'),
        el('button', {
          class: 'btn primary', type: 'button',
          onclick: () => {
            const n = Math.round(parseFloat(inp.value) || 0);
            if (n >= min && n <= max) close(n);
            else toast(`Enter ${min}–${max}${u}`, true);
          },
        }, 'Set Hold')));
  });
  if (!v) return;
  commit(v);
};

function startupMenu(anchor = null, { primeGrams = 0 } = {}) {
  const st = PF.settings?.startup?.start_to_mode || {};
  const u = degUnit();
  const defMode = st.after_startup_mode === 'Smoke' ? 'Smoke' : 'Hold';
  const defTemp = Math.round(st.primary_setpoint > 0 ? st.primary_setpoint : (PF.units === 'C' ? 107 : 225));
  const { min, max } = spRange();

  const launch = (mode, tempVal = 0) => {
    if (mode === 'Hold') {
      const n = Math.round(tempVal);
      if (!(n >= min && n <= max)) { toast(`Enter ${min}–${max}${u}`, true); return false; }
      if (primeGrams > 0) cmd({ cmd: 'prime', amount: primeGrams, next: 'Startup', after_mode: 'Hold', setpoint: n });
      else cmd({ cmd: 'mode', mode: 'Hold', setpoint: n });
      return true;
    }
    if (primeGrams > 0) cmd({ cmd: 'prime', amount: primeGrams, next: 'Startup', after_mode: 'Smoke' });
    else cmd({ cmd: 'mode', mode: 'Smoke' });
    return true;
  };

  if (anchor && anchor.getBoundingClientRect) {
    if (activeHoldPop?.anchor === anchor && activeHoldPop?.primeGrams === primeGrams) { closeHoldPop(); return; }
    closeHoldPop();
    let selMode = defMode;
    let selTemp = defTemp;
    const scrim = el('div', { class: 'cg-pop-scrim', onclick: closeHoldPop });
    const inp = el('input', {
      type: 'text', inputmode: 'decimal', class: 'cg-hold-in sm',
      value: String(selTemp), 'aria-label': `Startup Hold Temperature (${u})`,
      onfocus: (e) => e.target.select(),
      oninput: () => {
        const n = Math.round(parseFloat(inp.value) || 0);
        if (n > 0) selTemp = n;
        syncGrid();
      },
      onkeydown: (e) => {
        if (e.key === 'Enter') { e.preventDefault(); confirmBtn.click(); }
      },
    });
    const gridBtns = [];
    const syncGrid = () => {
      for (const { val, btn } of gridBtns) btn.classList.toggle('active', val === selTemp);
    };
    const grid = el('div', { class: 'cg-temp-grid' }, ...presets().map((t) => {
      const btn = el('button', {
        type: 'button',
        class: `btn cg-temp-cell${t === selTemp ? ' active' : ''}`,
        onclick: () => { selTemp = t; inp.value = String(t); syncGrid(); },
      }, `${t}${u}`);
      gridBtns.push({ val: t, btn });
      return btn;
    }));
    const holdSection = el('div', { class: 'cg-start-hold', hidden: selMode !== 'Hold' },
      el('div', { class: 'cg-hold-in-wrap' }, inp, el('span', { class: 'cg-hold-unit' }, u)),
      grid);

    const cancelBtn = el('button', {
      type: 'button', class: 'btn ghost', onclick: closeHoldPop,
    }, 'Cancel');
    const confirmBtn = el('button', {
      type: 'button', class: 'btn primary',
      onclick: () => { if (launch(selMode, parseFloat(inp.value) || selTemp)) closeHoldPop(); },
    }, primeGrams > 0 ? `Prime & Startup` : 'Startup');
    const actionsRow = el('div', { class: 'cg-start-acts' }, cancelBtn, confirmBtn);

    const modeToggle = segmented([['Smoke', 'Smoke'], ['Hold', 'Hold']], selMode, (v) => {
      selMode = v;
      holdSection.hidden = selMode !== 'Hold';
    });

    const arrow = el('span', { class: 'cg-pop-arrow', 'aria-hidden': 'true' });
    const pop = el('div', { class: 'cg-hold-pop cg-start-pop', role: 'dialog', 'aria-label': primeGrams > 0 ? `Prime ${primeGrams}g & Startup` : 'Confirm Startup' },
      el('div', { class: 'cg-pop-lbl' }, primeGrams > 0 ? `Prime ${primeGrams}g & Startup` : 'Confirm Startup'),
      holdSection,
      modeToggle,
      actionsRow,
      arrow);
    const onKey = (e) => { if (e.key === 'Escape') closeHoldPop(); };
    document.addEventListener('keydown', onKey);
    document.body.append(scrim, pop);
    const r = anchor.getBoundingClientRect();
    const popW = Math.min(288, window.innerWidth - 24);
    pop.style.width = `${popW}px`;
    const cx = r.left + r.width / 2;
    const left = Math.max(12, Math.min(window.innerWidth - popW - 12, Math.round(cx - popW / 2)));
    pop.style.left = `${left}px`;
    pop.style.bottom = `${Math.round(window.innerHeight - r.top + 10)}px`;
    arrow.style.left = `${Math.max(18, Math.min(popW - 18, Math.round(cx - left)))}px`;
    requestAnimationFrame(() => pop.classList.add('in'));
    activeHoldPop = { anchor, primeGrams, scrim, pop, onKey };
    return;
  }

  // Fallback modal if opened without an anchor element
  dialog((close) => {
    let selMode = defMode;
    const inp = el('input', {
      type: 'text', inputmode: 'decimal', class: 'cg-hold-in',
      value: String(defTemp), 'aria-label': `Startup Hold Temperature (${u})`,
      onfocus: (e) => e.target.select(),
    });
    const grid = el('div', { class: 'cg-temp-grid' }, ...presets().map((t) => el('button', {
      type: 'button',
      class: `btn cg-temp-cell${t === defTemp ? ' active' : ''}`,
      onclick: () => { if (launch('Hold', t)) close(); },
    }, `${t}${u}`)));
    const holdSection = el('div', { class: 'cg-start-hold', hidden: selMode !== 'Hold' },
      el('div', { class: 'cg-hold-in-wrap' }, inp, el('span', { class: 'cg-hold-unit' }, u)),
      grid);
    return el('div', { class: 'cg-hold-pad' },
      el('h3', {}, primeGrams > 0 ? `Prime ${primeGrams}g & Startup` : 'Startup To'),
      segmented([['Smoke', 'Smoke'], ['Hold', 'Hold']], selMode, (v) => { selMode = v; holdSection.hidden = selMode !== 'Hold'; }),
      holdSection,
      el('div', { class: 'btnrow', style: 'margin-top:12px' },
        el('button', { class: 'btn ghost', type: 'button', onclick: () => close() }, 'Cancel'),
        el('button', {
          class: 'btn primary', type: 'button',
          onclick: () => { if (launch(selMode, parseFloat(inp.value) || 0)) close(); },
        }, 'Start')));
  });
}

function primeMenu(anchor = null) {
  const go = (g) => {
    closeHoldPop();
    cmd({ cmd: 'prime', amount: g, next: '' });
  };
  const amounts = [10, 15, 25, 50];
  if (anchor && anchor.getBoundingClientRect) {
    if (activeHoldPop?.anchor === anchor && !activeHoldPop?.primeGrams) { closeHoldPop(); return; }
    closeHoldPop();
    const scrim = el('div', { class: 'cg-pop-scrim', onclick: closeHoldPop });
    const arrow = el('span', { class: 'cg-pop-arrow', 'aria-hidden': 'true' });
    const pop = el('div', { class: 'cg-hold-pop cg-prime-pop', role: 'dialog', 'aria-label': 'Prime Auger' },
      el('div', { class: 'cg-pop-lbl' }, 'Prime Auger'),
      el('div', { class: 'cg-prime-grid' }, ...amounts.map((g) => el('button', {
        type: 'button', class: 'btn cg-temp-cell', onclick: () => go(g),
      }, `${g}g`))),
      el('div', { class: 'cg-pop-lbl' }, 'Prime & Startup'),
      el('div', { class: 'cg-prime-grid' }, ...amounts.map((g) => el('button', {
        type: 'button', class: 'btn cg-temp-cell prime-start', onclick: () => startupMenu(anchor, { primeGrams: g }),
      }, `${g}g`))),
      arrow);
    const onKey = (e) => { if (e.key === 'Escape') closeHoldPop(); };
    document.addEventListener('keydown', onKey);
    document.body.append(scrim, pop);
    const r = anchor.getBoundingClientRect();
    const popW = Math.min(276, window.innerWidth - 24);
    pop.style.width = `${popW}px`;
    const cx = r.left + r.width / 2;
    const left = Math.max(12, Math.min(window.innerWidth - popW - 12, Math.round(cx - popW / 2)));
    pop.style.left = `${left}px`;
    pop.style.bottom = `${Math.round(window.innerHeight - r.top + 10)}px`;
    arrow.style.left = `${Math.max(18, Math.min(popW - 18, Math.round(cx - left)))}px`;
    requestAnimationFrame(() => pop.classList.add('in'));
    activeHoldPop = { anchor, primeGrams: 0, scrim, pop, onKey };
    return;
  }
  return dialog((close) => el('div', {}, el('h3', {}, 'Prime Auger'),
    el('p', { class: 'help' }, 'Refills the auger after the hopper runs empty.'),
    el('div', { class: 'opts' },
      ...amounts.map((g) => el('button', { class: 'btn', type: 'button', onclick: () => { close(); cmd({ cmd: 'prime', amount: g, next: '' }); } }, `Prime ${g} g`)),
      el('button', { class: 'btn primary', type: 'button', onclick: async () => { close(); const g = await numberDialog('Prime Amount', 15, { min: 1, max: 100, step: 5, unit: ' g', presets: [10, 15, 25, 50] }); if (g) startupMenu(null, { primeGrams: g }); } }, 'Prime & Start')),
    el('button', { class: 'btn ghost block', type: 'button', onclick: () => close() }, 'Cancel')));
}

function pmodePicker(s) {
  const cur = PF.settings?.cycle_data?.PMode ?? 2;
  return dialog((close) => el('div', {},
    el('h3', {}, 'P-Mode'),
    s.mode === 'Smoke' ? el('button', { class: 'btn block', type: 'button', style: 'margin-bottom:12px', onclick: async () => {
      close();
      const to = !s.s_plus;
      if (await confirmDialog(to ? 'Switch to Smoke+?' : 'Switch to Smoke?', to ? 'Fan cycles on and off for more smoke.' : 'Fan runs continuously.', to ? 'Smoke+' : 'Smoke')) {
        cmd({ cmd: 'smoke_plus', enabled: to });
      }
    } }, s.s_plus ? 'Switch to Smoke' : 'Switch to Smoke+') : null,
    el('div', { class: 'help' }, `Current P${cur} · Higher = less feed, more smoke`),
    el('div', { class: 'presets pad' }, ...[1, 2, 3, 4, 5, 6, 7, 8, 9, 10].map((n) =>
      el('button', {
        class: `btn ${n === cur ? 'primary' : ''}`, type: 'button',
        onclick: async () => { close(); try { await patchSettings('cycle_data', { PMode: n }); toast(`P-Mode ${n}`); } catch (e) { toast(e.message, true); } },
      }, `P${n}`))),
    el('button', { class: 'btn ghost block', type: 'button', onclick: () => close() }, 'Cancel')));
}

function smokeMenu(s) { return pmodePicker(s); }

const shutdown = (s) => dialog((close) => el('div', {},
  el('h3', {}, 'End Cook?'),
  el('p', { class: 'muted' }, `Runs the fan for ${fmtDur(s.timers.shutdown_duration)} to safely cool down the fire pot.`),
  el('button', {
    class: 'btn primary block', type: 'button', style: 'min-height:48px;font-size:15px',
    onclick: () => { close(); cmd({ cmd: 'mode', mode: 'Shutdown' }); },
  }, lucide(MODE_ICON.Shutdown, 'ic btn-ic'), el('span', {}, 'End Cook & Cool Down')),
  el('button', {
    class: 'btn ghost block', type: 'button', style: 'margin-top:8px',
    onclick: () => close(),
  }, 'Keep Cooking'),
  el('div', { style: 'margin-top:14px;padding-top:10px;border-top:1px solid var(--line);text-align:center' },
    el('button', {
      type: 'button',
      style: 'background:none;border:0;color:var(--danger-ink);font:inherit;font-size:12.5px;font-weight:600;padding:6px 10px;cursor:pointer;opacity:.85',
      onclick: async () => {
        close();
        if (await confirmDialog('Emergency Stop?', 'Cuts fan, auger, and igniter immediately without running the cool-down cycle.', 'Emergency Stop', true)) {
          cmd({ cmd: 'stop' });
        }
      },
    }, 'Emergency Stop (cut power immediately)'))));

const stopGrill = (s) => (s.mode === 'Error' ? cmd({ cmd: 'stop' }) : confirmDialog('Stop Grill?', 'All outputs off immediately.', 'Stop', true).then((ok) => ok && cmd({ cmd: 'stop' })));

const setText = (node, text) => { if (node.textContent !== text) node.textContent = text; };

function fmtShortEta(secs) {
  const m = Math.max(1, Math.round(secs / 60));
  return m >= 60 ? `${Math.floor(m / 60)}h${String(m % 60).padStart(2, '0')}` : `${m}m`;
}

function vertBattSvg(pct) {
  const fillH = pct > 0 ? Math.max(1, Math.min(7, Math.round((7 * Math.min(100, pct)) / 100))) : 0;
  const ns = 'http://www.w3.org/2000/svg';
  const svg = document.createElementNS(ns, 'svg');
  svg.setAttribute('viewBox', '0 0 8 13');
  svg.setAttribute('class', 'cg-vbatt');
  svg.setAttribute('aria-hidden', 'true');
  svg.innerHTML = `<rect x="2" y="0" width="4" height="2" fill="currentColor"/><rect x="0.5" y="2.5" width="7" height="10" fill="none" stroke="currentColor" stroke-width="1"/>${fillH > 0 ? `<rect x="2" y="${4 + (7 - fillH)}" width="4" height="${fillH}" fill="currentColor"/>` : ''}`;
  return svg;
}

const ackedProbeHits = new Map();

export function probeCard(label, onOpen = null) {
  const c = {};
  c.name = el('span', { class: 'cg-pname' });
  c.links = el('span', { class: 'cg-plinks' });
  c.tempVal = el('div', { class: 'cg-ptemp' }, '--');
  c.bl = el('span', { class: 'cg-pbl' });
  c.br = el('span', { class: 'cg-pbr' });
  c.root = el('button', {
    class: 'cg-pcard',
    type: 'button',
    onclick: () => {
      const flashing = c.root.classList.contains('alert') || c.root.classList.contains('hit');
      if (flashing) {
        if (c._lastAlert) api('/alarms/ack', { body: { all: true } }).catch(() => {});
        if (c._hitKey) ackedProbeHits.set(label, c._hitKey);
        c.root.classList.remove('alert', 'hit');
        if (c._hitKey) c.root.classList.add('hit-acked');
        c._lastAlert = false;
        toast(`${c._probeName || label} acknowledged`);
        return;
      }
      if (onOpen) onOpen();
      else openProbe(label, { returnOnSet: true });
    },
  },
    el('div', { class: 'cg-pcard-head' }, c.name, c.links),
    c.tempVal,
    el('div', { class: 'cg-pfoot' }, c.bl, c.br));
  return c;
}

export function updateProbeCard(c, p, cyclePhase = false) {
  const resting = !!p.resting;
  const restDone = resting && !!p.rest_done;
  const hit = !resting && p.target > 0 && p.valid && p.temp >= p.target;
  const step = PF.units === 'C' ? 3 : 5;
  const over = hit ? p.temp - p.target : 0;
  const level = !hit ? '' : over >= 2 * step ? 'hit-way' : over >= step ? 'hit-over' : 'hit-done';
  const has = p.target > 0;
  c._probeName = p.name || p.label;
  c._lastAlert = !!p.alert;
  if (!hit || !has) {
    ackedProbeHits.delete(p.label);
    c._hitKey = '';
  } else {
    c._hitKey = `${p.target}:${level}`;
  }
  const hitAcked = hit && ackedProbeHits.get(p.label) === c._hitKey;
  const hitCls = !hit ? '' : hitAcked ? ` hit-acked ${level}` : ` hit ${level}`;
  const cls = `cg-pcard${p.valid ? '' : ' invalid'}${has ? ' has-target' : ''}${restDone ? ' rest-done' : ''}${hitCls}${p.alert ? ' alert' : ''}`;
  if (c.root.className !== cls) c.root.className = cls;

  setText(c.name, (p.name || '?').toUpperCase());

  /* Top-right: wireless probes cycle between BT+signal and battery every 2s */
  const hasBat = p.wireless && p.battery != null && p.battery >= 0;
  const showBatTop = hasBat && cyclePhase;
  const lk = !p.wireless ? '' : showBatTop ? `B:${p.battery}` : `S:${p.valid ? p.signal ?? 0 : 0}`;
  if (c.links.dataset.k !== lk) {
    c.links.dataset.k = lk;
    c.links.className = `cg-plinks${showBatTop ? (p.battery <= 20 ? ' crit' : ' bat') : ''}`;
    if (!p.wireless) c.links.replaceChildren();
    else if (showBatTop) c.links.replaceChildren(vertBattSvg(p.battery), document.createTextNode(`${p.battery}%`));
    else c.links.replaceChildren(...[btIcon(), sigBars(p.valid ? Math.max(0, Math.min(4, p.signal ?? 0)) : 0)].filter(Boolean));
  }

  /* Center: big centered reading (matches grill display) */
  setText(c.tempVal, p.valid ? fmtTemp(p.temp) : '--');

  /* Bottom-left & Bottom-right:
     - Rest complete: centered "REST COMPLETE"
     - Resting: "REST" on bottom-left, live rest countdown on bottom-right
     - Otherwise: synchronized 2s cycle between next step and final target */
  const fmtRestCountdown = (sec) => {
    const s = Math.max(0, Math.round(sec));
    if (s >= 3600) {
      const m = Math.round(s / 60);
      return `${Math.floor(m / 60)}h${String(m % 60).padStart(2, '0')}`;
    }
    return `${Math.floor(s / 60)}:${String(s % 60).padStart(2, '0')}`;
  };
  const hasStep = !p.alert && !resting && !hit && !!p.next_step && (p.next_step_temp > 0 || p.eta_step_s > 0);
  const showStep = hasStep && (!has || !cyclePhase);

  const blText = restDone
    ? 'REST COMPLETE'
    : resting
      ? 'REST'
      : showStep
        ? (p.eta_step_s > 0 ? fmtShortEta(p.eta_step_s) : '')
        : (has && !hit && !p.alert && p.eta_s > 0 ? fmtShortEta(p.eta_s) : '');
  const blIsLbl = resting;
  const blKey = `${blIsLbl ? 'L:' : ''}${blText}`;
  if (c.bl.dataset.k !== blKey) {
    c.bl.dataset.k = blKey;
    c.bl.className = `cg-pbl${blIsLbl ? ' is-lbl' : ''}`;
    c.bl.textContent = blText;
  }

  const brIsLbl = !restDone && !resting && (!!p.alert || (showStep && !(p.next_step_temp > 0)));
  const brKey = restDone
    ? 'RD'
    : resting
      ? `R:${p.rest_remaining_s > 0 ? Math.round(p.rest_remaining_s) : ''}`
      : p.alert
        ? `A:${p.alert}`
        : showStep
          ? `S:${p.next_step_temp > 0 ? fmtTemp(p.next_step_temp) : p.next_step}`
          : has
            ? `F:${fmtTemp(p.target)}`
            : '';
  if (c.br.dataset.k !== brKey) {
    c.br.dataset.k = brKey;
    c.br.className = `cg-pbr${brIsLbl ? ' is-lbl' : ''}`;
    if (restDone) {
      c.br.replaceChildren();
    } else if (resting) {
      c.br.replaceChildren(document.createTextNode(p.rest_remaining_s > 0 ? fmtRestCountdown(p.rest_remaining_s) : ''));
    } else if (p.alert) {
      c.br.replaceChildren(el('span', { class: 'cg-pbr-txt' }, p.alert.toUpperCase()));
    } else if (showStep) {
      const lbl = p.next_step_temp > 0 ? fmtTemp(p.next_step_temp) : p.next_step.toUpperCase();
      c.br.replaceChildren(lucide('rotate-ccw', 'ic cg-pbr-ic'), el('span', { class: 'cg-pbr-txt' }, lbl));
    } else if (has) {
      c.br.replaceChildren(document.createTextNode(fmtTemp(p.target)));
    } else {
      c.br.replaceChildren();
    }
  }
}

const natCmp = (a, b) => String(a || '').localeCompare(String(b || ''), undefined, { numeric: true, sensitivity: 'base' });

function orderProbes(food) {
  return [...food].sort((a, b) => natCmp(a.name, b.name) || natCmp(a.label, b.label));
}

function renderProbeList(grid, cards, probes, showBatPhase = false) {
  const ordered = orderProbes(probes);
  const seen = new Set();
  for (const p of ordered) {
    let c = cards.get(p.label);
    if (!c) { c = probeCard(p.label); cards.set(p.label, c); }
    updateProbeCard(c, p, showBatPhase);
    seen.add(p.label);
  }
  for (const [label, c] of cards) if (!seen.has(label)) { c.root.remove(); cards.delete(label); }
  const want = ordered.map((p) => cards.get(p.label).root);
  if (want.length !== grid.children.length || want.some((n, i) => grid.children[i] !== n)) grid.replaceChildren(...want);
  const cols = ordered.length === 1 ? 'cols-1' : (ordered.length === 3 || ordered.length >= 5) ? 'cols-3' : '';
  grid.className = `cg-probe-grid ${cols}`.trim();
  grid.hidden = !ordered.length;
}

function renderProbeGrid(grid, cards, s, showBatPhase = false) {
  const food = s.probes.filter((p) => p.enabled && p.role === 'Food' && !p.companion && p.home !== false);
  renderProbeList(grid, cards, food, showBatPhase);
}

function renderAmbientGrid(grid, cards, s, showBatPhase = false) {
  const amb = s.probes.filter((p) => p.enabled && p.role !== 'Primary' && (p.role !== 'Food' || !!p.companion) && p.home === true);
  renderProbeList(grid, cards, amb, showBatPhase);
}

function drawPitSparkline(svgBox, pts, setpoint, curTemp) {
  const wide = window.innerWidth >= 768;
  const W = Math.max(260, Math.round(svgBox.clientWidth) || 340);
  const H = wide ? 86 : 54;
  const padL = 26, padR = 4, padY = wide ? 8 : 6;
  const data = pts.length >= 2 ? pts : (curTemp != null ? [curTemp, curTemp] : []);
  if (!data.length) {
    svgBox.innerHTML = `<svg viewBox="0 0 ${W} ${H}"><line x1="${padL}" y1="${H / 2}" x2="${W - padR}" y2="${H / 2}" stroke="rgba(255,255,255,0.08)" stroke-dasharray="3 3"/></svg>`;
    return;
  }
  const vals = [...data, ...(setpoint > 0 ? [setpoint] : [])];
  const rawMin = Math.min(...vals) - 10, rawMax = Math.max(...vals) + 10;
  const minV = Math.floor(rawMin / 5) * 5;
  const maxV = Math.ceil(rawMax / 5) * 5;
  const span = Math.max(15, maxV - minV);
  const X = (i) => padL + (i / Math.max(1, data.length - 1)) * (W - padL - padR);
  const Y = (v) => padY + (1 - (v - minV) / span) * (H - padY * 2);
  const line = data.map((v, i) => `${i ? 'L' : 'M'}${X(i).toFixed(1)},${Y(v).toFixed(1)}`).join(' ');
  const area = `${line} L${X(data.length - 1).toFixed(1)},${H} L${X(0).toFixed(1)},${H} Z`;
  const spY = setpoint > 0 ? Y(setpoint) : null;
  const lastX = X(data.length - 1).toFixed(1);
  const lastY = Y(data[data.length - 1]).toFixed(1);
  const lbl = (y, txt, fill = 'rgba(255,255,255,0.48)', fw = '600') =>
    `<text x="${padL - 5}" y="${(y + 3).toFixed(1)}" text-anchor="end" fill="${fill}" font-size="9.5" font-weight="${fw}" font-family="inherit" style="font-variant-numeric:tabular-nums">${txt}</text>`;
  const yTop = Y(maxV), yBot = Y(minV), yMid = Y(Math.round((minV + maxV) / 2));
  const yLabels = [];
  if (spY == null || Math.abs(yTop - spY) >= 11) yLabels.push(lbl(yTop, Math.round(maxV)));
  if (spY != null) yLabels.push(lbl(spY, Math.round(setpoint), '#FF8A1F', '700'));
  else if (wide) yLabels.push(lbl(yMid, Math.round((minV + maxV) / 2)));
  if (spY == null || Math.abs(yBot - spY) >= 11) yLabels.push(lbl(yBot, Math.round(minV)));
  svgBox.innerHTML = `<svg viewBox="0 0 ${W} ${H}" aria-label="Pit temperature trend">
    <defs><linearGradient id="pitGrad" x1="0" y1="0" x2="0" y2="1">
      <stop offset="0%" stop-color="#FF7A00" stop-opacity="0.22"/>
      <stop offset="100%" stop-color="#FF7A00" stop-opacity="0"/>
    </linearGradient></defs>
    <line x1="${padL}" y1="${yTop.toFixed(1)}" x2="${W - padR}" y2="${yTop.toFixed(1)}" stroke="rgba(255,255,255,0.06)" stroke-width="1"/>
    <line x1="${padL}" y1="${yBot.toFixed(1)}" x2="${W - padR}" y2="${yBot.toFixed(1)}" stroke="rgba(255,255,255,0.06)" stroke-width="1"/>
    ${spY != null ? `<line x1="${padL}" y1="${spY.toFixed(1)}" x2="${W - padR}" y2="${spY.toFixed(1)}" stroke="rgba(255,122,0,0.45)" stroke-dasharray="4 3" stroke-width="1.1"/>` : ''}
    ${yLabels.join('')}
    <path d="${area}" fill="url(#pitGrad)"/>
    <path d="${line}" fill="none" stroke="#FF7A00" stroke-width="${wide ? 2.1 : 1.8}" stroke-linecap="round" stroke-linejoin="round"/>
    <circle cx="${lastX}" cy="${lastY}" r="${wide ? 3.6 : 3}" fill="#FF7A00" stroke="#181513" stroke-width="1.5"/>
  </svg>`;
}

async function openTimerControl(s) {
  const tm = s.timer || {};
  if (!tm.running) {
    const r = await timerDialog();
    if (r) { cmd({ cmd: 'timer', op: 'start', ...r }); toast('Timer started'); }
    return;
  }
  const tRem = Math.max(0, Math.round(tm.remaining || 0));
  const tPaused = !!tm.paused;
  await dialog((close) => el('div', {},
    el('h3', {}, tPaused ? 'Timer Paused' : 'Timer Running'),
    el('p', { class: 'muted', style: 'font-size:28px;font-weight:700;text-align:center;margin:8px 0 14px;font-variant-numeric:tabular-nums' }, fmtDur(tRem)),
    el('div', { class: 'btnrow' },
      el('button', { class: 'btn', type: 'button', onclick: () => { close(); cmd({ cmd: 'timer', op: tPaused ? 'resume' : 'pause' }); } }, tPaused ? 'Resume' : 'Pause'),
      el('button', { class: 'btn', type: 'button', onclick: () => { close(); cmd({ cmd: 'timer', op: 'start', seconds: tRem + 300, after: tm.after || 0 }); } }, '+5m'),
      el('button', { class: 'btn danger', type: 'button', onclick: () => { close(); cmd({ cmd: 'timer', op: 'cancel' }); } }, 'Cancel')),
    el('button', { class: 'btn ghost block', type: 'button', style: 'margin-top:8px', onclick: () => close() }, 'Close')));
}

function canSkipStartup(s) {
  const pit = s?.probes?.find((p) => p.role === 'Primary');
  const minOp = PF.settings?.safety?.min_target ?? (PF.units === 'C' ? 71 : 160);
  return !!(pit && pit.valid && pit.temp >= minOp);
}

function dockFamily(mode) {
  if (mode === 'Stop' || mode === 'Monitor' || mode === 'Prime') return 'idle';
  if (mode === 'Startup' || mode === 'Relight') return 'startup';
  if (mode === 'Smoke' || mode === 'Hold') return 'active';
  if (mode === 'Shutdown') return 'finish';
  if (mode === 'Manual') return 'manual';
  if (mode === 'Error') return 'error';
  return 'other';
}

function positionDockThumb(remote, targetBtn, animate = true) {
  const thumb = remote?.querySelector(':scope > .cg-rm-thumb');
  if (!thumb) return;
  if (!targetBtn) {
    thumb.classList.remove('show');
    return;
  }
  const isCool = targetBtn.classList.contains('cool');
  const isDanger = targetBtn.classList.contains('danger') && targetBtn.classList.contains('active');
  thumb.classList.toggle('cool', isCool);
  thumb.classList.toggle('danger', isDanger);
  if (!animate) thumb.classList.add('no-anim');
  const x = targetBtn.offsetLeft;
  const w = targetBtn.offsetWidth;
  if (w > 0) {
    thumb.style.width = `${w}px`;
    thumb.style.transform = `translateX(${x}px)`;
    thumb.classList.add('show');
  }
  if (!animate) {
    void thumb.offsetWidth;
    thumb.classList.remove('no-anim');
  }
}

export function buildDock(s, onOpt = null) {
  const pm = PF.settings?.cycle_data?.PMode ?? 2;
  const key = (cls, ic, label, sub, onclick, opts = {}) => {
    const btn = el('button', {
      class: `cg-rm-key ${cls}`.trim(), type: 'button', disabled: !!opts.disabled,
      'data-mode': opts.mode || '',
      'aria-label': opts.aria || label, 'aria-pressed': opts.active ? 'true' : undefined,
    },
      ic ? lucide(ic, 'ic') : null,
      el('span', { class: 'cg-rm-lbl' }, label),
      sub ? el('span', { class: 'cg-rm-sub' }, sub) : null,
      opts.caret ? lucide('chevron-up', 'ic cg-rm-caret') : null);
    btn._onTap = onclick || null;
    btn.addEventListener('click', (e) => { btn._onTap?.(e); });
    return btn;
  };
  const thumb = () => el('span', { class: 'cg-rm-thumb', 'aria-hidden': 'true' });

  switch (s.mode) {
    case 'Stop':
    case 'Monitor':
    case 'Prime': {
      const isStop = s.mode === 'Stop';
      const isMon = s.mode === 'Monitor';
      const isPrime = s.mode === 'Prime';
      return [el('div', { class: 'cg-remote has-thumb cols-4', role: 'group', 'aria-label': 'Grill Mode Slider' },
        thumb(),
        key(isStop ? 'active danger' : '', null, 'Stop', null,
          () => { if (!isStop) { onOpt?.('Stop'); cmd({ cmd: 'stop' }); } }, { active: isStop, mode: 'Stop' }),
        key(isMon ? 'active' : '', null, 'Monitor', null,
          () => { if (!isMon) { onOpt?.('Monitor'); cmd({ cmd: 'mode', mode: 'Monitor' }); } }, { active: isMon, mode: 'Monitor' }),
        key(isPrime ? 'active' : '', null, isPrime ? `Prime ${s.timers?.prime_amount || ''}g` : 'Prime', null,
          (e) => primeMenu(e.currentTarget), { active: isPrime, caret: true, mode: 'Prime' }),
        key('cta', null, 'Startup', null, (e) => startupMenu(e.currentTarget), { caret: true, mode: 'Startup' }))];
    }
    case 'Startup':
    case 'Relight': {
      const toHold = s.next_mode === 'Hold' && s.setpoint > 0;
      const suLbl = s.mode === 'Relight' ? 'Relight' : 'Startup';
      const hotEnough = canSkipStartup(s);
      const askSkip = (modeLbl) => confirmDialog(
        `Skip to ${modeLbl}?`,
        hotEnough ? 'Ends startup. Confirm the fire is lit.' : 'Grill is not at operating temperature. Confirm skip startup?',
        'Skip Startup',
        !hotEnough);
      return [el('div', { class: 'cg-remote has-thumb cols-4', role: 'group', 'aria-label': 'Grill Mode Slider' },
        thumb(),
        key('active', null, suLbl, null, null, { active: true, mode: 'Startup' }),
        key('', null, 'Smoke', null, () => askSkip('Smoke').then((ok) => { if (ok) { onOpt?.('Smoke'); cmd({ cmd: 'mode', mode: 'Smoke', force: true }); } }), { mode: 'Smoke' }),
        key('', null, toHold ? `Hold ${fmtTemp(s.setpoint)}°` : 'Hold', null,
          (e) => {
            const btn = e.currentTarget;
            askSkip('Hold').then((ok) => ok && holdAt(s, false, true, null, btn));
          }, { caret: true, mode: 'Hold' }),
        key('', null, 'Finish', null, () => shutdown(s), { mode: 'Shutdown' }))];
    }
    case 'Smoke':
      return [el('div', { class: 'cg-remote has-thumb', role: 'group', 'aria-label': 'Grill Mode Slider' },
        thumb(),
        key('active', MODE_ICON.Smoke, s.s_plus ? 'Smoke+' : 'Smoke', `P${pm}`, () => smokeMenu(s), { active: true, mode: 'Smoke' }),
        key('', MODE_ICON.Hold, 'Hold', null, (e) => holdAt(s, false, false, null, e.currentTarget), { caret: true, mode: 'Hold' }),
        key('', MODE_ICON.Shutdown, 'Finish', null, () => shutdown(s), { mode: 'Shutdown' }))];
    case 'Hold':
      return [el('div', { class: 'cg-remote has-thumb', role: 'group', 'aria-label': 'Grill Mode Slider' },
        thumb(),
        key('', MODE_ICON.Smoke, 'Smoke', null, () => { onOpt?.('Smoke'); cmd({ cmd: 'mode', mode: 'Smoke' }); }, { mode: 'Smoke' }),
        key('active', MODE_ICON.Hold, `Hold ${fmtTemp(s.setpoint)}°`, null, (e) => holdAt(s, true, false, null, e.currentTarget), { active: true, caret: true, mode: 'Hold' }),
        key('', MODE_ICON.Shutdown, 'Finish', null, () => shutdown(s), { mode: 'Shutdown' }))];
    case 'Shutdown': {
      return [el('div', { class: 'cg-remote has-thumb cols-5', role: 'group', 'aria-label': 'Grill Mode Slider' },
        thumb(),
        key('active cool', null, 'Finish', null, null, { active: true, mode: 'Shutdown' }),
        key('danger', null, 'Stop', null, () => stopGrill(s), { aria: 'Emergency Stop', mode: 'Stop' }),
        key('', null, 'Startup', null, (e) => startupMenu(e.currentTarget), { caret: true, mode: 'Startup' }),
        key('', null, 'Smoke', null, () => { onOpt?.('Smoke'); cmd({ cmd: 'mode', mode: 'Smoke' }); }, { mode: 'Smoke' }),
        key('', null, 'Hold', null, (e) => holdAt(s, false, false, null, e.currentTarget), { caret: true, mode: 'Hold' }))];
    }
    case 'Manual':
      return [el('div', { class: 'cg-remote has-thumb', role: 'group', 'aria-label': 'Grill Mode Slider' },
        thumb(),
        key('active', 'wrench', 'Manual Outputs', null, () => { location.hash = '#/more/manual'; }, { active: true, mode: 'Manual' }),
        key('danger', MODE_ICON.Stop, 'Stop', null, () => stopGrill(s), { mode: 'Stop' }))];
    case 'Error':
      return [el('div', { class: 'cg-remote', role: 'group', 'aria-label': 'Grill Mode Slider' },
        key('danger', MODE_ICON.Stop, 'Clear Error & Stop', null, () => stopGrill(s), { mode: 'Stop' }))];
    default:
      return [];
  }
}

export function createModeDock() {
  const dock = el('div', { class: 'cg-dock' });
  let lastDockKey = '';
  let lastDockFamily = '';
  let lastDockMode = '';
  let dockShiftTimer = null;
  let dockShiftTarget = '';
  let latestDockStatus = null;
  let optMode = '';
  let optUntil = 0;

  const triggerOptimistic = (mode) => {
    if (!latestDockStatus) return;
    optMode = mode;
    optUntil = Date.now() + 2500;
    const fake = { ...latestDockStatus, mode };
    latestDockStatus = fake;
    applyDockStatus(fake);
  };

  const mountDock = (s, shiftLeft = false) => {
    const built = buildDock(s, triggerOptimistic);
    dock.replaceChildren(...built);
    const remote = dock.querySelector('.cg-remote');
    if (remote) {
      const act = remote.querySelector('.cg-rm-key.active');
      requestAnimationFrame(() => positionDockThumb(remote, act, false));
      if (shiftLeft) {
        remote.classList.add('shift-left');
        setTimeout(() => remote.classList.remove('shift-left'), 210);
      }
    }
    lastDockFamily = dockFamily(s.mode);
    lastDockMode = s.mode;
  };

  const applyDockStatus = (s) => {
    const pm = PF.settings?.cycle_data?.PMode ?? 2;
    const dk = `${s.mode}|${s.next_mode}|${s.s_plus}|${s.setpoint}|${pm}|${s.timers?.prime_amount}|${(s.mode === 'Startup' || s.mode === 'Relight') ? (canSkipStartup(s) ? 1 : 0) : 0}`;
    if (dk === lastDockKey) return;
    lastDockKey = dk;
    const nextFam = dockFamily(s.mode);
    const curRemote = dock.querySelector('.cg-remote');

    if (dockShiftTimer && dockShiftTarget === s.mode) return;
    if (dockShiftTimer) {
      clearTimeout(dockShiftTimer);
      dockShiftTimer = null;
      dockShiftTarget = '';
    }

    if (!curRemote || !lastDockFamily) {
      mountDock(s, false);
    } else if (nextFam === lastDockFamily) {
      // Same bar family: update button DOM & _onTap handlers in-place so thumb glides smoothly
      const fresh = buildDock(s, triggerOptimistic)[0];
      const curKeys = [...curRemote.querySelectorAll(':scope > .cg-rm-key')];
      const newKeys = fresh ? [...fresh.querySelectorAll(':scope > .cg-rm-key')] : [];
      if (fresh && curKeys.length === newKeys.length) {
        for (let i = 0; i < curKeys.length; i++) {
          curKeys[i].className = newKeys[i].className;
          curKeys[i].disabled = newKeys[i].disabled;
          curKeys[i].dataset.mode = newKeys[i].dataset.mode;
          curKeys[i].setAttribute('aria-label', newKeys[i].getAttribute('aria-label') || '');
          if (newKeys[i].hasAttribute('aria-pressed')) curKeys[i].setAttribute('aria-pressed', 'true');
          else curKeys[i].removeAttribute('aria-pressed');
          curKeys[i]._onTap = newKeys[i]._onTap;
          curKeys[i].replaceChildren(...newKeys[i].childNodes);
        }
        const act = curRemote.querySelector('.cg-rm-key.active');
        requestAnimationFrame(() => positionDockThumb(curRemote, act, true));
        lastDockMode = s.mode;
      } else {
        mountDock(s, false);
      }
    } else {
      // Cross-family transition: glide thumb to target button first, then shift bar left into new layout
      const matchMode = s.mode === 'Relight' ? 'Startup' : s.mode;
      const targetBtn = curRemote.querySelector(`:scope > .cg-rm-key[data-mode="${matchMode}"]`);
      if (targetBtn && curRemote.classList.contains('has-thumb')) {
        curRemote.querySelectorAll(':scope > .cg-rm-key.active').forEach((b) => {
          b.classList.remove('active', 'cool', 'danger');
          b.removeAttribute('aria-pressed');
        });
        targetBtn.classList.add('active');
        if (s.mode === 'Shutdown') targetBtn.classList.add('cool');
        if (s.mode === 'Stop') targetBtn.classList.add('danger');
        targetBtn.setAttribute('aria-pressed', 'true');
        positionDockThumb(curRemote, targetBtn, true);
        dockShiftTarget = s.mode;
        dockShiftTimer = setTimeout(() => {
          dockShiftTimer = null;
          dockShiftTarget = '';
          mountDock(latestDockStatus || s, true);
        }, 165);
      } else {
        mountDock(s, true);
      }
    }
  };

  const dockRo = new ResizeObserver(() => {
    const remote = dock.querySelector('.cg-remote');
    const act = remote?.querySelector('.cg-rm-key.active');
    if (remote && act) positionDockThumb(remote, act, false);
  });
  dockRo.observe(dock);

  const update = (s) => {
    if (!s) return;
    if (optMode) {
      if (s.mode === optMode || Date.now() > optUntil) {
        optMode = '';
        optUntil = 0;
      } else {
        return;
      }
    }
    latestDockStatus = s;
    applyDockStatus(s);
  };

  const destroy = () => {
    if (dockShiftTimer) clearTimeout(dockShiftTimer);
    dockRo.disconnect();
  };

  return { el: dock, update, destroy };
}

export function renderHome(view) {
  // Pit Chamber Hero with Setpoint Stepper, Future-Setpoint Rail, and Live Sparkline
  const pitLabel = el('div', { class: 'cg-chamber-kicker' }, 'PIT TEMPERATURE');
  const pitTempNum = el('span', {}, '—');
  const pitTempUnit = el('small', {}, degUnit());
  const pitTempWrap = el('div', { class: 'cg-chamber-temp' }, pitTempNum, pitTempUnit);

  const modeLbl = el('div', { class: 'cg-mode-top' }, 'Stop');
  const spValBtn = el('button', { type: 'button', class: 'cg-sp-val' }, 'Set');
  const spStepper = el('div', { class: 'cg-sp-stepper cg-mode-box' }, modeLbl, spValBtn);
  const pitMeta = el('div', { class: 'cg-chamber-meta' }, '');

  // Temperature bar with setpoint marker + subdued -/+ oscillation markers
  const railFill = el('div', { class: 'cg-rail-fill', style: 'width:0%' });
  const railPin = el('div', { class: 'cg-rail-pin', hidden: true });
  const railOscLoLbl = el('span', { class: 'cg-rail-osc-lbl lo' }, '');
  const railOscLo = el('div', { class: 'cg-rail-osc lo', hidden: true }, railOscLoLbl);
  const railOscHiLbl = el('span', { class: 'cg-rail-osc-lbl hi' }, '');
  const railOscHi = el('div', { class: 'cg-rail-osc hi', hidden: true }, railOscHiLbl);
  const railTrack = el('div', { class: 'cg-rail-track' }, railFill, railOscLo, railOscHi, railPin);
  const railTicks = el('div', { class: 'cg-rail-ticks' });
  const railWrap = el('div', { class: 'cg-rail-wrap', title: 'Tap to set target temperature' }, railTrack, railTicks);

  // Live Pit Progress Sparkline with range selector (All, 5m, 15m, 30m, 60m)
  const trendRanges = [
    { label: 'All', mins: 0 },
    { label: '5m', mins: 5 },
    { label: '15m', mins: 15 },
    { label: '30m', mins: 30 },
    { label: '60m', mins: 60 },
  ];
  let sparkMins = 30;
  try {
    const raw = localStorage.getItem('pf_pit_trend_min');
    if (raw !== null && trendRanges.some((r) => r.mins === Number(raw))) sparkMins = Number(raw);
  } catch {}
  const sparkBtns = new Map();
  const sparkRangeBar = el('div', { class: 'cg-spark-ranges', role: 'group', 'aria-label': 'Pit trend window' },
    ...trendRanges.map((r) => {
      const b = el('button', {
        type: 'button',
        class: `cg-sr-btn${r.mins === sparkMins ? ' on' : ''}`,
        onclick: (e) => {
          e.stopPropagation();
          if (sparkMins === r.mins) return;
          sparkMins = r.mins;
          try { localStorage.setItem('pf_pit_trend_min', String(sparkMins)); } catch {}
          for (const [m, btn] of sparkBtns) btn.classList.toggle('on', m === sparkMins);
          fetchSpark();
        },
      }, r.label);
      sparkBtns.set(r.mins, b);
      return b;
    }));
  const sparkSvg = el('div', { style: 'cursor:pointer', title: 'View pit temperature chart & controls' });
  const pitHeadBtn = el('button', { type: 'button', style: 'all:unset;cursor:pointer;display:block;min-width:0', title: 'View pit temperature chart & controls' }, pitLabel, pitTempWrap);
  const sparkBox = el('div', { class: 'cg-spark' },
    el('div', { class: 'cg-spark-hdr' }, el('span', {}, 'Pit Trend'), sparkRangeBar),
    sparkSvg);

  // Option 3: Phase Progress Footer under the trend graph (Startup / Shutdown / Heating to Setpoint)
  const phaseFoot = el('div', { class: 'cg-phase-foot', hidden: true });
  let lastPhaseKey = '';
  let climbStartTemp = null;
  let climbTargetSp = 0;

  const chamberCard = el('div', { class: 'cg-chamber' },
    el('div', { class: 'cg-chamber-top' },
      pitHeadBtn,
      el('div', { class: 'cg-chamber-goal' }, spStepper, pitMeta)),
    railWrap,
    sparkBox,
    phaseFoot);

  // Equipment Telemetry Strip (above main grill temp): Fan | Auger | Igniter | P-Mode (when active) | Hopper (right-most)
  const makeStat = (label, key, asBtn = false) => {
    const val = el('span', { class: 'cg-tstat-val' }, 'OFF');
    const item = el(asBtn ? 'button' : 'div', { class: `cg-tstat${asBtn ? ' interactive' : ''}`, ...(asBtn ? { type: 'button' } : {}), 'data-k': key },
      el('span', { class: 'cg-tstat-top' }, el('i', { class: 'cg-led' }), el('span', {}, label)),
      val);
    return { item, val };
  };
  const sFan = makeStat('Fan', 'fan');
  const sAug = makeStat('Auger', 'auger');
  const sIgn = makeStat('Igniter', 'igniter');
  const sPmd = makeStat('P-Mode', 'pmode', true);
  const hopFill = el('i', { style: 'width:0%' });
  const hopVal = el('span', { class: 'cg-tstat-val' }, '—');
  const hopEta = el('span', { class: 'cg-hop-eta', hidden: true }, '');
  const hopItem = el('div', { class: 'cg-tstat hopper', 'data-k': 'hopper' },
    el('span', { class: 'cg-tstat-top' }, el('span', {}, 'Hopper'), hopVal),
    el('div', { class: 'cg-hop-bar' }, hopFill),
    hopEta);
  const sHop = { item: hopItem, val: hopVal, fill: hopFill, eta: hopEta };
  const telemetryBar = el('div', { class: 'cg-telemetry', 'aria-label': 'Equipment status' },
    sFan.item, sAug.item, sIgn.item, sPmd.item, sHop.item);

  // Interactive Manual Output controls — ONLY visible in Monitor mode
  const manualBox = el('div', { class: 'cg-manual-box', hidden: true });
  const statusStrip = el('div', { class: 'cg-status-strip', hidden: true });

  // Probes Grid: two separate groups on Home — Food Probes and Ambient Probes
  const probesHdr = el('div', { class: 'cg-sec-hdr' }, el('span', {}, 'Food Probes'), el('a', { href: '#/probes' }, 'Manage'));
  const probeGrid = el('div', { class: 'cg-probe-grid' });
  const ambHdr = el('div', { class: 'cg-sec-hdr', hidden: true }, el('span', {}, 'Ambient Probes'));
  const ambGrid = el('div', { class: 'cg-probe-grid', hidden: true });
  const probesPanel = el('div', { class: 'cg-probes-panel' }, probesHdr, probeGrid, ambHdr, ambGrid);
  const cards = new Map();
  const ambCards = new Map();

  // Pinned Bottom Action Dock (shared sliding mode bar)
  const modeDock = createModeDock();
  const dock = modeDock.el;

  view.append(el('div', { class: 'cg-home' },
    telemetryBar, chamberCard, statusStrip, probesPanel,
    el('div', { class: 'cg-home-foot' }, manualBox, dock)));

  let pelletBrand = '';
  api('/pellets').then((p) => { pelletBrand = p.current?.brand || ''; }).catch(() => {});

  // Sparkline history polling (every 15s)
  let sparkPts = [];
  let lastPrimaryTemp = null;
  let lastSetpoint = 0;
  let lastCookElapsed = 0;
  const fetchSpark = () => {
    const q = sparkMins > 0
      ? `/history?minutes=${sparkMins}`
      : `/history?from=${lastCookElapsed > 0 ? Math.max(0, Math.floor(Date.now() / 1000 - lastCookElapsed)) : 0}`;
    api(q).then((h) => {
      const primary = PF.status?.probes?.find((p) => p.role === 'Primary')?.label;
      const arr = (primary && h?.probes?.[primary]?.temp) || Object.values(h?.probes || {})[0]?.temp || [];
      sparkPts = arr.filter((v) => v != null);
      drawPitSparkline(sparkSvg, sparkPts, lastSetpoint, lastPrimaryTemp);
    }).catch(() => {});
  };
  fetchSpark();
  const sparkTimer = setInterval(() => { if (!document.hidden) fetchSpark(); }, 15000);
  let lastSparkW = 0;
  const sparkRo = new ResizeObserver(() => {
    const w = Math.round(sparkSvg.clientWidth);
    if (w > 0 && Math.abs(w - lastSparkW) > 4) {
      lastSparkW = w;
      drawPitSparkline(sparkSvg, sparkPts, lastSetpoint, lastPrimaryTemp);
    }
  });
  sparkRo.observe(sparkSvg);

  let showBatPhase = false;
  let lastStatus = null;
  const batTimer = setInterval(() => {
    if (document.hidden || !lastStatus) return;
    showBatPhase = !showBatPhase;
    renderProbeGrid(probeGrid, cards, lastStatus, showBatPhase);
  }, 2000);

  let lastFanSliderKey = '';
  let lastTicksUnit = '';

  const update = (s) => {
    if (!s) return;
    lastStatus = s;
    const primary = s.probes.find((p) => p.role === 'Primary');
    const stopped = s.mode === 'Stop';
    const u = degUnit();
    const isC = PF.units === 'C';
    const railMin = isC ? 20 : 50;
    const railMax = isC ? 300 : 550;

    if (lastTicksUnit !== u) {
      lastTicksUnit = u;
      const ticks = isC ? [50, 100, 150, 200, 250, 300] : [100, 200, 300, 400, 500];
      railTicks.replaceChildren(...ticks.map((v) => el('span', {}, `${v}`)));
    }

    const t = stopped ? 0 : primary?.valid ? primary.temp : null;
    lastPrimaryTemp = t;
    lastCookElapsed = s.cook_elapsed || 0;
    if (primary?.label) {
      pitHeadBtn.onclick = () => openProbe(primary.label);
      sparkSvg.onclick = () => openProbe(primary.label);
    }
    setText(pitLabel, (primary?.name && primary.name !== 'Pit' ? primary.name : 'PIT TEMPERATURE').toUpperCase());
    setText(pitTempNum, t == null ? '—' : fmtTemp(t));
    setText(pitTempUnit, u);
    pitTempWrap.classList.toggle('muted', stopped || t == null);

    const holdLike = s.mode === 'Hold' || s.mode === 'Relight' || (s.mode === 'Startup' && s.next_mode === 'Hold');
    const sp = holdLike && s.setpoint > 0 ? s.setpoint : 0;
    lastSetpoint = sp;

    const pmCur = PF.settings?.cycle_data?.PMode ?? 2;
    const modeRemTop = Math.max(0, Math.round(s.timers?.mode_remaining || 0));
    const fmtClk = (sec) => {
      const m = Math.floor(sec / 60), r = sec % 60;
      return `${m}:${String(r).padStart(2, '0')}`;
    };
    let mTxt = s.mode || 'Stop';
    let vTxt = '';
    let vCls = 'cg-sp-val';
    let vClick = () => holdAt(s, holdLike);
    if (s.mode === 'Hold' && s.setpoint > 0) {
      mTxt = 'Hold';
      vTxt = `${fmtTemp(s.setpoint)}`;
    } else if (s.mode === 'Smoke') {
      mTxt = 'Smoke';
      vTxt = `P-${pmCur}`;
      vCls = 'cg-sp-val plain';
      vClick = () => pmodePicker(s);
    } else if (s.mode === 'Startup' || s.mode === 'Relight') {
      mTxt = s.mode === 'Startup' && s.smart_start?.proven ? 'Start 2/2' : s.mode;
      vTxt = modeRemTop > 0 ? fmtClk(modeRemTop) : (sp > 0 ? `${fmtTemp(sp)}` : '');
      vCls = modeRemTop > 0 ? 'cg-sp-val plain' : 'cg-sp-val';
    } else if (s.mode === 'Shutdown') {
      mTxt = 'Finish';
      vTxt = modeRemTop > 0 ? fmtClk(modeRemTop) : '';
      vCls = 'cg-sp-val plain';
      vClick = null;
    } else if (s.mode === 'Prime') {
      mTxt = 'Prime';
      vTxt = modeRemTop > 0 ? fmtClk(modeRemTop) : '';
      vCls = 'cg-sp-val plain';
      vClick = null;
    } else if (s.mode === 'Error') {
      mTxt = (s.safety?.error_code || 'Error').slice(0, 10);
      vTxt = 'STOP';
      vCls = 'cg-sp-val danger';
      vClick = () => stopGrill(s);
    } else {
      mTxt = s.mode || 'Stop';
      vTxt = '';
      vCls = 'cg-sp-val';
      vClick = null;
    }
    if (s.lid_open) {
      vTxt = 'LID OPEN';
      vCls = 'cg-sp-val lid-open';
      vClick = null;
    } else if (s.lid_recovering) {
      vTxt = 'RECOVER';
      vCls = 'cg-sp-val lid-rec';
      vClick = null;
    }
    setText(modeLbl, mTxt);
    modeLbl.className = `cg-mode-top${s.mode === 'Error' ? ' danger' : ''}${vTxt ? '' : ' solo'}`;
    setText(spValBtn, vTxt);
    spValBtn.className = vCls;
    spValBtn.hidden = !vTxt;
    spValBtn.onclick = vClick;
    spValBtn.disabled = !vClick;

    const canSetRail = s.mode === 'Hold' || s.mode === 'Smoke' || s.mode === 'Startup' || s.mode === 'Relight';
    railWrap.classList.toggle('readonly', !canSetRail);
    railWrap.title = canSetRail ? 'Tap to set target temperature' : '';
    railWrap.onclick = canSetRail ? (e) => {
      const rect = railTrack.getBoundingClientRect();
      const frac = Math.max(0, Math.min(1, (e.clientX - rect.left) / Math.max(1, rect.width)));
      const rng = spRange();
      const picked = Math.min(rng.max, Math.max(rng.min, Math.round((railMin + frac * (railMax - railMin)) / 5) * 5));
      holdAt(s, holdLike, false, picked);
    } : null;

    // Keep top meta line ultra-clean
    const modeRem = Math.max(0, Math.round(s.timers?.mode_remaining || 0));
    const metaBits = [];
    if (s.lid_open) metaBits.push('Lid open');
    else if (s.mode === 'Monitor') metaBits.push('Monitor mode');
    else if (s.mode === 'Stop') metaBits.push('Ready');
    setText(pitMeta, metaBits.join(' · '));
    pitMeta.hidden = !metaBits.length;

    // Option 3 Phase Progress Footer under the trend graph:
    // Pops down for Startup/Relight countdown (+ Est. to setpoint), Shutdown countdown,
    // or whenever Hold is climbing to a new setpoint.
    const climbingToSp = holdLike && s.setpoint_eta_s > 0 && t != null && sp - t > (isC ? 3 : 5);
    if (climbingToSp) {
      if (climbTargetSp !== sp || climbStartTemp == null) { climbTargetSp = sp; climbStartTemp = t; }
    } else {
      climbTargetSp = 0; climbStartTemp = null;
    }
    const isSu = s.mode === 'Startup' || s.mode === 'Relight';
    const isSd = s.mode === 'Shutdown';
    const showPhase = isSu || isSd || (s.mode === 'Hold' && climbingToSp);
    phaseFoot.hidden = !showPhase;
    if (showPhase) {
      const etaSec = climbingToSp ? Math.max(1, Math.round(s.setpoint_eta_s)) : 0;
      const etaMin = etaSec > 0 ? Math.max(1, Math.round(etaSec / 60)) : 0;
      const etaTxt = etaSec <= 0 ? '' : etaSec < 60 ? '< 1 min' : etaMin >= 60 ? `~${Math.floor(etaMin / 60)}h ${etaMin % 60}m` : `~${etaMin} min`;
      const readyAt = etaMin > 0 ? fmtTime(Math.round(Date.now() / 60000) * 60 + etaMin * 60) : '';
      const pk = `${s.mode}|${isSu || isSd ? modeRem : 0}|${etaMin}|${sp}|${t != null ? Math.round(t / 2) : ''}`;
      if (pk !== lastPhaseKey) {
        lastPhaseKey = pk;
        phaseFoot.className = `cg-phase-foot${isSd ? ' cool' : ''}`;
        if (isSu) {
          const total = Math.max(1, s.timers?.startup_duration || 300);
          const pct = modeRem > 0 ? Math.max(4, Math.min(100, ((total - modeRem) / total) * 100)) : 100;
          const lbl = s.mode === 'Relight' ? 'Relighting' : 'Starting up';
          phaseFoot.replaceChildren(...[
            el('div', { class: 'cg-pf-left' },
              el('div', { class: 'cg-pf-status' }, lbl, modeRem > 0 ? el('span', {}, fmtDur(modeRem)) : null),
              el('div', { class: 'cg-pf-bar' }, el('i', { style: `width:${pct.toFixed(1)}%` }))),
            etaMin > 0 ? el('div', { class: 'cg-pf-right' },
              el('div', { class: 'cg-pf-kv' }, el('small', {}, `Ready ${readyAt}`), el('strong', {}, etaTxt))) : null,
          ].filter(Boolean));
        } else if (isSd) {
          const total = Math.max(1, s.timers?.shutdown_duration || 240);
          const pct = modeRem > 0 ? Math.max(4, Math.min(100, ((total - modeRem) / total) * 100)) : 100;
          phaseFoot.replaceChildren(
            el('div', { class: 'cg-pf-left' },
              el('div', { class: 'cg-pf-status' }, 'Shutting down', modeRem > 0 ? el('span', {}, fmtDur(modeRem)) : null),
              el('div', { class: 'cg-pf-bar' }, el('i', { style: `width:${pct.toFixed(1)}%` }))));
        } else {
          // Hold climbing to a new setpoint — smooth minutes-only ETA + arrival clock
          const base = climbStartTemp != null ? climbStartTemp : (isC ? 20 : 70);
          const pct = Math.max(6, Math.min(98, ((t - base) / Math.max(1, sp - base)) * 100));
          phaseFoot.replaceChildren(
            el('div', { class: 'cg-pf-left' },
              el('div', { class: 'cg-pf-status' }, `Heating to ${fmtTemp(sp)}`, el('span', {}, etaTxt)),
              el('div', { class: 'cg-pf-bar' }, el('i', { style: `width:${pct.toFixed(1)}%` }))),
            el('div', { class: 'cg-pf-right' },
              el('div', { class: 'cg-pf-kv' }, el('small', {}, 'Est. Ready'), el('strong', {}, readyAt))));
        }
      }
    } else lastPhaseKey = '';

    // Rail fill & future setpoint pin
    const toPct = (v) => Math.max(0, Math.min(100, ((v - railMin) / (railMax - railMin)) * 100));
    railFill.style.width = t == null ? '0%' : `${toPct(t).toFixed(1)}%`;
    let band = 'accent';
    if (s.mode === 'Hold' && t != null && sp > 0) {
      const e = t - sp, tight = isC ? 4 : 7, wide = isC ? 8 : 15;
      band = Math.abs(e) <= tight ? 'ok' : Math.abs(e) <= wide ? 'accent' : e < 0 ? 'cold' : 'hot';
    }
    railFill.className = `cg-rail-fill ${band}`;

    const showRailSp = sp > 0;
    const showOsc = s.mode === 'Hold' && showRailSp && !!s.pit_osc?.valid && !s.lid_open;
    railWrap.classList.toggle('has-sp', showOsc);
    railPin.hidden = !showRailSp;
    railOscLo.hidden = !showOsc;
    railOscHi.hidden = !showOsc;
    if (showRailSp) {
      const spPct = toPct(sp);
      railPin.style.left = `${spPct.toFixed(1)}%`;
      if (showOsc) {
        const mVal = Math.round(Math.max(0, Number(s.pit_osc.minus) || 0));
        const pVal = Math.round(Math.max(0, Number(s.pit_osc.plus) || 0));
        const loPct = Math.max(2, Math.min(spPct - 5, toPct(sp - mVal)));
        const hiPct = Math.min(98, Math.max(spPct + 5, toPct(sp + pVal)));
        railOscLo.style.left = `${loPct.toFixed(1)}%`;
        railOscHi.style.left = `${hiPct.toFixed(1)}%`;
        setText(railOscLoLbl, `-${mVal}`);
        setText(railOscHiLbl, `+${pVal}`);
      }
    }

    drawPitSparkline(sparkSvg, sparkPts, sp, t);

    // Equipment Telemetry Strip (Fan | Auger | Igniter | P-Mode when active | Hopper right-most)
    const mon = s.mode === 'Monitor';
    const fanOn = !!s.outputs.fan;
    const augOn = !!s.outputs.auger;
    const ignOn = !!s.outputs.igniter;
    const pm = PF.settings?.cycle_data?.PMode ?? 2;
    const showPmode = s.mode === 'Smoke';

    sFan.item.className = `cg-tstat${fanOn ? ' on ok' : ''}`;
    setText(sFan.val, fanOn ? (PF.settings?.platform?.dc_fan ? `${s.outputs.fan_pct}%` : 'ON') : 'OFF');

    sAug.item.className = `cg-tstat${augOn ? ' on info' : ''}`;
    setText(sAug.val, augOn ? 'ON' : 'OFF');

    sIgn.item.className = `cg-tstat${ignOn ? ' on' : ''}`;
    setText(sIgn.val, ignOn ? 'ON' : 'OFF');

    sPmd.item.hidden = !showPmode;
    if (showPmode) {
      sPmd.item.className = `cg-tstat interactive${s.mode === 'Smoke' ? ' on' : ''}`;
      setText(sPmd.val, s.s_plus ? `P${pm}+` : `P${pm}`);
      sPmd.item.onclick = () => pmodePicker(s);
    }

    sHop.item.hidden = !(s.hopper_pct >= 0);
    if (s.hopper_pct >= 0) {
      const pct = Math.max(0, Math.min(100, s.hopper_pct));
      const lvl = pct <= 10 ? 'crit' : pct <= 25 ? 'low' : 'ok';
      sHop.item.className = `cg-tstat hopper ${lvl}`;
      let etaTag = '';
      if (s.hopper_eta_s > 0) {
        const hrs = s.hopper_eta_s / 3600;
        etaTag = hrs >= 1 ? `~${Math.round(hrs)}h left` : `~${Math.max(1, Math.round(s.hopper_eta_s / 60))}m left`;
      }
      setText(sHop.val, `${pct}%`);
      setText(sHop.eta, etaTag);
      sHop.eta.hidden = !etaTag;
      sHop.fill.style.width = `${pct}%`;
      const etaTip = s.hopper_eta_s > 0 ? ` · est. ${fmtEta(Math.max(60, Math.round(s.hopper_eta_s / 60) * 60))} left` : '';
      sHop.item.title = `${pelletBrand ? `Hopper · ${pelletBrand}` : 'Hopper'}${etaTip}`;
    }

    // Dedicated interactive Manual Output controls ONLY in Monitor mode
    manualBox.hidden = !mon;
    if (mon) {
      const mk = `${fanOn}|${augOn}|${ignOn}|${s.outputs.fan_pct}`;
      if (mk !== lastFanSliderKey) {
        lastFanSliderKey = mk;
        const mbtn = (label, key, on) => el('button', {
          class: `cg-mbtn${on ? ' on' : ''}`, type: 'button',
          onclick: () => cmd({ cmd: 'manual', output: key, on: !on }),
        }, label);
        const kids = [
          el('div', { class: 'cg-manual-hdr' }, 'Manual Output Controls · Monitor Mode'),
        ];
        if (PF.settings?.platform?.dc_fan && fanOn) {
          const pct = el('span', { class: 'fanpct' }, `${s.outputs.fan_pct}%`);
          const sl = el('input', { type: 'range', min: 10, max: 100, step: 5, value: s.outputs.fan_pct || 100,
            oninput: (e) => (pct.textContent = `${e.target.value}%`),
            onchange: (e) => cmd({ cmd: 'manual', output: 'pwm', pct: Number(e.target.value) }) });
          kids.push(el('div', { class: 'fanrow', style: 'border-top:0;padding:2px 0' }, el('span', { class: 'muted' }, 'Fan Speed'), sl, pct));
        }
        kids.push(el('div', { class: 'cg-manual-grid' },
          mbtn(fanOn ? 'Fan On' : 'Fan', 'fan', fanOn),
          mbtn(augOn ? 'Auger On' : 'Auger', 'auger', augOn),
          mbtn(ignOn ? 'Igniter On' : 'Igniter', 'igniter', ignOn)));
        manualBox.replaceChildren(...kids);
      }
    } else lastFanSliderKey = '';

    // Active Recipe Tracker Card / Auto-Tuning Strip
    const rc = s.recipe;
    const tn = s.tuning;
    statusStrip.classList.toggle('is-recipe', !!rc?.active);
    if (rc?.active) {
      statusStrip.hidden = false;
      const stepIx = rc.step ?? 0;
      const total = Math.max(1, rc.nsteps || 1);
      const pct = Math.max(4, Math.min(100, Math.round(((stepIx + 1) / total) * 100)));
      const subParts = [];
      if (rc.waiting) {
        subParts.push(rc.needs_lid ? 'Open lid to continue' : (rc.message || 'Ready to proceed to next step'));
      } else {
        if (rc.step_mode) subParts.push(rc.step_mode === 'Hold' && s.setpoint > 0 ? `Hold ${fmtTemp(s.setpoint)}${u}` : rc.step_mode);
        if (rc.clock_s > 0) subParts.push(`${fmtDur(rc.clock_s)} left`);
        else if (rc.step_mode === 'Hold' && rc.at_temp === false) subParts.push('Heating to setpoint');
      }
      const backBtn = el('button', {
        type: 'button', class: 'cg-rc-btn', disabled: stepIx === 0,
        onclick: async () => {
          if (await confirmDialog('Previous Step?', `Restart step ${stepIx}?`, 'Back')) cmd({ cmd: 'recipe', op: 'back' });
        },
      }, lucide('chevron-left', 'ic'), el('span', {}, 'Back'));
      const isStartupStep = !rc.waiting && (rc.step_mode === 'Startup' || s.mode === 'Startup' || s.mode === 'Relight');
      const nextBtn = el('button', {
        type: 'button',
        class: `cg-rc-btn${rc.waiting ? ' primary' : ''}`,
        onclick: async () => {
          if (rc.waiting) {
            if (rc.needs_lid) { toast('Open Lid to Continue'); return; }
            if (await confirmDialog('Continue Recipe?', rc.message || 'Proceed to next step.', 'Continue')) cmd({ cmd: 'recipe', op: 'next' });
          } else if (isStartupStep && !canSkipStartup(s)) {
            if (await confirmDialog('Skip Startup?', 'Grill is not at operating temperature. Confirm skip startup?', 'Skip Startup', true)) {
              cmd({ cmd: 'recipe', op: 'skip' });
            }
          } else if (await confirmDialog('Skip Step?', `End step ${stepIx + 1} and move to step ${stepIx + 2}?`, 'Skip')) {
            cmd({ cmd: 'recipe', op: 'skip' });
          }
        },
      }, el('span', {}, rc.waiting ? 'Continue' : 'Skip Step'), lucide('chevron-right', 'ic'));
      const stopBtn = el('button', {
        type: 'button', class: 'cg-rc-btn danger icon-only', 'aria-label': 'Stop Recipe', title: 'Stop Recipe',
        onclick: async () => {
          if (await confirmDialog('Stop Recipe?', `End "${rc.name || 'Recipe'}"? The grill will keep its current mode.`, 'Stop', true)) {
            cmd({ cmd: 'recipe', op: 'stop' });
          }
        },
      }, lucide('x', 'ic'));
      statusStrip.replaceChildren(
        el('div', { class: 'cg-rc-head' },
          el('div', { class: 'cg-rc-title' }, lucide('book-open', 'ic'), el('span', {}, rc.name || 'Active Recipe')),
          el('span', { class: 'cg-rc-pill' }, `Step ${stepIx + 1} of ${total}`)),
        el('div', { class: 'cg-rc-prog' }, el('div', { class: 'cg-rc-fill', style: `width:${pct}%` })),
        subParts.length ? el('div', { class: `cg-rc-msg${rc.waiting ? ' waiting' : ''}` }, subParts.join(' · ')) : null,
        el('div', { class: 'cg-rc-actions' }, backBtn, nextBtn, stopBtn));
    } else if (tn?.running) {
      statusStrip.hidden = false;
      const [phase, det] = tuneLive(tn);
      statusStrip.replaceChildren(
        el('div', { class: 'cg-st-l' }, lucide('activity', 'ic'), el('span', {}, phase || 'Auto Tuning')),
        el('span', { class: 'muted' }, det || `${tn.setpoint}${u} · ${tn.step}/${tn.steps}`));
    } else {
      statusStrip.hidden = true;
    }

    // Food Probes & Ambient Probes Grids (separate sections on Home)
    renderProbeGrid(probeGrid, cards, s, showBatPhase);
    renderAmbientGrid(ambGrid, ambCards, s, showBatPhase);
    probesHdr.hidden = probeGrid.hidden;
    ambHdr.hidden = ambGrid.hidden;
    probesPanel.hidden = probeGrid.hidden && ambGrid.hidden;

    // Pinned Bottom Mode Control Bar with instant optimistic thumb glide + cross-family shift-left
    modeDock.update(s);
  };

  update(PF.status);
  const offStatus = onStatus(update);
  return () => {
    offStatus();
    clearInterval(sparkTimer);
    clearInterval(batTimer);
    sparkRo.disconnect();
    modeDock.destroy();
  };
}

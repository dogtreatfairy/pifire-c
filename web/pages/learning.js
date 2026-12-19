import { PF, el, api, patchSettings, toast, onStatus, confirmDialog, numberDialog, dialog, degUnit, fmtDur, tuneLive, actionBtn, dataTable, transferRow, pushScreen, itemRow, iconBtn, addRow, screenActions } from '../app.js';
import { icon as lucide, MODE_ICON } from '../icons.js';

const PHASE_TEXT = {
  starting: 'Starting',
  settling: 'Settling',
  testing: 'Measuring',
  verifying: 'Verifying',
  next: 'Next Set Point',
  finishing: 'Shutting Down',
};

// The nine temperatures the single-temperature picker offers, in the user's units.
const PRESETS_F = [180, 200, 225, 250, 275, 300, 350, 400, 450];
const PRESETS_C = [80, 95, 105, 120, 135, 150, 175, 205, 230];

/* The page this fills is a short list of sections, so the parts are handed to whoever is laying it
   out rather than appended in one stream: `slots.tuning` gets everything about measuring the grill,
   `slots.learning` everything about what it works out for itself, and `slots.note` the one line
   saying which tuning is in force. Without slots they all go into the view in that order. */
export function renderLearning(view, slots = {}) {
  const tuneWrap = el('div', { class: 'cg-tune-wrap' });
  const ffCard = el('div', { class: 'card' });
  const warmupCard = el('div', { class: 'card' });
  const carryCard = el('div', { class: 'card' });
  const recent = el('div', { class: 'list' });
  const note = el('div', { class: 'card', id: 'learned-note' }, el('div', { class: 'muted' }, 'Loading…'));
  const tuningInto = slots.tuning || view;
  const learningInto = slots.learning || view;
  if (slots.note) slots.note.append(note);
  else view.append(el('h2', {}, 'Tuning in Use'), note);
  if (!slots.tuning) tuningInto.append(el('h2', {}, 'Autotune'));
  tuningInto.append(tuneWrap);
  if (!slots.learning) learningInto.append(el('h2', {}, 'Feed-Forward Model'));
  learningInto.append(ffCard,
    el('h3', { class: 'subhead' }, 'Warm-Up & Climb History'), warmupCard,
    el('h3', { class: 'subhead' }, 'Food Probe Carryover'), carryCard,
    el('h3', { class: 'subhead' }, 'Recent Observations'), el('div', { class: 'card' }, recent));

  let data = null;
  let tune = null;
  let pick = PF.units === 'C' ? 105 : 225;             // the single temperature to tune

  async function load() {
    [data, tune] = await Promise.all([api('/learning'), api('/tune')]);
    render();
  }

  // The run moves through phases over hours, so poll it faster than the rest of the page.
  /* Rebuilding the section is for when the run has changed -- a phase, a step, a new anchor --
     not for every poll. The elapsed time is the one thing that moves between polls, and it is
     one span. Replacing the whole rail, table and rows every few seconds (and, before this,
     every status message) was what froze the page on a phone: the elements under a thumb were
     being torn down and rebuilt faster than a tap could land on them. */
  /* The row in hand says what it is doing and what its number is an estimate of, because "3:40"
     with nothing beside it was being read as time-to-finish when it was time-to-settle. Reaching
     the set point is estimated from the pit's climb; settling and verifying are clocks; measuring
     has no honest estimate and is counted in crossings instead. */
  const liveText = () => {
    const [phase, detail] = tuneLive(tune);
    return phase ? `${phase}${detail ? ` · ${detail}` : ''}` : '';
  };
  const SRC = { tuned: 'Autotune', learned: 'Learning', typed: 'Typed' };
  let tuneKey = '';
  async function loadTune() {
    tune = await api('/tune');
    const { elapsed_s, eta, crossings, ...rest } = tune;
    const key = JSON.stringify(rest);
    if (key !== tuneKey) { tuneKey = key; renderTune(); }
    else updateLive();
  }
  /* the words that move without the page being rebuilt */
  function updateLive() {
    if (tune?.running) {
      const st = tuneWrap.querySelector('.rr-state.rr-live');
      if (st) st.textContent = liveText();
    }
    const s = PF.status;
    const t = s?.controller?.tuning;
    if (t) {
      note.replaceChildren(
        el('h3', { class: 'subhead' }, 'Tuning In Use'),
        el('div', { class: 'kv' },
          el('div', {}, 'Proportional Band'), el('div', {}, `${t.PB}${degUnit()}`),
          el('div', {}, 'Integral Time'), el('div', {}, `${t.Ti} s`),
          el('div', {}, 'Derivative Time'), el('div', {}, `${t.Td} s`),
          el('div', {}, 'From'), el('div', {}, SRC[t.src] || t.src)),
        el('p', { class: 'help' },
          s?.mode === 'Hold' ? `Active · Hold ${s.setpoint}${degUnit()}` : 'Applies at next Hold.'));
    }
    const now = ffCard.querySelector('.ff-now');
    if (now) now.textContent = s?.mode === 'Hold' ? `Now: ff ${(s.cycle.u_ff * 100).toFixed(0)}% \u00b7 applied ${(s.cycle.u_applied * 100).toFixed(0)}%` : '';
  }

  async function start(body, label) {
    /* Erasing gets the red button, because it is the one that cannot be undone. */
    if (!await confirmDialog(label.title, label.text, label.danger ? 'Erase & Start' : 'Start', !!label.danger)) return;
    try { await api('/tune/start', { body }); toast('Tuning started'); } catch (e) { toast(e.message, true); }
    loadTune();
  }

  /* The numbers behind one measured temperature, for when you do want them. */
  const anchorSheet = (a) => dialog((close) => el('div', { class: 'sheet' },
    el('div', { class: 'sheet-head' },
      el('div', {}, el('h3', {}, `${a.setpoint}${degUnit()}`),
        el('div', { class: 'help' }, `${a.runs || 1} run${(a.runs || 1) === 1 ? '' : 's'}`)),
      a.ambient != null ? el('div', { class: 'sheet-now' }, `${a.ambient}${degUnit()}`, el('small', {}, 'ambient')) : null),
    el('div', { class: 'sheet-body' },
      el('h2', {}, 'Tuning'),
      el('div', { class: 'kv' },
        el('div', {}, 'Proportional Band'), el('div', {}, `${a.PB}${degUnit()}`),
        el('div', {}, 'Integral Time'), el('div', {}, `${a.Ti} s`),
        el('div', {}, 'Derivative Time'), el('div', {}, `${a.Td} s`)),
      el('h2', {}, 'Measurement'),
      el('div', { class: 'kv' },
        el('div', {}, 'Ultimate Gain'), el('div', {}, a.Ku ? a.Ku.toFixed(4) : '\u2014'),
        el('div', {}, 'Period'), el('div', {}, a.Pu ? `${Math.round(a.Pu)} s` : '\u2014'),
        el('div', {}, 'Wind'), el('div', {}, a.wind_kmh ? `${a.wind_kmh} km/h` : '\u2014')),
      a.K ? el('h2', {}, 'Grill Model') : null,
      a.K ? el('div', { class: 'kv' },
        el('div', {}, 'Gain'), el('div', {}, `${a.K}${degUnit()} / full feed`),
        el('div', {}, 'Time Constant'), el('div', {}, `${a.tau} s`),
        el('div', {}, 'Dead Time'), el('div', {}, `${a.theta} s`)) : null,
      a.K ? el('div', { class: 'help' }, 'Used for dead-time prediction.') : null),
    /* Remove lives here, on the entry's own sheet, with a confirmation -- the way a recipe or a
       rule is deleted from inside its editor -- so one duplicate or one bad run can be pruned
       without clearing the library. Dismissive and destructive on the left, as everywhere. */
    el('div', { class: 'form-actions' },
      iconBtn('trash-2', `Remove ${a.setpoint}${degUnit()} Measurement`, { class: 'danger', onclick: async () => {
        if (!await confirmDialog(`Remove ${a.setpoint}${degUnit()}?`, 'Other measurements are kept. Falls back to typed values when none remain.', 'Remove', true)) return;
        try { await api('/tune/remove', { body: { setpoint: a.setpoint } }); close(); toast(`Removed ${a.setpoint}${degUnit()}`); loadTune(); } catch (e) { toast(e.message, true); }
      } }),
      el('button', { class: 'btn ghost', type: 'button', onclick: async () => {
        const line = `${a.setpoint}${degUnit()}: PB ${a.PB}${degUnit()}, Ti ${a.Ti} s, Td ${a.Td} s`;
        try { await navigator.clipboard.writeText(line); toast('Copied'); } catch { toast(line); }
      } }, 'Copy'),
      actionBtn('cancel', 'Close', { size: '', onclick: () => close() }))));

  /* The profile's set points, edited like a recipe's steps: one row each, tap to change the
     temperature, remove with the mark, add another at the foot, back to the standard two in one
     tap. Saved in order, lowest first, which is the order the run walks them. */
  const STANDARD_F = [250, 350], STANDARD_C = [120, 175];
  function editProfile() {
    const units = PF.units === 'C' ? PRESETS_C : PRESETS_F;
    let pts = [...(tune?.profile || [])];
    return pushScreen((close) => {
      const wrap = el('div', { class: 'sheet' });
      const body = el('div');
      let ready = false;
      const touched = () => { if (ready) wrap.dispatchEvent(new CustomEvent('pf-dirty', { bubbles: true })); };
      const draw = () => {
        body.innerHTML = '';
        const list = el('div', { class: 'ios-list' });
        pts.forEach((v, i) => list.append(itemRow({
          icon: MODE_ICON.Hold, color: '#30d158', title: `Hold ${v}${degUnit()}`, meta: 'Settle, measure, verify',
          onclick: async () => { const nv = await numberDialog('Hold at', v, { min: units[0], max: units[8], step: 5, presets: units }); if (nv != null) { pts[i] = nv; touched(); draw(); } },
          actions: [iconBtn('trash-2', 'Remove', { class: 'danger', onclick: (e) => { e.stopPropagation(); pts.splice(i, 1); touched(); draw(); } })],
        })));
        if (!pts.length) list.append(el('p', { class: 'help', style: 'padding:var(--sp-3)' }, 'No set points. Add at least one.'));
        list.append(addRow('Add Set Point', async () => {
          const nv = await numberDialog('Hold at', pts.length ? Math.min(units[8], pts[pts.length - 1] + (PF.units === 'C' ? 50 : 100)) : units[3], { min: units[0], max: units[8], step: 5, presets: units });
          if (nv != null) { pts.push(nv); touched(); draw(); }
        }));
        body.append(el('p', { class: 'help', style: 'padding:6px 0' }, 'Two holds 100\u00b0 apart measure gain directly. More holds widen the range, ~1 h each.'),
          list,
          el('button', { class: 'btn ghost block', type: 'button', style: 'margin-top:var(--sp-3)', onclick: () => { pts = [...(PF.units === 'C' ? STANDARD_C : STANDARD_F)]; touched(); draw(); } }, 'Reset to Default'));
      };
      draw();
      wrap.append(el('div', { class: 'sheet-body' }, body),
        screenActions({
          onCancel: () => close(undefined),
          onSave: async () => {
            const clean = [...new Set(pts.map((v) => Math.round(v)))].filter((v) => v > 0).sort((a, b) => a - b);
            if (!clean.length) { toast('Set Point Required', true); return; }
            try { await patchSettings('learning', { tune_setpoints: clean }); toast('Saved'); close(clean); loadTune(); }
            catch (e) { toast(e.message, true); }
          },
          dirty: false,
        }));
      setTimeout(() => { ready = true; }, 0);
      return wrap;
    }, { title: 'Tuning Profile', back: 'Back' });
  }

  function renderTune() {
    if (!tune) return;
    const s = PF.status;
    tuneWrap.innerHTML = '';

    const running = !!tune.running;
    const pts = running ? (tune.setpoints || []) : (tune.profile || []);
    const anchors = tune.anchors || [];
    const busy = s && s.mode !== 'Stop' && s.mode !== 'Monitor';
    const units = PF.units === 'C' ? PRESETS_C : PRESETS_F;

    /* ---- Section 1: Modernized Tuning Timeline Card ---- */
    const rows = [{ ic: MODE_ICON.Startup, title: 'Startup', sub: 'Ignite & stabilize', kind: 'start' }];
    pts.forEach((v, i) => {
      rows.push({ ic: MODE_ICON.Hold, title: `Hold ${v}${degUnit()}`, sub: 'Settle, oscillate & fit', kind: 'measure', i });
      rows.push({ ic: 'circle-check', title: `Verify ${v}${degUnit()}`, sub: 'Confirm hold accuracy', kind: 'verify', i });
    });
    rows.push({ ic: MODE_ICON.Shutdown, title: 'Shutdown', sub: 'Cool down fire pot', kind: 'end' });

    let cur = -1;
    if (running) {
      const step = Math.max(0, (tune.step || 1) - 1);
      cur = tune.phase === 'starting' ? 0
        : tune.phase === 'finishing' ? rows.length - 1
        : tune.phase === 'verifying' ? 1 + step * 2 + 1
        : 1 + step * 2;
    }
    const skips = tune.skip_verify || [];
    const rail = el('div', { class: 'run-rail' });
    rows.forEach((r, i) => {
      const state = !running ? 'rr-plan' : i < cur ? 'rr-done' : i === cur ? 'rr-now' : 'rr-todo';
      const skipped = r.kind === 'verify' && skips[r.i];
      const textWrap = el('div', { class: 'rr-body' },
        el('div', { class: 'rr-title' }, r.title),
        el('div', { class: 'rr-sub' }, skipped ? 'Skipped' : r.sub));
      const right = el('div', { class: 'rr-acts' });
      if (state === 'rr-now') {
        const lt = liveText();
        if (lt) right.append(el('span', { class: 'rr-pill rr-state rr-live' }, lt));
      }
      if (running && r.kind === 'verify' && state !== 'rr-done') {
        right.append(iconBtn('chevrons-right', skipped ? 'Run Verification' : 'Skip Verification', {
          class: skipped ? 'on' : '',
          onclick: async () => {
            if (!skipped && state === 'rr-now' && !await confirmDialog(`Skip Verification at ${pts[r.i]}${degUnit()}?`, 'Measured tune is kept.', 'Skip')) return;
            try { await api('/tune/skip_verify', { body: { step: r.i, skip: !skipped } }); loadTune(); } catch (e) { toast(e.message, true); }
          } }));
      }
      rail.append(el('div', { class: `rr-step ${state}${skipped ? ' rr-skip' : ''}` },
        el('span', { class: 'rr-glyph' }, lucide(state === 'rr-done' ? 'check' : skipped ? 'chevrons-right' : r.ic)),
        textWrap, right));
    });

    const tlCard = el('div', { class: 'cg-tl-card' },
      el('div', { class: 'cg-tl-hdr' },
        el('span', { class: 'cg-tl-kicker' }, 'TUNING TIMELINE'),
        el('span', { class: `cg-tl-badge${running ? ' live' : ''}` },
          running ? 'Running' : `${pts.length} temp${pts.length === 1 ? '' : 's'} · ~${pts.length}h`)),
      rail);

    if (running) {
      tlCard.append(el('div', { class: 'form-actions' }, el('button', {
        class: 'btn danger block', type: 'button',
        onclick: async () => { if (await confirmDialog('Stop Tuning?', 'Grill shuts down. Completed measurements are kept.', 'Stop', true)) { await api('/tune/stop', { body: {} }); loadTune(); } },
      }, 'Stop Tuning')));
    } else {
      if (tune.phase === 'done' || tune.phase === 'failed') {
        tlCard.append(el('div', { class: `notice${tune.phase === 'failed' ? ' warn' : ''}`, style: 'margin:10px 0 0' },
          tune.phase === 'done' ? `Last run complete: ${tune.measured} temperature${tune.measured === 1 ? '' : 's'} measured.` : `Last run stopped: ${tune.message}`));
      }
      const have = anchors.length > 0;
      const listStr = pts.map((v) => `${v}${degUnit()}`).join(' · ');
      const runProfile = () => dialog((close) => {
        let scratch = false;
        const sw = el('label', { class: 'toggle' },
          el('div', {}, el('div', {}, 'Erase Library First'), el('div', { class: 'help' }, 'For a changed grill. No undo.')),
          el('span', { class: 'switch' }, el('input', { type: 'checkbox', onchange: (e) => { scratch = e.target.checked; } }), el('span')));
        return el('div', {},
          el('h3', {}, have ? 'Run Tuning Profile?' : 'Start Tune?'),
          el('p', { class: 'muted' }, `${listStr}. Auto start; settle, measure and verify at each temperature; auto shutdown. ~1 h per temperature. Grill must be empty.`),
          have ? sw : null,
          el('div', { class: 'btnrow' },
            el('button', { class: 'btn ghost', type: 'button', onclick: () => close() }, 'Cancel'),
            el('button', { class: `btn ${scratch ? 'danger' : 'primary'}`, type: 'button', onclick: async () => {
              close();
              try { await api('/tune/start', { body: { full_profile: true, from_scratch: scratch } }); toast('Tuning started'); } catch (e) { toast(e.message, true); }
              loadTune();
            } }, 'Run')));
      });
      tlCard.append(el('div', { class: 'form-actions' },
        el('button', { class: 'btn ghost', type: 'button', onclick: editProfile }, lucide('pencil', 'ic btn-ic'), el('span', {}, 'Edit Profile')),
        el('button', { class: 'btn primary', type: 'button', style: 'flex:1', disabled: busy, onclick: runProfile },
          lucide('play', 'ic btn-ic'), el('span', {}, busy ? 'Stop Grill First' : 'Run Profile'))));
    }
    tuneWrap.append(tlCard);

    /* ---- Section 2: Measured Library (clean iOS list rows) ---- */
    tuneWrap.append(el('h3', { class: 'subhead' }, 'Measured Library'));
    if (anchors.length) {
      const libList = el('div', { class: 'ios-list' });
      for (const a of anchors) {
        const meta = [`${a.runs || 1} run${(a.runs || 1) === 1 ? '' : 's'}`, a.ambient != null ? `${a.ambient}${degUnit()} ambient` : null, a.wind_kmh ? `${a.wind_kmh} km/h` : null].filter(Boolean).join(' · ');
        libList.append(itemRow({
          icon: MODE_ICON.Hold, color: '#30d158',
          title: `${a.setpoint}${degUnit()}`,
          meta,
          value: `PB ${a.PB}${degUnit()}`,
          onclick: () => anchorSheet(a),
        }));
      }
      const lo = anchors[0].setpoint, hi = anchors[anchors.length - 1].setpoint;
      tuneWrap.append(libList,
        el('p', { class: 'help', style: 'padding:6px 4px 0' }, anchors.length > 1
          ? `Covers ${lo}–${hi}${degUnit()}; interpolated between, flat outside.`
          : 'Single measurement applied across all temperatures.'),
        transferRow({
          what: 'the tuning library', filename: 'pifire-tuning',
          fetchDoc: () => api('/tune/export'),
          confirmText: 'Replaces all measurements.',
          importDoc: async (doc) => { const r = await api('/tune/import', { body: doc }); toast(`Imported ${r.restored} set point${r.restored === 1 ? '' : 's'}`); renderTune(); },
        }));
    } else {
      tuneWrap.append(el('div', { class: 'cg-tl-empty' }, 'No measured temperatures yet. Run a profile or tune one temperature below.'));
    }

    /* ---- Section 3: Quick Tools ---- */
    tuneWrap.append(el('h3', { class: 'subhead' }, 'Tools'));
    const list = el('div', { class: 'ios-list' });
    list.append(itemRow({
      icon: MODE_ICON.Hold, color: '#ff7a00', title: 'Tune One Temperature', meta: busy ? 'Stop the grill first' : 'Add or refine a single set point',
      value: `${pick}${degUnit()}`,
      onclick: async () => {
        if (busy) { toast('Stop the grill first', true); return; }
        const v = await numberDialog('Tune at', pick, { min: units[0], max: units[8], step: 5, presets: units });
        if (v == null) return;
        pick = v; renderTune();
        start({ setpoints: [pick], full_profile: false }, { title: `Tune at ${pick}${degUnit()}?`, text: 'Auto start and shutdown. Grill must be empty.' });
      },
    }));
    if (tune.plant) {
      list.append(itemRow({
        icon: 'activity', color: '#0a84ff', title: 'Grill Model', meta: `Gain ${tune.plant.K}${degUnit()} · τ ${tune.plant.tau} s`,
        value: `θ ${tune.plant.theta} s`,
        onclick: () => dialog((close) => el('div', { class: 'sheet' },
          el('div', { class: 'sheet-head' }, el('h3', {}, 'Grill Model')),
          el('div', { class: 'sheet-body' },
            el('div', { class: 'kv' },
              el('div', {}, 'Gain'), el('div', {}, `${tune.plant.K}${degUnit()} per unit of feed`),
              el('div', {}, 'Time Constant'), el('div', {}, `${tune.plant.tau} s`),
              el('div', {}, 'Dead Time'), el('div', {}, `${tune.plant.theta} s`)),
            el('p', { class: 'help' }, 'Fitted from each startup rise. Used for dead-time prediction.')),
          el('div', { class: 'form-actions' }, actionBtn('cancel', 'Close', { size: '', onclick: () => close() })))),
      }));
    }
    tuneWrap.append(list);

    if (anchors.length || tune.plant) {
      tuneWrap.append(el('div', { style: 'margin-top:12px;text-align:center' }, el('button', {
        type: 'button',
        style: 'background:none;border:0;color:var(--danger-ink);font:inherit;font-size:12.5px;font-weight:600;padding:8px 12px;cursor:pointer',
        onclick: async () => {
          if (!await confirmDialog('Clear Measured Tuning?',
            'Deletes the library, last autotune and grill model. Reverts to typed values. No undo.', 'Clear', true)) return;
          try { await api('/tune/clear', { body: {} }); toast('Revert to Typed Values'); setTimeout(() => load().catch(() => {}), 400); }
          catch (e) { toast(e.message, true); }
        },
      }, 'Clear Measured Tuning')));
    }
  }

  function render() {
    tuneKey = '';
    renderTune();
    if (!data) return;
    const s = PF.status;
    const f = data.feedforward;
    ffCard.innerHTML = '';
    ffCard.append(...[
      // The switch lives in the Learning section above, once. This card only reports what it found.
      data.enabled ? null : el('div', { class: 'notice warn' }, 'Learning off. Not updating.'),
      el('p', { class: 'help' }, `feed = ${f.a.toFixed(3)} + ${f.b_per_degC.toFixed(4)} × (set point − ambient °C) · ${f.observations} obs${f.observations ? ` · rms ${f.rms.toFixed(3)}` : ' · prior'}`),
      el('div', { class: 'kv' }, ...f.examples.flatMap((e) => [el('div', {}, `Hold ${e.setpoint}${degUnit()} at ${f.example_ambient}${degUnit()} ambient`), el('div', {}, `${(e.u * 100).toFixed(0)}% feed`)])),
      el('p', { class: 'help ff-now' }, s?.mode === 'Hold' ? `Now: ff ${(s.cycle.u_ff * 100).toFixed(0)}% · applied ${(s.cycle.u_applied * 100).toFixed(0)}%` : ''),
      // Clearing what the grill taught itself belongs here, with the rest of the learning. The
      // other clearing -- throwing the measurements away and going back to the typed values -- sits
      // under Auto Tuning, beside the library it removes.
      el('div', { class: 'form-actions' },
        actionBtn('delete', 'Clear Learning', { onclick: async () => { if (await confirmDialog('Clear Learning?', 'Clears observations and controller corrections. Measured tuning is kept.', 'Clear', true)) { await api('/learning/forget', { body: {} }); load(); } } })),
      transferRow({
        what: 'grill & food learning history',
        filename: 'pifire-learning',
        fetchDoc: () => api('/learning/export'),
        importDoc: async (doc) => {
          const r = await api('/learning/import', { body: doc });
          toast(`Imported ${r.grill_imported || 0} grill & ${r.food_imported || 0} food records`);
          load();
        },
        confirmText: 'Restores grill learning (feed-forward, startups, climbs, tuning) and food learning history from this file.',
      })].filter(Boolean));

    /* What governs the set point right now, sent with every status rather than left over from the
       last cycle the controller ran: between cooks the controller's own note is whatever was in
       force during the last one, which straight after a tuning run is the one moment it is
       certainly wrong. Where it came from is said in words, because "which of these three numbers
       am I actually running" is the whole question this card exists to answer. */
    const t = s?.controller?.tuning;
    if (t) {
      note.replaceChildren(
        el('h3', { class: 'subhead' }, 'Tuning In Use'),
        el('div', { class: 'kv' },
          el('div', {}, 'Proportional Band'), el('div', {}, `${t.PB}${degUnit()}`),
          el('div', {}, 'Integral Time'), el('div', {}, `${t.Ti} s`),
          el('div', {}, 'Derivative Time'), el('div', {}, `${t.Td} s`),
          el('div', {}, 'From'), el('div', {}, SRC[t.src] || t.src)),
        el('p', { class: 'help' },
          s?.mode === 'Hold' ? `Active · Hold ${s.setpoint}${degUnit()}` : 'Applies at next Hold.'));
    }

    warmupCard.innerHTML = '';
    const suList = data.startups || [];
    const clList = (data.climbs || []).filter((c) => !c.legacy_startup);
    const avgSu = suList.length ? Math.round(suList.reduce((a, b) => a + b.dur_s, 0) / suList.length / 60) : 0;
    const warmBits = [];
    if (suList.length) {
      warmBits.push(el('p', { class: 'help' }, `Learned startup: ~${Math.max(1, avgSu)} min avg across ${suList.length} start${suList.length === 1 ? '' : 's'}.`));
      const ul = el('div', { class: 'list' });
      for (const su of suList.slice(0, 6)) {
        const mins = Math.max(1, Math.round(su.dur_s / 60));
        ul.append(el('div', { class: 'item', style: 'display:flex;justify-content:space-between;align-items:center;gap:8px' },
          el('div', {},
            el('div', {}, `Startup ~${mins} min · from ${su.from}${degUnit()} (ambient ${su.ambient}${degUnit()})`),
            el('div', { class: 'meta' }, su.ts ? new Date(su.ts * 1000).toLocaleString() : '')),
          iconBtn('trash-2', 'Remove startup outlier', { class: 'danger', onclick: async () => {
            if (!await confirmDialog('Remove Startup Entry?', 'Removes this outlier from startup time predictions.', 'Remove', true)) return;
            try { await api('/learning/remove', { body: { kind: 'startup', index: su.index } }); toast('Removed'); load(); } catch (e) { toast(e.message, true); }
          } })));
      }
      warmBits.push(ul);
    }
    if (clList.length) {
      warmBits.push(el('p', { class: 'help', style: suList.length ? 'margin-top:10px' : '' }, `Recorded Hold climbs (${clList.length}):`));
      const ul = el('div', { class: 'list' });
      for (const cl of clList.slice(0, 8)) {
        const mins = Math.max(1, Math.round(cl.dur_s / 60));
        ul.append(el('div', { class: 'item', style: 'display:flex;justify-content:space-between;align-items:center;gap:8px' },
          el('div', {},
            el('div', {}, `${cl.from}${degUnit()} → ${cl.to}${degUnit()} in ~${mins} min · ambient ${cl.ambient}${degUnit()}`),
            el('div', { class: 'meta' }, cl.ts ? new Date(cl.ts * 1000).toLocaleString() : '')),
          iconBtn('trash-2', 'Remove climb outlier', { class: 'danger', onclick: async () => {
            if (!await confirmDialog('Remove Climb Entry?', 'Removes this outlier from climb ETA predictions.', 'Remove', true)) return;
            try { await api('/learning/remove', { body: { kind: 'climb', index: cl.index } }); toast('Removed'); load(); } catch (e) { toast(e.message, true); }
          } })));
      }
      warmBits.push(ul);
    }
    if (!warmBits.length) warmBits.push(el('div', { class: 'muted' }, 'Recorded automatically after each Startup and Hold climb.'));
    warmupCard.append(...warmBits);

    carryCard.innerHTML = '';
    const carryList = data.carryover || [];
    if (carryList.length) {
      const ul = el('div', { class: 'list' });
      for (const c of carryList) {
        const label = String(c.scope || 'Custom').replace(/:/g, ' · ');
        const pct = Math.round((c.k - 1) * 100);
        const adj = pct === 0 ? 'On model (×1.00)' : `${pct > 0 ? '+' : ''}${pct}% (×${Number(c.k).toFixed(2)})`;
        ul.append(el('div', { class: 'item', style: 'display:flex;justify-content:space-between;align-items:center;gap:8px' },
          el('div', {},
            el('div', {}, label),
            el('div', { class: 'meta' }, `${c.rests} recorded rest${c.rests === 1 ? '' : 's'}`)),
          el('div', { style: 'font-weight:600;color:var(--accent-ink)' }, adj)));
      }
      carryCard.append(
        el('p', { class: 'help' }, 'Refines the 1D heat-transfer carryover model by meat, cut thickness class, and heat regime.'),
        ul);
    } else {
      carryCard.append(el('div', { class: 'muted' }, 'Calibrated automatically from resting peak temperatures after food comes off the heat.'));
    }

    recent.innerHTML = '';
    for (const o of data.recent) recent.append(el('div', { class: 'item' }, el('div', {}, el('div', {}, `Hold ${o.setpoint}${degUnit()} · ambient ${o.ambient}${degUnit()} · feed ${(o.u * 100).toFixed(0)}%`), el('div', { class: 'meta' }, `${o.controller} · ${new Date(o.ts * 1000).toLocaleString()}`))));
    if (!data.recent.length) recent.append(el('div', { class: 'muted' }, 'Recorded after several minutes of steady Hold.'));
  }

  load().catch((e) => toast(e.message, true));
  const off = onStatus(() => updateLive());
  const t = setInterval(load, 30000);
  const tt = setInterval(() => loadTune().catch(() => {}), 5000);
  return () => { off(); clearInterval(t); clearInterval(tt); };
}

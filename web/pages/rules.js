import { PF, el, api, patchSettings, transferActions, actionBar, toast, confirmDialog, dialog, pushScreen, degUnit, actionBtn, screenActions, iconBtn, segmented, selectBox } from '../app.js';
import { icon as lucide } from '../icons.js';
import { titleCase, describeNode, catalogue, cat, domainOf, hoistFor, fmtSecs } from '../conditions.js';

// Conditional Notifications: unified timeline & recursive Home Assistant-style condition builder
// matching the Library / Recipe design language (AND / OR first, uniform .ha-card at every depth,
// relative Pit Temperature +/- from Current Setpoint, per-condition "For at least" duration, and
// automatic rearming on setpoint change).

const LEVELS = [['info', 'Info'], ['normal', 'Normal'], ['high', 'High'], ['critical', 'Critical']];
const RANK = { critical: 0, high: 1, normal: 2, info: 3 };
const byUrgencyThenName = (a, b) => (RANK[a.level] ?? 2) - (RANK[b.level] ?? 2) ||
  String(a.name || a.id).localeCompare(String(b.name || b.id), undefined, { sensitivity: 'base', numeric: true });
const SINKS = [['app', 'In App'], ['webpush', 'This Device'], ['pushover', 'Pushover'], ['ntfy', 'ntfy']];
const ROLES = [['any', 'Any Probe'], ['Food', 'Food Probes'], ['Primary', 'Pit Probe'], ['Aux', 'Aux Probes']];
const LINKS = [['any', 'Wired & Bluetooth'], ['bluetooth', 'Bluetooth Only'], ['wired', 'Wired Only']];
const MODES = ['Startup', 'Smoke', 'Hold', 'Shutdown', 'Monitor', 'Stop', 'Error'];

/* Shared clipboard for Cut / Copy / Paste across notification conditions */
let ruleClip = null;
const clipCopy = (n) => { ruleClip = structuredClone(n); };
const clipPaste = () => (ruleClip ? structuredClone(ruleClip) : null);

function isGroup(n) {
  return !!n && (n.op === 'all' || n.op === 'any') && Array.isArray(n.conditions);
}

function fmtFor(s) {
  const n = Math.round(Number(s) || 0);
  if (n <= 0) return '';
  if (n % 60 === 0) return `for ${n / 60} min`;
  return `for ${fmtSecs(n)}`;
}

function condCardTitle(c, domain) {
  const u = degUnit();
  if (isGroup(c)) {
    const cnt = c.conditions.length;
    return c.op === 'any'
      ? `If any of ${cnt} condition${cnt === 1 ? '' : 's'} match`
      : `If ${cnt} condition${cnt === 1 ? '' : 's'} match`;
  }
  const ent = c.entity || domain || 'grill';
  const tr = c.trait || '';
  const hold = c.for_s > 0 ? ` · ${fmtFor(c.for_s)}` : '';
  if (ent === 'grill' && tr === 'within') {
    return `Pit within ±${c.value ?? 10}${u} of setpoint${hold}`;
  }
  if (ent === 'grill' && tr === 'over') {
    const v = Number(c.value ?? 0);
    if (c.op === '<=' || c.op === '<') return `Pit ${Math.abs(v)}${u} below setpoint${hold}`;
    return `Pit ${Math.abs(v)}${u} above setpoint${hold}`;
  }
  if (ent === 'grill' && tr === 'temp') {
    return `Pit temp ${c.op || '>='} ${c.value ?? 225}${u}${hold}`;
  }
  if (ent === 'grill' && tr === 'mode') {
    return `Grill mode ${c.op === '!=' ? 'is not' : 'is'} ${c.value || 'Hold'}${hold}`;
  }
  return `${describeNode(c, domain, true) || 'Condition'}${hold}`;
}

function condCardIcon(c, domain) {
  if (isGroup(c)) return c.op === 'any' ? 'logic-or' : 'ampersand';
  const ent = c.entity || domain || 'grill';
  if (ent === 'grill') return c.trait === 'mode' ? 'flame' : 'thermometer';
  if (ent === 'probe') return 'thermometer';
  if (ent === 'hopper') return 'package';
  if (ent === 'timer') return 'timer';
  if (ent === 'weather') return 'cloud-sun';
  return 'activity';
}

function summarise(r) {
  const dom = r.select?.domain || 'grill';
  const what = describeNode(r.when, dom, true);
  const rearm = r.rearm_on_setpoint ? ' · Rearms on setpoint' : '';
  return `${what || 'No conditions'}${rearm}`;
}

const blankRule = () => ({
  id: `r${Date.now().toString(36)}`,
  name: 'New Notification',
  enabled: true,
  select: { domain: 'grill', role: 'Food', link: 'any', match: 'any', include: [], exclude: [] },
  when: { op: 'all', conditions: [{ entity: 'grill', trait: 'within', op: '<=', value: PF.units === 'C' ? 5 : 10, for_s: 180 }] },
  title: 'Grill Reached Set Point',
  body: 'Pit is at {grill_temp} (target {setpoint}).',
  level: 'normal',
  sinks: ['app', 'webpush', 'pushover'],
  for_s: 0,
  cooldown_s: 300,
  repeat_s: 0,
  only_while_cooking: true,
  rearm_on_setpoint: true,
});

const setpointReachedPreset = () => ({
  id: `r${Date.now().toString(36)}`,
  name: 'Grill Reached Set Point',
  enabled: true,
  select: { domain: 'grill', role: 'any', link: 'any', match: 'any', include: [], exclude: [] },
  when: {
    op: 'all',
    conditions: [
      { entity: 'grill', trait: 'mode', op: '==', value: 'Hold', for_s: 0 },
      { entity: 'grill', trait: 'within', op: '<=', value: PF.units === 'C' ? 5 : 10, for_s: 180 },
    ],
  },
  title: 'Grill Reached Set Point',
  body: 'Pit stabilized at {grill_temp} (target {setpoint}).',
  level: 'normal',
  sinks: ['app', 'webpush', 'pushover'],
  for_s: 0,
  cooldown_s: 120,
  repeat_s: 0,
  only_while_cooking: true,
  rearm_on_setpoint: true,
});

// ---- editor -------------------------------------------------------------

function ruleEditor(rule, isNew, allRules) {
  const r = structuredClone(rule);
  r.select ||= { domain: 'grill', role: 'any', link: 'any', match: 'any' };
  r.when ||= { op: 'all', conditions: [] };
  if (!isGroup(r.when)) r.when = { op: 'all', conditions: [r.when] };
  r.when.conditions ||= [];
  if (r.for_s > 0 && !r.when.for_s) r.when.for_s = r.for_s;
  r.for_s = 0;
  hoistFor(r.when);

  return pushScreen((close) => {
    const wrap = el('div', { class: 'rule-edit sheet' });
    let ready = false;
    const touched = () => { if (ready) wrap.dispatchEvent(new CustomEvent('pf-dirty', { bubbles: true })); };
    const preview = el('div', { class: 'rule-preview' }, el('div', { class: 'muted' }, 'Preview…'));
    let previewTimer = null;
    const refreshPreview = () => {
      clearTimeout(previewTimer);
      previewTimer = setTimeout(async () => {
        try {
          const p = await api('/rules/preview', { body: r });
          preview.innerHTML = '';
          preview.append(
            el('div', { class: 'pv-title' }, p.title || '(Untitled)'),
            p.body ? el('div', { class: 'pv-body' }, p.body) : null,
            el('div', { class: 'meta' }, `${p.selected} watched · ${p.matching} matching`));
        } catch { /* leave last preview */ }
      }, 300);
    };

    const pickConditionDialog = (onAdd) => dialog((dc) => {
      const defTol = PF.units === 'C' ? 5 : 10;
      const items = [
        ['ampersand', 'AND', 'All nested conditions must match', () => ({ op: 'all', conditions: [], _open: true })],
        ['logic-or', 'OR', 'Any nested condition must match', () => ({ op: 'any', conditions: [], _open: true })],
        ['thermometer', 'Pit Temperature', 'Within ±, above, or below setpoint or custom temp', () => ({ entity: 'grill', trait: 'within', op: '<=', value: defTol, for_s: 180, _open: true })],
        ['flame', 'Grill Mode', 'When grill is in Hold, Smoke, Startup, etc.', () => ({ entity: 'grill', trait: 'mode', op: '==', value: 'Hold', for_s: 0, _open: true })],
        ['thermometer', 'Food Probe', 'Probe temp, battery, signal, or connection', () => {
          r.select.domain = 'probe';
          r.select.role = r.select.role || 'Food';
          return { entity: 'probe', trait: 'temp', op: '>=', value: PF.units === 'C' ? 74 : 165, for_s: 0, _open: true };
        }],
        ['package', 'Hopper Level', 'Alert when pellets drop below a level', () => ({ entity: 'hopper', trait: 'level', op: '<=', value: 20, for_s: 60, _open: true })],
        ['door-open', 'Lid Open', 'Alert if lid is left open', () => ({ entity: 'grill', trait: 'lid_open', op: 'is_on', value: true, for_s: 120, _open: true })],
        ['timer', 'Timer / System', 'Timer remaining, outdoor temp, Wi-Fi, updates', () => ({ entity: 'system', trait: 'wifi_signal', op: '<=', value: 25, for_s: 60, _open: true })],
      ];
      const clip = clipPaste();
      return el('div', { class: 'ha-menu-sheet' },
        el('div', { class: 'ha-menu-title' }, 'Add Condition'),
        el('div', { class: 'ha-menu-list' },
          clip ? el('button', {
            type: 'button', class: 'ha-menu-item',
            onclick: () => { dc(); clip._open = true; onAdd(clip); },
          }, lucide('clipboard', 'ic ha-menu-ic'), el('span', { class: 'ha-menu-lbl' }, `Paste: ${condCardTitle(clip, r.select.domain)}`)) : null,
          clip ? el('div', { class: 'ha-menu-sep' }) : null,
          ...items.map(([ic, title, sub, make]) => el('button', {
            type: 'button', class: 'ha-menu-item',
            onclick: () => { dc(); onAdd(make()); },
          },
            lucide(ic, 'ic ha-menu-ic'),
            el('span', { class: 'ha-menu-lbl' },
              el('div', { style: 'font-weight:600' }, title),
              el('div', { class: 'help', style: 'margin:0;font-size:12px' }, sub))))),
        el('button', { class: 'btn ghost block', type: 'button', style: 'margin-top:8px', onclick: () => dc() }, 'Cancel'));
    });

    const body = el('div', { class: 'cg-ha-flow', style: 'gap:12px' });

    const renderConditionCard = (node, list, idx, redraw) => {
      const u = degUnit();
      const dom = r.select.domain || 'grill';
      const det = el('details', { class: 'ha-card', open: !!node._open });
      det.addEventListener('toggle', () => { node._open = det.open; });

      const titleEl = el('div', { class: 'ha-card-title' }, condCardTitle(node, dom));
      const syncTitle = () => { titleEl.textContent = condCardTitle(node, r.select.domain || 'grill'); refreshPreview(); };

      const menuBtn = el('button', {
        type: 'button', class: 'ha-hdr-btn', 'aria-label': 'Condition actions',
        onclick: (e) => {
          e.preventDefault(); e.stopPropagation();
          const clip = clipPaste();
          dialog((dc) => el('div', { class: 'ha-menu-sheet' },
            el('div', { class: 'ha-menu-title' }, condCardTitle(node, dom)),
            el('div', { class: 'ha-menu-list' },
              el('button', { type: 'button', class: 'ha-menu-item', onclick: () => { dc(); pickConditionDialog((c) => { list.splice(idx, 0, c); touched(); redraw(); }); } }, lucide('arrow-up', 'ic ha-menu-ic'), el('span', { class: 'ha-menu-lbl' }, 'Insert Above')),
              el('button', { type: 'button', class: 'ha-menu-item', onclick: () => { dc(); pickConditionDialog((c) => { list.splice(idx + 1, 0, c); touched(); redraw(); }); } }, lucide('arrow-down', 'ic ha-menu-ic'), el('span', { class: 'ha-menu-lbl' }, 'Insert Below')),
              clip ? el('button', { type: 'button', class: 'ha-menu-item', onclick: () => { dc(); clip._open = true; list.splice(idx, 0, clip); touched(); redraw(); } }, lucide('clipboard', 'ic ha-menu-ic'), el('span', { class: 'ha-menu-lbl' }, 'Paste Above')) : null,
              clip ? el('button', { type: 'button', class: 'ha-menu-item', onclick: () => { dc(); clip._open = true; list.splice(idx + 1, 0, clip); touched(); redraw(); } }, lucide('clipboard', 'ic ha-menu-ic'), el('span', { class: 'ha-menu-lbl' }, 'Paste Below')) : null,
              el('div', { class: 'ha-menu-sep' }),
              el('button', { type: 'button', class: 'ha-menu-item', onclick: () => { dc(); clipCopy(node); toast('Condition copied'); } }, lucide('copy', 'ic ha-menu-ic'), el('span', { class: 'ha-menu-lbl' }, 'Copy')),
              el('button', { type: 'button', class: 'ha-menu-item', onclick: () => { dc(); clipCopy(node); list.splice(idx, 1); touched(); redraw(); toast('Condition cut'); } }, lucide('scissors', 'ic ha-menu-ic'), el('span', { class: 'ha-menu-lbl' }, 'Cut')),
              el('button', { type: 'button', class: 'ha-menu-item', disabled: idx === 0, onclick: () => { dc(); const [m] = list.splice(idx, 1); list.splice(idx - 1, 0, m); touched(); redraw(); } }, lucide('chevron-up', 'ic ha-menu-ic'), el('span', { class: 'ha-menu-lbl' }, 'Move Up')),
              el('button', { type: 'button', class: 'ha-menu-item', disabled: idx === list.length - 1, onclick: () => { dc(); const [m] = list.splice(idx, 1); list.splice(idx + 1, 0, m); touched(); redraw(); } }, lucide('chevron-down', 'ic ha-menu-ic'), el('span', { class: 'ha-menu-lbl' }, 'Move Down')),
              el('div', { class: 'ha-menu-sep' }),
              el('button', { type: 'button', class: 'ha-menu-item danger', onclick: () => { dc(); list.splice(idx, 1); touched(); redraw(); } }, lucide('trash-2', 'ic ha-menu-ic'), el('span', { class: 'ha-menu-lbl' }, 'Delete'))),
            el('button', { class: 'btn ghost block', type: 'button', style: 'margin-top:8px', onclick: () => dc() }, 'Cancel')));
        },
      }, lucide('ellipsis-vertical', 'ic'));

      const head = el('summary', { class: 'ha-card-head' },
        el('span', { class: 'ha-chev' }, lucide('chevron-down', 'ic')),
        el('span', { class: 'ha-type-ic' }, lucide(condCardIcon(node, dom), 'ic')),
        el('div', { class: 'ha-card-titles' }, titleEl),
        menuBtn);

      const cBody = el('div', { class: 'ha-card-body' });

      if (isGroup(node)) {
        cBody.append(el('div', { class: 'field' },
          el('label', {}, 'Match Mode'),
          segmented([['all', 'AND (All Match)'], ['any', 'OR (Any Matches)']], node.op, (v) => {
            node.op = v;
            touched();
            redraw();
          })));
        const nested = el('div', { class: 'ha-nested-list' });
        node.conditions.forEach((child, ci) => nested.append(renderConditionCard(child, node.conditions, ci, redraw)));
        nested.append(el('button', {
          type: 'button', class: 'ha-add-pill',
          onclick: () => pickConditionDialog((c) => { node.conditions.push(c); touched(); redraw(); }),
        }, lucide('plus', 'ic'), el('span', {}, 'Add condition')));
        cBody.append(nested);
      } else {
        const ent = node.entity || dom;
        const isPitTemp = ent === 'grill' && (node.trait === 'within' || node.trait === 'over' || node.trait === 'temp');

        if (isPitTemp) {
          const refMode = node.trait === 'temp' ? 'custom' : 'setpoint';
          const dir = node.trait === 'within' ? 'within'
            : (node.trait === 'over' && (node.op === '<=' || node.op === '<')) ? 'below' : 'above';
          cBody.append(el('div', { class: 'field' },
            el('label', {}, 'Reference'),
            segmented([['setpoint', 'Current Setpoint'], ['custom', 'Custom Temp']], refMode, (v) => {
              if (v === 'setpoint') {
                node.trait = 'within';
                node.op = '<=';
                node.value = PF.units === 'C' ? 5 : 10;
              } else {
                node.trait = 'temp';
                node.op = '>=';
                node.value = PF.units === 'C' ? 107 : 225;
              }
              touched();
              redraw();
            })));
          if (refMode === 'setpoint') {
            cBody.append(
              el('div', { class: 'field' },
                el('label', {}, 'Condition'),
                selectBox([
                  ['within', 'Within ± of Setpoint'],
                  ['above', 'Above Setpoint (+)'],
                  ['below', 'Below Setpoint (−)'],
                ], dir, (v) => {
                  const mag = Math.abs(Number(node.value) || (PF.units === 'C' ? 5 : 10));
                  if (v === 'within') { node.trait = 'within'; node.op = '<='; node.value = mag; }
                  else if (v === 'above') { node.trait = 'over'; node.op = '>='; node.value = mag; }
                  else { node.trait = 'over'; node.op = '<='; node.value = -mag; }
                  touched();
                  redraw();
                })),
              el('div', { class: 'field' },
                el('label', {}, `Offset (${u})`),
                el('input', {
                  type: 'text', inputmode: 'decimal',
                  value: String(Math.abs(Number(node.value ?? 10))),
                  onchange: (e) => {
                    const mag = Math.max(0, parseFloat(e.target.value) || 0);
                    node.value = (node.trait === 'over' && (node.op === '<=' || node.op === '<')) ? -mag : mag;
                    touched();
                    syncTitle();
                  },
                })));
          } else {
            cBody.append(
              el('div', { class: 'field' },
                el('label', {}, 'Comparison'),
                selectBox([['>=', 'At or above (≥)'], ['<=', 'At or below (≤)'], ['>', 'Above (>)'], ['<', 'Below (<)']], node.op || '>=', (v) => {
                  node.op = v; touched(); syncTitle();
                })),
              el('div', { class: 'field' },
                el('label', {}, `Temperature (${u})`),
                el('input', {
                  type: 'text', inputmode: 'decimal', value: String(node.value ?? 225),
                  onchange: (e) => { node.value = parseFloat(e.target.value) || 0; touched(); syncTitle(); },
                })));
          }
        } else if (ent === 'grill' && node.trait === 'mode') {
          cBody.append(
            el('div', { class: 'field' },
              el('label', {}, 'Condition'),
              selectBox([['==', 'Mode is'], ['!=', 'Mode is not']], node.op === '!=' ? '!=' : '==', (v) => {
                node.op = v; touched(); syncTitle();
              })),
            el('div', { class: 'field' },
              el('label', {}, 'Mode'),
              selectBox(MODES.map((m) => [m, m]), node.value || 'Hold', (v) => {
                node.value = v; touched(); syncTitle();
              })));
        } else {
          // Generic catalogue trait editor (Probes, Hopper, Weather, Timer, System)
          const domains = (cat().domains || []).filter((d) => d.id !== 'step');
          const dObj = domainOf(ent) || domains[0];
          const traits = dObj?.traits || [];
          const tObj = traits.find((t) => t.id === node.trait) || traits[0];
          if (tObj && !node.trait) node.trait = tObj.id;

          cBody.append(
            el('div', { class: 'field' },
              el('label', {}, 'Source'),
              selectBox(domains.map((d) => [d.id, titleCase(d.id)]), ent, (v) => {
                node.entity = v;
                if (v === 'probe') r.select.domain = 'probe';
                const nt = domainOf(v)?.traits?.[0];
                node.trait = nt?.id || '';
                node.op = nt?.type === 'bool' ? 'is_on' : '>=';
                node.value = nt?.type === 'bool' ? true : 0;
                touched();
                redraw();
              })),
            el('div', { class: 'field' },
              el('label', {}, 'Property'),
              selectBox(traits.map((t) => [t.id, t.label || titleCase(t.id)]), node.trait || '', (v) => {
                node.trait = v;
                const nt = traits.find((t) => t.id === v);
                if (nt?.type === 'bool') { node.op = 'is_on'; node.value = true; }
                else if (node.op === 'is_on' || node.op === 'is_off') { node.op = '>='; node.value = 0; }
                touched();
                redraw();
              })));

          if (tObj?.type === 'bool') {
            cBody.append(el('div', { class: 'field' },
              el('label', {}, 'State'),
              segmented([['is_on', 'On / True'], ['is_off', 'Off / False']], node.op === 'is_off' ? 'is_off' : 'is_on', (v) => {
                node.op = v; node.value = v === 'is_on'; touched(); syncTitle();
              })));
          } else {
            cBody.append(
              el('div', { class: 'field' },
                el('label', {}, 'Comparison'),
                selectBox([['>=', 'At or above (≥)'], ['<=', 'At or below (≤)'], ['>', 'Above (>)'], ['<', 'Below (<)'], ['==', 'Equals (=)']], node.op || '>=', (v) => {
                  node.op = v; touched(); syncTitle();
                })),
              el('div', { class: 'field' },
                el('label', {}, `Value${tObj?.unit ? ` (${tObj.unit === 'deg' ? u : tObj.unit})` : ''}`),
                el('input', {
                  type: 'text', inputmode: tObj?.type === 'string' ? 'text' : 'decimal',
                  value: String(node.value ?? ''),
                  onchange: (e) => {
                    node.value = tObj?.type === 'string' ? e.target.value : (parseFloat(e.target.value) || 0);
                    touched();
                    syncTitle();
                  },
                })));
          }
        }

        // Universal "For at least" duration control on every leaf condition (like Home Assistant)
        const forMins = Math.round((Number(node.for_s) || 0) / 60 * 10) / 10;
        cBody.append(el('div', { class: 'field' },
          el('label', {}, 'For at least (minutes · 0 = instant)'),
          el('input', {
            type: 'text', inputmode: 'decimal',
            value: String(forMins || 0),
            onchange: (e) => {
              const m = Math.max(0, parseFloat(e.target.value) || 0);
              node.for_s = Math.round(m * 60);
              touched();
              syncTitle();
            },
          })));
      }

      det.append(head, cBody);
      return det;
    };

    const draw = () => {
      body.innerHTML = '';
      const sel = r.select;
      const isProbe = sel.domain === 'probe';
      const instances = domainOf('probe')?.instances || [];

      // Name card
      const nameCard = el('div', { class: 'card tight cg-set-card' },
        el('div', { class: 'field' },
          el('label', {}, 'Notification Name'),
          el('input', {
            type: 'text', value: r.name || '', placeholder: 'e.g. Grill Reached Set Point',
            onchange: (e) => { r.name = e.target.value; touched(); },
          })));

      // Step 1: Trigger (What arms this notification recipe)
      const trigMode = r.rearm_on_setpoint ? 'setpoint' : r.rearm_on_mode ? 'mode' : 'always';
      const trigLabel = trigMode === 'setpoint' ? 'When a new setpoint is set'
        : trigMode === 'mode' ? 'When grill mode changes'
        : 'Always armed';
      const triggerCard = el('details', { class: 'ha-card', open: true },
        el('summary', { class: 'ha-card-head' },
          el('span', { class: 'ha-chev' }, lucide('chevron-down', 'ic')),
          el('span', { class: 'ha-type-ic' }, lucide('zap', 'ic')),
          el('div', { class: 'ha-card-titles' },
            el('div', { class: 'ha-card-title' }, 'Trigger'),
            el('div', { class: 'ha-card-sub' }, `${trigLabel}${r.only_while_cooking !== false ? ' · Cooking only' : ''}`))),
        el('div', { class: 'ha-card-body' },
          el('div', { class: 'field' },
            el('label', {}, 'Arm Notification On'),
            selectBox([
              ['always', 'Always Armed (Condition Only)'],
              ['setpoint', 'New Setpoint Set'],
              ['mode', 'Grill Mode Changed'],
            ], trigMode, (v) => {
              r.rearm_on_setpoint = v === 'setpoint';
              r.rearm_on_mode = v === 'mode';
              touched();
              draw();
            })),
          el('label', { class: 'toggle' },
            el('div', {},
              el('div', {}, 'Only While Cooking'),
              el('div', { class: 'help' }, 'Off: also active while stopped')),
            el('span', { class: 'switch' }, el('input', {
              type: 'checkbox', checked: r.only_while_cooking !== false,
              onchange: (e) => { r.only_while_cooking = e.target.checked; touched(); draw(); },
            }), el('span')))));

      // Step 2: Conditions (What must be true to proceed)
      const condList = el('div', { class: 'ha-nested-list' });
      r.when.conditions.forEach((c, ci) => condList.append(renderConditionCard(c, r.when.conditions, ci, draw)));
      if (!r.when.conditions.length) {
        condList.append(el('p', { class: 'help', style: 'margin:0' }, 'Add one or more conditions that must match to proceed.'));
      }
      condList.append(el('button', {
        type: 'button', class: 'ha-add-pill',
        onclick: () => pickConditionDialog((c) => { r.when.conditions.push(c); touched(); draw(); }),
      }, lucide('plus', 'ic'), el('span', {}, 'Add condition')));

      const probeScope = isProbe ? el('div', { class: 'card tight cg-set-card', style: 'margin-bottom:8px' },
        el('div', { class: 'field' }, el('label', {}, 'Probes Watched'),
          selectBox(ROLES, sel.role || 'Food', (v) => { sel.role = v; touched(); draw(); refreshPreview(); })),
        el('div', { class: 'field' }, el('label', {}, 'Connection'),
          selectBox(LINKS, sel.link || 'any', (v) => { sel.link = v; touched(); refreshPreview(); })),
        el('div', { class: 'field' }, el('label', {}, 'Trigger Mode'),
          segmented([['any', 'Any Matching'], ['every', 'All Matching']], sel.match || 'any', (v) => { sel.match = v; touched(); refreshPreview(); })),
        instances.length ? el('div', { class: 'field' },
          el('label', {}, 'Only These Probes (optional)'),
          el('div', { class: 'chips' }, ...instances.map((p) => {
            sel.include ||= [];
            const on = sel.include.includes(p.name) || sel.include.includes(p.label);
            return el('button', {
              class: `chip ${on ? 'on' : ''}`, type: 'button',
              onclick: () => {
                sel.include = on ? sel.include.filter((x) => x !== p.name && x !== p.label) : [...sel.include, p.name];
                touched(); draw(); refreshPreview();
              },
            }, p.name);
          }))) : null) : null;

      const whenCard = el('details', { class: 'ha-card', open: true },
        el('summary', { class: 'ha-card-head' },
          el('span', { class: 'ha-chev' }, lucide('chevron-down', 'ic')),
          el('span', { class: 'ha-type-ic' }, lucide(r.when.op === 'any' ? 'logic-or' : 'ampersand', 'ic')),
          el('div', { class: 'ha-card-titles' },
            el('div', { class: 'ha-card-title' }, 'Conditions'),
            el('div', { class: 'ha-card-sub' }, `${r.when.op === 'any' ? 'Any' : 'All'} of ${r.when.conditions.length} condition${r.when.conditions.length === 1 ? '' : 's'}`))),
        el('div', { class: 'ha-card-body' },
          r.when.conditions.length > 1 ? el('div', { class: 'field' },
            el('label', {}, 'Match Mode'),
            segmented([['all', 'AND (All)'], ['any', 'OR (Any)']], r.when.op, (v) => { r.when.op = v; touched(); draw(); })) : null,
          probeScope,
          condList));

      // Step 3: Actions (Send Notification + Display on Grill Screen)
      const tokenChips = el('div', { class: 'chips' });
      let lastFocused = null;
      const track = (input) => { input.addEventListener('focus', () => (lastFocused = input)); return input; };
      const titleIn = track(el('input', { type: 'text', value: r.title || '', oninput: (e) => { r.title = e.target.value; refreshPreview(); } }));
      const bodyIn = track(el('textarea', { rows: 2, oninput: (e) => { r.body = e.target.value; refreshPreview(); } }));
      bodyIn.value = r.body || '';
      for (const t of (cat().tokens || [])) {
        tokenChips.append(el('button', { class: 'chip', type: 'button', onclick: () => {
          const input = lastFocused || titleIn;
          const at = input.selectionStart ?? input.value.length;
          input.value = `${input.value.slice(0, at)}{${t}}${input.value.slice(at)}`;
          if (input === titleIn) r.title = input.value; else r.body = input.value;
          input.focus();
          input.selectionStart = input.selectionEnd = at + t.length + 2;
          touched();
          refreshPreview();
        } }, `{${t}}`));
      }
      const sinkBox = el('div', { class: 'chips' });
      r.sinks ||= ['app'];
      const allSelected = SINKS.every(([v]) => r.sinks.includes(v));
      sinkBox.append(el('button', {
        class: `chip ${allSelected ? 'on' : ''}`, type: 'button',
        onclick: () => {
          r.sinks = allSelected ? ['app'] : SINKS.map(([v]) => v);
          touched(); draw();
        },
      }, 'All Devices'));
      for (const [v, l] of SINKS) {
        const on = r.sinks.includes(v);
        sinkBox.append(el('button', { class: `chip ${on ? 'on' : ''}`, type: 'button', onclick: () => {
          r.sinks = on ? r.sinks.filter((x) => x !== v) : [...r.sinks, v];
          touched(); draw();
        } }, l));
      }
      const flashOn = typeof r.flash === 'string' ? r.flash.length > 0 : !!r.flash;
      const actionSummary = [
        allSelected ? 'All devices' : `${(r.sinks || []).length} channel${(r.sinks || []).length === 1 ? '' : 's'}`,
        flashOn ? 'Grill screen' : null,
      ].filter(Boolean).join(' · ');

      const thenCard = el('details', { class: 'ha-card', open: true },
        el('summary', { class: 'ha-card-head' },
          el('span', { class: 'ha-chev' }, lucide('chevron-down', 'ic')),
          el('span', { class: 'ha-type-ic' }, lucide('bell', 'ic')),
          el('div', { class: 'ha-card-titles' },
            el('div', { class: 'ha-card-title' }, 'Actions'),
            el('div', { class: 'ha-card-sub' }, `${titleCase(r.level || 'normal')} · ${actionSummary}`))),
        el('div', { class: 'ha-card-body' },
          el('div', { class: 'field' }, el('label', {}, 'Send Notification To'), sinkBox),
          el('label', { class: 'toggle' },
            el('div', {},
              el('div', {}, 'Display on External Grill Screen'),
              el('div', { class: 'help' }, 'Flash this alert on the ILI9341 display until acknowledged.')),
            el('span', { class: 'switch' }, el('input', {
              type: 'checkbox', checked: flashOn,
              onchange: (e) => { r.flash = e.target.checked ? (r.title || r.name || 'Alert') : ''; touched(); draw(); },
            }), el('span'))),
          flashOn ? el('div', { class: 'field' },
            el('label', {}, 'Grill Screen Text'),
            el('input', {
              type: 'text', value: typeof r.flash === 'string' ? r.flash : (r.title || ''),
              placeholder: 'e.g. Set Point Reached',
              onchange: (e) => { r.flash = e.target.value.trim() || 'Alert'; touched(); },
            })) : null,
          el('div', { class: 'field' }, el('label', {}, 'Title'), titleIn),
          el('div', { class: 'field' }, el('label', {}, 'Message'), bodyIn),
          el('details', { class: 'ha-card', style: 'margin:4px 0' },
            el('summary', { class: 'ha-card-head' },
              el('span', { class: 'ha-chev' }, lucide('chevron-down', 'ic')),
              el('div', { class: 'ha-card-titles' }, el('div', { class: 'ha-card-title', style: 'font-size:13px' }, 'Insert Dynamic Value ({setpoint}, {grill_temp}, …)'))),
            el('div', { class: 'ha-card-body' }, tokenChips)),
          preview,
          el('div', { class: 'field' }, el('label', {}, 'Urgency'),
            segmented(LEVELS, r.level || 'normal', (v) => { r.level = v; touched(); draw(); })),
          el('div', { class: 'form-actions' },
            actionBtn('test', 'Send Test', { size: '', onclick: async () => {
              try { await api('/rules/test', { body: r }); toast('Test Sent'); } catch (e) { toast(e.message, true); }
            } }, 'send')),
          el('details', { class: 'ha-card', style: 'margin-top:6px' },
            el('summary', { class: 'ha-card-head' },
              el('span', { class: 'ha-chev' }, lucide('chevron-down', 'ic')),
              el('span', { class: 'ha-type-ic' }, lucide('sliders-horizontal', 'ic')),
              el('div', { class: 'ha-card-titles' },
                el('div', { class: 'ha-card-title', style: 'font-size:13px' }, 'Cooldown & Advanced'))),
            el('div', { class: 'ha-card-body' },
              el('div', { class: 'field' },
                el('label', {}, 'Cooldown (seconds between sends)'),
                el('input', { type: 'text', inputmode: 'numeric', value: String(r.cooldown_s ?? 300), onchange: (e) => { r.cooldown_s = parseInt(e.target.value, 10) || 0; touched(); } })),
              el('div', { class: 'field' },
                el('label', {}, 'Repeat Every (seconds · 0 = once per trigger)'),
                el('input', { type: 'text', inputmode: 'numeric', value: String(r.repeat_s ?? 0), onchange: (e) => { r.repeat_s = parseInt(e.target.value, 10) || 0; touched(); } })),
              el('div', { class: 'field' },
                el('label', {}, 'Stands In For (silences these while active)'),
                el('div', { class: 'chips' }, (allRules || []).filter((o) => o.id !== r.id).map((o) => {
                  const on = (r.supersedes || []).includes(o.id);
                  return el('button', { class: `chip ${on ? 'on' : ''}`, type: 'button', onclick: () => {
                    r.supersedes = on ? (r.supersedes || []).filter((x) => x !== o.id) : [...(r.supersedes || []), o.id];
                    touched(); draw();
                  } }, o.name || o.id);
                })))))));

      // Visual timeline flow: 1. Trigger -> 2. Conditions -> 3. Actions
      const stepWrap = (num, card, isLast) => el('div', { class: `cg-ha-step${isLast ? ' last' : ''}` },
        el('div', { class: 'cg-ha-rail', 'aria-hidden': 'true' },
          el('span', { class: 'cg-ha-node' }, String(num)),
          !isLast ? el('span', { class: 'cg-ha-line' }) : null),
        card);

      body.append(
        nameCard,
        stepWrap(1, triggerCard, false),
        stepWrap(2, whenCard, false),
        stepWrap(3, thenCard, true));
      refreshPreview();
    };
    draw();

    const stripUiFlags = (node) => {
      if (!node || typeof node !== 'object') return node;
      const out = { ...node };
      delete out._open;
      if (Array.isArray(out.conditions)) out.conditions = out.conditions.map(stripUiFlags);
      return out;
    };

    const dismiss = async () => {
      if (JSON.stringify(stripUiFlags(r)) !== base && !await confirmDialog('Discard Changes?', r.name || '', 'Discard', true)) return;
      close(undefined);
    };
    wrap.append(
      el('div', { class: 'sheet-body' }, body),
      screenActions({
        onDelete: isNew ? null : () => close('delete'),
        deleteTitle: 'Delete Notification',
        onCancel: dismiss,
        onSave: () => close(stripUiFlags(r)),
        dirty: isNew,
      }));
    let base = JSON.stringify(stripUiFlags(r));
    setTimeout(() => { ready = true; base = JSON.stringify(stripUiFlags(r)); }, 0);
    return wrap;
  }, { title: isNew ? 'New Notification' : rule.name, back: 'Notifications' });
}

// ---- the table ----------------------------------------------------------

export async function renderRules(view) {
  await catalogue();
  const data = await api('/rules');
  let rules = data.rules || [];

  const list = el('div', { class: 'ios-list' });
  const save = async () => {
    try {
      await patchSettings('notify', { rules });
      rules = (await api('/rules')).rules || [];
      toast('Saved');
      draw();
    } catch (e) { toast(e.message, true); draw(); }
  };
  const edit = async (rule, isNew) => {
    const r = await ruleEditor(rule, isNew, rules);
    if (!r) return;
    if (r === 'delete') {
      if (!await confirmDialog('Delete Notification?', rule.name, 'Delete', true)) return;
      rules = rules.filter((x) => x.id !== rule.id);
    } else if (isNew) rules.push(r);
    else rules = rules.map((x) => (x.id === r.id ? r : x));
    await save();
  };

  const addNewPrompt = () => dialog((dc) => el('div', { class: 'ha-menu-sheet' },
    el('div', { class: 'ha-menu-title' }, 'New Conditional Notification'),
    el('div', { class: 'ha-menu-list' },
      el('button', { type: 'button', class: 'ha-menu-item', onclick: () => { dc(); edit(setpointReachedPreset(), true); } },
        lucide('crosshair', 'ic ha-menu-ic'),
        el('span', { class: 'ha-menu-lbl' },
          el('div', { style: 'font-weight:600' }, 'Grill Reached Set Point'),
          el('div', { class: 'help', style: 'margin:0;font-size:12px' }, 'Pit within ±10° for 3 min · rearms on setpoint change'))),
      el('button', { type: 'button', class: 'ha-menu-item', onclick: () => { dc(); edit(blankRule(), true); } },
        lucide('plus', 'ic ha-menu-ic'),
        el('span', { class: 'ha-menu-lbl' },
          el('div', { style: 'font-weight:600' }, 'Custom Notification'),
          el('div', { class: 'help', style: 'margin:0;font-size:12px' }, 'Build your own AND / OR condition flow')))),
    el('button', { class: 'btn ghost block', type: 'button', style: 'margin-top:8px', onclick: () => dc() }, 'Cancel')));

  let filter = 'all';
  const FILTERS = [['all', 'All'], ['on', 'On'], ['off', 'Off']];
  const filterBar = el('div', { class: 'filter-bar' });
  const paintBar = () => filterBar.replaceChildren(segmented(FILTERS, filter, (v) => { filter = v; draw(); }));
  paintBar();

  const draw = () => {
    list.innerHTML = '';
    const shown = [...rules]
      .filter((r) => filter === 'all' || (filter === 'on' ? r.enabled !== false : r.enabled === false))
      .sort(byUrgencyThenName);
    for (const r of shown) {
      const sw = el('label', { class: 'switch', onclick: (e) => e.stopPropagation() },
        el('input', { type: 'checkbox', checked: r.enabled !== false, onchange: async (e) => { r.enabled = e.target.checked; await save(); } }), el('span'));
      list.append(el('div', { class: `prow rule-row ${r.enabled === false ? 'off' : ''}` },
        el('div', { class: 'row' },
          el('button', { class: 'rule-main', type: 'button', onclick: () => edit(r, false) },
            el('span', { class: 'body' },
              el('span', { class: 't' }, r.name || r.id,
                el('span', { class: `pill sm lvl-${r.level || 'normal'}` }, (r.level || 'normal').toUpperCase())),
              el('span', { class: 's' }, summarise(r)))),
          sw)));
    }
    if (!shown.length) list.append(el('p', { class: 'help', style: 'padding:var(--sp-3)' }, rules.length ? 'No notifications in this filter.' : 'No Conditional Notifications'));
  };
  draw();

  const xfer = transferActions({
    what: 'notifications', filename: 'pifire-notifications',
    fetchDoc: () => api('/rules/export'),
    confirmText: 'Matching IDs are replaced. Temperatures convert to this grill\u2019s unit.',
    importDoc: async (doc) => {
      const r = await api('/rules/import', { body: doc });
      toast(`Imported ${r.imported} notification${r.imported === 1 ? '' : 's'}${r.replaced ? `, ${r.replaced} replaced` : ''}`);
      rules = (await api('/rules')).rules || [];
      draw();
    },
  });
  const bar = actionBar(
    [iconBtn('upload', 'Import', { onclick: xfer.upload }), iconBtn('download', 'Export', { onclick: xfer.download })],
    [actionBtn('add', 'Add Notification', { size: '', class: 'primary', onclick: addNewPrompt })]);

  view.append(
    el('h2', {}, 'Conditional Notifications'),
    filterBar,
    list);
  queueMicrotask(() => (view.closest('main') || view).append(bar));
}

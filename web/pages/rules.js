import { PF, el, api, patchSettings, transferActions, actionBar, toast, confirmDialog, dialog, pushScreen, degUnit, actionBtn, screenActions, iconBtn, segmented, selectBox } from '../app.js';
import { icon as lucide } from '../icons.js';
import { titleCase, describeNode, catalogue, cat, domainOf, hoistFor, fmtSecs } from '../conditions.js';

// Conditional Notifications ("Notification Recipes"):
// Home Assistant-inspired Trigger -> Conditions -> Actions timeline using State, Numeric State,
// AND, and OR cards — matching the exact design language of Recipes & Food Library.

const LEVELS = [['info', 'Info'], ['normal', 'Normal'], ['high', 'High'], ['critical', 'Critical']];
const RANK = { critical: 0, high: 1, normal: 2, info: 3 };
const byUrgencyThenName = (a, b) => (RANK[a.level] ?? 2) - (RANK[b.level] ?? 2) ||
  String(a.name || a.id).localeCompare(String(b.name || b.id), undefined, { sensitivity: 'base', numeric: true });
const SINKS = [['app', 'In App'], ['webpush', 'This Device'], ['pushover', 'Pushover'], ['ntfy', 'ntfy']];
const ROLES = [['any', 'Any Probe'], ['Food', 'Food Probes'], ['Primary', 'Pit Probe'], ['Aux', 'Aux Probes']];
const LINKS = [['any', 'Wired & Bluetooth'], ['bluetooth', 'Bluetooth Only'], ['wired', 'Wired Only']];
const MODES = ['Startup', 'Smoke', 'Hold', 'Shutdown', 'Relight', 'Monitor', 'Stop', 'Error'];

/* Curated State entities (discrete / boolean / enum states) */
const STATE_ENTITIES = [
  { key: 'grill:mode', entity: 'grill', trait: 'mode', label: 'Grill Mode', pill: 'Grill Mode', kind: 'enum', options: MODES },
  { key: 'grill:target_reached', entity: 'grill', trait: 'target_reached', label: 'Grill Set Point Reached', pill: 'Set Point', kind: 'bool', on: 'Reached', off: 'Not Reached' },
  { key: 'grill:lid_open', entity: 'grill', trait: 'lid_open', label: 'Grill Lid', pill: 'Grill Lid', kind: 'bool', on: 'Open', off: 'Closed' },
  { key: 'grill:heating', entity: 'grill', trait: 'heating', label: 'Grill Heating', pill: 'Heating', kind: 'bool', on: 'Heating', off: 'Idle' },
  { key: 'grill:error', entity: 'grill', trait: 'error', label: 'Grill Error Code', pill: 'Grill Error', kind: 'string' },
  { key: 'probe:at_target', entity: 'probe', trait: 'at_target', label: 'Food Probe: At Target (Rest To / Remove At)', pill: 'Food Probes', kind: 'bool', on: 'At Target', off: 'Below Target' },
  { key: 'probe:step_due', entity: 'probe', trait: 'step_due', label: 'Food Probe: Next Cook Step Reached', pill: 'Food Probes', kind: 'bool', on: 'Step Reached', off: 'Pending' },
  { key: 'probe:resting', entity: 'probe', trait: 'resting', label: 'Food Probe: Resting', pill: 'Food Probes', kind: 'bool', on: 'Resting', off: 'Cooking' },
  { key: 'probe:rest_done', entity: 'probe', trait: 'rest_done', label: 'Food Probe: Rest Complete', pill: 'Food Probes', kind: 'bool', on: 'Rest Done', off: 'Resting' },
  { key: 'probe:connected', entity: 'probe', trait: 'connected', label: 'Food Probe: Connection', pill: 'Food Probes', kind: 'bool', on: 'Connected', off: 'Disconnected' },
  { key: 'probe:in_use', entity: 'probe', trait: 'in_use', label: 'Food Probe: In This Cook', pill: 'Food Probes', kind: 'bool', on: 'In Cook', off: 'Unused' },
  { key: 'timer:running', entity: 'timer', trait: 'running', label: 'Timer State', pill: 'Timer', kind: 'bool', on: 'Running', off: 'Stopped' },
  { key: 'system:tailscale_online', entity: 'system', trait: 'tailscale_online', label: 'Tailscale VPN', pill: 'Tailscale', kind: 'bool', on: 'Online', off: 'Offline' },
  { key: 'system:backup_done', entity: 'system', trait: 'backup_done', label: 'Backup Finished', pill: 'Backup', kind: 'bool', on: 'Finished', off: 'Idle' },
  { key: 'system:backup_failed', entity: 'system', trait: 'backup_failed', label: 'Backup Failed', pill: 'Backup', kind: 'bool', on: 'Failed', off: 'OK' },
  { key: 'system:restarted', entity: 'system', trait: 'restarted', label: 'Grill Restarted', pill: 'System', kind: 'bool', on: 'Restarted', off: 'Normal' },
  { key: 'system:update_available', entity: 'system', trait: 'update_available', label: 'PiFire Update Available', pill: 'System', kind: 'bool', on: 'Available', off: 'Up to Date' },
];

/* Curated Numeric State entities (continuous readings) */
const NUMERIC_ENTITIES = [
  { key: 'grill:pit', entity: 'grill', trait: 'within', label: 'Pit Temperature', pill: 'Pit Temp', unit: 'deg', supportsSetpointRef: true },
  { key: 'grill:setpoint', entity: 'grill', trait: 'setpoint', label: 'Grill Set Point', pill: 'Set Point', unit: 'deg' },
  { key: 'grill:aiming_s', entity: 'grill', trait: 'aiming_s', label: 'Time Since Mode / Setpoint Change (s)', pill: 'Grill Timer', unit: 's' },
  { key: 'grill:cook_elapsed', entity: 'grill', trait: 'cook_elapsed', label: 'Total Cook Time (s)', pill: 'Cook Time', unit: 's' },
  { key: 'probe:temp', entity: 'probe', trait: 'temp', label: 'Food Probe Temperature', pill: 'Food Probes', unit: 'deg', supportsProbeTargetRef: true },
  { key: 'probe:over', entity: 'probe', trait: 'over', label: 'Food Probe Degrees Past Target', pill: 'Food Probes', unit: 'deg' },
  { key: 'probe:eta', entity: 'probe', trait: 'eta', label: 'Food Probe Time To Target (s)', pill: 'Food Probes', unit: 's' },
  { key: 'probe:eta_step', entity: 'probe', trait: 'eta_step', label: 'Food Probe Time To Next Step (s)', pill: 'Food Probes', unit: 's' },
  { key: 'probe:battery', entity: 'probe', trait: 'battery', label: 'Food Probe Battery (%)', pill: 'Probe Battery', unit: '%' },
  { key: 'probe:signal', entity: 'probe', trait: 'signal', label: 'Food Probe Signal Bars', pill: 'Probe Signal', unit: 'bars' },
  { key: 'hopper:level', entity: 'hopper', trait: 'level', label: 'Hopper Pellet Level (%)', pill: 'Hopper', unit: '%' },
  { key: 'timer:remaining', entity: 'timer', trait: 'remaining', label: 'Timer Remaining (s)', pill: 'Timer', unit: 's' },
  { key: 'weather:temp', entity: 'weather', trait: 'temp', label: 'Outdoor Temperature', pill: 'Weather', unit: 'deg' },
  { key: 'weather:wind', entity: 'weather', trait: 'wind', label: 'Wind Speed', pill: 'Weather', unit: 'km/h' },
  { key: 'system:mem_free_pct', entity: 'system', trait: 'mem_free_pct', label: 'Raspberry Pi Available RAM (%)', pill: 'Pi RAM', unit: '%' },
  { key: 'system:cpu_temp', entity: 'system', trait: 'cpu_temp', label: 'Raspberry Pi CPU Temp', pill: 'Pi CPU', unit: 'deg' },
  { key: 'system:wifi_signal', entity: 'system', trait: 'wifi_signal', label: 'Wi-Fi Signal (%)', pill: 'Wi-Fi', unit: '%' },
];

let ruleClip = null;
const clipCopy = (n) => { ruleClip = structuredClone(n); };
const clipPaste = () => (ruleClip ? structuredClone(ruleClip) : null);

function isGroup(n) {
  return !!n && (n.op === 'all' || n.op === 'any') && Array.isArray(n.conditions);
}

function isRefValue(v) {
  return !!v && typeof v === 'object' && typeof v.trait === 'string';
}

function fmtFor(s) {
  const n = Math.round(Number(s) || 0);
  if (n <= 0) return '';
  if (n % 60 === 0) return `for ${n / 60} min`;
  return `for ${fmtSecs(n)}`;
}

function isStateCondition(c, domain) {
  const ent = c.entity || domain || 'grill';
  const tr = c.trait || '';
  if (STATE_ENTITIES.some((s) => s.entity === ent && s.trait === tr)) return true;
  if (c.op === 'is_on' || c.op === 'is_off' || typeof c.value === 'boolean') return true;
  const tDef = domainOf(ent)?.traits?.find((t) => t.id === tr);
  return tDef?.type === 'bool' || tDef?.type === 'enum' || tDef?.type === 'string';
}

function condMeta(c, domain) {
  const u = degUnit();
  if (isGroup(c)) {
    const cnt = c.conditions.length;
    return {
      icon: c.op === 'any' ? 'logic-or' : 'ampersand',
      title: c.op === 'any' ? `If any of ${cnt} match` : `If ${cnt} condition${cnt === 1 ? '' : 's'} match`,
      pill: c.op === 'any' ? 'OR' : 'AND',
    };
  }
  const ent = c.entity || domain || 'grill';
  const tr = c.trait || '';
  const hold = c.for_s > 0 ? ` · ${fmtFor(c.for_s)}` : '';

  // State condition
  const stDef = STATE_ENTITIES.find((s) => s.entity === ent && s.trait === tr);
  if (stDef) {
    if (stDef.kind === 'bool') {
      const wantOn = c.op !== 'is_off' && c.value !== false;
      return { icon: 'activity', title: `State is ${wantOn ? stDef.on : stDef.off}${hold}`, pill: stDef.pill };
    }
    if (stDef.kind === 'enum') {
      const not = c.op === '!=' || c.op === 'is_not';
      return { icon: 'activity', title: `State ${not ? 'is not' : 'is'} ${c.value || 'Hold'}${hold}`, pill: stDef.pill };
    }
    return { icon: 'activity', title: `${stDef.label} ${c.op === '!=' ? '!=' : 'is'} ${c.value || '—'}${hold}`, pill: stDef.pill };
  }

  // Pit Temp numeric state (within / over / temp)
  if (ent === 'grill' && tr === 'within') {
    return { icon: 'gauge', title: `Within ±${c.value ?? 10}${u} of setpoint${hold}`, pill: 'Pit Temp' };
  }
  if (ent === 'grill' && tr === 'over') {
    const v = Number(c.value ?? 0);
    const dir = (c.op === '<=' || c.op === '<') ? 'below' : 'above';
    return { icon: 'gauge', title: `${Math.abs(v)}${u} ${dir} setpoint${hold}`, pill: 'Pit Temp' };
  }
  if (ent === 'grill' && tr === 'temp') {
    return { icon: 'gauge', title: `${c.op || '>='} ${isRefValue(c.value) ? titleCase(c.value.trait) : `${c.value ?? 225}${u}`}${hold}`, pill: 'Pit Temp' };
  }

  // Other numeric state
  const numDef = NUMERIC_ENTITIES.find((n) => n.entity === ent && n.trait === tr);
  const unitTxt = numDef?.unit === 'deg' ? u : (numDef?.unit || '');
  let valTxt = '';
  if (isRefValue(c.value)) {
    const refLbl = c.value.trait === 'target' ? 'Probe Target' : c.value.trait === 'setpoint' ? 'Setpoint' : titleCase(c.value.trait);
    const off = Number(c.value.offset || 0);
    valTxt = off ? `${refLbl} ${off > 0 ? `+ ${off}` : `− ${Math.abs(off)}`}${unitTxt}` : refLbl;
  } else {
    valTxt = `${c.value ?? 0}${unitTxt}`;
  }
  return {
    icon: isStateCondition(c, domain) ? 'activity' : 'gauge',
    title: `${c.op || '>='} ${valTxt}${hold}`,
    pill: numDef?.pill || titleCase(tr || ent),
  };
}

function summarise(r) {
  const dom = r.select?.domain || 'grill';
  const what = describeNode(r.when, dom, true);
  const trig = r.rearm_on_setpoint ? 'On new setpoint · ' : r.rearm_on_mode ? 'On mode change · ' : '';
  return `${trig}${what || 'No conditions'}`;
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
  sinks: ['app', 'webpush', 'pushover', 'ntfy'],
  for_s: 0,
  cooldown_s: 120,
  repeat_s: 0,
  only_while_cooking: true,
  rearm_on_setpoint: true,
});

const probeAtTargetPreset = () => ({
  id: `r${Date.now().toString(36)}`,
  name: 'Probe Reached Target',
  enabled: true,
  select: { domain: 'probe', role: 'Food', link: 'any', match: 'any', include: [], exclude: [] },
  when: {
    op: 'all',
    conditions: [
      { entity: 'probe', trait: 'in_use', op: 'is_on', value: true, for_s: 0 },
      { entity: 'probe', trait: 'at_target', op: 'is_on', value: true, for_s: 0 },
    ],
  },
  title: '{probe} Ready to Remove',
  body: '{probe} reached {temp} (target {target}).',
  level: 'high',
  sinks: ['app', 'webpush', 'pushover', 'ntfy'],
  flash: 'Remove from Heat',
  for_s: 0,
  cooldown_s: 300,
  repeat_s: 0,
  only_while_cooking: true,
  rearm_on_setpoint: false,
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
        ['activity', 'State', 'Grill mode, probe at target / flip / resting, lid, error, VPN', () => ({ entity: 'grill', trait: 'mode', op: '==', value: 'Hold', for_s: 0, _open: true })],
        ['gauge', 'Numeric State', 'Pit temp (± setpoint), probe temp, battery, hopper, Pi RAM/CPU', () => ({ entity: 'grill', trait: 'within', op: '<=', value: defTol, for_s: 180, _open: true })],
      ];
      const clip = clipPaste();
      return el('div', { class: 'ha-menu-sheet' },
        el('div', { class: 'ha-menu-title' }, 'Add Condition'),
        el('div', { class: 'ha-menu-list' },
          clip ? el('button', {
            type: 'button', class: 'ha-menu-item',
            onclick: () => { dc(); clip._open = true; onAdd(clip); },
          }, lucide('clipboard', 'ic ha-menu-ic'), el('span', { class: 'ha-menu-lbl' }, `Paste: ${condMeta(clip, r.select.domain).title}`)) : null,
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

    const body = el('div', { class: 'cg-ha-flow' });

    const renderConditionCard = (node, list, idx, redraw) => {
      const u = degUnit();
      const dom = r.select.domain || 'grill';
      const det = el('details', { class: 'ha-card', open: !!node._open });
      det.addEventListener('toggle', () => { node._open = det.open; });

      const meta0 = condMeta(node, dom);
      const titleEl = el('div', { class: 'ha-card-title' }, meta0.title);
      const pillEl = el('span', { class: 'ha-entity-pill' }, meta0.pill);
      const syncTitle = () => {
        const m = condMeta(node, r.select.domain || 'grill');
        titleEl.textContent = m.title;
        pillEl.textContent = m.pill;
        refreshPreview();
      };

      const menuBtn = el('button', {
        type: 'button', class: 'ha-hdr-btn', 'aria-label': 'Condition actions',
        onclick: (e) => {
          e.preventDefault(); e.stopPropagation();
          const clip = clipPaste();
          dialog((dc) => el('div', { class: 'ha-menu-sheet' },
            el('div', { class: 'ha-menu-title' }, condMeta(node, dom).title),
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
        el('span', { class: 'ha-type-ic' }, lucide(meta0.icon, 'ic')),
        el('div', { class: 'ha-card-titles ha-title-row' }, titleEl, pillEl),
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
        const asState = isStateCondition(node, dom);

        // Allow switching between State and Numeric State right inside the card
        cBody.append(el('div', { class: 'field' },
          el('label', {}, 'Condition Type'),
          segmented([['state', 'State'], ['numeric', 'Numeric State']], asState ? 'state' : 'numeric', (v) => {
            if (v === 'state') {
              node.entity = 'grill'; node.trait = 'mode'; node.op = '=='; node.value = 'Hold';
            } else {
              node.entity = 'grill'; node.trait = 'within'; node.op = '<='; node.value = PF.units === 'C' ? 5 : 10;
            }
            touched();
            redraw();
          })));

        if (asState) {
          const curSt = STATE_ENTITIES.find((s) => s.entity === ent && s.trait === node.trait) || STATE_ENTITIES[0];
          const opts = STATE_ENTITIES.map((s) => [s.key, s.label]);
          const curKey = STATE_ENTITIES.some((s) => s.entity === ent && s.trait === node.trait) ? curSt.key : `${ent}:${node.trait}`;
          if (!STATE_ENTITIES.some((s) => s.key === curKey)) {
            opts.unshift([curKey, `${titleCase(ent)}: ${titleCase(node.trait)}`]);
          }
          cBody.append(el('div', { class: 'field' },
            el('label', {}, 'Entity'),
            selectBox(opts, curKey, (v) => {
              const found = STATE_ENTITIES.find((s) => s.key === v);
              if (found) {
                node.entity = found.entity;
                node.trait = found.trait;
                if (found.entity === 'probe') { r.select.domain = 'probe'; r.select.role = r.select.role || 'Food'; }
                if (found.kind === 'bool') { node.op = 'is_on'; node.value = true; }
                else if (found.kind === 'enum') { node.op = '=='; node.value = found.options[0]; }
                else { node.op = '=='; node.value = ''; }
              }
              touched();
              redraw();
            })));

          if (curSt.kind === 'bool') {
            const isOn = node.op !== 'is_off' && node.value !== false;
            cBody.append(el('div', { class: 'field' },
              el('label', {}, 'State'),
              segmented([['on', curSt.on], ['off', curSt.off]], isOn ? 'on' : 'off', (v) => {
                node.op = v === 'on' ? 'is_on' : 'is_off';
                node.value = v === 'on';
                touched();
                syncTitle();
              })));
          } else if (curSt.kind === 'enum') {
            cBody.append(
              el('div', { class: 'field' },
                el('label', {}, 'Comparison'),
                segmented([['==', 'Is'], ['!=', 'Is Not']], node.op === '!=' ? '!=' : '==', (v) => {
                  node.op = v; touched(); syncTitle();
                })),
              el('div', { class: 'field' },
                el('label', {}, 'State'),
                selectBox(curSt.options.map((m) => [m, m]), String(node.value || curSt.options[0]), (v) => {
                  node.value = v; touched(); syncTitle();
                })));
          } else {
            const strVal = isRefValue(node.value) ? '' : String(node.value ?? '');
            cBody.append(
              el('div', { class: 'field' },
                el('label', {}, 'Comparison'),
                selectBox([['==', 'Equals'], ['!=', 'Does not equal'], ['not_empty', 'Is not empty']], node.op || '==', (v) => {
                  node.op = v; touched(); syncTitle();
                })),
              node.op !== 'not_empty' ? el('div', { class: 'field' },
                el('label', {}, 'State Value'),
                el('input', {
                  type: 'text', value: strVal, placeholder: 'e.g. E01_OVERTEMP',
                  onchange: (e) => { node.value = e.target.value; touched(); syncTitle(); },
                })) : null);
          }
        } else {
          // Numeric State
          const isPitTemp = ent === 'grill' && (node.trait === 'within' || node.trait === 'over' || node.trait === 'temp');
          const curKey = isPitTemp ? 'grill:pit' : `${ent}:${node.trait}`;
          const numOpts = NUMERIC_ENTITIES.map((n) => [n.key, n.label]);
          if (!NUMERIC_ENTITIES.some((n) => n.key === curKey)) {
            numOpts.unshift([curKey, `${titleCase(ent)}: ${titleCase(node.trait)}`]);
          }
          const curNum = NUMERIC_ENTITIES.find((n) => n.key === curKey);

          cBody.append(el('div', { class: 'field' },
            el('label', {}, 'Entity'),
            selectBox(numOpts, curKey, (v) => {
              const found = NUMERIC_ENTITIES.find((n) => n.key === v);
              if (found) {
                node.entity = found.entity;
                node.trait = found.trait;
                if (found.entity === 'probe') { r.select.domain = 'probe'; r.select.role = r.select.role || 'Food'; }
                if (found.key === 'grill:pit') {
                  node.op = '<=';
                  node.value = PF.units === 'C' ? 5 : 10;
                } else if (found.key === 'probe:temp') {
                  node.op = '>=';
                  node.value = { trait: 'target' };
                } else {
                  node.op = '<=';
                  node.value = found.unit === '%' ? 20 : 0;
                }
              }
              touched();
              redraw();
            })));

          if (isPitTemp) {
            const refMode = node.trait === 'temp' ? 'custom' : 'setpoint';
            const dir = node.trait === 'within' ? 'within'
              : (node.trait === 'over' && (node.op === '<=' || node.op === '<')) ? 'below' : 'above';
            cBody.append(el('div', { class: 'field' },
              el('label', {}, 'Compare To'),
              segmented([['setpoint', 'Pit Target (Setpoint)'], ['custom', 'Custom Temp']], refMode, (v) => {
                if (v === 'setpoint') {
                  node.trait = 'within'; node.op = '<='; node.value = PF.units === 'C' ? 5 : 10;
                } else {
                  node.trait = 'temp'; node.op = '>='; node.value = PF.units === 'C' ? 107 : 225;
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
                    const mag = Math.abs(Number(isRefValue(node.value) ? 10 : node.value) || (PF.units === 'C' ? 5 : 10));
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
                    value: String(Math.abs(Number(isRefValue(node.value) ? 10 : (node.value ?? 10)))),
                    onchange: (e) => {
                      const mag = Math.max(0, parseFloat(e.target.value) || 0);
                      node.value = (node.trait === 'over' && (node.op === '<=' || node.op === '<')) ? -mag : mag;
                      touched();
                      syncTitle();
                    },
                  })));
            } else {
              const numVal = isRefValue(node.value) ? (PF.units === 'C' ? 107 : 225) : Number(node.value ?? 225);
              cBody.append(
                el('div', { class: 'field' },
                  el('label', {}, 'Comparison'),
                  selectBox([['>=', 'At or above (≥)'], ['<=', 'At or below (≤)'], ['>', 'Above (>)'], ['<', 'Below (<)']], node.op || '>=', (v) => {
                    node.op = v; touched(); syncTitle();
                  })),
                el('div', { class: 'field' },
                  el('label', {}, `Temperature (${u})`),
                  el('input', {
                    type: 'text', inputmode: 'decimal', value: String(numVal),
                    onchange: (e) => { node.value = parseFloat(e.target.value) || 0; touched(); syncTitle(); },
                  })));
            }
          } else {
            const unitTxt = curNum?.unit === 'deg' ? u : (curNum?.unit || '');
            const refObj = isRefValue(node.value) ? node.value : null;
            const cmpMode = refObj ? (refObj.trait === 'target' ? 'target' : 'setpoint') : 'custom';

            cBody.append(el('div', { class: 'field' },
              el('label', {}, 'Comparison'),
              selectBox([['>=', 'At or above (≥)'], ['<=', 'At or below (≤)'], ['>', 'Above (>)'], ['<', 'Below (<)'], ['==', 'Equals (=)']], node.op || '>=', (v) => {
                node.op = v; touched(); syncTitle();
              })));

            if (curNum?.supportsProbeTargetRef || refObj) {
              cBody.append(el('div', { class: 'field' },
                el('label', {}, 'Compare To'),
                segmented([['target', 'Probe Target'], ['custom', 'Custom Value']], cmpMode === 'custom' ? 'custom' : 'target', (v) => {
                  if (v === 'target') node.value = { trait: 'target', offset: 0 };
                  else node.value = PF.units === 'C' ? 74 : 165;
                  touched();
                  redraw();
                })));
            }

            if (isRefValue(node.value)) {
              cBody.append(el('div', { class: 'field' },
                el('label', {}, `Offset from ${node.value.trait === 'target' ? 'Probe Target' : titleCase(node.value.trait)} (${unitTxt || u})`),
                el('input', {
                  type: 'text', inputmode: 'decimal',
                  value: String(Number(node.value.offset || 0)),
                  onchange: (e) => { node.value.offset = parseFloat(e.target.value) || 0; touched(); syncTitle(); },
                })));
            } else {
              cBody.append(el('div', { class: 'field' },
                el('label', {}, `Value${unitTxt ? ` (${unitTxt})` : ''}`),
                el('input', {
                  type: 'text', inputmode: 'decimal',
                  value: String(node.value ?? 0),
                  onchange: (e) => { node.value = parseFloat(e.target.value) || 0; touched(); syncTitle(); },
                })));
            }
          }
        }

        // Home Assistant-style "For at least" duration (mm : ss)
        const totS = Math.max(0, Math.round(Number(node.for_s) || 0));
        const curM = Math.floor(totS / 60);
        const curS = totS % 60;
        const mIn = el('input', { type: 'text', inputmode: 'numeric', value: String(curM), placeholder: '0', 'aria-label': 'Minutes' });
        const sIn = el('input', { type: 'text', inputmode: 'numeric', value: String(curS), placeholder: '0', 'aria-label': 'Seconds' });
        const updateFor = () => {
          const mm = Math.max(0, parseInt(mIn.value, 10) || 0);
          const ss = Math.max(0, Math.min(59, parseInt(sIn.value, 10) || 0));
          node.for_s = mm * 60 + ss;
          touched();
          syncTitle();
        };
        mIn.onchange = updateFor;
        sIn.onchange = updateFor;
        cBody.append(el('div', { class: 'field' },
          el('label', {}, 'For at least'),
          el('div', { class: 'ha-for-row' },
            el('div', { class: 'ha-for-box' }, mIn, el('span', { class: 'muted' }, 'min')),
            el('span', { class: 'muted' }, ':'),
            el('div', { class: 'ha-for-box' }, sIn, el('span', { class: 'muted' }, 'sec')))));
      }

      det.append(head, cBody);
      return det;
    };

    const draw = () => {
      body.innerHTML = '';
      const sel = r.select;
      const isProbe = sel.domain === 'probe' || JSON.stringify(r.when).includes('"entity":"probe"');
      const instances = domainOf('probe')?.instances || [];

      const nameCard = el('div', { class: 'card tight cg-set-card' },
        el('div', { class: 'field' },
          el('label', {}, 'Notification Name'),
          el('input', {
            type: 'text', value: r.name || '', placeholder: 'e.g. Grill Reached Set Point',
            onchange: (e) => { r.name = e.target.value; touched(); },
          })));

      // Step 1: Trigger
      const trigMode = r.rearm_on_setpoint ? 'setpoint' : r.rearm_on_mode ? 'mode' : 'always';
      const trigLabel = trigMode === 'setpoint' ? 'New Setpoint Set'
        : trigMode === 'mode' ? 'Grill Mode Changed'
        : 'Always Armed';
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

      // Step 2: Conditions
      const condList = el('div', { class: 'ha-nested-list' });
      r.when.conditions.forEach((c, ci) => condList.append(renderConditionCard(c, r.when.conditions, ci, draw)));
      if (!r.when.conditions.length) {
        condList.append(el('p', { class: 'help', style: 'margin:0' }, 'Add a State, Numeric State, AND, or OR condition.'));
      }
      condList.append(el('button', {
        type: 'button', class: 'ha-add-pill',
        onclick: () => pickConditionDialog((c) => { r.when.conditions.push(c); touched(); draw(); }),
      }, lucide('plus', 'ic'), el('span', {}, 'Add condition')));

      const probeScope = isProbe ? el('div', { class: 'card tight cg-set-card', style: 'margin-bottom:8px' },
        el('div', { class: 'field' }, el('label', {}, 'Food Probes'),
          segmented([['any', 'Any Probe'], ['every', 'All Probes']], sel.match || 'any', (v) => { sel.match = v; touched(); refreshPreview(); })),
        el('div', { class: 'field' }, el('label', {}, 'Probe Role'),
          selectBox(ROLES, sel.role || 'Food', (v) => { sel.role = v; touched(); draw(); refreshPreview(); })),
        el('div', { class: 'field' }, el('label', {}, 'Connection'),
          selectBox(LINKS, sel.link || 'any', (v) => { sel.link = v; touched(); refreshPreview(); })),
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
            el('div', { class: 'ha-card-sub' }, `${r.when.op === 'any' ? 'OR · Any' : 'AND · All'} of ${r.when.conditions.length} condition${r.when.conditions.length === 1 ? '' : 's'}`))),
        el('div', { class: 'ha-card-body' },
          r.when.conditions.length > 1 ? el('div', { class: 'field' },
            el('label', {}, 'Match Mode'),
            segmented([['all', 'AND (All)'], ['any', 'OR (Any)']], r.when.op, (v) => { r.when.op = v; touched(); draw(); })) : null,
          probeScope,
          condList));

      // Step 3: Actions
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
              el('div', { class: 'help' }, 'Flash alert on the ILI9341 display until acknowledged.')),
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
    el('div', { class: 'ha-menu-title' }, 'New Notification Recipe'),
    el('div', { class: 'ha-menu-list' },
      el('button', { type: 'button', class: 'ha-menu-item', onclick: () => { dc(); edit(setpointReachedPreset(), true); } },
        lucide('crosshair', 'ic ha-menu-ic'),
        el('span', { class: 'ha-menu-lbl' },
          el('div', { style: 'font-weight:600' }, 'Grill Reached Set Point'),
          el('div', { class: 'help', style: 'margin:0;font-size:12px' }, 'New Setpoint → Pit ±10° for 3 min → Notify'))),
      el('button', { type: 'button', class: 'ha-menu-item', onclick: () => { dc(); edit(probeAtTargetPreset(), true); } },
        lucide('thermometer', 'ic ha-menu-ic'),
        el('span', { class: 'ha-menu-lbl' },
          el('div', { style: 'font-weight:600' }, 'Food Probe At Target'),
          el('div', { class: 'help', style: 'margin:0;font-size:12px' }, 'State(Food Probes: Any = At Target) → Notify & Grill Screen'))),
      el('button', { type: 'button', class: 'ha-menu-item', onclick: () => { dc(); edit(blankRule(), true); } },
        lucide('plus', 'ic ha-menu-ic'),
        el('span', { class: 'ha-menu-lbl' },
          el('div', { style: 'font-weight:600' }, 'Custom Notification'),
          el('div', { class: 'help', style: 'margin:0;font-size:12px' }, 'Build with State, Numeric State, AND / OR')))),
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

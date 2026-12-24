import { PF, el, api, patchSettings, transferActions, actionBar, toast, confirmDialog, dialog, pushScreen, degUnit, actionBtn, screenActions, iconBtn, segmented, selectBox } from '../app.js';
import { icon as lucide } from '../icons.js';
import {
  titleCase, describeNode, catalogue, cat, domainOf, hoistFor,
  forDurationField, fmtForDuration, entityPickerField, liveProbes, haMenuDialog,
} from '../conditions.js';

// Conditional Notifications & Automations:
// Node-RED + Home Assistant-inspired Trigger -> Conditions -> Multi-Action Chains.
// Supports searchable Category + Individual Entity picker, universal For (S/Min/Hr/Days),
// inline per-probe reference isolation, and compoundable actions (Notify, Display, Mode/E-Stop,
// Output/Fan with duration, Delay, Set Target, Set Timer, Run Recipe).

const LEVELS = [['info', 'Info'], ['normal', 'Normal'], ['high', 'High'], ['critical', 'Critical']];
const RANK = { critical: 0, high: 1, normal: 2, info: 3 };
const byUrgencyThenName = (a, b) => (RANK[a.level] ?? 2) - (RANK[b.level] ?? 2) ||
  String(a.name || a.id).localeCompare(String(b.name || b.id), undefined, { sensitivity: 'base', numeric: true });
const SINKS = [['app', 'In App'], ['webpush', 'This Device'], ['pushover', 'Pushover'], ['ntfy', 'ntfy']];
const ROLES = [['any', 'Any Probe'], ['Food', 'Food Probes'], ['Primary', 'Pit Probe'], ['Ambient', 'Ambient Probes'], ['Aux', 'Aux Probes']];
const LINKS = [['any', 'Wired & Bluetooth'], ['bluetooth', 'Bluetooth Only'], ['wired', 'Wired Only']];
const MODES = [
  ['Stop', 'Stop'],
  ['Monitor', 'Monitor'],
  ['Prime', 'Prime'],
  ['Startup', 'Startup'],
  ['Relight', 'Relight'],
  ['Smoke', 'Smoke'],
  ['Hold', 'Hold'],
  ['Shutdown', 'Finish (Shutdown)'],
  ['Manual', 'Manual'],
  ['Error', 'Error'],
];
const modeLabel = (m) => MODES.find(([v]) => v === m)?.[1] || m || 'Hold';
const ACTION_MODES = [
  ['Stop', 'Emergency Stop (Immediate Off)'],
  ['Shutdown', 'Finish (Graceful Shutdown)'],
  ['Hold', 'Hold (Set Temperature)'],
  ['Smoke', 'Smoke'],
  ['Startup', 'Startup'],
  ['Monitor', 'Monitor'],
  ['Manual', 'Manual'],
];
const OUTPUTS = [
  ['fan', 'Fan'],
  ['auger', 'Auger'],
  ['igniter', 'Igniter'],
  ['power', 'Power'],
];
const SENSORS = [
  ['lid', 'Lid Switch Sensor'],
  ['aux', 'Aux Hardware Sensor'],
];

/* Curated State & Event entities (Categories) */
const STATE_CATS = [
  { id: 'grill:mode', section: 'category', icon: 'flame', entity: 'grill', trait: 'mode', label: 'Grill: Mode', sub: 'Category · Mode is / Mode changed', pill: 'Grill Mode', kind: 'enum', options: MODES },
  { id: 'grill:setpoint_evt', section: 'category', icon: 'crosshair', entity: 'grill', trait: 'setpoint', label: 'Grill: Set Point Target', sub: 'Category · New target / Target cleared', pill: 'Set Point', kind: 'target_evt' },
  { id: 'grill:target_reached', section: 'category', icon: 'crosshair', entity: 'grill', trait: 'target_reached', label: 'Pit Probe: Set Point Reached', sub: 'Category · Pit Probe', pill: 'Pit Probe', kind: 'bool', on: 'Reached', off: 'Not Reached', onEvt: 'Reaches Setpoint', offEvt: 'Leaves Setpoint' },
  { id: 'grill:lid_open', section: 'category', icon: 'door-open', entity: 'grill', trait: 'lid_open', label: 'Grill: Lid State', sub: 'Category · Open / Closed / Opens / Closes', pill: 'Grill Lid', kind: 'bool', on: 'Open', off: 'Closed', onEvt: 'Opens', offEvt: 'Closes' },
  { id: 'grill:lid_recovering', section: 'category', icon: 'door-open', entity: 'grill', trait: 'lid_recovering', label: 'Grill: Lid Recovering', sub: 'Category · Grill', pill: 'Lid Recovery', kind: 'bool', on: 'Recovering', off: 'Normal' },
  { id: 'grill:smoke_plus', section: 'category', icon: 'cloud', entity: 'grill', trait: 'smoke_plus', label: 'Grill: Smoke+', sub: 'Category · Grill', pill: 'Smoke+', kind: 'bool', on: 'On', off: 'Off', onEvt: 'Turns On', offEvt: 'Turns Off' },
  { id: 'grill:heating', section: 'category', icon: 'flame', entity: 'grill', trait: 'heating', label: 'Grill: Heating', sub: 'Category · Grill', pill: 'Heating', kind: 'bool', on: 'Heating', off: 'Idle' },
  { id: 'grill:error', section: 'category', icon: 'triangle-alert', entity: 'grill', trait: 'error', label: 'Grill: Error Code', sub: 'Category · Grill', pill: 'Grill Error', kind: 'string' },
  { id: 'probe:connected', section: 'category', icon: 'bluetooth', entity: 'probe', role: 'any', trait: 'connected', label: 'Probes: Connection', sub: 'Category · Connects / Disconnects / Unavailable', pill: 'Probes', kind: 'conn', on: 'Connected', off: 'Disconnected', onEvt: 'Connects', offEvt: 'Disconnects' },
  { id: 'probe:target_evt', section: 'category', icon: 'crosshair', entity: 'probe', role: 'Food', trait: 'target', label: 'Food Probes: Target Event', sub: 'Category · New target / Target cleared', pill: 'Food Probes', kind: 'target_evt' },
  { id: 'probe:at_target', section: 'category', icon: 'thermometer', entity: 'probe', role: 'Food', trait: 'at_target', label: 'Food Probes: At Target (Rest To / Remove At)', sub: 'Category · Per-probe inline reference', pill: 'Food Probes', kind: 'bool', on: 'At Target', off: 'Below Target', onEvt: 'Reaches Target', offEvt: 'Drops Below Target' },
  { id: 'probe:step_due', section: 'category', icon: 'thermometer', entity: 'probe', role: 'Food', trait: 'step_due', label: 'Food Probes: Next Cook Step Reached', sub: 'Category · Flip / Wrap / Spritz', pill: 'Food Probes', kind: 'bool', on: 'Step Reached', off: 'Pending' },
  { id: 'probe:resting', section: 'category', icon: 'thermometer', entity: 'probe', role: 'Food', trait: 'resting', label: 'Food Probes: Resting', sub: 'Category · Food Probe', pill: 'Food Probes', kind: 'bool', on: 'Resting', off: 'Cooking' },
  { id: 'probe:rest_done', section: 'category', icon: 'circle-check', entity: 'probe', role: 'Food', trait: 'rest_done', label: 'Food Probes: Rest Complete', sub: 'Category · Food Probe', pill: 'Food Probes', kind: 'bool', on: 'Rest Done', off: 'Resting' },
  { id: 'probe:in_use', section: 'category', icon: 'thermometer', entity: 'probe', role: 'Food', trait: 'in_use', label: 'Food Probes: In This Cook', sub: 'Category · Active cook probes', pill: 'Food Probes', kind: 'bool', on: 'In Cook', off: 'Unused' },
  { id: 'sensor:lid', section: 'category', icon: 'zap', entity: 'sensor:lid', trait: 'state', label: 'Sensor: Lid Switch', sub: 'Category · Hardware sensor On / Off', pill: 'Lid Sensor', kind: 'bool', on: 'On', off: 'Off', onEvt: 'Turns On', offEvt: 'Turns Off' },
  { id: 'recipe:active', section: 'category', icon: 'book-open', entity: 'recipe', trait: 'active', label: 'Recipe: Active', sub: 'Category · Recipe', pill: 'Recipe', kind: 'bool', on: 'Running', off: 'Stopped', onEvt: 'Starts', offEvt: 'Ends' },
  { id: 'recipe:waiting', section: 'category', icon: 'hand', entity: 'recipe', trait: 'waiting', label: 'Recipe: Waiting for Confirmation', sub: 'Category · Recipe', pill: 'Recipe', kind: 'bool', on: 'Waiting', off: 'Running' },
  { id: 'timer:expired', section: 'category', icon: 'timer', entity: 'timer', trait: 'expired', label: 'Timer: Expired', sub: 'Category · Fires when cook timer finishes', pill: 'Timer', kind: 'bool', on: 'Expired', off: 'Idle', onEvt: 'Expires', offEvt: 'Clears' },
  { id: 'timer:running', section: 'category', icon: 'timer', entity: 'timer', trait: 'running', label: 'Timer: Running', sub: 'Category · Timer', pill: 'Timer', kind: 'bool', on: 'Running', off: 'Stopped', onEvt: 'Starts', offEvt: 'Stops' },
  { id: 'timer:paused', section: 'category', icon: 'timer', entity: 'timer', trait: 'paused', label: 'Timer: Paused', sub: 'Category · Timer', pill: 'Timer', kind: 'bool', on: 'Paused', off: 'Active' },
  { id: 'system:tailscale_online', section: 'category', icon: 'network', entity: 'system', trait: 'tailscale_online', label: 'System: Tailscale VPN', sub: 'Category · System', pill: 'Tailscale', kind: 'conn', on: 'Connected', off: 'Disconnected', onEvt: 'Connects', offEvt: 'Disconnects' },
  { id: 'system:backup_done', section: 'category', icon: 'archive', entity: 'system', trait: 'backup_done', label: 'System: Backup Finished', sub: 'Category · System', pill: 'Backup', kind: 'bool', on: 'Finished', off: 'Idle' },
  { id: 'system:backup_failed', section: 'category', icon: 'triangle-alert', entity: 'system', trait: 'backup_failed', label: 'System: Backup Failed', sub: 'Category · System', pill: 'Backup', kind: 'bool', on: 'Failed', off: 'OK' },
  { id: 'system:restarted', section: 'category', icon: 'power', entity: 'system', trait: 'restarted', label: 'System: Grill Restarted', sub: 'Category · System', pill: 'System', kind: 'bool', on: 'Restarted', off: 'Normal' },
  { id: 'system:update_available', section: 'category', icon: 'activity', entity: 'system', trait: 'update_available', label: 'System: PiFire Update Available', sub: 'Category · System', pill: 'System', kind: 'bool', on: 'Available', off: 'Up to Date' },
];

/* Curated Numeric State entities (Categories) */
const NUMERIC_CATS = [
  { id: 'grill:pit', section: 'category', icon: 'gauge', entity: 'grill', trait: 'within', label: 'Pit Probe: Temperature', sub: 'Category · Pit Probe (± setpoint or custom)', pill: 'Pit Probe', unit: 'deg', supportsSetpointRef: true },
  { id: 'grill:setpoint', section: 'category', icon: 'crosshair', entity: 'grill', trait: 'setpoint', label: 'Grill: Set Point', sub: 'Category · Grill', pill: 'Set Point', unit: 'deg' },
  { id: 'probe:temp', section: 'category', icon: 'thermometer', entity: 'probe', role: 'Food', trait: 'temp', label: 'Food Probes: Temperature', sub: 'Category · Per-probe inline reference', pill: 'Food Probes', unit: 'deg', supportsProbeTargetRef: true },
  { id: 'probe:food_ambient', section: 'category', icon: 'thermometer', entity: 'probe', role: 'Food', trait: 'ambient', label: 'Food Probes: Ambient Temp', sub: 'Category · Active probe ambient sensor', pill: 'Probe Ambient', unit: 'deg' },
  { id: 'probe:ambient', section: 'category', icon: 'thermometer', entity: 'probe', role: 'Ambient', trait: 'ambient', label: 'Ambient Probes: Temperature', sub: 'Category · Ambient / Aux Probe', pill: 'Ambient Probe', unit: 'deg' },
  { id: 'probe:over', section: 'category', icon: 'thermometer', entity: 'probe', role: 'Food', trait: 'over', label: 'Food Probes: Degrees Past Target', sub: 'Category · Per-probe inline reference', pill: 'Food Probes', unit: 'deg' },
  { id: 'probe:eta', section: 'category', icon: 'hourglass', entity: 'probe', role: 'Food', trait: 'eta', label: 'Food Probes: Time To Target (s)', sub: 'Category · Per-probe ETA', pill: 'Food Probes', unit: 's' },
  { id: 'probe:eta_step', section: 'category', icon: 'hourglass', entity: 'probe', role: 'Food', trait: 'eta_step', label: 'Food Probes: Time To Next Step (s)', sub: 'Category · Flip / Wrap ETA', pill: 'Food Probes', unit: 's' },
  { id: 'probe:battery', section: 'category', icon: 'battery', entity: 'probe', role: 'any', trait: 'battery', label: 'Food Probes: Battery (%)', sub: 'Category · Wireless probes', pill: 'Probe Battery', unit: '%' },
  { id: 'probe:signal', section: 'category', icon: 'wifi', entity: 'probe', role: 'any', trait: 'signal', label: 'Food Probes: Signal Bars', sub: 'Category · Wireless probes', pill: 'Probe Signal', unit: 'bars' },
  { id: 'grill:aiming_s', section: 'category', icon: 'timer', entity: 'grill', trait: 'aiming_s', label: 'Grill: Time Since Mode / Setpoint Change (s)', sub: 'Category · Grill', pill: 'Grill Timer', unit: 's' },
  { id: 'grill:cook_elapsed', section: 'category', icon: 'timer', entity: 'grill', trait: 'cook_elapsed', label: 'Grill: Total Cook Time (s)', sub: 'Category · Grill', pill: 'Cook Time', unit: 's' },
  { id: 'hopper:level', section: 'category', icon: 'package', entity: 'hopper', trait: 'level', label: 'Hopper: Pellet Level (%)', sub: 'Category · Hopper', pill: 'Hopper', unit: '%' },
  { id: 'timer:remaining', section: 'category', icon: 'timer', entity: 'timer', trait: 'remaining', label: 'Timer: Remaining (s)', sub: 'Category · Timer', pill: 'Timer', unit: 's' },
  { id: 'weather:temp', section: 'category', icon: 'cloud-sun', entity: 'weather', trait: 'temp', label: 'Weather: Outdoor Temperature', sub: 'Category · Weather', pill: 'Weather', unit: 'deg' },
  { id: 'weather:wind', section: 'category', icon: 'cloud-sun', entity: 'weather', trait: 'wind', label: 'Weather: Wind Speed', sub: 'Category · Weather', pill: 'Weather', unit: 'km/h' },
  { id: 'system:mem_free_pct', section: 'category', icon: 'activity', entity: 'system', trait: 'mem_free_pct', label: 'Raspberry Pi: Available RAM (%)', sub: 'Category · System', pill: 'Pi RAM', unit: '%' },
  { id: 'system:cpu_temp', section: 'category', icon: 'thermometer', entity: 'system', trait: 'cpu_temp', label: 'Raspberry Pi: CPU Temp', sub: 'Category · System', pill: 'Pi CPU', unit: 'deg' },
  { id: 'system:wifi_signal', section: 'category', icon: 'wifi', entity: 'system', trait: 'wifi_signal', label: 'System: Wi-Fi Signal (%)', sub: 'Category · System', pill: 'Wi-Fi', unit: '%' },
];

function buildStateEntityItems() {
  const items = [...STATE_CATS];
  for (const p of liveProbes()) {
    const tag = `${p.role || 'Food'}${p.wireless ? ' · Bluetooth' : ''}`;
    items.push(
      { id: `probe:${p.label}|connected`, section: 'individual', icon: 'bluetooth', entity: `probe:${p.label}`, trait: 'connected', label: `${p.name}: Connection`, sub: `Individual Probe · ${tag}`, pill: p.name, kind: 'conn', on: 'Connected', off: 'Disconnected', onEvt: 'Connects', offEvt: 'Disconnects' },
      { id: `probe:${p.label}|target_evt`, section: 'individual', icon: 'crosshair', entity: `probe:${p.label}`, trait: 'target', label: `${p.name}: Target Event`, sub: `Individual Probe · ${tag}`, pill: p.name, kind: 'target_evt' },
      { id: `probe:${p.label}|at_target`, section: 'individual', icon: 'thermometer', entity: `probe:${p.label}`, trait: 'at_target', label: `${p.name}: At Target`, sub: `Individual Probe · ${tag}`, pill: p.name, kind: 'bool', on: 'At Target', off: 'Below Target', onEvt: 'Reaches Target', offEvt: 'Drops Below Target' },
      { id: `probe:${p.label}|step_due`, section: 'individual', icon: 'thermometer', entity: `probe:${p.label}`, trait: 'step_due', label: `${p.name}: Next Cook Step`, sub: `Individual Probe · ${tag}`, pill: p.name, kind: 'bool', on: 'Step Reached', off: 'Pending' },
    );
  }
  for (const [k, lbl] of OUTPUTS) {
    items.push({
      id: `output:${k}|state`, section: 'individual', icon: k === 'fan' ? 'fan' : 'zap',
      entity: `output:${k}`, trait: 'state', label: `Output: ${lbl}`, sub: 'Individual Output', pill: lbl, kind: 'bool', on: 'On', off: 'Off', onEvt: 'Turns On', offEvt: 'Turns Off',
    });
  }
  for (const [k, lbl] of SENSORS) {
    items.push({
      id: `sensor:${k}|state`, section: 'individual', icon: 'zap',
      entity: `sensor:${k}`, trait: 'state', label: `Sensor: ${lbl}`, sub: 'Individual Sensor', pill: lbl, kind: 'bool', on: 'On', off: 'Off', onEvt: 'Turns On', offEvt: 'Turns Off',
    });
  }
  return items;
}

function buildNumericEntityItems() {
  const items = [...NUMERIC_CATS];
  for (const p of liveProbes()) {
    const tag = `${p.role || 'Food'}${p.wireless ? ' · Bluetooth' : ''}`;
    items.push(
      { id: `probe:${p.label}|temp`, section: 'individual', icon: 'thermometer', entity: `probe:${p.label}`, trait: 'temp', label: `${p.name}: Temperature`, sub: `Individual Probe · ${tag}`, pill: p.name, unit: 'deg', supportsProbeTargetRef: true },
      { id: `probe:${p.label}|ambient`, section: 'individual', icon: 'thermometer', entity: `probe:${p.label}`, trait: 'ambient', label: `${p.name}: Ambient Temp`, sub: `Individual Probe · ${tag}`, pill: p.name, unit: 'deg' },
      { id: `probe:${p.label}|battery`, section: 'individual', icon: 'battery', entity: `probe:${p.label}`, trait: 'battery', label: `${p.name}: Battery (%)`, sub: `Individual Probe · ${tag}`, pill: p.name, unit: '%' },
    );
  }
  items.push({
    id: 'output:fan|percent', section: 'individual', icon: 'fan',
    entity: 'output:fan', trait: 'percent', label: 'Output: Fan Speed (%)', sub: 'Individual Output', pill: 'Fan %', unit: '%',
  });
  return items;
}

let ruleClip = null;
let actionClip = null;
const clipCopy = (n) => { ruleClip = structuredClone(n); };
const clipPaste = () => (ruleClip ? structuredClone(ruleClip) : null);

function isGroup(n) {
  return !!n && (n.op === 'all' || n.op === 'any') && Array.isArray(n.conditions);
}

function isRefValue(v) {
  return !!v && typeof v === 'object' && typeof v.trait === 'string';
}

function isStateCondition(c, domain) {
  const ent = c.entity || domain || 'grill';
  const baseEnt = String(ent).split(':')[0];
  const tr = c.trait || '';
  if (['is_on', 'is_off', 'changed', 'connects', 'disconnects', 'became_on', 'became_off', 'new_target', 'target_cleared', 'unavailable', 'available'].includes(c.op)) return true;
  if (STATE_CATS.some((s) => s.entity === baseEnt && s.trait === tr && s.kind !== 'target_evt')) return true;
  if ((baseEnt === 'output' || baseEnt === 'sensor') && tr === 'state') return true;
  if (typeof c.value === 'boolean') return true;
  const tDef = domainOf(baseEnt)?.traits?.find((t) => t.id === tr);
  return tDef?.type === 'bool' || tDef?.type === 'enum' || tDef?.type === 'string';
}

function condMeta(c, domain) {
  const u = degUnit();
  const hold = c.for_s > 0 ? ` · ${fmtForDuration(c.for_s)}` : '';
  if (isGroup(c)) {
    const joiner = c.op === 'any' ? ' or ' : ' and ';
    const parts = (c.conditions || []).map((k) => {
      const m = condMeta(k, domain);
      return isGroup(k) ? `(${m.title})` : `${m.pill} ${m.title}`;
    }).filter(Boolean);
    return {
      icon: c.op === 'any' ? 'logic-or' : 'ampersand',
      title: parts.length ? `${parts.join(joiner)}${hold}` : 'No conditions yet',
      pill: c.op === 'any' ? 'OR' : 'AND',
    };
  }
  const ent = c.entity || domain || 'grill';
  const [baseEnt, instName] = String(ent).split(':');
  const tr = c.trait || '';
  const pillOverride = instName ? (liveProbes().find((p) => p.label === instName)?.name || titleCase(instName)) : null;

  // State condition
  const stDef = STATE_CATS.find((s) => (s.entity === ent || s.entity === baseEnt) && s.trait === tr)
    || ((baseEnt === 'output' || baseEnt === 'sensor') && tr === 'state'
      ? { kind: 'bool', on: 'On', off: 'Off', onEvt: 'Turns On', offEvt: 'Turns Off', pill: pillOverride || titleCase(baseEnt), label: titleCase(baseEnt) }
      : null);
  if (stDef) {
    if (c.op === 'unavailable') return { icon: 'activity', title: `Unavailable${hold}`, pill: pillOverride || stDef.pill };
    if (c.op === 'available') return { icon: 'activity', title: `${stDef.kind === 'target_evt' ? 'Has Target' : 'Available'}${hold}`, pill: pillOverride || stDef.pill };
    if (c.op === 'new_target') return { icon: 'activity', title: `New Target${hold}`, pill: pillOverride || stDef.pill };
    if (c.op === 'target_cleared') return { icon: 'activity', title: `Target Cleared${hold}`, pill: pillOverride || stDef.pill };
    if (c.op === 'changed') return { icon: 'activity', title: `Changed${hold}`, pill: pillOverride || stDef.pill };
    if (c.op === 'connects' || c.op === 'became_on') return { icon: 'activity', title: `${stDef.onEvt || `Becomes ${stDef.on || 'On'}`}${hold}`, pill: pillOverride || stDef.pill };
    if (c.op === 'disconnects' || c.op === 'became_off') return { icon: 'activity', title: `${stDef.offEvt || `Becomes ${stDef.off || 'Off'}`}${hold}`, pill: pillOverride || stDef.pill };
    if (stDef.kind === 'bool' || stDef.kind === 'conn') {
      const wantOn = c.op !== 'is_off' && c.value !== false;
      return { icon: 'activity', title: `State is ${wantOn ? stDef.on : stDef.off}${hold}`, pill: pillOverride || stDef.pill };
    }
    if (stDef.kind === 'enum') {
      const not = c.op === '!=' || c.op === 'is_not';
      return { icon: 'activity', title: `Mode ${not ? 'is not' : 'is'} ${modeLabel(c.value || 'Hold')}${hold}`, pill: pillOverride || stDef.pill };
    }
    return { icon: 'activity', title: `${stDef.label} ${c.op === '!=' ? '!=' : 'is'} ${c.value || '—'}${hold}`, pill: pillOverride || stDef.pill };
  }

  // Pit Temp numeric state (within / over / temp)
  if (baseEnt === 'grill' && tr === 'within') {
    return { icon: 'gauge', title: `Within ±${c.value ?? 10}${u} of setpoint${hold}`, pill: 'Pit Probe' };
  }
  if (baseEnt === 'grill' && tr === 'over') {
    const v = Number(c.value ?? 0);
    const dir = (c.op === '<=' || c.op === '<') ? 'below' : 'above';
    return { icon: 'gauge', title: `${Math.abs(v)}${u} ${dir} setpoint${hold}`, pill: 'Pit Probe' };
  }
  if (baseEnt === 'grill' && tr === 'temp') {
    return { icon: 'gauge', title: `${c.op || '>='} ${isRefValue(c.value) ? titleCase(c.value.trait) : `${c.value ?? 225}${u}`}${hold}`, pill: 'Pit Probe' };
  }

  // Other numeric state
  const numDef = NUMERIC_CATS.find((n) => n.entity === baseEnt && n.trait === tr);
  const unitTxt = numDef?.unit === 'deg' ? u : (numDef?.unit || (tr === 'percent' ? '%' : ''));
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
    pill: pillOverride || numDef?.pill || titleCase(tr || baseEnt),
  };
}

function actionMeta(a, recipes = []) {
  const u = degUnit();
  if (a.type === 'notify') {
    const sinks = a.sinks || [];
    const ch = sinks.length >= SINKS.length ? 'All devices' : `${sinks.length || 1} channel${sinks.length === 1 ? '' : 's'}`;
    return { icon: 'bell', title: a.title || 'Send Notification', pill: ch };
  }
  if (a.type === 'display') {
    return { icon: 'monitor', title: `Grill Screen: ${a.text || 'Alert'}`, pill: 'Display' };
  }
  if (a.type === 'mode') {
    const m = a.mode || 'Stop';
    const extra = m === 'Hold' && a.setpoint > 0 ? ` ${a.setpoint}${u}` : '';
    return { icon: m === 'Stop' ? 'octagon-x' : 'flame', title: m === 'Stop' ? 'Emergency Stop' : `Set Mode: ${modeLabel(m)}${extra}`, pill: 'Grill Mode' };
  }
  if (a.type === 'lid') {
    return { icon: 'door-open', title: a.state === false ? 'Cancel Lid Open' : 'Trigger Lid Open', pill: 'Lid' };
  }
  if (a.type === 'recipe_step') {
    const map = { next: 'Continue Recipe Step', skip: 'Skip Recipe Step', back: 'Previous Recipe Step', stop: 'Stop Recipe' };
    return { icon: 'book-open', title: map[a.op] || 'Continue Recipe Step', pill: 'Recipe' };
  }
  if (a.type === 'smoke_plus') {
    return { icon: 'cloud', title: `Smoke+ ${a.enabled === false ? 'Off' : 'On'}`, pill: 'Smoke+' };
  }
  if (a.type === 'output') {
    const lbl = titleCase(a.output || 'fan');
    const st = a.state === false ? 'Off' : 'On';
    const dur = a.state !== false && a.duration_s > 0 ? ` ${fmtForDuration(a.duration_s)}` : '';
    return { icon: a.output === 'fan' ? 'fan' : 'zap', title: `${lbl} ${st}${dur}`, pill: 'Output' };
  }
  if (a.type === 'set_target') {
    const kind = a.target_kind === 'probe' ? (a.label ? a.label : 'Matched Probe') : 'Pit Setpoint';
    return { icon: 'crosshair', title: `Set ${kind} to ${a.temp || 0}${u}`, pill: 'Target' };
  }
  if (a.type === 'delay') {
    return { icon: 'clock', title: `Wait ${fmtForDuration(a.duration_s || 60).replace(/^for /, '')}`, pill: 'Delay' };
  }
  if (a.type === 'timer') {
    return { icon: 'timer', title: `Start Timer (${fmtForDuration(a.seconds || 600).replace(/^for /, '')})`, pill: 'Timer' };
  }
  if (a.type === 'recipe') {
    const rec = recipes.find((x) => Number(x.id) === Number(a.recipe_id));
    return { icon: 'play', title: `Run Recipe: ${rec?.name || `#${a.recipe_id || '?'}`}`, pill: 'Recipe' };
  }
  if (a.type === 'run_rule') {
    const label = a.rule_name || a.rule_id || 'Select rule';
    return { icon: a.rule_kind === 'automation' ? 'zap' : 'bell', title: `Trigger: ${label}`, pill: a.rule_kind === 'automation' ? 'Automation' : 'Notification' };
  }
  return { icon: 'zap', title: titleCase(a.type || 'Action'), pill: 'Action' };
}

function condFullTitle(c, domain, sel) {
  const m = condMeta(c, domain);
  if (isGroup(c)) return `${m.pill}: ${m.title.replace(' · ', ' ')}`;
  const ent = c.entity || domain || 'grill';
  const [baseEnt, instName] = String(ent).split(':');
  let subject = m.pill;
  if (!instName && baseEnt === 'probe') {
    const scope = sel?.match === 'every' ? 'All' : 'Any';
    const role = sel?.role === 'Ambient' ? 'Ambient Probe' : sel?.role === 'Primary' ? 'Pit Probe' : 'Food Probe';
    subject = `${scope} ${role}${scope === 'All' ? 's' : ''}`;
  } else if (!instName && baseEnt === 'grill' && (c.trait === 'temp' || c.trait === 'within' || c.trait === 'over')) {
    subject = 'Any Pit Probe';
  }
  const cleanTitle = m.title
    .replace(/^State /, '')
    .replace(' · ', ' ')
    .replace(/\bfor (\d+) sec\b/, 'for $1 Sec')
    .replace(/\bfor (\d+) min\b/, 'for $1 Min')
    .replace(/\bfor (\d+) hr\b/, 'for $1 Hr');
  return `${subject} ${cleanTitle}`;
}

function actionFullTitle(a, recipes = []) {
  const m = actionMeta(a, recipes);
  if (a.type === 'notify') return `Notify: ${m.title} (${m.pill})`;
  if (a.type === 'display') return m.title;
  if (a.type === 'mode') return m.title.startsWith('Set Mode') ? m.title : `Set Mode: ${m.title}`;
  if (a.type === 'output') return `Output: ${m.title}`;
  return m.title;
}

function ensureRuleActions(r) {
  if (Array.isArray(r.actions) && r.actions.length) return r.actions;
  const arr = [{
    type: 'notify',
    title: r.title || r.name || '{grill}',
    body: r.body || '',
    level: r.level || 'normal',
    sinks: Array.isArray(r.sinks) && r.sinks.length ? [...r.sinks] : ['app', 'webpush', 'pushover'],
  }];
  const flashOn = typeof r.flash === 'string' ? r.flash.length > 0 : !!r.flash;
  if (flashOn) {
    arr.push({ type: 'display', text: typeof r.flash === 'string' ? r.flash : (r.title || 'Alert') });
  }
  r.actions = arr;
  return r.actions;
}

function syncLegacyActionFields(r) {
  const firstNotify = (r.actions || []).find((a) => a.type === 'notify');
  if (firstNotify) {
    r.title = firstNotify.title || r.name || '{grill}';
    r.body = firstNotify.body || '';
    r.level = firstNotify.level || r.level || 'normal';
    r.sinks = Array.isArray(firstNotify.sinks) && firstNotify.sinks.length ? [...firstNotify.sinks] : ['app'];
  }
  const firstDisplay = (r.actions || []).find((a) => a.type === 'display');
  r.flash = firstDisplay ? (firstDisplay.text || r.title || 'Alert') : '';
}

function summarise(r) {
  const dom = r.select?.domain || 'grill';
  const trigs = Array.isArray(r.triggers) && r.triggers.length
    ? r.triggers.map((t) => condFullTitle(t, dom, r.select)).join(' or ')
    : describeNode(r.when, dom, true);
  const nAct = Array.isArray(r.actions) ? r.actions.length : 1;
  const actTag = nAct > 1 ? ` → ${nAct} actions` : '';
  return `${trigs || 'No triggers'}${actTag}`;
}

function isAutomationRule(r) {
  if (!r) return false;
  if (r.safety === true || r.kind === 'automation') return true;
  if (Array.isArray(r.actions) && r.actions.length) {
    return r.actions.some((a) => a && a.type && a.type !== 'notify' && a.type !== 'display');
  }
  return false;
}

function hasNotifyAction(r) {
  if (!r) return false;
  if (Array.isArray(r.actions) && r.actions.length) {
    return r.actions.some((a) => a && a.type === 'notify');
  }
  return !isAutomationRule(r);
}

const blankRule = (mode = 'notifications') => {
  const isSafety = mode === 'safety';
  const isAuto = mode === 'automations' || isSafety;
  return {
    id: `r${Date.now().toString(36)}`,
    kind: isAuto ? 'automation' : 'notification',
    ...(isSafety ? { safety: true } : {}),
    name: '',
    enabled: true,
    ignore_unavailable: true,
    select: { domain: 'grill', role: 'any', link: 'any', match: 'any', include: [], exclude: [] },
    triggers: [isAuto
      ? { entity: 'grill', trait: 'mode', op: '==', value: 'Hold', for_s: 300, _open: true }
      : { entity: 'grill', trait: 'mode', op: 'changed', for_s: 0, _open: true }],
    when: { op: 'all', conditions: [] },
    actions: [isAuto
      ? { type: 'mode', mode: 'Shutdown', _open: false }
      : { type: 'notify', title: '', body: '', level: 'normal', sinks: ['app', 'webpush'], _open: false }],
    title: '',
    body: '',
    level: isSafety ? 'critical' : 'normal',
    sinks: ['app', 'webpush'],
    for_s: 0,
    cooldown_s: 60,
    repeat_s: 0,
    only_while_cooking: false,
  };
};

const setpointReachedPreset = () => ({
  id: `r${Date.now().toString(36)}`,
  name: 'Grill Reached Set Point',
  enabled: true,
  trigger_mode: 'edge',
  ignore_unavailable: true,
  select: { domain: 'grill', role: 'any', link: 'any', match: 'any', include: [], exclude: [] },
  when: {
    op: 'all',
    conditions: [
      { entity: 'grill', trait: 'mode', op: '==', value: 'Hold', for_s: 0 },
      { entity: 'grill', trait: 'within', op: '<=', value: PF.units === 'C' ? 5 : 10, for_s: 180 },
    ],
  },
  actions: [
    { type: 'notify', title: 'Grill Reached Set Point', body: 'Pit stabilized at {grill_temp} (target {setpoint}).', level: 'normal', sinks: ['app', 'webpush', 'pushover', 'ntfy'] },
  ],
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
  trigger_mode: 'edge',
  ignore_unavailable: true,
  select: { domain: 'probe', role: 'Food', link: 'any', match: 'any', include: [], exclude: [] },
  when: {
    op: 'all',
    conditions: [
      { entity: 'probe', trait: 'in_use', op: 'is_on', value: true, for_s: 0 },
      { entity: 'probe', trait: 'at_target', op: 'is_on', value: true, for_s: 0 },
    ],
  },
  actions: [
    { type: 'notify', title: '{probe} Ready to Remove', body: '{probe} reached {temp} (target {target}).', level: 'high', sinks: ['app', 'webpush', 'pushover', 'ntfy'] },
    { type: 'display', text: 'Remove from Heat' },
  ],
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

const overheatSafetyPreset = () => ({
  id: `r${Date.now().toString(36)}`,
  name: 'Overheat Safety Shutdown',
  enabled: true,
  trigger_mode: 'edge',
  ignore_unavailable: true,
  select: { domain: 'grill', role: 'any', link: 'any', match: 'any', include: [], exclude: [] },
  when: {
    op: 'all',
    conditions: [
      { entity: 'grill', trait: 'temp', op: '>=', value: PF.units === 'C' ? 288 : 550, for_s: 15 },
    ],
  },
  actions: [
    { type: 'notify', title: 'Overheat Detected!', body: 'Pit reached {grill_temp}. Triggering Emergency Stop and cooling fan.', level: 'critical', sinks: ['app', 'webpush', 'pushover', 'ntfy'] },
    { type: 'display', text: 'OVERHEAT STOP' },
    { type: 'mode', mode: 'Stop' },
    { type: 'output', output: 'fan', state: true, fan_pct: 100, duration_s: 300 },
  ],
  title: 'Overheat Detected!',
  body: 'Pit reached {grill_temp}. Triggering Emergency Stop and cooling fan.',
  level: 'critical',
  sinks: ['app', 'webpush', 'pushover', 'ntfy'],
  flash: 'OVERHEAT STOP',
  for_s: 0,
  cooldown_s: 300,
  repeat_s: 0,
  only_while_cooking: true,
  rearm_on_setpoint: false,
});

const btDisconnectPreset = () => ({
  id: `r${Date.now().toString(36)}`,
  name: 'Bluetooth Probe Disconnected',
  enabled: true,
  trigger_mode: 'edge',
  ignore_unavailable: false,
  select: { domain: 'probe', role: 'Food', link: 'bluetooth', match: 'any', include: [], exclude: [] },
  when: {
    op: 'all',
    conditions: [
      { entity: 'probe', trait: 'connected', op: 'disconnects', for_s: 0 },
    ],
  },
  actions: [
    { type: 'notify', title: '{probe} Disconnected', body: 'Lost Bluetooth connection to {probe}.', level: 'high', sinks: ['app', 'webpush', 'pushover', 'ntfy'] },
  ],
  title: '{probe} Disconnected',
  body: 'Lost Bluetooth connection to {probe}.',
  level: 'high',
  sinks: ['app', 'webpush', 'pushover', 'ntfy'],
  for_s: 0,
  cooldown_s: 120,
  repeat_s: 0,
  only_while_cooking: true,
});

const holdTimeoutPreset = () => ({
  id: `r${Date.now().toString(36)}`,
  name: 'Hold Timeout to Finish',
  enabled: true,
  trigger_mode: 'edge',
  ignore_unavailable: true,
  select: { domain: 'grill', role: 'any', link: 'any', match: 'any', include: [], exclude: [] },
  when: {
    op: 'all',
    conditions: [
      { entity: 'grill', trait: 'mode', op: '==', value: 'Hold', for_s: 300 },
    ],
  },
  actions: [
    { type: 'notify', title: 'Hold Complete — Finishing', body: 'Grill held for 5 min. Starting Finish cooldown.', level: 'normal', sinks: ['app', 'webpush'] },
    { type: 'mode', mode: 'Shutdown' },
  ],
  title: 'Hold Complete — Finishing',
  body: 'Grill held for 5 min. Starting Finish cooldown.',
  level: 'normal',
  sinks: ['app', 'webpush'],
  for_s: 0,
  cooldown_s: 300,
  repeat_s: 0,
  only_while_cooking: true,
});

const lidSensorPreset = () => ({
  id: `r${Date.now().toString(36)}`,
  name: 'Lid Sensor Auto-Pause',
  enabled: true,
  trigger_mode: 'edge',
  ignore_unavailable: true,
  select: { domain: 'grill', role: 'any', link: 'any', match: 'any', include: [], exclude: [] },
  when: {
    op: 'all',
    conditions: [
      { entity: 'sensor:lid', trait: 'state', op: 'became_on', for_s: 0 },
    ],
  },
  actions: [
    { type: 'lid', state: true },
  ],
  title: 'Lid Opened',
  body: 'Lid sensor triggered lid-open recovery.',
  level: 'info',
  sinks: ['app'],
  for_s: 0,
  cooldown_s: 5,
  repeat_s: 0,
  only_while_cooking: true,
});

// ---- editor -------------------------------------------------------------

function ruleEditor(rule, isNew, allRules, recipes = [], mode = 'notifications') {
  const r = structuredClone(rule);
  const isAuto = mode === 'automations' || isAutomationRule(r);
  const noun = isAuto ? 'Automation' : 'Notification';
  const plural = isAuto ? 'Automations' : 'Notifications';
  r.select ||= { domain: 'grill', role: 'any', link: 'any', match: 'any' };
  r.when ||= { op: 'all', conditions: [] };
  if (!isGroup(r.when)) r.when = { op: 'all', conditions: [r.when] };
  r.when.conditions ||= [];
  if (r.for_s > 0 && !r.when.for_s) r.when.for_s = r.for_s;
  r.for_s = 0;
  hoistFor(r.when);
  /* Normalize triggers[] array (Home Assistant When -> And if -> Then do model).
   * Legacy rules that only had when[] keep working seamlessly: promote their first condition into triggers[]
   * only when editing a new rule; existing legacy rules show triggers[] or when[] cleanly. */
  if (!Array.isArray(r.triggers)) {
    if (r.trigger && Array.isArray(r.trigger.conditions) && r.trigger.conditions.length) {
      r.triggers = r.trigger.conditions;
    } else if (!isNew && r.when.conditions.length) {
      r.triggers = [...r.when.conditions];
      r.when.conditions = [];
    } else {
      r.triggers = [];
    }
  }
  delete r.trigger;
  delete r.rearm_on_setpoint;
  delete r.rearm_on_mode;
  ensureRuleActions(r);

  return pushScreen((close) => {
    const wrap = el('div', { class: 'rule-edit sheet' });
    let ready = false;
    const touched = () => { if (ready) wrap.dispatchEvent(new CustomEvent('pf-dirty', { bubbles: true })); };
    const preview = el('div', { class: 'rule-preview' }, el('div', { class: 'muted' }, 'Preview…'));
    let previewTimer = null;
    const refreshPreview = () => {
      syncLegacyActionFields(r);
      clearTimeout(previewTimer);
      previewTimer = setTimeout(async () => {
        try {
          const p = await api('/rules/preview', { body: r });
          preview.innerHTML = '';
          preview.append(...[
            el('div', { class: 'pv-title' }, p.title || '(Untitled)'),
            p.body ? el('div', { class: 'pv-body' }, p.body) : null,
            el('div', { class: 'meta' }, `${p.selected} watched · ${p.matching} matching`),
          ].filter(Boolean));
        } catch { /* leave last preview */ }
      }, 300);
    };

    const pickTriggerDialog = (onAdd) => {
      const defTol = PF.units === 'C' ? 5 : 10;
      const clip = clipPaste();
      haMenuDialog('Add Trigger', [
        clip && !isGroup(clip) ? { icon: 'clipboard', label: `Paste: ${condFullTitle(clip, r.select.domain, r.select)}`, action: () => { clip._open = true; onAdd(clip); } } : null,
        clip && !isGroup(clip) ? { sep: true } : null,
        { icon: 'activity', label: 'Entity state', sub: 'Probe connects/disconnects, mode changes, sensor on/off, target events', action: () => onAdd({ entity: 'grill', trait: 'mode', op: 'changed', for_s: 0, _open: true }) },
        { icon: 'gauge', label: 'Entity numeric state', sub: 'Pit temp > threshold for duration, probe temp, battery, hopper, Pi', action: () => onAdd({ entity: 'grill', trait: 'temp', op: '>=', value: PF.units === 'C' ? 288 : 550, for_s: 10, _open: true }) },
      ]);
    };

    const pickConditionDialog = (onAdd) => {
      const defTol = PF.units === 'C' ? 5 : 10;
      const clip = clipPaste();
      haMenuDialog('Add Condition', [
        clip ? { icon: 'clipboard', label: `Paste: ${condFullTitle(clip, r.select.domain, r.select)}`, action: () => { clip._open = true; onAdd(clip); } } : null,
        clip ? { sep: true } : null,
        { icon: 'ampersand', label: 'AND', sub: 'All nested conditions must match', action: () => onAdd({ op: 'all', conditions: [], for_s: 0, _open: true }) },
        { icon: 'logic-or', label: 'OR', sub: 'Any nested condition must match', action: () => onAdd({ op: 'any', conditions: [], for_s: 0, _open: true }) },
        { sep: true },
        { icon: 'activity', label: 'Entity state', sub: 'Grill mode, probe at target, outputs, lid, VPN', action: () => onAdd({ entity: 'grill', trait: 'mode', op: '==', value: 'Hold', for_s: 0, _open: true }) },
        { icon: 'gauge', label: 'Entity numeric state', sub: 'Pit temp, probe temp, ambient, battery, hopper, Pi', action: () => onAdd({ entity: 'grill', trait: 'within', op: '<=', value: defTol, for_s: 180, _open: true }) },
      ]);
    };

    const pickActionDialog = (onAdd) => {
      haMenuDialog('Add Action', [
        actionClip ? { icon: 'clipboard', label: `Paste: ${actionFullTitle(actionClip, recipes)}`, action: () => { const cp = structuredClone(actionClip); cp._open = true; onAdd(cp); } } : null,
        actionClip ? { sep: true } : null,
        { icon: 'bell', label: 'Send Notification', sub: 'App, Pushover, ntfy, or this device', action: () => onAdd({ type: 'notify', title: r.name || '{grill}', body: '', level: 'normal', sinks: ['app', 'webpush', 'pushover'], _open: true }) },
        { icon: 'send', label: 'Trigger Linked Notification', sub: 'Fire an existing Notification with active probe context', action: () => {
          const firstN = (allRules || []).find((x) => x.id !== r.id && !isAutomationRule(x));
          onAdd({ type: 'run_rule', rule_kind: 'notification', rule_id: firstN?.id || '', rule_name: firstN?.name || '', _open: true });
        } },
        { icon: 'zap', label: 'Trigger Linked Automation', sub: 'Run an existing Automation with active context', action: () => {
          const firstA = (allRules || []).find((x) => x.id !== r.id && isAutomationRule(x));
          onAdd({ type: 'run_rule', rule_kind: 'automation', rule_id: firstA?.id || '', rule_name: firstA?.name || '', _open: true });
        } },
        { icon: 'monitor', label: 'Display on Grill Screen', sub: 'Flash alert on ILI9341 display', action: () => onAdd({ type: 'display', text: r.name || 'Alert', _open: true }) },
        { sep: true },
        { icon: 'flame', label: 'Set Grill Mode / E-Stop', sub: 'Emergency Stop, Finish, Hold, Smoke, Startup, Manual', action: () => onAdd({ type: 'mode', mode: 'Stop', setpoint: PF.units === 'C' ? 107 : 225, _open: true }) },
        { icon: 'door-open', label: 'Trigger / Cancel Lid Open', sub: 'Enter or cancel lid-open recovery pause', action: () => onAdd({ type: 'lid', state: true, _open: true }) },
        { icon: 'fan', label: 'Control Output', sub: 'Fan, auger, igniter, or power with duration', action: () => onAdd({ type: 'output', output: 'fan', state: true, fan_pct: 100, duration_s: 300, _open: true }) },
        { icon: 'cloud', label: 'Toggle Smoke+', sub: 'Turn Smoke+ fan cycling on or off', action: () => onAdd({ type: 'smoke_plus', enabled: true, _open: true }) },
        { icon: 'crosshair', label: 'Set Target', sub: 'Pit setpoint or probe target temperature', action: () => onAdd({ type: 'set_target', target_kind: 'pit', label: '', temp: PF.units === 'C' ? 107 : 225, _open: true }) },
        { icon: 'clock', label: 'Wait / Delay', sub: 'Pause before the next action', action: () => onAdd({ type: 'delay', duration_s: 300, _open: true }) },
        { icon: 'timer', label: 'Set Timer', sub: 'Start the grill cook timer', action: () => onAdd({ type: 'timer', seconds: 600, after: 0, _open: true }) },
        { icon: 'play', label: 'Run Recipe', sub: 'Start a saved cook recipe', action: () => onAdd({ type: 'recipe', recipe_id: recipes[0]?.id || 0, _open: true }) },
        { icon: 'book-open', label: 'Control Recipe Step', sub: 'Continue, skip, go back, or stop active recipe', action: () => onAdd({ type: 'recipe_step', op: 'next', _open: true }) },
      ]);
    };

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
          haMenuDialog(condFullTitle(node, dom, r.select), [
            { icon: 'copy', label: 'Duplicate', action: () => { const cp = structuredClone(node); cp._open = true; list.splice(idx + 1, 0, cp); touched(); redraw(); } },
            { icon: 'copy', label: 'Copy', action: () => { clipCopy(node); toast('Condition copied'); } },
            { icon: 'scissors', label: 'Cut', action: () => { clipCopy(node); list.splice(idx, 1); touched(); redraw(); toast('Condition cut'); } },
            { icon: 'arrow-up', label: 'Move up', disabled: idx === 0, action: () => { const [m] = list.splice(idx, 1); list.splice(idx - 1, 0, m); touched(); redraw(); } },
            { icon: 'arrow-down', label: 'Move down', disabled: idx === list.length - 1, action: () => { const [m] = list.splice(idx, 1); list.splice(idx + 1, 0, m); touched(); redraw(); } },
            { sep: true },
            { icon: 'plus', label: 'Insert above', action: () => pickConditionDialog((c) => { list.splice(idx, 0, c); touched(); redraw(); }) },
            { icon: 'plus', label: 'Insert below', action: () => pickConditionDialog((c) => { list.splice(idx + 1, 0, c); touched(); redraw(); }) },
            clip ? { icon: 'clipboard', label: 'Paste above', action: () => { clip._open = true; list.splice(idx, 0, clip); touched(); redraw(); } } : null,
            clip ? { icon: 'clipboard', label: 'Paste below', action: () => { clip._open = true; list.splice(idx + 1, 0, clip); touched(); redraw(); } } : null,
            { sep: true },
            { icon: 'trash-2', label: 'Delete', danger: true, action: () => { list.splice(idx, 1); touched(); redraw(); } },
          ]);
        },
      }, lucide('ellipsis-vertical', 'ic'));

      const head = el('summary', { class: 'ha-card-head' },
        el('span', { class: 'ha-chev' }, lucide('chevron-down', 'ic')),
        el('span', { class: 'ha-type-ic' }, lucide(meta0.icon, 'ic')),
        el('div', { class: 'ha-card-titles ha-title-row' }, pillEl, titleEl),
        menuBtn);

      const cBody = el('div', { class: 'ha-card-body' });

      if (isGroup(node)) {
        cBody.append(
          el('div', { class: 'field' },
            el('label', {}, 'Match Mode'),
            segmented([['all', 'AND (All Match)'], ['any', 'OR (Any Matches)']], node.op, (v) => {
              node.op = v;
              touched();
              redraw();
            })),
          forDurationField(node, 'for_s', () => { touched(); syncTitle(); }, { label: 'Group Held For' }));
        const nested = el('div', { class: 'ha-nested-list' });
        node.conditions.forEach((child, ci) => nested.append(renderConditionCard(child, node.conditions, ci, redraw)));
        nested.append(el('button', {
          type: 'button', class: 'ha-add-pill',
          onclick: () => pickConditionDialog((c) => { node.conditions.push(c); touched(); redraw(); }),
        }, lucide('plus', 'ic'), el('span', {}, 'Add condition')));
        cBody.append(nested);
      } else {
        const ent = node.entity || dom;
        const [baseEnt] = String(ent).split(':');
        const asState = isStateCondition(node, dom);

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
          const items = buildStateEntityItems();
          const curId = items.find((x) => x.entity === ent && x.trait === node.trait)?.id
            || items.find((x) => x.entity === baseEnt && x.trait === node.trait)?.id
            || items[0].id;
          const curSt = items.find((x) => x.id === curId) || items[0];

          cBody.append(entityPickerField(curId, items, (picked) => {
            node.entity = picked.entity;
            node.trait = picked.trait;
            if (picked.entity === 'probe') {
              r.select.domain = 'probe';
              if (picked.role) r.select.role = picked.role;
            }
            if (picked.kind === 'conn') { node.op = 'disconnects'; delete node.value; }
            else if (picked.kind === 'target_evt') { node.op = 'new_target'; delete node.value; }
            else if (picked.kind === 'bool') { node.op = 'is_on'; node.value = true; }
            else if (picked.kind === 'enum') { node.op = '=='; node.value = picked.options[0][0]; }
            else { node.op = '=='; node.value = ''; }
            touched();
            redraw();
          }, { label: 'Entity' }));

          if (curSt.kind === 'conn') {
            const connOpts = [
              ['connects', curSt.onEvt || 'Connects'],
              ['disconnects', curSt.offEvt || 'Disconnects'],
              ['is_on', curSt.on || 'Connected'],
              ['is_off', curSt.off || 'Disconnected'],
              ['unavailable', 'Unavailable'],
            ];
            const curOp = connOpts.some(([v]) => v === node.op) ? node.op : 'disconnects';
            cBody.append(el('div', { class: 'field' },
              el('label', {}, 'If State'),
              selectBox(connOpts, curOp, (v) => {
                node.op = v;
                if (v === 'is_on') node.value = true;
                else if (v === 'is_off') node.value = false;
                else delete node.value;
                touched();
                syncTitle();
              })));
          } else if (curSt.kind === 'target_evt') {
            const tgOpts = [
              ['new_target', 'New Target Set'],
              ['target_cleared', 'Target Cleared'],
              ['available', 'Has Target'],
              ['unavailable', 'No Target / Unavailable'],
            ];
            const curOp = tgOpts.some(([v]) => v === node.op) ? node.op : 'new_target';
            cBody.append(el('div', { class: 'field' },
              el('label', {}, 'If State'),
              selectBox(tgOpts, curOp, (v) => {
                node.op = v;
                delete node.value;
                touched();
                syncTitle();
              })));
          } else if (curSt.kind === 'bool') {
            const bOpts = [
              ['is_on', curSt.on || 'On'],
              ['is_off', curSt.off || 'Off'],
              ['became_on', curSt.onEvt || `Turns ${curSt.on || 'On'}`],
              ['became_off', curSt.offEvt || `Turns ${curSt.off || 'Off'}`],
              ['unavailable', 'Unavailable'],
            ];
            const curOp = bOpts.some(([v]) => v === node.op) ? node.op : (node.value === false ? 'is_off' : 'is_on');
            cBody.append(el('div', { class: 'field' },
              el('label', {}, 'If State'),
              selectBox(bOpts, curOp, (v) => {
                node.op = v;
                if (v === 'is_on') node.value = true;
                else if (v === 'is_off') node.value = false;
                else delete node.value;
                touched();
                syncTitle();
              })));
          } else if (curSt.kind === 'enum') {
            const eOp = ['==', '!=', 'changed'].includes(node.op) ? node.op : '==';
            cBody.append(...[
              el('div', { class: 'field' },
                el('label', {}, 'If State'),
                segmented([['==', 'Is'], ['!=', 'Is Not'], ['changed', 'Changed']], eOp, (v) => {
                  node.op = v;
                  if (v === 'changed') delete node.value;
                  else if (!node.value) node.value = curSt.options[0][0];
                  touched();
                  redraw();
                })),
              eOp !== 'changed' ? el('div', { class: 'field' },
                el('label', {}, 'Mode'),
                selectBox(curSt.options, String(node.value || curSt.options[0][0]), (v) => {
                  node.value = v; touched(); syncTitle();
                })) : null,
            ].filter(Boolean));
          } else {
            const strVal = isRefValue(node.value) ? '' : String(node.value ?? '');
            cBody.append(...[
              el('div', { class: 'field' },
                el('label', {}, 'If State'),
                selectBox([['==', 'Equals'], ['!=', 'Does not equal'], ['not_empty', 'Is not empty']], node.op || '==', (v) => {
                  node.op = v; touched(); syncTitle();
                })),
              node.op !== 'not_empty' ? el('div', { class: 'field' },
                el('label', {}, 'Value'),
                el('input', {
                  type: 'text', value: strVal, placeholder: 'e.g. E01_OVERTEMP',
                  onchange: (e) => { node.value = e.target.value; touched(); syncTitle(); },
                })) : null,
            ].filter(Boolean));
          }
        } else {
          const items = buildNumericEntityItems();
          const isPitTemp = baseEnt === 'grill' && (node.trait === 'within' || node.trait === 'over' || node.trait === 'temp');
          const curId = isPitTemp
            ? 'grill:pit'
            : (items.find((x) => x.entity === ent && x.trait === node.trait)?.id
              || items.find((x) => x.entity === baseEnt && x.trait === node.trait)?.id
              || items[0].id);
          const curNum = items.find((x) => x.id === curId) || items[0];

          cBody.append(entityPickerField(curId, items, (picked) => {
            node.entity = picked.entity;
            node.trait = picked.trait;
            if (picked.entity === 'probe') {
              r.select.domain = 'probe';
              if (picked.role) r.select.role = picked.role;
            }
            if (picked.id === 'grill:pit') {
              node.op = '<=';
              node.value = PF.units === 'C' ? 5 : 10;
            } else if (picked.supportsProbeTargetRef) {
              node.op = '>=';
              node.value = { trait: 'target', offset: 0 };
            } else {
              node.op = '<=';
              node.value = picked.unit === '%' ? 20 : 0;
            }
            touched();
            redraw();
          }, { label: 'Entity' }));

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
                  el('label', {}, 'If State'),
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
                  el('label', {}, 'If State'),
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
              el('label', {}, 'If State'),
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

        if (ent === 'probe') {
          cBody.append(el('p', { class: 'help', style: 'margin:0' }, 'Inline per-probe reference: each probe is evaluated strictly against its own readings and target.'));
        }

        // Universal Node-RED-style "For" duration (Seconds / Minutes / Hours / Days)
        cBody.append(forDurationField(node, 'for_s', () => { touched(); syncTitle(); }, { label: 'For' }));
      }

      det.append(head, cBody);
      return det;
    };

    const renderActionCard = (act, list, idx, redraw) => {
      const u = degUnit();
      const det = el('details', { class: 'ha-card', open: !!act._open });
      det.addEventListener('toggle', () => { act._open = det.open; });

      const meta0 = actionMeta(act, recipes);
      const titleEl = el('div', { class: 'ha-card-title' }, meta0.title);
      const pillEl = el('span', { class: 'ha-entity-pill' }, meta0.pill);
      const syncActTitle = () => {
        const m = actionMeta(act, recipes);
        titleEl.textContent = m.title;
        pillEl.textContent = m.pill;
        refreshPreview();
      };

      const menuBtn = el('button', {
        type: 'button', class: 'ha-hdr-btn', 'aria-label': 'Action options',
        onclick: (e) => {
          e.preventDefault(); e.stopPropagation();
          haMenuDialog(actionFullTitle(act, recipes), [
            { icon: 'copy', label: 'Duplicate', action: () => { const cp = structuredClone(act); cp._open = true; list.splice(idx + 1, 0, cp); touched(); redraw(); } },
            { icon: 'copy', label: 'Copy', action: () => { actionClip = structuredClone(act); toast('Action copied'); } },
            { icon: 'scissors', label: 'Cut', action: () => { actionClip = structuredClone(act); list.splice(idx, 1); touched(); redraw(); toast('Action cut'); } },
            { icon: 'arrow-up', label: 'Move up', disabled: idx === 0, action: () => { const [m] = list.splice(idx, 1); list.splice(idx - 1, 0, m); touched(); redraw(); } },
            { icon: 'arrow-down', label: 'Move down', disabled: idx === list.length - 1, action: () => { const [m] = list.splice(idx, 1); list.splice(idx + 1, 0, m); touched(); redraw(); } },
            { sep: true },
            { icon: 'plus', label: 'Insert above', action: () => pickActionDialog((a) => { list.splice(idx, 0, a); touched(); redraw(); }) },
            { icon: 'plus', label: 'Insert below', action: () => pickActionDialog((a) => { list.splice(idx + 1, 0, a); touched(); redraw(); }) },
            actionClip ? { icon: 'clipboard', label: 'Paste above', action: () => { const cp = structuredClone(actionClip); cp._open = true; list.splice(idx, 0, cp); touched(); redraw(); } } : null,
            actionClip ? { icon: 'clipboard', label: 'Paste below', action: () => { const cp = structuredClone(actionClip); cp._open = true; list.splice(idx + 1, 0, cp); touched(); redraw(); } } : null,
            { sep: true },
            { icon: 'trash-2', label: 'Delete', danger: true, action: () => { list.splice(idx, 1); touched(); redraw(); } },
          ]);
        },
      }, lucide('ellipsis-vertical', 'ic'));

      const head = el('summary', { class: 'ha-card-head' },
        el('span', { class: 'ha-chev' }, lucide('chevron-down', 'ic')),
        el('span', { class: 'ha-type-ic' }, lucide(meta0.icon, 'ic')),
        el('div', { class: 'ha-card-titles ha-title-row' }, pillEl, titleEl),
        menuBtn);

      const aBody = el('div', { class: 'ha-card-body' });

      if (act.type === 'notify') {
        act.sinks ||= ['app', 'webpush', 'pushover'];
        const allSelected = SINKS.every(([v]) => act.sinks.includes(v));
        const sinkBox = el('div', { class: 'chips' },
          el('button', {
            class: `chip ${allSelected ? 'on' : ''}`, type: 'button',
            onclick: () => { act.sinks = allSelected ? ['app'] : SINKS.map(([v]) => v); touched(); redraw(); },
          }, 'All Devices'),
          ...SINKS.map(([v, l]) => {
            const on = act.sinks.includes(v);
            return el('button', {
              class: `chip ${on ? 'on' : ''}`, type: 'button',
              onclick: () => { act.sinks = on ? act.sinks.filter((x) => x !== v) : [...act.sinks, v]; touched(); redraw(); },
            }, l);
          }));

        let lastFocused = null;
        const track = (inp) => { inp.addEventListener('focus', () => (lastFocused = inp)); return inp; };
        const tplPreview = el('div', { class: 'help', style: 'margin:0' });
        const paintTplPreview = () => {
          const u = degUnit();
          const ex = {
            probe_name: 'Probe 1', probe: 'Probe 1', name: 'Probe 1',
            probe_target: PF.units === 'C' ? '52°C' : '125°F', target: PF.units === 'C' ? '52°C' : '125°F',
            probe_temp: PF.units === 'C' ? '52°C' : '125°F', temp: PF.units === 'C' ? '52°C' : '125°F',
            probe_ambient: PF.units === 'C' ? '274°C' : '525°F', ambient: PF.units === 'C' ? '274°C' : '525°F',
            food: 'Beef · Rare', grill: 'My Grill', grill_name: 'My Grill',
            pit_temp: PF.units === 'C' ? '107°C' : '225°F', grill_temp: PF.units === 'C' ? '107°C' : '225°F',
            setpoint: PF.units === 'C' ? '107°C' : '225°F', pit_target: PF.units === 'C' ? '107°C' : '225°F',
            hopper: '65%', mode: 'Hold', rest: ` · Rest to ${PF.units === 'C' ? '54' : '130'}${u}`,
          };
          const sub = (s) => String(s || '').replace(/\{([A-Za-z0-9_]+)\}/g, (m, k) => ex[k.toLowerCase()] ?? m);
          const pt = sub(act.title || '');
          const pb = sub(act.body || '');
          tplPreview.textContent = pt || pb ? `Preview: ${pt}${pb ? ` — ${pb}` : ''}` : '';
          tplPreview.hidden = !(pt || pb);
        };
        const titleIn = track(el('input', { type: 'text', value: act.title || '', placeholder: 'e.g. Remove {Probe_Name} from heat!', oninput: (e) => { act.title = e.target.value; paintTplPreview(); touched(); syncActTitle(); } }));
        const bodyIn = track(el('textarea', { rows: 2, placeholder: 'e.g. {Probe_Name} has reached {Probe_Target}', oninput: (e) => { act.body = e.target.value; paintTplPreview(); touched(); syncActTitle(); } }));
        bodyIn.value = act.body || '';
        const primaryTokens = ['Probe_Name', 'Probe_Target', 'Probe_Temp', 'Probe_Ambient', 'Food', 'Pit_Temp', 'Setpoint', 'Grill_Name', 'Hopper'];
        const extraTokens = (cat().tokens || []).filter((t) => !primaryTokens.some((p) => p.toLowerCase() === t.toLowerCase()));
        const tokenChips = el('div', { class: 'chips' }, ...[...primaryTokens, ...extraTokens].map((t) => el('button', {
          class: 'chip', type: 'button',
          onclick: () => {
            const inp = lastFocused || titleIn;
            const at = inp.selectionStart ?? inp.value.length;
            inp.value = `${inp.value.slice(0, at)}{${t}}${inp.value.slice(at)}`;
            if (inp === titleIn) act.title = inp.value; else act.body = inp.value;
            inp.focus();
            inp.selectionStart = inp.selectionEnd = at + t.length + 2;
            paintTplPreview(); touched(); syncActTitle();
          },
        }, `{${t}}`)));
        paintTplPreview();

        aBody.append(
          el('div', { class: 'field' }, el('label', {}, 'Send To'), sinkBox),
          el('div', { class: 'field' }, el('label', {}, 'Title Template'), titleIn),
          el('div', { class: 'field' }, el('label', {}, 'Message Template'), bodyIn),
          tplPreview,
          el('details', { class: 'ha-card', style: 'margin:4px 0' },
            el('summary', { class: 'ha-card-head' },
              el('span', { class: 'ha-chev' }, lucide('chevron-down', 'ic')),
              el('div', { class: 'ha-card-titles' }, el('div', { class: 'ha-card-title', style: 'font-size:13px' }, 'Insert Template Variable ({Probe_Name}, {Probe_Target}, …)'))),
            el('div', { class: 'ha-card-body' }, tokenChips)),
          el('div', { class: 'field' }, el('label', {}, 'Urgency'),
            segmented(LEVELS, act.level || 'normal', (v) => { act.level = v; touched(); syncActTitle(); })));
      } else if (act.type === 'display') {
        aBody.append(el('div', { class: 'field' },
          el('label', {}, 'Grill Screen Text'),
          el('input', {
            type: 'text', value: act.text || '', placeholder: 'e.g. Remove from Heat',
            onchange: (e) => { act.text = e.target.value; touched(); syncActTitle(); },
          }),
          el('div', { class: 'help' }, 'Flashes on the ILI9341 display until acknowledged.')));
      } else if (act.type === 'mode') {
        aBody.append(
          el('div', { class: 'field' },
            el('label', {}, 'Grill Mode'),
            selectBox(ACTION_MODES, act.mode || 'Stop', (v) => { act.mode = v; touched(); redraw(); })),
          act.mode === 'Hold' ? el('div', { class: 'field' },
            el('label', {}, `Setpoint (${u})`),
            el('input', {
              type: 'text', inputmode: 'decimal', value: String(act.setpoint || (PF.units === 'C' ? 107 : 225)),
              onchange: (e) => { act.setpoint = Math.round(parseFloat(e.target.value) || 0); touched(); syncActTitle(); },
            })) : null);
      } else if (act.type === 'output') {
        aBody.append(
          el('div', { class: 'field' },
            el('label', {}, 'Output'),
            selectBox(OUTPUTS, act.output || 'fan', (v) => { act.output = v; touched(); redraw(); })),
          el('div', { class: 'field' },
            el('label', {}, 'State'),
            segmented([['on', 'Turn On'], ['off', 'Turn Off']], act.state === false ? 'off' : 'on', (v) => {
              act.state = v === 'on'; touched(); redraw();
            })),
          act.state !== false && act.output === 'fan' ? el('div', { class: 'field' },
            el('label', {}, 'Fan Speed (%)'),
            el('input', {
              type: 'text', inputmode: 'numeric', value: String(act.fan_pct ?? 100),
              onchange: (e) => { act.fan_pct = Math.max(0, Math.min(100, parseInt(e.target.value, 10) || 100)); touched(); syncActTitle(); },
            })) : null,
          act.state !== false ? forDurationField(act, 'duration_s', () => { touched(); syncActTitle(); }, {
            label: 'Run For (0 = stay on)',
            help: 'Automatically switches the output back off after this duration.',
          }) : null);
      } else if (act.type === 'set_target') {
        const probeOpts = [['', 'Matched Probe (Inline)'], ...liveProbes().map((p) => [p.label, p.name])];
        aBody.append(
          el('div', { class: 'field' },
            el('label', {}, 'Target Type'),
            segmented([['pit', 'Pit Setpoint'], ['probe', 'Probe Target']], act.target_kind || 'pit', (v) => {
              act.target_kind = v; touched(); redraw();
            })),
          act.target_kind === 'probe' ? el('div', { class: 'field' },
            el('label', {}, 'Probe'),
            selectBox(probeOpts, act.label || '', (v) => { act.label = v; touched(); syncActTitle(); })) : null,
          el('div', { class: 'field' },
            el('label', {}, `Temperature (${u})`),
            el('input', {
              type: 'text', inputmode: 'decimal', value: String(act.temp ?? (PF.units === 'C' ? 107 : 225)),
              onchange: (e) => { act.temp = Math.round(parseFloat(e.target.value) || 0); touched(); syncActTitle(); },
            })));
      } else if (act.type === 'delay') {
        aBody.append(forDurationField(act, 'duration_s', () => { touched(); syncActTitle(); }, {
          label: 'Wait Duration',
          help: 'Pauses subsequent actions in this automation without blocking the grill.',
        }));
      } else if (act.type === 'timer') {
        aBody.append(
          forDurationField(act, 'seconds', () => { touched(); syncActTitle(); }, { label: 'Timer Duration' }),
          el('div', { class: 'field' },
            el('label', {}, 'When Timer Ends'),
            selectBox([['0', 'Notify Only'], ['1', 'Keep Warm'], ['2', 'Shutdown Grill']], String(act.after || 0), (v) => {
              act.after = parseInt(v, 10) || 0; touched(); syncActTitle();
            })));
      } else if (act.type === 'lid') {
        aBody.append(el('div', { class: 'field' },
          el('label', {}, 'Lid Recovery Action'),
          segmented([['open', 'Trigger Lid Open'], ['close', 'Cancel Lid Open']], act.state === false ? 'close' : 'open', (v) => {
            act.state = v === 'open'; touched(); syncActTitle();
          })));
      } else if (act.type === 'recipe_step') {
        aBody.append(el('div', { class: 'field' },
          el('label', {}, 'Recipe Action'),
          selectBox([
            ['next', 'Continue (Next Step)'],
            ['skip', 'Skip Current Step'],
            ['back', 'Previous Step'],
            ['stop', 'Stop Recipe'],
          ], act.op || 'next', (v) => { act.op = v; touched(); syncActTitle(); })));
      } else if (act.type === 'smoke_plus') {
        aBody.append(el('div', { class: 'field' },
          el('label', {}, 'Smoke+'),
          segmented([['on', 'Turn On'], ['off', 'Turn Off']], act.enabled === false ? 'off' : 'on', (v) => {
            act.enabled = v === 'on'; touched(); syncActTitle();
          })));
      } else if (act.type === 'recipe') {
        const recOpts = recipes.length ? recipes.map((x) => [String(x.id), x.name || `Recipe #${x.id}`]) : [['0', 'No saved recipes']];
        aBody.append(el('div', { class: 'field' },
          el('label', {}, 'Recipe'),
          selectBox(recOpts, String(act.recipe_id || recOpts[0][0]), (v) => {
            act.recipe_id = parseInt(v, 10) || 0; touched(); syncActTitle();
          })));
      } else if (act.type === 'run_rule') {
        const wantAuto = act.rule_kind === 'automation';
        const pool = (allRules || []).filter((x) => x.id !== r.id && (wantAuto ? isAutomationRule(x) : (!isAutomationRule(x) || hasNotifyAction(x))));
        const opts = pool.length ? pool.map((x) => [x.id, x.name || x.id]) : [['', wantAuto ? 'No other automations' : 'No saved notifications']];
        const curId = act.rule_id || opts[0][0];
        if (!act.rule_id && curId) {
          act.rule_id = curId;
          act.rule_name = pool.find((x) => x.id === curId)?.name || curId;
        }
        aBody.append(
          el('div', { class: 'field' },
            el('label', {}, 'Link Type'),
            segmented([['notification', 'Notification'], ['automation', 'Automation']], wantAuto ? 'automation' : 'notification', (v) => {
              act.rule_kind = v;
              act.rule_id = '';
              act.rule_name = '';
              touched();
              redraw();
            })),
          el('div', { class: 'field' },
            el('label', {}, wantAuto ? 'Automation' : 'Notification'),
            selectBox(opts, curId, (v) => {
              act.rule_id = v;
              act.rule_name = pool.find((x) => x.id === v)?.name || v;
              touched();
              syncActTitle();
            })),
          el('p', { class: 'help', style: 'margin:0' }, 'Passes active probe context ({probe}, {temp}, {ambient}, {target}) to the linked rule.'));
      }

      det.append(head, aBody);
      return det;
    };

    const draw = () => {
      body.innerHTML = '';
      const sel = r.select;
      const usesCategoryProbe = sel.domain === 'probe'
        || JSON.stringify(r.triggers).includes('"entity":"probe"')
        || JSON.stringify(r.when).includes('"entity":"probe"');
      const instances = liveProbes();

      const nameCard = el('div', { class: 'card tight cg-set-card' },
        el('div', { class: 'field' },
          el('label', {}, `${noun} Name`),
          el('input', {
            type: 'text', value: r.name || '', placeholder: isAuto ? 'e.g. Overheat Safety Shutdown' : 'e.g. Grill Reached Set Point',
            onchange: (e) => { r.name = e.target.value; touched(); },
          })));

      const probeScope = usesCategoryProbe ? el('div', { class: 'card tight cg-set-card', style: 'margin-bottom:8px' },
        el('div', { class: 'field' }, el('label', {}, 'Probe Category Scope'),
          segmented([['any', 'Any Probe (Inline)'], ['every', 'All Probes']], sel.match || 'any', (v) => { sel.match = v; touched(); refreshPreview(); })),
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

      // Step 1: When (Triggers — OR-joined: ANY trigger firing starts the automation)
      const trigList = el('div', { class: 'ha-nested-list' });
      r.triggers.forEach((t, ti) => trigList.append(renderConditionCard(t, r.triggers, ti, draw)));
      if (!r.triggers.length) {
        trigList.append(el('p', { class: 'help', style: 'margin:0' }, 'Add one or more triggers (when ANY trigger fires, this automation runs).'));
      }
      trigList.append(el('button', {
        type: 'button', class: 'ha-add-pill',
        onclick: () => pickTriggerDialog((t) => { r.triggers.push(t); touched(); draw(); }),
      }, lucide('plus', 'ic'), el('span', {}, 'Add trigger')));

      const triggerCard = el('details', { class: 'ha-card', open: true },
        el('summary', { class: 'ha-card-head' },
          el('span', { class: 'ha-chev' }, lucide('chevron-down', 'ic')),
          el('span', { class: 'ha-type-ic' }, lucide('zap', 'ic')),
          el('div', { class: 'ha-card-titles' },
            el('div', { class: 'ha-card-title' }, 'When'),
            el('div', { class: 'ha-card-sub' }, r.triggers.length
              ? `Any of ${r.triggers.length} trigger${r.triggers.length === 1 ? '' : 's'} fires`
              : 'No triggers yet'))),
        el('div', { class: 'ha-card-body' },
          probeScope,
          trigList));

      // Step 2: And if (Conditions — optional guards checked when a trigger fires)
      const condList = el('div', { class: 'ha-nested-list' });
      r.when.conditions.forEach((c, ci) => condList.append(renderConditionCard(c, r.when.conditions, ci, draw)));
      if (!r.when.conditions.length) {
        condList.append(el('p', { class: 'help', style: 'margin:0' }, 'Optional: add conditions that must also be true when triggered (e.g. Grill Mode is Hold).'));
      }
      condList.append(el('button', {
        type: 'button', class: 'ha-add-pill',
        onclick: () => pickConditionDialog((c) => { r.when.conditions.push(c); touched(); draw(); }),
      }, lucide('plus', 'ic'), el('span', {}, 'Add condition')));

      const whenCard = el('details', { class: 'ha-card', open: r.when.conditions.length > 0 },
        el('summary', { class: 'ha-card-head' },
          el('span', { class: 'ha-chev' }, lucide('chevron-down', 'ic')),
          el('span', { class: 'ha-type-ic' }, lucide(r.when.op === 'any' ? 'logic-or' : 'ampersand', 'ic')),
          el('div', { class: 'ha-card-titles' },
            el('div', { class: 'ha-card-title' }, 'And if'),
            el('div', { class: 'ha-card-sub' }, r.when.conditions.length
              ? r.when.conditions.map((c) => { const m = condMeta(c, sel.domain || 'grill'); return isGroup(c) ? `(${m.title})` : `${m.pill} ${m.title}`; }).join(r.when.op === 'any' ? ' or ' : ' and ')
              : 'Optional · Always allow'))),
        el('div', { class: 'ha-card-body' },
          r.when.conditions.length > 1 ? el('div', { class: 'field' },
            el('label', {}, 'Match Mode'),
            segmented([['all', 'AND (All)'], ['any', 'OR (Any)']], r.when.op, (v) => { r.when.op = v; touched(); draw(); })) : null,
          condList));

      // Step 3: Then do (Sequential multi-action automation chain)
      const actList = el('div', { class: 'ha-nested-list' });
      r.actions.forEach((a, ai) => actList.append(renderActionCard(a, r.actions, ai, draw)));
      if (!r.actions.length) {
        actList.append(el('p', { class: 'help', style: 'margin:0' }, 'Add one or more actions to perform when triggered.'));
      }
      actList.append(el('button', {
        type: 'button', class: 'ha-add-pill',
        onclick: () => pickActionDialog((a) => { r.actions.push(a); touched(); draw(); }),
      }, lucide('plus', 'ic'), el('span', {}, 'Add action')));

      const thenCard = el('details', { class: 'ha-card', open: true },
        el('summary', { class: 'ha-card-head' },
          el('span', { class: 'ha-chev' }, lucide('chevron-down', 'ic')),
          el('span', { class: 'ha-type-ic' }, lucide('play', 'ic')),
          el('div', { class: 'ha-card-titles' },
            el('div', { class: 'ha-card-title' }, 'Then do'),
            el('div', { class: 'ha-card-sub' }, `${r.actions.length} action${r.actions.length === 1 ? '' : 's'} in sequence`))),
        el('div', { class: 'ha-card-body' },
          actList,
          preview,
          el('div', { class: 'form-actions' },
            actionBtn('test', 'Test Notification', { size: '', onclick: async () => {
              syncLegacyActionFields(r);
              try { await api('/rules/test', { body: r }); toast('Test Sent (hardware actions skipped)'); } catch (e) { toast(e.message, true); }
            } }, 'send')),
          el('details', { class: 'ha-card', style: 'margin-top:6px' },
            el('summary', { class: 'ha-card-head' },
              el('span', { class: 'ha-chev' }, lucide('chevron-down', 'ic')),
              el('span', { class: 'ha-type-ic' }, lucide('sliders-horizontal', 'ic')),
              el('div', { class: 'ha-card-titles' },
                el('div', { class: 'ha-card-title', style: 'font-size:13px' }, 'Options & Cooldown'))),
            el('div', { class: 'ha-card-body' },
              el('div', { class: 'nr-check-list', style: 'margin-bottom:8px' },
                el('label', { class: 'nr-check-row' },
                  el('input', {
                    type: 'checkbox', checked: !!r.ignore_unavailable,
                    onchange: (e) => { r.ignore_unavailable = e.target.checked; touched(); },
                  }),
                  el('span', {}, 'Ignore when probe / entity is unavailable')),
                el('label', { class: 'nr-check-row' },
                  el('input', {
                    type: 'checkbox', checked: !!r.only_while_cooking,
                    onchange: (e) => { r.only_while_cooking = e.target.checked; touched(); },
                  }),
                  el('span', {}, 'Only run while grill is cooking'))),
              forDurationField(r, 'cooldown_s', () => touched(), { label: 'Cooldown Between Runs' }),
              forDurationField(r, 'repeat_s', () => touched(), { label: 'Repeat Every (0 = once per trigger)' }),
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
      if (Array.isArray(node)) return node.map(stripUiFlags);
      const out = {};
      for (const [k, v] of Object.entries(node)) {
        if (k.startsWith('_')) continue;
        out[k] = stripUiFlags(v);
      }
      return out;
    };

    const prepareSave = () => {
      if (!r.name || !r.name.trim()) r.name = summarise(r).slice(0, 48) || `New ${noun}`;
      const hasGrillAction = Array.isArray(r.actions) && r.actions.some((a) => a && a.type && a.type !== 'notify' && a.type !== 'display');
      r.kind = (hasGrillAction || isAuto) ? 'automation' : 'notification';
      syncLegacyActionFields(r);
      const out = stripUiFlags(r);
      delete out.trigger;
      return out;
    };

    const dismiss = async () => {
      if (JSON.stringify(prepareSave()) !== base && !await confirmDialog('Discard Changes?', r.name || '', 'Discard', true)) return;
      close(undefined);
    };
    wrap.append(
      el('div', { class: 'sheet-body' }, body),
      screenActions({
        onDelete: isNew ? null : () => close('delete'),
        deleteTitle: `Delete ${noun}`,
        onCancel: dismiss,
        onSave: () => close(prepareSave()),
        dirty: isNew,
      }));
    let base = JSON.stringify(prepareSave());
    setTimeout(() => { ready = true; base = JSON.stringify(prepareSave()); }, 0);
    return wrap;
  }, { title: isNew ? `New ${noun}` : rule.name, back: plural });
}

// ---- the table ----------------------------------------------------------

export async function renderRules(view, { mode = 'notifications' } = {}) {
  const isSafetyView = mode === 'safety';
  const isAuto = mode === 'automations' || isSafetyView;
  const noun = isSafetyView ? 'Safety Automation' : isAuto ? 'Automation' : 'Notification';
  const plural = isSafetyView ? 'Safety & Critical Automations' : isAuto ? 'Automations' : 'Notifications';
  await catalogue();
  const [data, recData] = await Promise.all([
    api('/rules'),
    api('/recipes').catch(() => ({ recipes: [] })),
  ]);
  let rules = data.rules || [];
  const recipes = Array.isArray(recData) ? recData : (recData?.recipes || []);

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
    const r = await ruleEditor(rule, isNew, rules, recipes, mode);
    if (!r) return;
    if (r === 'delete') {
      const title = rule.safety ? 'Delete Safety Automation?' : `Delete ${noun}?`;
      const body = rule.safety
        ? `Deleting "${rule.name || rule.id}" permanently removes an active grill safety protection. Are you sure?`
        : rule.name;
      if (!await confirmDialog(title, body, rule.safety ? 'Delete Safety' : 'Delete', true)) return;
      rules = rules.filter((x) => x.id !== rule.id);
    } else if (isNew) rules.push(r);
    else rules = rules.map((x) => (x.id === r.id ? r : x));
    await save();
  };

  const addNewPrompt = () => edit(blankRule(mode), true);

  let filter = 'all';
  const FILTERS = [['all', 'All'], ['on', 'On'], ['off', 'Off']];
  const filterBar = el('div', { class: 'filter-bar' });
  const paintBar = () => filterBar.replaceChildren(segmented(FILTERS, filter, (v) => { filter = v; draw(); }));
  paintBar();

  const renderRow = (r) => {
    const sw = el('label', { class: 'switch', onclick: (e) => e.stopPropagation() },
      el('input', {
        type: 'checkbox',
        checked: r.enabled !== false,
        onchange: async (e) => {
          const next = e.target.checked;
          if (!next && r.safety) {
            const ok = await confirmDialog(
              'Disable Safety Automation?',
              `Disabling "${r.name || r.id}" turns off a critical grill safety protection. Are you sure you want to disable it?`,
              'Disable Safety',
              true);
            if (!ok) { e.target.checked = true; return; }
          }
          r.enabled = next;
          await save();
        },
      }),
      el('span'));
    const badges = [];
    if (r.safety) badges.push(el('span', { class: 'pill sm lvl-critical' }, 'SAFETY'));
    else badges.push(el('span', { class: `pill sm lvl-${r.level || 'normal'}` }, (r.level || 'normal').toUpperCase()));
    if (!isAuto && isAutomationRule(r)) {
      badges.push(el('span', { class: 'pill sm', title: 'Linked to an automation' }, 'AUTOMATION'));
    } else if (isAuto && hasNotifyAction(r)) {
      badges.push(el('span', { class: 'pill sm', title: 'Sends a linked notification' }, 'NOTIFY'));
    }
    return el('div', { class: `prow rule-row ${r.enabled === false ? 'off' : ''}` },
      el('div', { class: 'row' },
        el('button', { class: 'rule-main', type: 'button', onclick: () => edit(r, false) },
          el('span', { class: 'body' },
            el('span', { class: 't' }, r.name || r.id, ...badges),
            el('span', { class: 's' }, summarise(r)))),
        sw));
  };

  const sectionsWrap = el('div');

  const notifyGroupOf = (r) => {
    if (r.safety === true || r.level === 'critical') return 'safety';
    const dom = r.select?.domain || '';
    const id = r.id || '';
    if (dom === 'probe' || dom === 'timer' || dom === 'recipe' || id.startsWith('probe-') || id.startsWith('timer-') || id.startsWith('recipe-')) return 'cook';
    if (dom === 'grill' || dom === 'hopper' || id.startsWith('grill-') || id.startsWith('hopper-')) return 'grill';
    return 'system';
  };

  const draw = () => {
    sectionsWrap.innerHTML = '';
    const bucket = rules.filter((r) => (isSafetyView
      ? (r.safety === true || r.level === 'critical')
      : isAuto ? isAutomationRule(r) : (!isAutomationRule(r) || hasNotifyAction(r))));
    const shown = [...bucket]
      .filter((r) => filter === 'all' || (filter === 'on' ? r.enabled !== false : r.enabled === false))
      .sort(byUrgencyThenName);

    const addGroup = (heading, items) => {
      if (!items.length) return;
      const box = el('div', { class: 'ios-list' });
      for (const r of items) box.append(renderRow(r));
      sectionsWrap.append(el('h2', {}, heading), box);
    };

    if (!shown.length) {
      sectionsWrap.append(el('div', { class: 'ios-list' },
        el('p', { class: 'help', style: 'padding:var(--sp-3)' },
          bucket.length ? `No ${plural.toLowerCase()} in this filter.` : `No ${plural} yet. Tap Add ${noun} below to create one.`)));
      return;
    }

    if (isSafetyView) {
      addGroup('Safety Automations', shown.filter((r) => r.safety === true));
      addGroup('Critical Alerts', shown.filter((r) => !r.safety));
    } else if (isAuto) {
      addGroup('Safety Automations', shown.filter((r) => r.safety === true));
      addGroup('Automations', shown.filter((r) => !r.safety));
    } else {
      addGroup('Safety & Critical', shown.filter((r) => notifyGroupOf(r) === 'safety'));
      addGroup('Cooking & Probes', shown.filter((r) => notifyGroupOf(r) === 'cook'));
      addGroup('Grill & Hopper', shown.filter((r) => notifyGroupOf(r) === 'grill'));
      addGroup('System', shown.filter((r) => notifyGroupOf(r) === 'system'));
    }
  };
  draw();

  const xfer = transferActions({
    what: plural.toLowerCase(), filename: `pifire-${plural.toLowerCase()}`,
    fetchDoc: () => api('/rules/export'),
    confirmText: 'Matching IDs are replaced. Temperatures convert to this grill\u2019s unit.',
    importDoc: async (doc) => {
      const r = await api('/rules/import', { body: doc });
      toast(`Imported ${r.imported} rule${r.imported === 1 ? '' : 's'}${r.replaced ? `, ${r.replaced} replaced` : ''}`);
      rules = (await api('/rules')).rules || [];
      draw();
    },
  });

  const bar = actionBar(
    [iconBtn('upload', 'Import', { onclick: xfer.upload }), iconBtn('download', 'Export', { onclick: xfer.download })],
    [actionBtn('add', `Add ${noun}`, { size: '', class: 'primary', onclick: addNewPrompt })]);

  view.append(
    el('h2', {}, plural),
    filterBar,
    sectionsWrap);
  queueMicrotask(() => (view.closest('main') || view).append(bar));
}

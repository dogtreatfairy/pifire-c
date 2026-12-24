import { PF, el, api, patchSettings, toast, degUnit, confirmDialog, setBack, alertSupport, requestAlertPermission, showSystemNotification, ensurePushSubscription, onStatus, fold, actionBtn, pushScreen } from '../app.js';
import { renderRules } from './rules.js';
import { icon as lucide, brandIcon, tileStyle, MODE_ICON } from '../icons.js';
import { renderLearning } from './learning.js';
import { renderPellets } from './pellets.js';
import { renderNetwork } from './network.js';
import { listGroup } from '../app.js';

// Field descriptors: path relative to the group, type: num|int|bool|select|text|temp|tempdelta
const T = (path, label, help, extra = {}) => ({ path, label, help, type: 'temp', ...extra });
const N = (path, label, help, extra = {}) => ({ path, label, help, type: 'num', ...extra });
const I = (path, label, help, extra = {}) => ({ path, label, help, type: 'int', ...extra });
const B = (path, label, help) => ({ path, label, help, type: 'bool' });
const S = (path, label, help, options, bool = false) => ({ path, label, help, type: 'select', options, bool });
const X = (path, label, help) => ({ path, label, help, type: 'text' });
const TM = (path, label, help) => ({ path, label, help, type: 'time' });
const DAYS = (path, label, help) => ({ path, label, help, type: 'days' });

// Settings pages. Each page holds one or more sections; a section maps to one settings group (its `id`)
// and saves independently, so a page can combine related groups (e.g. startup + shutdown).
const PAGES = [
  // ---- Grill
  /* Named for the mode it governs. Everything here decides how the grill holds a temperature: the
     controller, its tuning, and the cycle the auger feeds on. None of it touches Smoke. */
  { key: 'controller', title: 'Hold Mode', sub: 'Controller, tuning, feed cycle, lid detection', section: 'Cooking', icon: MODE_ICON.Hold, color: '#ff8a1f', custom: controllerPage },
  { key: 'probesetup', title: 'Probes', sub: 'Connect, name and assign profiles', section: 'Hardware', icon: 'thermometer', color: '#ff453a', custom: (v) => import('./probes.js').then((m) => m.renderProbes(v, { setup: true })) },
  { key: 'probeprofiles', title: 'Probe Profiles', sub: 'Steinhart\u2013Hart curves per probe', section: 'Hardware', icon: 'activity', color: '#ff9f0a', custom: (v) => import('./probes.js').then((m) => m.renderProbeProfiles(v)) },
  { key: 'hardware', title: 'Grill Hardware', sub: 'Board, pins, display, hopper sensor', section: 'Hardware', icon: 'cpu', color: '#64d2ff', custom: (v) => import('./more.js').then((m) => m.hardware(v)) },
  { key: 'startup', title: 'Startup & Shutdown', sub: 'Ignition, next mode, cool-down', section: 'Cooking', icon: 'play', color: '#30d158', sections: [
    /* What Start asks and where it goes, then how the fire is lit and proven, then how it is put
       out: three groups, each saved on its own, in the order they happen. They were one card of
       nine rows in which the question Start asks sat beside the rise that proves ignition. */
    { id: 'startup', title: 'Start', fields: [
      B('start_to_mode.ask', 'Ask when starting', 'Start prompts for mode and temperature. Off: uses the defaults below'),
      S('start_to_mode.after_startup_mode', 'Default mode', 'Mode after startup; preselected when Start prompts', [['Smoke', 'Smoke'], ['Hold', 'Hold']]),
      T('start_to_mode.primary_setpoint', 'Default hold temperature', 'Preset for Hold; used directly when Start does not prompt'),
    ] },
    { id: 'startup', title: 'Ignition', fields: [
      I('prime_on_startup', 'Prime before startup (g)', 'Pellets fed to the pot before ignition (0 = off)', { min: 0 }),
      /* Stored with the grill's general settings and set here, with the priming it belongs to. It
         sat on the General page between the temperature units and debug logging. */
      { ...B('prime_ignition', 'Igniter on while priming', 'Prime & Start only: the pot is already hot when startup begins'), group: 'globals' },
      { ...I('pwm_duty_cycle', 'Fan speed during startup (%)', '', { min: 10, max: 100 }), dc: true },
      /* Smart Start: how the grill decides it is lit, for a first light and a Relight alike */
      I('smartstart.prove_s', 'Smart Start time (s)', 'Each rise must come within this, or failed start', { min: 60, max: 300 }),
      { path: 'smartstart.prove_rise', label: 'Ignition rise', help: 'Over the lowest reading: proves ignition', type: 'tempdelta' },
      { path: 'smartstart.exit_rise', label: 'Exit rise', help: 'Over the lowest reading: ends startup', type: 'tempdelta' },
    ] },
    { id: 'shutdown', title: 'Shutdown', fields: [
      I('shutdown_duration', 'Cool-down fan time (s)', 'Fan run time after the auger stops', { min: 30 }),
      B('auto_power_off', 'Power off the Pi after shutdown', ''),
    ] },
  ] },
  /* Smoke is driven by the P-mode and a fixed auger cycle, not by the controller, so its timings
     live here rather than beside settings that only affect Hold. */
  { key: 'smoke', title: 'Smoke Mode', sub: 'P-mode, auger cycle, Smoke+', section: 'Cooking', icon: MODE_ICON.Smoke, color: '#8e8e93', sections: [
    { id: 'cycle_data', title: 'Auger Cycle', fields: [
      I('PMode', 'P-mode', 'Higher = longer pauses, less feed, more smoke (0–9)', { min: 0, max: 9 }),
      I('SmokeOnCycleTime', 'Auger on (s)', 'Auger run time per cycle in Smoke and during startup', { min: 1 }),
      I('SmokeOffCycleTime', 'Auger off (s)', 'Base pause between runs; each P-mode level adds 10 s', { min: 1 }),
      { ...T('smoke_min', 'Smoke minimum', 'Set P-mode to hold at or above this. Below: flame-out or feed too low'), group: 'safety' },
    ] },
    { id: 'smoke_plus', title: 'Smoke+', fields: [
    S('enabled', 'Default smoke mode', 'Initial Smoke mode; switchable from Home', [['false', 'Smoke'], ['true', 'Smoke+']], true),
    T('max_temp', 'Smoke+ works below', 'Above this the fan stays on'),
    I('on_time', 'Fan on (s)', '', { min: 1 }), I('off_time', 'Fan off (s)', '', { min: 1 }),
    { ...B('fan_ramp', 'Ramp fan speed', 'Ramp up instead of switching'), dc: true }, { ...I('duty_cycle', 'Ramp target speed (%)', '', { min: 10, max: 100 }), dc: true },
    ] },
  ] },
  { key: 'fan', title: 'DC Fan', sub: 'PWM speed control', section: 'Hardware', icon: 'fan', color: '#64d2ff', dc: true, sections: [{ id: 'pwm', fields: [
    B('pwm_control', 'Vary fan speed with temperature', 'Default for new cooks; adjustable while cooking'),
    I('frequency', 'PWM frequency (Hz)', '25 000 Hz for 4-wire PC fans', { min: 100, max: 100000 }),
    I('min_duty_cycle', 'Minimum fan speed (%)', 'Some fans stall below this', { min: 0, max: 100 }),
    I('max_duty_cycle', 'Maximum fan speed (%)', '', { min: 10, max: 100 }),
    I('update_time', 'Speed update interval (s)', '', { min: 1 }),
  ] }] },
  /* Safety is three subjects, and each page is one of them: the temperatures the grill refuses to
     pass, what it does when the fire or the power goes, and what an output may do by hand or at
     most. Flame-out was five rows at the foot of Temperature Limits with its own switch in the
     middle of them, and power loss -- the same question, "the fire went out, light it again?" --
     was a page of two rows next door. */
  { key: 'safety', title: 'Temperature Limits', sub: 'Overheat, set point range, probe fault', section: 'Safety', icon: 'shield-check', color: '#ff453a', sections: [
    { id: 'safety', title: 'Limits', fields: [
      T('maxtemp', 'Overheat', 'Any mode: all outputs off, grill to Error'),
      T('min_target', 'Minimum set point', 'Lower set points are refused'),
      T('max_target', 'Maximum set point', 'Higher set points are refused; below Overheat'),
    ] },
    { id: 'safety', title: 'Faults', fields: [
      I('probe_fault_s', 'Pit probe timeout (s)', 'Seconds without a valid pit reading before Error', { min: 3 }),
      I('error_cooldown_fan_s', 'Fan run after an error (s)', 'Cools the pot after an error while hot', { min: 0 }),
    ] },
  ] },
  { key: 'recovery', title: 'Flame-Out & Power Loss', sub: 'Relight, cook recovery after an outage', section: 'Safety', icon: 'flame', color: '#ff9f0a', sections: [
    { id: 'safety', title: 'Flame-Out', fields: [
      /* the switch first: the rows under it are what it does */
      B('relight_enabled', 'Relight on flame-out', 'Off: a flame-out stops the grill'),
      I('reigniteretries', 'Relight attempts', 'Per cook, before Error', { min: 0, max: 3 }),
      { path: 'relight_drop', label: 'Flame-out drop', help: 'Below the set point, or below the peak while heating; at least 6% of the pit\'s rise above the outdoor air', type: 'tempdelta' },
      I('relight_confirm_s', 'Flame-out confirm (s)', 'The drop must last this long before a relight: a flaring fire is not a lost one', { min: 0, max: 600 }),
      I('relight_prove_s', 'Igniter proving time (s)', 'Igniter on when the pit comes down to a lower set point', { min: 0, max: 300 }),
    ] },
    { id: 'safety', title: 'Power Loss', fields: [
      B('power_loss.recovery', 'Recover after a power loss', 'Relight through Smart Start and resume if power returns in time'),
      I('power_loss.max_s', 'Longest outage to recover from (s)', 'Longer outages go to Error instead of relighting', { min: 30, max: 3600 }),
    ] },
  ] },
  { key: 'limits', title: 'Output Limits', sub: 'Igniter and auger caps, manual outputs', section: 'Safety', icon: 'zap', color: '#ffd60a', sections: [
    { id: 'safety', title: 'Output Caps', fields: [
      I('igniter_max_on_s', 'Igniter maximum on time (s)', 'Igniter forced off after this', { min: 60, max: 300 }),
      I('auger_max_on_s', 'Auger maximum continuous run (s)', 'Absolute cap, regardless of controller or manual control', { min: 5 }),
    ] },
    { id: 'safety', title: 'Manual Outputs', fields: [
      B('allow_manual_changes', 'Allow manual outputs while cooking', 'Switch outputs by hand from Diagnostics \u2192 Manual Outputs'),
      I('manual_override_time', 'Manual override lasts (s)', 'Then the grill takes the output back', { min: 5 }),
    ] },
  ] },
  { key: 'safety_rules', title: 'Safety & Critical Automations', sub: 'Overheat, flame-out, probe fault, ignition & alerts', section: 'Safety', icon: 'triangle-alert', color: '#ff453a', custom: (v) => renderRules(v, { mode: 'safety' }) },
  // ---- Cook
  /* There was a Misc page here: auger rate, lid-open detection, rest-to targets, keep warm. A page
     named for having no subject is where settings go to be lost. The auger's feed rate is with the
     pellets it meters, lid detection is with the Hold mode it pauses, and the two things that
     happen when a probe reaches its target are this page. */
  { key: 'targets', title: 'Probe Targets', sub: 'Rest-to offset, keep warm', section: 'Cooking', icon: 'thermometer', color: '#ff453a', sections: [
    { id: 'notify', title: 'Rest-To Targets', fields: [{ path: 'rest_margin', label: 'Rest-to offset', help: 'Added to rest-to targets so the rested temperature lands on target', type: 'tempdelta' }] },
    { id: 'keep_warm', title: 'Keep Warm', fields: [T('temp', 'Keep-warm temperature', 'When a Keep Warm probe reaches target'), B('s_plus', 'Use Smoke+ while keeping warm', '')] },
  ] },
  { key: 'pellets', title: 'Pellets & Hopper', sub: 'Hopper level, feed rate, loaded pellets', section: 'Cooking', icon: 'package', color: '#ac8e68', custom: pelletsPage },
  { key: 'history', title: 'Data & History', sub: 'Chart sampling and retention', section: 'System', icon: 'database', color: '#5e5ce6', sections: [{ id: 'history', fields: [
    I('sample_s', 'Sample every (s)', '', { min: 1, max: 60 }), I('retention_hours', 'Keep for (hours)', '', { min: 1 }), B('clear_on_startup', 'Clear chart at cook start', ''),
  ] }] },
  // ---- Connectivity
  /* Automations (grill control, sensors, safety) and Notifications (alert-primary rules)
     share the same rules engine and When -> And if -> Then do editor, separated cleanly
     by intent right next to the delivery services. */
  { key: 'automations', title: 'Automations', sub: 'Grill control, sensors, lid & safety rules', section: 'Automations & Notifications', icon: 'zap', color: '#ff9f0a', custom: (v) => renderRules(v, { mode: 'automations' }) },
  { key: 'rules', title: 'Notifications', sub: 'Alert rules for probes, pit & system', section: 'Automations & Notifications', icon: 'bell', color: '#bf5af2', custom: (v) => renderRules(v, { mode: 'notifications' }) },
  /* Where a notification goes. Each service is its own dropdown saying whether it is set up, so
     the page is a short list of names rather than every field of every service at once. This is
     not only a phone: a browser on a laptop subscribes the same way, and MQTT and a webhook go
     nowhere near a phone at all. */
  { key: 'services', title: 'Notification Services', sub: 'Delivery targets', section: 'Automations & Notifications', icon: 'send', color: '#ff453a', sections: [
    { id: 'notify', title: 'This Device', sub: 'Browser push, this device', icon: 'smartphone', color: '#0a84ff', collapsible: 'webpush.enabled', state: browserState, fields: [
      { type: 'note', help: 'This browser only; works with PiFire closed. iPhone: requires Home Screen app.' },
      { type: 'pushstate' },
      { type: 'action', label: 'Notification permission', endpoint: '', client: 'alerts' },
      { type: 'action', label: 'Local test', endpoint: '', client: 'alerttest' },
      /* The one above asks the browser to draw a notification locally, which proves the permission
         and nothing else. This one goes out through the push service and back to the device, which
         is the path that matters and the path that was silently failing. */
      { type: 'action', label: 'Push test', endpoint: '/notify/test/webpush' },
      /* Apple refuses a push whose sender gives no valid contact -- 403, every time, silently --
         and it is the one push service that checks. Blank uses the project's address. */
      X('webpush.contact', 'Push contact', 'mailto: or https: URI (required by Apple). Blank = project address'),
      B('webpush.targets', 'Targets & timers', ''), B('webpush.alarms', 'Alarms & errors', ''), B('webpush.pellets', 'Pellets low', ''), B('webpush.tuning', 'Tuning runs', ''), B('webpush.system', 'Other system notices', ''),
    ] },
    { id: 'notify', title: 'Pushover', sub: 'Phone push, priorities and sounds', brand: 'pushover', collapsible: 'pushover.enabled', fields: [
      { type: 'note', help: 'User key from the Pushover app; application token from pushover.net/apps/build.' },
      B('pushover.enabled', 'Pushover', 'Send to Pushover'),
      X('pushover.user_key', 'User key', 'Shown at the top of the Pushover app'), { path: 'pushover.app_token', label: 'Application token', type: 'password' },
      S('pushover.priority', 'Priority', 'For targets, timers and pellets', [[-1, 'Quiet (no sound)'], [0, 'Normal'], [1, 'High (bypasses quiet hours)']]),
      S('pushover.alarm_priority', 'Alarm priority', 'For limit alarms and grill errors', [[0, 'Normal'], [1, 'High'], [2, 'Emergency (repeats until acknowledged)']]),
      X('pushover.sound', 'Sound', 'Blank = app default; e.g. cosmic, bike, siren'),
      B('pushover.targets', 'Targets & timers', 'Target reached, the predictive warning, cook timer, recipe steps'), B('pushover.alarms', 'Alarms & errors', 'Probe limit alarms, flame-out, over-temperature'), B('pushover.pellets', 'Pellets low', ''), B('pushover.tuning', 'Tuning runs', 'Started, finished or aborted'), B('pushover.system', 'Other system notices', ''),
      { type: 'action', label: 'Test notification', endpoint: '/notify/test/pushover' },
    ] },
    { id: 'notify', title: 'ntfy', sub: 'Free push over a topic', brand: 'ntfy', collapsible: 'ntfy.enabled', fields: [
      { type: 'note', help: 'Subscribe to a private topic in the ntfy app and enter it here.' },
      B('ntfy.enabled', 'ntfy', ''), X('ntfy.server', 'Server', 'https://ntfy.sh or self-hosted'), X('ntfy.topic', 'Topic', 'Use an unguessable name'), { path: 'ntfy.token', label: 'Access token', help: 'Only for protected topics', type: 'password' },
      S('ntfy.priority', 'Priority', 'For targets, timers and pellets', [[1, 'Min'], [2, 'Low'], [3, 'Default'], [4, 'High'], [5, 'Urgent']]),
      S('ntfy.alarm_priority', 'Alarm priority', 'For grill errors', [[3, 'Default'], [4, 'High'], [5, 'Urgent']]),
      B('ntfy.targets', 'Targets & timers', ''), B('ntfy.alarms', 'Alarms & errors', ''), B('ntfy.pellets', 'Pellets low', ''), B('ntfy.tuning', 'Tuning runs', 'Started, finished or aborted'), B('ntfy.system', 'Other system notices', ''),
      { type: 'action', label: 'Test notification', endpoint: '/notify/test/ntfy' },
    ] },
    { id: 'notify', title: 'Home Assistant', sub: 'MQTT with autodiscovery', brand: 'homeassistant', collapsible: 'mqtt.enabled', fields: [
      { type: 'note', help: 'MQTT with Home Assistant discovery. Grill and probes appear as entities.' },
      B('mqtt.enabled', 'MQTT', 'Publish state to a broker'),
      X('mqtt.broker', 'Broker host', ''), I('mqtt.port', 'Broker port', '', { min: 1, max: 65535 }),
      X('mqtt.username', 'Username', ''), { path: 'mqtt.password', label: 'Password', type: 'password' },
      X('mqtt.id', 'Device ID', 'Topic prefix'), I('mqtt.update_sec', 'Publish every (s)', '', { min: 5 }),
    ] },
    { id: 'notify', title: 'Webhook', sub: 'POST events as JSON', icon: 'webhook', color: '#8e8e93', collapsible: 'webhook.enabled', fields: [
      { type: 'note', help: 'POSTs every event as JSON.' },
      B('webhook.enabled', 'Webhook', 'POST events as JSON to a URL'), X('webhook.url', 'Webhook URL', ''),
    ] },
  ] },
  { key: 'network', title: 'Wi-Fi & Hotspot', sub: 'Networks, connection, hotspot', section: 'Network', icon: 'wifi', color: '#0a84ff', custom: networkPage },
  { key: 'remote', title: 'Tailscale', sub: 'Remote access over the tailnet', section: 'Network', brand: 'tailscale', custom: (v) => import('./more.js').then((m) => m.remote(v)) },
  { key: 'cloudflare', title: 'Cloudflare', sub: 'Remote access on your own domain', section: 'Network', brand: 'cloudflare', custom: (v) => import('./more.js').then((m) => m.cloudflare(v)) },
  { key: 'webserver', title: 'Web Server', sub: 'Port', section: 'Network', icon: 'network', color: '#8e8e93', sections: [{ id: 'web', fields: [I('port', 'Port', 'Restart required', { min: 1, max: 65535 })] }] },
  // ---- System
  { key: 'general', title: 'General', sub: 'Name, units', section: 'System', icon: 'settings-2', color: '#8e8e93', sections: [{ id: 'globals', fields: [
    X('grill_name', 'Grill name', 'Header and notifications'),
    S('units', 'Temperature units', 'Temperature settings convert automatically', [['F', 'Fahrenheit'], ['C', 'Celsius']]),
  ] }] },
  { key: 'appearance', title: 'Appearance', sub: 'Theme, recipes, probe order', section: 'System', icon: 'palette', color: '#bf5af2', sections: [
    { id: 'globals', title: 'Theme', fields: [
      S('theme', 'Theme', '', [['dark', 'Dark'], ['light', 'Light'], ['auto', 'Follow system']]),
    ] },
    { id: 'globals', title: 'Layout', fields: [
      B('show_recipes', 'Show recipes', 'Recipe programs on the Cook page'),
      B('probe_priority', 'Prioritize probe cards', 'Home: alerting probes first, then probes in use, then the rest, each A–Z. Off: probe settings order'),
    ] },
  ] },
  { key: 'backup', title: 'Backup', sub: 'Settings, tuning, recipes, cook files', section: 'System', icon: 'archive', color: '#30d158', custom: (v) => import('./backup.js').then((m) => m.renderBackup(v)) },
  { key: 'updates', title: 'Software Updates', sub: 'PiFire and system packages', section: 'System', icon: 'refresh-cw', color: '#0a84ff', before: (v) => import('./updates.js').then((m) => m.renderUpdates(v)), sections: [
    /* One form for the page. The update source is not here: it is part of what PiFire installs
       from, so it sits in the PiFire list above, beside the branch and the release. */
    { id: 'update', title: 'Automatic Updates', fields: [
      B('auto_check', 'Check on schedule', 'PiFire and system; system only while idle'),
      TM('auto_install_time', 'At', 'Local time'),
      DAYS('auto_install_days', 'Days'),
      B('auto_install', 'Install PiFire updates', 'At the scheduled check. Stop or Monitor only'),
      B('auto_install_system', 'Install system updates', 'At the scheduled check. Stop or Monitor only'),
      B('hot_update', 'Update while cooking', 'Manual PiFire installs; the cook resumes'),
      B('show_in_header', 'Show Update Available', 'In the status bar. Ignore hides one release'),
    ] },
  ] },
];
// index order: what you cook with, the hardware, the safety net, connectivity, data, the app itself
// Every concern has exactly one home. Settings = what you configure; More = what you do and what you
// look at (manual outputs, events, logs, system health). Sections follow the questions people ask:
// how it cooks, what it is made of, what keeps it safe, how it tells me, how I reach it, the app itself.
/* Diagnostics last: what you look at when something is wrong, after everything you configure.
   It used to be a tab of its own called More, which is a name for "the rest of it" rather than for
   anything, and it held one row -- Manual Outputs -- that only applies in Monitor mode and is
   already on Home when you are in it. */
const SECTIONS = ['Cooking', 'Hardware', 'Safety', 'Automations & Notifications', 'Network', 'System', 'Diagnostics'];
/* The order a cook actually happens in. */
const ORDER = {
  Cooking: ['startup', 'controller', 'smoke', 'targets', 'pellets'],
  /* the board, what is bolted to it, then what is plugged into it */
  Hardware: ['hardware', 'fan', 'probesetup', 'probeprofiles'],
  Safety: ['safety', 'recovery', 'limits', 'safety_rules'],
  /* the grill itself, how the app looks, then what it keeps and how it is kept up to date */
  System: ['general', 'appearance', 'history', 'backup', 'updates'],
  /* what the grill does, what it says, then where alerts go */
  'Automations & Notifications': ['automations', 'rules', 'services'],
};
const LINKS = {
  /* Probes has a tab of its own, so this is a pointer to it rather than a second copy: one page,
     reachable from the place habit sends you as well as from the bar. Taking the row away entirely
     left no route to pairing a probe from Settings at all. */

  Diagnostics: [
    /* The only road to Manual mode, and to switching an output by hand during a cook when Safety
       allows it. It was taken off this list as "already on Home", which is true of Monitor's
       switches and of nothing else: the setting that permits manual outputs while cooking pointed
       at a page no row led to. */
    { href: '#/more/manual', icon: 'sliders-horizontal', color: '#ff9f0a', title: 'Manual Outputs', sub: 'Fan, auger and igniter by hand' },
    { href: '#/more/events', icon: 'scroll-text', color: '#ffd60a', title: 'Events', sub: 'Alerts and mode changes' },
    { href: '#/more/logs', icon: 'file-text', color: '#8e8e93', title: 'Logs', sub: 'Daemon log, debug logging' },
    { href: '#/more/system', icon: 'monitor', color: '#8e8e93', title: 'System Health', sub: 'Version, uptime, temperatures, restart, power off' },
    { href: '#/more/about', icon: 'info', color: '#8e8e93', title: 'About', sub: 'Version and licences' },
  ],
};

/* Being able to reach this browser is not a setting: the browser grants permission and then holds
   a subscription, and either can be withdrawn without PiFire being told. So the summary reports
   what is true right now rather than what was last saved. */
async function browserState() {
  try {
    const info = await api('/push');
    if (!info.available) return { on: false, label: 'Unavailable' };
    const reg = await navigator.serviceWorker?.getRegistration();
    const sub = await reg?.pushManager?.getSubscription();
    if (sub) return { on: true, label: 'Subscribed' };
    if (typeof Notification !== 'undefined' && Notification.permission === 'granted') return { on: false, label: 'Not subscribed' };
    return { on: false, label: 'Not allowed' };
  } catch { return { on: false, label: 'Unknown' }; }
}

/* Conditional notifications. There used to be a "Predictive Alerts" card above the list holding a
   single number, `notify.eta_warn_min` -- and it had not driven anything since schema 5, when that
   setting was folded into the "Almost There" rule. It was a control that controlled nothing, sitting
   above the list of rules that had taken its job. The warning is a rule like any other now, editable
   in the same place and on the same terms. */
async function conditionalPage(view) {
  return renderRules(view);
}

const get = (obj, path) => path.split('.').reduce((o, k) => (o == null ? undefined : o[k]), obj);
const setDeep = (obj, path, v) => { const ks = path.split('.'); let o = obj; for (const k of ks.slice(0, -1)) o = o[k] ??= {}; o[ks.at(-1)] = v; };

export function fieldInput(f, value) {
  if (f.type === 'note') return el('p', { class: 'help' }, f.help);
  if (f.type === 'pushstate') {
    /* Whether this device is actually reachable with the app closed, which is the only question
       that matters and the one the permission prompt does not answer. */
    const state = el('div', { class: 'help' }, 'Checking…');
    const btn = el('button', { class: 'btn sm', type: 'button' }, 'Subscribe');
    const refresh = async () => {
      try {
        const info = await api('/push');
        if (!info.available) { state.textContent = 'Web push not supported by this build.'; btn.disabled = true; return; }
        const reg = await navigator.serviceWorker?.getRegistration();
        const sub = await reg?.pushManager?.getSubscription();
        state.textContent = sub
          ? `Subscribed. ${info.devices} device${info.devices === 1 ? '' : 's'} total.`
          : 'Not subscribed. Allow notifications first.';
        btn.textContent = sub ? 'Re-subscribe' : 'Subscribe';
      } catch { state.textContent = 'Status unavailable.'; }
    };
    btn.onclick = async () => {
      const sup = alertSupport();
      if (!sup.ok) { toast(sup.why, true); return; }
      const sub = await ensurePushSubscription();
      toast(sub ? 'Subscribed' : 'Subscribe failed', !sub);
      refresh();
    };
    refresh();
    return el('div', { class: 'field inline' }, el('div', {}, el('label', {}, 'Background push'), state), btn);
  }
  if (f.client === 'alerts') {
    /* Asking the browser for permission has to happen from a tap, so it lives here rather than
       being something the app does on its own. The state line says plainly whether it can work. */
    const state = el('div', { class: 'help' });
    const btn = el('button', { class: 'btn sm', type: 'button' }, 'Allow');
    const refresh = () => {
      const sup = alertSupport();
      state.textContent = sup.ok ? 'Allowed.' : sup.why;
      btn.disabled = sup.ok || (typeof Notification !== 'undefined' && Notification.permission === 'denied');
      btn.textContent = sup.ok ? 'Allowed' : 'Allow';
    };
    btn.onclick = async () => { await requestAlertPermission(); refresh(); };
    refresh();
    return el('div', { class: 'field inline' }, el('div', {}, el('label', {}, f.label), state), btn);
  }
  if (f.client === 'alerttest') {
    const state = el('div', { class: 'help' }, 'This device only. Shows while the app is in the background.');
    const btn = el('button', { class: 'btn sm', type: 'button' }, 'Test');
    btn.onclick = async () => {
      const sup = alertSupport();
      if (!sup.ok) { toast(sup.why, true); return; }
      /* a notification only shows while the page is hidden, which is the case worth testing, so
         give the tester a few seconds to put the app in the background */
      state.textContent = 'Sending in 5 s. Background the app.';
      setTimeout(async () => {
        await showSystemNotification({ title: 'PiFire', body: 'Test notification.', code: 'Test_Notify' });
        state.textContent = 'Sent. If not shown, check phone notification settings.';
      }, 5000);
    };
    return el('div', { class: 'field inline' }, el('div', {}, el('label', {}, f.label), state), btn);
  }
  if (f.type === 'action') return el('div', { class: 'field inline' }, el('div', {}, el('label', {}, f.label), f.help ? el('div', { class: 'help' }, f.help) : null),
    el('button', { class: 'btn sm', type: 'button', onclick: async (e) => { const b = e.currentTarget; b.disabled = true; try { await api(f.endpoint, { body: {} }); toast('Test Sent'); } catch (err) { toast(err.message, true); } b.disabled = false; } }, 'Send Test'));
  if (f.type === 'weather') {
    const box = el('div', { class: 'kv', style: 'margin-top:6px' });
    const load = async () => { try { const w = await api('/weather'); box.innerHTML = ''; const rows = w.valid ? [['Location', w.place], ['Outdoor', `${PF.units === 'C' ? w.temp_c.toFixed(1) + ' °C' : (w.temp_c * 9 / 5 + 32).toFixed(0) + ' °F'}`], ['Wind', `${w.wind_kmh} km/h (gusts ${w.gust_kmh})`], ['Humidity', `${w.humidity}%`], ['Updated', `${Math.round(w.age_s / 60)} min ago`]] : [['Status', w.error || (w.enabled ? 'awaiting first fetch…' : 'off')]]; for (const [k, v] of rows) box.append(el('div', {}, k), el('div', {}, v)); } catch { /* ignore */ } };
    load();
    return el('div', {}, box, el('button', { class: 'btn sm ghost', type: 'button', style: 'margin-top:6px', onclick: async () => { try { await api('/weather/refresh', { body: {} }); toast('Refreshing…'); setTimeout(load, 4000); } catch (err) { toast(err.message, true); } } }, 'Refresh'));
  }
  const id = 'f_' + f.path.replace(/\W/g, '_') + '_' + Math.random().toString(36).slice(2, 6);
  if (f.type === 'days') {
    /* the days of the week, Sunday first, each a chip that is on or off; none on reads as every day */
    const on = new Set(Array.isArray(value) ? value : [0, 1, 2, 3, 4, 5, 6]);
    const store = el('input', { type: 'hidden', name: f.path, value: JSON.stringify([...on].sort()) });
    const chips = ['S', 'M', 'T', 'W', 'T', 'F', 'S'].map((d, i) => el('button', {
      type: 'button', class: `day-chip ${on.has(i) ? 'on' : ''}`, 'aria-pressed': String(on.has(i)),
      'aria-label': ['Sunday', 'Monday', 'Tuesday', 'Wednesday', 'Thursday', 'Friday', 'Saturday'][i],
      onclick: (e) => {
        if (on.has(i)) on.delete(i); else on.add(i);
        e.currentTarget.classList.toggle('on', on.has(i));
        e.currentTarget.setAttribute('aria-pressed', String(on.has(i)));
        store.value = JSON.stringify([...on].sort());
        store.dispatchEvent(new Event('input', { bubbles: true }));
      } }, d));
    return el('div', { class: 'field inline days' }, el('div', {}, el('label', {}, f.label), f.help ? el('div', { class: 'help' }, f.help) : null), el('div', { class: 'day-chips' }, chips, store));
  }
  let input;
  switch (f.type) {
    case 'bool': input = el('input', { type: 'checkbox', id, name: f.path, checked: !!value }); break;
    case 'select': input = el('select', { id, name: f.path }, (f.options || []).map(([v, l]) => el('option', { value: v, selected: String(v) === String(value) }, l))); break;
    case 'password': input = el('input', { type: 'password', id, name: f.path, value: value ?? '', autocomplete: 'off' }); break;
    case 'text': input = el('input', { type: 'text', id, name: f.path, value: value ?? '' }); break;
    /* the phone's own time wheel; the value is local wall-clock "HH:MM" */
    case 'time': input = el('input', { type: 'time', id, name: f.path, value: value || '02:00', step: 60 }); break;
    default: input = el('input', { type: 'text', inputmode: 'decimal', id, name: f.path, value: value ?? '', pattern: '-?[0-9]*[.,]?[0-9]*' });
  }
  const unit = f.type === 'temp' || f.type === 'tempdelta' ? ` (${degUnit()})` : '';
  if (f.type === 'bool') {
    return el('label', { class: 'toggle', for: id }, el('div', {}, el('div', {}, f.label), f.help ? el('div', { class: 'help' }, f.help) : null), el('span', { class: 'switch' }, input, el('span')));
  }
  /* a time of day sits at the right of its own row, as a time does in iOS Settings */
  /* a number, a temperature or a time of day sits at the right of its own row, as in iOS Settings */
  const compact = f.type === 'time' || f.compact || ['num', 'int', 'temp', 'tempdelta'].includes(f.type);
  const cls = compact ? 'field inline time' : 'field inline';
  return el('div', { class: cls }, el('div', {}, el('label', { for: id }, f.label + unit), f.help ? el('div', { class: 'help' }, f.help) : null), input);
}

export function readField(f, form) {
  if (!f.path) return undefined;
  const input = form.querySelector(`[name="${CSS.escape(f.path)}"]`);
  if (!input) return undefined;
  if (f.type === 'bool') return input.checked;
  if (f.type === 'select') return f.bool ? input.value === 'true' : (f.options?.every(([v]) => typeof v === 'number') ? Number(input.value) : input.value);
  if (f.type === 'text' || f.type === 'password') return input.value;
  if (f.type === 'time') { if (!/^\d{2}:\d{2}$/.test(input.value)) throw new Error(`${f.label}: time required`); return input.value; }
  if (f.type === 'days') return JSON.parse(input.value || '[]');
  const v = parseFloat(String(input.value).replace(',', '.'));
  if (Number.isNaN(v)) throw new Error(`${f.label}: number required`);
  if (f.min != null && v < f.min) throw new Error(`${f.label}: minimum is ${f.min}`);
  if (f.max != null && v > f.max) throw new Error(`${f.label}: maximum is ${f.max}`);
  return f.type === 'int' ? Math.round(v) : v;
}

function pageCard(pg, opts = {}) {
  const wrap = el('div');
  /* Also hung on the element below, so a page whose settings are changed by something other than
     this form -- the hopper measuring itself, say -- can redraw the fields from what was stored. */
  const rerender = () => { wrap.innerHTML = ''; build(); };
  const build = () => {
  const dcFan = !!PF.settings.platform?.dc_fan;
  let groupList = null;
  const flushList = () => { if (groupList) { wrap.append(groupList); groupList = null; } };
  for (const sec0 of pg.sections) {
    const sec = { ...sec0, fields: sec0.fields.filter((f) => (!f.dc || dcFan) && (!f.ac || !dcFan)) };
    if (!sec.fields.length) continue;
    const data = PF.settings[sec.id] || {};
    let closePushed = null;
    let stateEl = null;
    const syncState = () => {
      if (!stateEl || !sec.collapsible) return;
      const cur = PF.settings[sec.id] || {};
      const sum = sec.summary ? sec.summary(cur) : null;
      const on = sum ? sum.on : !!get(cur, sec.collapsible);
      stateEl.textContent = sum ? sum.label : on ? 'On' : 'Off';
      stateEl.className = `fold-state ${on ? 'on' : ''}`;
    };
    const form = el('form', { onsubmit: async (e) => {
      e.preventDefault();
      const patches = { [sec.id]: {} };
      try {
        for (const f of sec.fields) {
          const v = readField(f, form);
          if (v === undefined) continue;
          const g = f.group || sec.id;
          setDeep(patches[g] ||= {}, f.path, v);
        }
      } catch (err) { toast(err.message, true); return; }
      const patch = patches[sec.id];
      const btn = form.querySelector('button[type=submit]');
      if (btn) btn.disabled = true;
      try {
        for (const [g, p] of Object.entries(patches)) if (g !== sec.id && Object.keys(p).length) await patchSettings(g, p);
        await patchSettings(sec.id, patch);
        toast('Saved');
        if (sec.id === 'globals' && 'units' in patch) location.reload();
        else if (sec.id === 'weather') api('/weather/refresh', { body: {} }).catch(() => {});
        syncState();
        opts.onSaved?.();
        if (closePushed) { const fn = closePushed; closePushed = null; fn(); }
        rerender();
      } catch (err) { toast(err.message, true); }
      if (btn) btn.disabled = false;
    } });
    const card = el('div', { class: 'card' });
    for (const f of sec.fields) {
      const row = fieldInput(f, f.path ? get(f.group ? (PF.settings[f.group] || {}) : data, f.path) : undefined);
      /* Auto-save boolean toggle switches immediately on change so users never have to hunt for Save. */
      if (f.type === 'bool' && f.path) {
        const cb = row.querySelector('input[type="checkbox"]');
        if (cb) {
          cb.onchange = async () => {
            cb.disabled = true;
            const g = f.group || sec.id;
            const p = {};
            setDeep(p, f.path, cb.checked);
            try {
              await patchSettings(g, p);
              if (g === 'weather') api('/weather/refresh', { body: {} }).catch(() => {});
              syncState();
              opts.onSaved?.();
              toast('Saved');
            } catch (err) {
              cb.checked = !cb.checked;
              toast(err.message, true);
            }
            cb.disabled = false;
          };
        }
      }
      card.append(row);
    }
    const needsSave = sec.fields.some((f) => f.path && f.type !== 'bool');
    if (needsSave) card.append(el('div', { class: 'form-actions' }, actionBtn('save', 'Save', { type: 'submit' })));
    if (sec.collapsible) {
      if (!groupList) groupList = el('div', { class: 'ios-list' });
      const sum = sec.summary ? sec.summary(data) : null;
      const on = sum ? sum.on : !!get(data, sec.collapsible);
      stateEl = el('span', { class: `fold-state ${on ? 'on' : ''}` }, sum ? sum.label : on ? 'On' : 'Off');
      form.append(card);
      const rowBtn = el('button', {
        class: 'row', type: 'button',
        onclick: () => pushScreen((close) => { closePushed = close; return form; }, { title: sec.title || pg.title, back: pg.title || 'Back' }).then(syncState),
      },
        sec.brand ? el('span', { class: 'tile brand' }, brandIcon(sec.brand))
                  : sec.icon ? el('span', { class: 'tile', style: tileStyle(sec.color) }, lucide(sec.icon)) : null,
        el('span', { class: 'body' }, el('span', { class: 't' }, sec.title || pg.title), sec.sub ? el('span', { class: 's' }, sec.sub) : null),
        sum && sum.label === '' ? null : stateEl,
        lucide('chevron-right', 'ic chev'));
      if (sec.state) Promise.resolve(sec.state()).then((r) => {
        if (!r) return;
        stateEl.textContent = r.label;
        stateEl.className = `fold-state ${r.on ? 'on' : ''}`;
      }).catch(() => {});
      groupList.append(rowBtn);
    } else {
      flushList();
      if (sec.title !== '') form.append(el('h2', {}, sec.title || pg.title));
      form.append(card);
      wrap.append(form);
    }
  }
  flushList();
  };
  build();
  wrap.rerender = rerender;
  return wrap;
}

/* `tuned` is true when autotune has measured this grill and its numbers are the ones in force.
   The boxes below are then not what the grill is running, and showing them invites someone to
   change a number that changes nothing. They are put away behind the one action that brings them
   back: clearing the measurement. */
async function controllerCard(tuned, onClear) {
  const controllers = await api('/controllers');
  const sel = PF.settings.controller.selected;
  const wrap = el('div');
  const render = (id) => {
    const c = controllers.find((x) => x.id === id) || controllers[0];
    const cfg = PF.settings.controller.config?.[c.id] || {};
    wrap.innerHTML = '';
    const form = el('form', { onsubmit: async (e) => {
      e.preventDefault();
      const patch = { selected: c.id, config: { [c.id]: {} } };
      try {
        for (const o of c.config) {
          const f = { path: o.option_name, label: o.option_friendly_name, type: o.option_type === 'bool' ? 'bool' : 'num' };
          patch.config[c.id][o.option_name] = readField(f, form);
        }
      } catch (err) { toast(err.message, true); return; }
      try { await patchSettings('controller', patch); toast('Controller saved'); } catch (err) { toast(err.message, true); }
    } });
    const card = el('div', { class: 'card' },
      el('div', { class: 'field' }, el('label', {}, 'Controller'), el('select', { onchange: (e) => render(e.target.value) }, controllers.map((x) => el('option', { value: x.id, selected: x.id === c.id }, x.name)))),
      el('p', { class: 'help' }, c.description),
      el('p', { class: 'help' }, `Recommended cycle: ${c.recommend.cycle_time}s, feed ${c.recommend.u_min}–${c.recommend.u_max}`));
    if (tuned) {
      card.append(
        el('p', { class: 'help' },
          'Measured values active. Clear Autotune to edit.'),
        el('div', { class: 'form-actions' }, el('button', { class: 'btn sm ghost', type: 'button', onclick: onClear }, 'Clear Autotune')));
    } else {
      for (const o of c.config) {
        const f = { path: o.option_name, label: o.option_friendly_name, help: o.option_description, type: o.option_type === 'bool' ? 'bool' : o.units === 'temp_delta' ? 'tempdelta' : 'num' };
        card.append(fieldInput(f, cfg[o.option_name] ?? o.option_default));
      }
      card.append(el('div', { class: 'form-actions' }, actionBtn('save', 'Save Controller', { type: 'submit' })));
    }
    form.append(el('h2', {}, 'Controller'), card);
    wrap.append(form);
  };
  render(sel);
  return wrap;
}

/* A collapsed section that still answers its own question from the summary line: you should be
   able to read what the controller is set to without opening anything. */
/* Built from the same parts as a settings row -- icon tile, title, value, chevron -- so a section
   you can open looks like the rows you tap, rather than a bordered box sitting on top of them. */

const holdCycleFields = [
  I('HoldCycleTime', 'Control cycle (s)', 'Auger cycle length in Hold. Smoke has its own timings.', { min: 5, max: 120 }),
  N('u_min', 'Minimum auger duty', 'Minimum auger fraction per cycle. Sustains the fire', { step: 0.01, min: 0, max: 1 }),
  N('u_max', 'Maximum auger duty', 'Maximum auger fraction per cycle. Prevents pot overfill', { step: 0.01, min: 0, max: 1 }),
  { ...B('FanPidEnabled', 'Modulate fan at minimum feed', 'Pulses the fan at minimum auger duty'), ac: true },
];
/* Lid detection only ever acts in Hold -- it is a drop below the set point, and what it pauses is
   the controller -- so it is a section of Hold Mode, beside the feed it holds. */
const lidFields = [
  B('LidOpenDetectEnabled', 'Detect an open lid', '12°F drop in 15s (between min and max pit target): holds learned feed, then eases gently back to setpoint'),
  I('LidOpenPauseTime', 'Max pause length (s)', 'Backstop if lid stays open; resumes sooner once pit rises off its low or reaches setpoint', { min: 10 }),
  { path: 'LidOpenResumeRise', label: 'Rise that closes it', help: 'Rise over lowest pit temp (or reaching setpoint) starts gentle recovery [default 10°F]', type: 'tempdelta' },
];

/* One switch for one question. There were three -- this one, "apply learned tuning" beside it, and
   the adaptive controller's own copy on the same page -- and they could disagree. */
const learningFields = [
  B('enabled', 'Learn from cooks', 'Fits the grill model each startup; refines tuning each cook'),
  B('use_library', 'Use measured tuning', 'On: measured values override typed values. Off: typed values only'),
  I('half_life_obs', 'Memory half-life (observations)', 'Decay of old cooks; ~12 observations per hour of Hold', { min: 5, max: 500 }),
];
const weatherFields = [
  { type: 'note', help: 'Outdoor temperature as the ambient reference for feed-forward and learning. Open-Meteo, every 15 min. An ambient probe takes precedence.' },
  B('enabled', 'Use local weather', ''), X('country', 'Country code', 'Two letters, e.g. us, ca, de'), X('postal_code', 'Postal / ZIP code', ''),
  { type: 'weather' },
];
/* Hold Mode: six sections, in the order you would think about them. What holds the temperature,
   how it is measured, what it learns from ordinary cooks, how the auger feeds, what pauses it when
   the lid comes up, and the weather all of that is judged against. Everything to do with one of them is inside that one section --
   including the button that clears it, which is why there is no row of clearing buttons anywhere. */
async function controllerPage(view) {
  const cyc = PF.settings?.cycle_data || {};
  let tuned = '', anchors = 0, deep = 1;
  try {
    const t = await api('/tune');
    anchors = (t.anchors || []).length;
    if (anchors) {
      deep = Math.max(...(t.anchors || []).map((a) => a.runs || 1));
      tuned = PF.settings?.learning?.use_library === false
        ? ' · measured, not in use'
        : ' · tuned';
    }
  } catch { /* the summary simply says less */ }

  const clearTuning = async () => {
    if (!await confirmDialog('Clear Measured Tuning?',
      'Deletes the library, last autotune and grill model. Reverts to typed values. Back up first; re-measuring takes hours.', 'Clear', true)) return;
    try { await api('/tune/clear', { body: {} }); toast('Revert to Typed Values'); setTimeout(() => location.reload(), 600); }
    catch (e) { toast(e.message, true); }
  };
  const ctl = await controllerCard(anchors > 0 && PF.settings?.learning?.use_library !== false, clearTuning);
  const sel = PF.settings?.controller?.selected || '';

  /* The three parts that report rather than configure -- which tuning is in force, the autotune and
     its library, what has been learned -- are built by the learning page and dropped into the
     section each belongs to. The tuning in force goes at the top of the Controller section, above
     the boxes you type in, because it is the answer and they are only where it starts. */
  const noteInto = el('div'), tuningInto = el('div'), learningInto = el('div');

  /* The summary line carries the numbers actually in force, not the ones typed into the form below
     it. Reading "PB 80 Ti 400 Td 30" on a grill running 82/523/33 is worse than reading nothing:
     the whole reason to put a value on a collapsed row is so it can be trusted without opening it. */
  const SRC = { tuned: 'measured', learned: 'learned', typed: 'typed' };
  const summarise = () => {
    const t = PF.status?.controller?.tuning;
    if (t) return `${sel} · PB ${t.PB} Ti ${t.Ti} Td ${t.Td} · ${SRC[t.src] || t.src}`;
    const cfg = PF.settings?.controller?.config?.[sel] || {};
    const pid = [cfg.PB != null ? `PB ${cfg.PB}` : null, cfg.Ti != null ? `Ti ${cfg.Ti}` : null, cfg.Td != null ? `Td ${cfg.Td}` : null].filter(Boolean).join(' ');
    return `${sel}${pid ? ` · ${pid}` : ''}${tuned}`;
  };
  const navRow = (icon, color, title, sub, val, onclick) => {
    const subEl = sub != null ? el('span', { class: 's' }, sub) : null;
    const valEl = val != null ? el('span', { class: 'v' }, val) : null;
    const btn = el('button', { class: 'row', type: 'button', onclick },
      el('span', { class: 'tile', style: tileStyle(color) }, lucide(icon)),
      el('span', { class: 'body' }, el('span', { class: 't' }, title), subEl),
      valEl,
      lucide('chevron-right', 'ic chev'));
    return { btn, subEl, valEl };
  };

  let refreshRows = () => {};
  const openSub = (title, content) => pushScreen(() => content, { title, back: 'Hold Mode' }).then(() => refreshRows());

  const ctlRow = navRow('sliders-horizontal', '#ff8a1f', 'Controller', summarise(), null,
    () => openSub('Controller', el('div', {}, noteInto, ctl)));
  const offStatus = onStatus(() => { if (ctlRow.subEl) ctlRow.subEl.textContent = summarise(); });

  const tuneSub = anchors
    ? `${anchors} temp${anchors === 1 ? '' : 's'} measured${deep > 1 ? ` · ${deep} runs` : ''}`
    : 'Not measured yet';
  const tuneRow = navRow('activity', '#0a84ff', 'Auto Tuning', tuneSub, null,
    () => openSub('Auto Tuning', tuningInto));

  const learnRow = navRow('brain', '#bf5af2', 'Learning', 'Feed-forward & observations',
    PF.settings?.learning?.enabled === false ? 'Off' : 'On',
    () => openSub('Learning', el('div', {}, pageCard({ title: '', sections: [{ id: 'learning', title: '', fields: learningFields }] }, { onSaved: refreshRows }), learningInto)));

  const feedRow = navRow('timer', '#ff9f0a', 'Feed', `${cyc.HoldCycleTime ?? '—'} s · ${cyc.u_min ?? '—'}–${cyc.u_max ?? '—'} duty`, null,
    () => openSub('Feed', pageCard({ title: '', sections: [{ id: 'cycle_data', title: '', fields: holdCycleFields }] }, { onSaved: refreshRows })));

  const lidRow = navRow('door-open', '#30d158', 'Lid Detection',
    cyc.LidOpenDetectEnabled ? `12°F / 15s drop · +${cyc.LidOpenResumeRise ?? 10}° rise` : 'Disabled',
    cyc.LidOpenDetectEnabled ? 'On' : 'Off',
    () => openSub('Lid Detection', pageCard({ title: '', sections: [{ id: 'cycle_data', title: '', fields: lidFields }] }, { onSaved: refreshRows })));

  const weatherRow = navRow('cloud-sun', '#64d2ff', 'Weather',
    PF.settings?.weather?.enabled ? (PF.settings.weather.postal_code || 'Local outdoor ambient') : 'Disabled',
    PF.settings?.weather?.enabled ? 'On' : 'Off',
    () => openSub('Weather', pageCard({ title: '', sections: [{ id: 'weather', title: '', fields: weatherFields }] }, { onSaved: refreshRows })));

  refreshRows = () => {
    const c = PF.settings?.cycle_data || {};
    const l = PF.settings?.learning || {};
    const w = PF.settings?.weather || {};
    if (ctlRow.subEl) ctlRow.subEl.textContent = summarise();
    if (learnRow.valEl) learnRow.valEl.textContent = l.enabled === false ? 'Off' : 'On';
    if (feedRow.subEl) feedRow.subEl.textContent = `${c.HoldCycleTime ?? '—'} s · ${c.u_min ?? '—'}–${c.u_max ?? '—'} duty`;
    if (lidRow.subEl) lidRow.subEl.textContent = c.LidOpenDetectEnabled ? `12°F / 15s drop · +${c.LidOpenResumeRise ?? 10}° rise` : 'Disabled';
    if (lidRow.valEl) lidRow.valEl.textContent = c.LidOpenDetectEnabled ? 'On' : 'Off';
    if (weatherRow.subEl) weatherRow.subEl.textContent = w.enabled ? (w.postal_code || 'Local outdoor ambient') : 'Disabled';
    if (weatherRow.valEl) weatherRow.valEl.textContent = w.enabled ? 'On' : 'Off';
  };

  view.append(
    el('section', { class: 'ios-group' }, el('h2', {}, 'Control & Tuning'), el('div', { class: 'ios-list' }, ctlRow.btn, tuneRow.btn, learnRow.btn)),
    el('section', { class: 'ios-group' }, el('h2', {}, 'Feed & Environment'), el('div', { class: 'ios-list' }, feedRow.btn, lidRow.btn, weatherRow.btn)));

  const stop = renderLearning(view, { note: noteInto, tuning: tuningInto, learning: learningInto });
  return () => { offStatus(); stop?.(); };
}
/* Pellets & Hopper: two subjects, each whole.
 *
 * The hopper is a sensor and a scale -- what it reads now, the two buttons that teach it the ends
 * of that scale, and the numbers those produce. The pellets are a brand, how much of them has been
 * burned, and the list to choose from. The level used to be printed inside the loaded-pellets card
 * with the calibration buttons under it, which put a control for the sensor inside a card about
 * which wood is in the grill. */
const hopperFields = [
  /* The low-pellet warning is a conditional notification like everything else, so it is set up
     where the others are rather than having a second switch here that disagrees with it. */
  { type: 'note', help: 'Levels, triggers, and actions live in Notifications \u2192 Automations.' },
  I('empty', 'Empty reading (cm)', 'Sensor to the bottom of the hopper', { min: 1 }),
  I('full', 'Full reading (cm)', 'Sensor to a full load', { min: 0 }),
];
function pelletsPage(view) {
  const hopper = el('div', { class: 'card' });
  const fields = pageCard({ sections: [{ id: 'pelletlevel', title: '', fields: hopperFields }] });
  /* How much the auger moves is what turns its run time into grams: the prime amounts and the
     "used since loading" figure below are both this number at work, so it is set beside them. */
  const auger = pageCard({ sections: [{ id: 'globals', title: 'Auger', fields: [
    N('augerrate', 'Feed rate (g/s)', 'Pellets per second of auger run. Sets prime amounts and the usage estimate', { step: 0.01, min: 0.01 }),
  ] }] });
  view.append(el('h2', {}, 'Hopper'), hopper, fields, auger);
  /* Measuring an end of the scale writes the same setting the boxes below hold, so those boxes are
     redrawn from what was stored. Two places showing one number, disagreeing, is the whole reason
     anyone stops trusting a screen. */
  return renderPellets(view, { hopper, onCalibrated: async () => {
    try { PF.settings = await api('/settings'); fields.rerender(); } catch { /* the boxes redraw on the next visit */ }
  } });
}

// Wi-Fi & hotspot: live connection and networks, then the hotspot settings
function networkPage(view) {
  // the hotspot's live state, its settings and its start/stop button belong together
  const hotspotExtra = pageCard({ sections: [{ id: 'network', title: '', fields: [
    X('hotspot_ssid', 'Hotspot name', 'Blank = PiFire-XXXX from the Wi-Fi address'),
    { path: 'hotspot_password', label: 'Hotspot password', help: 'At least 8 characters', type: 'text' },
    I('setup_timeout_s', 'Start hotspot after (s)', 'If no network connects within this time after boot', { min: 10, max: 600 }),
    B('force_setup', 'Start hotspot on next boot', 'One-shot: cleared automatically'),
  ] }] });
  return renderNetwork(view, { hotspotExtra });
}

export function renderSettings(view, rest) {
  if (!PF.settings) { view.append(el('div', { class: 'card muted' }, 'Loading…')); return; }
  const dc = !!PF.settings.platform?.dc_fan;
  const pages = PAGES.filter((p) => !p.dc || dc);
  /* pages that were folded into another keep their routes: a link or a habit still lands somewhere */
  const ALIAS = { lid: 'controller', misc: 'targets', keepwarm: 'targets', coldstart: 'startup', powerloss: 'recovery' };
  const page = ALIAS[rest?.[0]] || rest?.[0];
  if (page) {
    setBack('#/settings', 'Settings');
    /* Auger & Feed was split: the cycle and the duty limits only ever affected Hold, and the smoke
       timings only ever affected Smoke. The old address still works rather than dead-ending. */
    const MOVED = { auger: 'controller', push: 'services', integrations: 'services' };
    if (page === 'probes') { location.replace('#/probes'); return; }   // Probes is its own tab
    if (page === 'updates' && rest[1] === 'console') { setBack('#/settings/updates', 'Updates'); return import('./updates.js').then((m) => m.renderConsole(view)); }
    if (MOVED[page]) { location.replace(`#/settings/${MOVED[page]}`); return; }
    const pg = pages.find((x) => x.key === page);
    if (!pg) { view.append(el('div', { class: 'card muted' }, 'Page not found')); return; }
    if (pg.custom) return Promise.resolve(pg.custom(view)).catch((e) => { toast(e.message, true); });
    // pages made of settings fields, optionally with live content before (updates) or after (pellets)
    const parts = [];
    if (pg.before) { const slot = el('div'); view.append(slot); parts.push(Promise.resolve(pg.before(slot))); }
    view.append(pageCard(pg));
    if (pg.after) parts.push(Promise.resolve(pg.after(view)));
    return Promise.all(parts).then((ts) => () => ts.forEach((t) => typeof t === 'function' && t())).catch((e) => { toast(e.message, true); });
  }
  // index: iOS-style grouped lists, one row per page (2-column dashboard grid on tablet/desktop)
  const grid = el('div', { class: 'settings-grid' });
  for (const sec of SECTIONS) {
    /* Cooking reads in the order a cook happens rather than the order the pages were written:
       light it, hold it or smoke it, the things that happen during, and what is left afterwards.
       Anything not named here follows, so a new page appears rather than disappearing. */
    const order = ORDER[sec] || [];
    const rank = (p) => { const i = order.indexOf(p.key); return i < 0 ? order.length : i; };
    const rows = pages.filter((p) => p.section === sec).sort((a, b) => rank(a) - rank(b))
      .map((p) => ({ href: `#/settings/${p.key}`, icon: p.icon, brand: p.brand, color: p.color, title: p.title, sub: p.sub }));
    for (const l of LINKS[sec] || []) rows.push(l);
    if (rows.length) grid.append(listGroup(sec, rows));
  }
  view.append(grid);
}

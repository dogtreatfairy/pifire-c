import { PF, el, api, cmd, patchSettings, toast, onStatus, confirmDialog, setBack, dialog, fmtTime, degUnit, listGroup, fold, actionBtn, toggleRow, pushScreen } from '../app.js';
import { icon as lucide, tileStyle } from '../icons.js';
import { fieldInput, readField } from './settings.js';
import { renderNetwork } from './network.js';
import { renderPellets } from './pellets.js';
import { renderLearning } from './learning.js';

// More = things you do and things you look at. Everything you configure lives under Settings; the
// old More routes for those pages redirect so bookmarks and links keep working.
const go = (h) => () => { location.hash = h; };
const subpages = { events, logs, system, manual, about,
  hardware: go('#/settings/hardware'), network: go('#/settings/network'), remote: go('#/settings/remote'), learning: go('#/settings/controller'), pellets: go('#/settings/pellets'), probes: go('#/settings/probes') };

export function renderMore(view, rest) {
  const page = rest[0];
  if (page && subpages[page]) {
    if (['hardware', 'network', 'remote', 'learning', 'pellets', 'probes'].includes(page)) return subpages[page]();
    setBack('#/settings', 'Settings');
    return subpages[page](view, rest.slice(1));
  }
  /* There is no More any more: its pages are the Diagnostics group at the foot of Settings. The
     address still resolves so a bookmark or an old link lands somewhere. */
  location.replace('#/settings');
}

function events(view) {
  const list = el('div', { class: 'list' });
  view.append(el('h2', {}, 'Events'), el('div', { class: 'card' }, list));
  api('/events?limit=200').then((evs) => {
    list.innerHTML = '';
    for (const e of evs) list.append(el('div', { class: 'item' }, el('div', {}, el('div', { class: e.level >= 3 ? 'lvl-error' : e.level === 2 ? 'lvl-warn' : '' }, e.message), el('div', { class: 'meta' }, `${e.code} · ${new Date(e.ts * 1000).toLocaleString()}`))));
    if (!evs.length) list.append(el('div', { class: 'muted' }, 'No Events'));
  });
}

function logs(view) {
  const box = el('div', { class: 'mono card' });
  /* The switch for what the log holds is on the log. It takes effect at once, both ways. */
  const debug = el('div', { class: 'card' }, toggleRow('Debug logging', !!PF.settings?.globals?.debug_mode,
    async (on) => { try { await patchSettings('globals', { debug_mode: on }); toast(on ? 'Debug Logging On' : 'Debug Logging Off'); } catch (e) { toast(e.message, true); } },
    'Every control decision and probe read. Leave off unless chasing a fault'));
  view.append(el('h2', {}, 'Log'), debug, box);
  const load = () => api('/logs?limit=300').then((lines) => { box.innerHTML = ''; for (const l of lines) box.append(el('div', { class: `log-line lvl-${l.level}` }, `${fmtTime(l.ts)} ${l.msg}`)); box.scrollTop = box.scrollHeight; });
  load();
  const t = setInterval(load, 5000);
  return () => clearInterval(t);
}

function system(view) {
  const kv = el('div', { class: 'kv' });
  view.append(el('h2', {}, 'System'), el('div', { class: 'card' }, kv));
  const load = async () => {
    const s = await api('/system');
    kv.innerHTML = '';
    const rows = [['Version', s.version], ['Hostname', s.hostname], ['Uptime', `${Math.floor(s.uptime_s / 3600)}h ${Math.floor((s.uptime_s % 3600) / 60)}m`],
      ['CPU Temperature', s.cpu_temp_c > 0 ? `${s.cpu_temp_c.toFixed(1)} °C` : '—'], ['Load', s.load1?.toFixed(2)], ['Free Memory', `${(s.mem_available / 1048576).toFixed(0)} MB of ${(s.mem_total / 1048576).toFixed(0)} MB`],
      ['Wi-Fi Quality', s.wifi_quality_pct >= 0 ? `${s.wifi_quality_pct.toFixed(0)}%` : '—'], ['Throttled', s.throttled == null ? '—' : s.throttled ? 'YES' : 'no'], ['Under-voltage', s.under_voltage == null ? '—' : s.under_voltage ? 'YES' : 'no']];
    for (const i of s.interfaces || []) rows.push([i.name, `${i.ip}${i.mac ? ' · ' + i.mac : ''}`]);
    for (const [k, v] of rows) kv.append(el('div', {}, k), el('div', {}, v ?? '—'));
  };
  load();

  view.append(el('div', { class: 'btnrow' },
    el('button', { class: 'btn', onclick: async () => { if (await confirmDialog('Reboot?', 'Stop the grill first.', 'Reboot')) api('/admin/reboot', { body: {} }).then(() => toast('Rebooting…')).catch((e) => toast(e.message, true)); } }, 'Reboot'),
    el('button', { class: 'btn danger', onclick: async () => { if (await confirmDialog('Power Off?', 'Stop the grill first.', 'Power Off', true)) api('/admin/poweroff', { body: {} }).then(() => toast('Powering off…')).catch((e) => toast(e.message, true)); } }, 'Power Off')));
  const t = setInterval(load, 10000);
  return () => clearInterval(t);
}

function manual(view) {
  const card = el('div', { class: 'card' });
  view.append(el('h2', {}, 'Manual Outputs'), el('div', { class: 'card help' }, 'Manual mode, or while cooking if allowed in Safety \u2192 Output Limits. The auger cap applies.'), card);
  const update = (s) => {
    if (!s) return;
    card.innerHTML = '';
    const manual = s.mode === 'Manual', allowed = manual || PF.settings?.safety?.allow_manual_changes;
    if (!manual) card.append(el('button', { class: 'btn block', onclick: () => cmd({ cmd: 'mode', mode: 'Manual' }), disabled: !(s.mode === 'Stop' || s.mode === 'Monitor') }, 'Enter Manual Mode (from Stop)'));
    for (const o of ['power', 'fan', 'auger', 'igniter']) {
      const on = s.outputs[o];
      card.append(el('div', { class: 'toggle' }, el('div', {}, o[0].toUpperCase() + o.slice(1)),
        el('label', { class: 'switch' }, el('input', { type: 'checkbox', checked: on, disabled: !allowed, onchange: (e) => cmd({ cmd: 'manual', output: o, on: e.target.checked }) }), el('span'))));
    }
    if (PF.settings?.platform?.dc_fan) {
      const r = el('input', { type: 'range', min: 0, max: 100, value: s.outputs.fan_pct, disabled: !allowed, onchange: (e) => cmd({ cmd: 'manual', output: 'pwm', pct: Number(e.target.value) }) });
      card.append(el('div', { class: 'field' }, el('label', {}, `Fan speed ${s.outputs.fan_pct}%`), r));
    }
    if (manual) card.append(el('button', { class: 'btn danger block', onclick: () => cmd({ cmd: 'stop' }) }, 'Stop (All Off)'));
  };
  update(PF.status);
  return onStatus(update);
}

function network(view) {
  return renderNetwork(view);
}

// ---- remote access through Tailscale ----
export function remote(view) {
  const card = el('div', { class: 'card' });
  view.append(el('h2', {}, 'Tailscale'), card);
  let pollT = null;
  const act = async (verb, msg) => { try { await api(`/network/tailscale/${verb}`, { body: {} }); toast(msg); setTimeout(load, 1500); } catch (e) { toast(e.message, true); } };
  const load = async () => {
    let t;
    try { t = await api('/network/tailscale'); } catch (e) { card.innerHTML = ''; card.append(el('div', { class: 'muted' }, e.message)); return; }
    card.innerHTML = '';
    const intro = el('p', { class: 'help' }, 'Private network, reachable anywhere. No port forwarding. Phone and grill sign in to the same Tailscale account.');
    card.append(intro);
    const kv = el('div', { class: 'kv' });
    const running = t.state === 'Running';
    const url = t.dns_name ? `${t.https ? 'https' : 'http'}://${t.dns_name}${!t.https && t.port !== 80 ? ':' + t.port : ''}/` : '';
    const rows = [['Tailscale', !t.installed ? 'not installed' : `${t.version || 'installed'}`], ['Status', t.state === 'Running' ? (t.online ? 'connected' : 'connected (offline)') : t.state === 'NeedsLogin' ? 'awaiting sign-in' : t.state]];
    if (running) { rows.push(['Address', el('a', { href: url, target: '_blank' }, url)]); if (t.ips?.length) rows.push(['Tailnet IP', t.ips.join(', ')]); rows.push(['HTTPS', t.https ? 'on (tailscale serve, valid certificate)' : 'off']); }
    for (const [k, v] of rows) kv.append(el('div', {}, k), el('div', {}, v));
    card.append(kv);
    if (t.busy) card.append(el('p', { class: 'muted' }, `Working: ${t.last_action}…`));
    else if (t.last_action && t.last_ok === false) {
      const out = (t.last_output || '').trim();
      const link = out.match(/https?:\/\/\S+/)?.[0];
      const why = t.last_action === 'serve' && /not enabled/i.test(out) ? 'Enable HTTPS certificates for the tailnet (admin console → DNS), then retry Enable HTTPS.' : `${t.last_action} failed: ${out.split('\n').filter(Boolean).join(' · ') || 'see daemon log'}`;
      card.append(el('div', { class: 'card tight', style: 'margin:10px 0;border-color:var(--warn)' }, el('div', { class: 'help' }, why), link ? el('a', { class: 'btn sm', href: link, target: '_blank', style: 'margin-top:8px' }, 'Open Tailscale') : null));
    }
    const row = el('div', { class: 'btnrow', style: 'margin-top:10px' });
    if (t.state === 'Simulator') card.append(el('p', { class: 'muted' }, 'Not available in the simulator.'));
    else if (!t.installed) row.append(el('button', { class: 'btn primary', disabled: t.busy, onclick: async () => { if (await confirmDialog('Install Tailscale?', 'Adds the Tailscale package repository and installs it (~1 min).', 'Install')) act('install', 'Installing…'); } }, 'Install Tailscale'));
    else if (!running) {
      const hn = el('input', { type: 'text', value: t.hostname || 'pifire', style: 'max-width:160px' });
      card.append(el('div', { class: 'field inline' }, el('div', {}, el('label', {}, 'Machine Name'), el('div', { class: 'help' }, '<name>.<tailnet>.ts.net')), hn));
      if (t.auth_url) card.append(el('p', {}, el('a', { class: 'btn primary block', href: t.auth_url, target: '_blank' }, 'Sign In to Tailscale'), el('div', { class: 'help muted', style: 'margin-top:6px' }, 'Approve the machine in Tailscale, then return.')));
      row.append(el('button', { class: 'btn primary', disabled: t.busy, onclick: async () => { try { await patchSettings('network', { tailscale_hostname: hn.value.trim() || 'pifire' }); } catch (e) { toast(e.message, true); return; } act('up', 'Connecting… awaiting sign-in link'); } }, t.auth_url ? 'Restart Sign-In' : 'Connect'));
    } else {
      row.append(el('button', { class: 'btn', disabled: t.busy, onclick: () => act(t.https ? 'unserve' : 'serve', t.https ? 'Turning HTTPS off…' : 'Publishing over HTTPS…') }, t.https ? 'Disable HTTPS' : 'Enable HTTPS'),
        el('button', { class: 'btn ghost', disabled: t.busy, onclick: async () => { if (await confirmDialog('Disconnect?', 'Grill leaves the tailnet until reconnected.', 'Disconnect', true)) act('down', 'Disconnected'); } }, 'Disconnect'));
      card.append(el('p', { class: 'help' }, `Add to Home Screen from ${url}. Works on any network while Tailscale is signed in.`));
    }
    card.append(row);
    if (t.busy || t.state === 'NeedsLogin' || (t.installed && !running)) { clearTimeout(pollT); pollT = setTimeout(load, 3000); }
  };
  load();
  return () => clearTimeout(pollT);
}

// ---- remote access through a Cloudflare Tunnel ----
/* The tunnel, its public hostname and the Access policy in front of it are made in the Cloudflare
   dashboard; the grill runs the connector and checks the Access token on every request that comes
   through it. Until the team and audience tag are here, the tunnel is up but lets nothing in. */
export function cloudflare(view) {
  const card = el('div', { class: 'card' });
  view.append(el('h2', {}, 'Cloudflare'), card);
  let pollT = null;
  const act = async (verb, msg, body = {}) => { try { await api(`/network/cloudflare/${verb}`, { body }); toast(msg); setTimeout(load, 1500); } catch (e) { toast(e.message, true); } };
  const load = async () => {
    let t;
    try { t = await api('/network/cloudflare'); } catch (e) { card.innerHTML = ''; card.append(el('div', { class: 'muted' }, e.message)); return; }
    card.innerHTML = '';
    card.append(el('p', { class: 'help' }, 'Your own domain, reachable anywhere. No port forwarding and no app on the phone. Cloudflare Access signs you in, and the grill checks every request itself.'));
    const url = t.hostname ? `https://${t.hostname}/` : '';
    const access = t.team && t.aud;
    const state = { Connected: `connected (${t.connections} link${t.connections === 1 ? '' : 's'})`, Connecting: 'connecting…', Stopped: 'stopped', NoToken: 'no tunnel token', NotInstalled: 'not installed' }[t.state] || t.state;
    const rows = [['cloudflared', !t.installed ? 'not installed' : t.version || 'installed'], ['Status', state],
      ['Access', !t.verify ? 'this build cannot verify (no libcrypto)' : access ? `${t.team}.cloudflareaccess.com` : 'not set up (tunnel requests refused)']];
    if (url) rows.push(['Address', el('a', { href: url, target: '_blank' }, url)]);
    const kv = el('div', { class: 'kv' });
    for (const [k, v] of rows) kv.append(el('div', {}, k), el('div', {}, v));
    card.append(kv);
    if (t.busy) card.append(el('p', { class: 'muted' }, `Working: ${t.last_action}…`));
    else if (t.last_action && t.last_ok === false) {
      const out = (t.last_output || '').trim();
      card.append(el('div', { class: 'card tight', style: 'margin:10px 0;border-color:var(--warn)' }, el('div', { class: 'help' }, `${t.last_action} failed: ${out.split('\n').filter(Boolean).join(' · ') || 'see daemon log'}`)));
    }
    if (t.state === 'Simulator') { card.append(el('p', { class: 'muted' }, 'Not available in the simulator.')); return; }
    const row = el('div', { class: 'btnrow', style: 'margin-top:10px' });
    card.append(row);
    if (!t.installed) {
      row.append(actionBtn('download', 'Install cloudflared', { class: 'primary', disabled: t.busy, onclick: async () => { if (await confirmDialog('Install cloudflared?', 'Adds the Cloudflare package repository and installs the tunnel connector (~1 min).', 'Install')) act('install', 'Installing…'); } }));
    } else {
      /* Access first: a tunnel without it is refused request by request, so it is the step that
         decides whether the rest is any use. Set it from the local network -- through the tunnel
         nothing gets in until it is set. */
      const team = el('input', { type: 'text', value: t.team || '', placeholder: 'myteam', autocapitalize: 'off', spellcheck: false });
      const aud = el('input', { type: 'text', value: t.aud || '', placeholder: '64 hex characters', autocapitalize: 'off', spellcheck: false });
      card.append(el('h3', { style: 'margin-top:14px' }, 'Access'),
        el('div', { class: 'field' }, el('label', {}, 'Team Name'), el('div', { class: 'help' }, '<team>.cloudflareaccess.com (Zero Trust → Settings)'), team),
        el('div', { class: 'field' }, el('label', {}, 'Application Audience (AUD) Tag'), el('div', { class: 'help' }, 'Zero Trust → Access → Applications → your app'), aud),
        el('div', { class: 'form-actions' }, actionBtn('save', 'Save', { onclick: async () => {
          try { await patchSettings('network', { cloudflare_team: team.value.trim(), cloudflare_aud: aud.value.trim() }); toast('Saved'); load(); } catch (e) { toast(e.message, true); }
        } })));
      card.append(el('h3', { style: 'margin-top:14px' }, 'Tunnel'));
      const tunnel = el('div', { class: 'btnrow' });
      if (!t.active) {
        const tok = el('input', { type: 'password', autocomplete: 'off', placeholder: t.token ? 'stored; paste to replace' : 'eyJ…' });
        card.append(el('div', { class: 'field' }, el('label', {}, 'Tunnel Token'), el('div', { class: 'help' }, 'Networks → Tunnels → your tunnel. The token or the whole install command'), tok));
        /* dismissive on the left, the commit on the right */
        if (t.token) tunnel.append(actionBtn('delete', 'Forget Token', { disabled: t.busy, onclick: async () => { if (await confirmDialog('Forget the tunnel token?', 'The connector stops and the token is deleted from the grill.', 'Forget', true)) act('forget', 'Forgotten'); } }));
        tunnel.append(actionBtn('start', 'Connect', { class: 'primary', disabled: t.busy, onclick: () => {
          const v = tok.value.trim();
          if (!v && !t.token) { toast('Paste the tunnel token first', true); return; }
          act('start', 'Connecting…', { token: v });
        } }, 'play'));
      } else {
        tunnel.append(actionBtn('stop', 'Disconnect', { disabled: t.busy, onclick: async () => { if (await confirmDialog('Disconnect?', 'The grill is unreachable through Cloudflare until reconnected.', 'Disconnect', true)) act('stop', 'Disconnected'); } }, 'square'));
      }
      card.append(tunnel);
      card.append(el('p', { class: 'help', style: 'margin-top:12px' },
        'In the tunnel, add a public hostname (e.g. grill.example.com) with service HTTP → localhost:', String(t.port || 80),
        '. Then add an Access self-hosted application for that hostname with a policy that allows only you. Add to Home Screen from the https address.'));
    }
    if (t.busy || (t.active && !t.online)) { clearTimeout(pollT); pollT = setTimeout(load, 3000); }
  };
  load();
  return () => clearTimeout(pollT);
}

function about(view) {
  view.append(el('div', { class: 'card' }, el('h3', {}, 'PiFire'), el('p', { class: 'muted' }, 'Pellet grill controller in C for the Pi Zero 2 W and up. MIT. Includes civetweb, cJSON, SQLite, uPlot.')));
}

// ---- hardware wizard: board + pins + probe devices, from the manifest ----
export async function hardware(view) {
  const man = await api('/manifest');
  const plat = structuredClone(PF.settings.platform);
  const map = structuredClone(PF.settings.probe_settings.probe_map);
  const boards = man.modules.grillplatform;
  const boardCard = el('div', { class: 'card' });
  const get = (o, ks) => ks.reduce((a, k) => (a == null ? undefined : a[k]), o);
  const setp = (o, ks, v) => { let a = o; for (const k of ks.slice(0, -1)) a = a[k] ??= {}; a[ks.at(-1)] = v; };

  const renderBoard = () => {
    boardCard.innerHTML = '';
    const cur = boards[plat.current] ? plat.current : 'custom';
    boardCard.append(el('div', { class: 'field' }, el('label', {}, 'Board'), el('select', { onchange: (e) => { plat.current = e.target.value; applyDefaults(); applyBoardProbes(); renderBoard(); } }, Object.entries(boards).map(([id, b]) => el('option', { value: id, selected: id === cur }, b.friendly_name)))),
      el('p', { class: 'help' }, boards[cur].description));
    for (const [key, dep] of Object.entries(boards[cur].settings_dependencies)) {
      if (dep.hidden || key === 'current') continue;
      const path = dep.settings.slice(1); // drop leading "platform"
      const val = get(plat, path);
      boardCard.append(el('div', { class: 'field inline' }, el('div', {}, el('label', {}, dep.friendly_name), el('div', { class: 'help' }, dep.description)),
        el('select', { onchange: (e) => setp(plat, path, coerce(e.target.value)) }, Object.entries(dep.options).map(([v, l]) => el('option', { value: v, selected: String(val ?? 'None') === v || (val === null && v === 'None') }, l)))));
    }
  };
  /* An option's value is always a string by the time it comes back out of the DOM, so a schema
     whose list_values are real booleans has to be put back together here. It must accept the
     lowercase forms HTML produces as well as the capitalised ones the manifest inherited from
     PiFire's Python. */
  const coerce = (v) => (v === 'None' || v === 'null' ? null
    : /^true$/i.test(v) ? true : /^false$/i.test(v) ? false
    : /^-?\d+$/.test(v) ? Number(v) : v);
  const applyDefaults = () => {
    const b = boards[plat.current];
    for (const dep of Object.values(b.settings_dependencies)) {
      const path = dep.settings.slice(1);
      const opts = Object.keys(dep.options);
      const cur = get(plat, path);
      if (dep.hidden || !opts.includes(String(cur ?? 'None'))) setp(plat, path, coerce(opts[0]));
    }
  };

  // each PCB ships with a known ADC + probe wiring; adopt it when the board changes
  const applyBoardProbes = () => {
    const b = man.boards?.[plat.current];
    if (!b?.probe_map) return;
    map.probe_devices = structuredClone(b.probe_map.probe_devices);
    map.probe_info = structuredClone(b.probe_map.probe_info);
    toast(`Default probe map for ${b.name} applied (edit under Settings → Probes)`);
  };

  // display and hopper sensor modules, each with the config fields its manifest entry declares
  const mods = structuredClone(PF.settings.modules || {});
  const dispCfg = structuredClone(PF.settings.display || {});
  const distCfg = structuredClone(PF.settings.distance || {});
  const moduleCard = (title, modules, key, cfg) => {
    const card = el('div', { class: 'card' });
    const render = () => {
      card.innerHTML = '';
      const cur = modules[mods[key]] ? mods[key] : 'none';
      card.append(el('div', { class: 'field' }, el('label', {}, title), el('select', { onchange: (e) => { mods[key] = e.target.value; render(); } }, Object.entries(modules).map(([id, m]) => el('option', { value: id, selected: id === cur }, m.friendly_name)))),
        el('p', { class: 'help' }, modules[cur].description || ''));
      for (const c of modules[cur].config || []) {
        if (c.hidden) continue;
        const v = cfg[c.label] ?? c.default;
        const input = c.type === 'list'
          /* String(lv), because el() treats an attribute value of false as "leave it out" and true
             as "present but empty" -- right for `disabled`, wrong for `value`, where the boolean is
             the data. Swapping the panel to BGR stored an empty string and could never take. */
          ? el('select', { onchange: (e) => (cfg[c.label] = coerce(e.target.value)) }, c.list_values.map((lv, k) => el('option', { value: String(lv), selected: String(v) === String(lv) }, c.list_labels?.[k] ?? String(lv))))
          : el('input', { type: 'text', inputmode: 'decimal', value: v ?? '', onchange: (e) => (cfg[c.label] = c.type === 'int' || c.type === 'float' ? Number(e.target.value) : e.target.value) });
        card.append(el('div', { class: 'field inline' }, el('div', {}, el('label', {}, c.friendly_name), el('div', { class: 'help' }, c.description)), input));
      }
    };
    render();
    return card;
  };
  const displayCard = moduleCard('Display', man.modules.display, 'display', dispCfg);
  const distCard = moduleCard('Hopper Level Sensor', man.modules.distance, 'dist', distCfg);

  /* Probe hardware is hardware. It lived on the Probes page, which is about the probes themselves --
     what each one is called, what it is for, which profile converts it -- while this is the ADC,
     RTD and thermocouple boards they are wired to, chosen once when the grill is built. */
  const pmods = man.modules.probes;
  const moduleOf = (d) => pmods[d.module] || Object.values(pmods).find((m) => m.filename === d.module);
  const wirelessMod = (m) => !!m?.device_specific?.config?.some((c) => c.type === 'bt_address');
  const probeCard = el('div', {});
  const renderProbeHw = () => {
    probeCard.innerHTML = '';
    map.probe_devices.forEach((d, i) => {
      const m = moduleOf(d);
      const fields = [];
      for (const c of m?.device_specific?.config || []) {
        if (c.hidden) continue;
        const v = d.config?.[c.label] ?? c.default;
        const input = c.type === 'list'
          ? el('select', { onchange: (e) => ((d.config ??= {})[c.label] = e.target.value) }, c.list_values.map((lv, k) => el('option', { value: String(lv), selected: String(v) === String(lv) }, c.list_labels?.[k] ?? String(lv))))
          : el('input', { type: 'text', inputmode: c.type === 'bt_address' ? 'text' : 'decimal', value: v ?? '', onchange: (e) => ((d.config ??= {})[c.label] = c.type === 'int' || c.type === 'float' ? Number(e.target.value) : e.target.value.trim()) });
        fields.push(el('div', { class: 'field inline' }, el('div', {}, el('label', {}, c.friendly_name), c.description ? el('div', { class: 'help' }, c.description) : null), input));
      }
      const n = map.probe_info.filter((p) => p.device === d.device).length;
      fields.push(el('div', { class: 'form-actions' },
        actionBtn('delete', 'Remove', { onclick: async () => {
          if (!await confirmDialog('Remove Device?', `${d.device} and its ${n} probe${n === 1 ? '' : 's'}`, 'Remove', true)) return;
          map.probe_devices.splice(i, 1);
          map.probe_info = map.probe_info.filter((p) => p.device !== d.device);
          renderProbeHw();
        } })));
      probeCard.append(fold(d.device, `${m?.friendly_name || d.module} · ${n} probe${n === 1 ? '' : 's'}`, fields,
        wirelessMod(m) ? 'bluetooth' : 'cpu', wirelessMod(m) ? '#0a84ff' : '#64d2ff'));
    });
    const wired = Object.entries(pmods).filter(([, m]) => !wirelessMod(m));
    const sel = el('select', {}, wired.map(([id, m]) => el('option', { value: id }, m.friendly_name)));
    probeCard.append(el('div', { class: 'field inline' }, el('div', {}, el('label', {}, 'Add Device')), sel),
      el('div', { class: 'form-actions' }, actionBtn('add', 'Add', { onclick: () => {
        const id = sel.value, m = pmods[id];
        const cfg = {}; for (const c of m.device_specific?.config || []) cfg[c.label] = c.default;
        map.probe_devices.push({ device: `${id.toUpperCase()}_${map.probe_devices.length + 1}`, module: m.filename, ports: m.device_specific?.ports || [], config: cfg });
        renderProbeHw();
      } })));
  };
  renderProbeHw();

  renderBoard();
  /* A section says what it is SET TO, not what it is about -- the way a settings row reads
     "Language  English". "Panel, rotation, theme" describes a category nobody needed describing;
     what you want off a closed row is which board this grill is, which panel is fitted, whether a
     hopper sensor is there at all. */
  const nameOf = (mods_, key) => mods_[mods[key]]?.friendly_name || 'None';
  const nDev = map.probe_devices.length;
  const hwRow = (icon, color, title, val, content) => el('button', {
    class: 'row', type: 'button',
    onclick: () => pushScreen(() => el('div', { class: 'card' }, content), { title, back: 'Hardware' }),
  },
    el('span', { class: 'tile', style: tileStyle(color) }, lucide(icon)),
    el('span', { class: 'body' }, el('span', { class: 't' }, title)),
    el('span', { class: 'v' }, val),
    lucide('chevron-right', 'ic chev'));
  view.append(
    el('section', { class: 'ios-group' },
      el('h2', {}, 'Hardware Modules'),
      el('div', { class: 'ios-list' },
        hwRow('cpu', '#64d2ff', 'Board', boards[boards[plat.current] ? plat.current : 'custom'].friendly_name, boardCard),
        hwRow('monitor', '#5e5ce6', 'Display', nameOf(man.modules.display, 'display'), displayCard),
        hwRow('ruler', '#ac8e68', 'Hopper Sensor', nameOf(man.modules.distance, 'dist'), distCard),
        hwRow('thermometer', '#ff453a', 'Probe Hardware', `${nDev} device${nDev === 1 ? '' : 's'}`, probeCard))),
    el('div', { class: 'form-actions' }, actionBtn('save', 'Save Hardware', { onclick: async () => {
      try {
        plat.system_type = plat.system_type || 'rpi';
        await patchSettings('platform', plat);
        await patchSettings('probe_settings', { probe_map: { probe_devices: map.probe_devices, probe_info: map.probe_info } });
        await patchSettings('modules', { display: mods.display || 'none', dist: mods.dist || 'none' });
        await patchSettings('display', dispCfg);
        await patchSettings('distance', distCfg);
        if (PF.status?.sim) { toast('Saved'); return; }
        // write the boot configuration (relay pulls, PWM overlay, I2C/SPI/1-Wire) for this board
        let boot;
        try { boot = await api('/admin/boardcfg', { body: {} }); } catch (e) { toast(`Saved, but boot config failed: ${e.message}`, true); return; }
        if (boot.reboot && await confirmDialog('Reboot Now?', 'Boot configuration changed. Reboot required.', 'Reboot')) {
          await api('/admin/reboot', { body: {} }); toast('Rebooting…');
        } else toast(boot.reboot ? 'Saved · Reboot to apply boot configuration' : 'Saved');
      } catch (e) { toast(e.message, true); }
    } })));
}

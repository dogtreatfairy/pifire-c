import { PF, el, api, onStatus, fmtTemp, fmtTime, degUnit, segmented, toast, confirmDialog, actionBtn, iconBtn, itemRow, pushScreen } from '../app.js';
import { openProbe } from './cook.js';
import { fmtEta } from './probes.js';
import { icon as lucide } from '../icons.js';

const COLORS = ['#FF7A00', '#38BDF8', '#30D158', '#F43F5E', '#A855F7', '#FFB800', '#2DD4BF'];

function cookUnits(file) {
  const from = file.history_units || 'C', to = PF.units === 'C' ? 'C' : 'F';
  const h = file.history;
  if (!h || from === to) return;
  const conv = to === 'F' ? (v) => v * 9 / 5 + 32 : (v) => (v - 32) * 5 / 9;
  const each = (arr, positive) => { if (Array.isArray(arr)) for (let i = 0; i < arr.length; i++) if (typeof arr[i] === 'number' && (!positive || arr[i] > 0)) arr[i] = conv(arr[i]); };
  each(h.setpoint, true);
  for (const pr of h.probes || []) { each(pr.temp, false); each(pr.target, true); }
  file.history_units = to;
}

/* Estimate ETA in seconds for a food probe: prefer the daemon's own eta_s,
   fall back to linear slope over the last ~10 minutes of history if rising. */
function estimateEta(p, h) {
  if (!p || !p.valid || !(p.target > 0) || p.temp >= p.target) return 0;
  if (p.eta_s > 0) return p.eta_s;
  const t = h?.t || [];
  const arr = h?.probes?.[p.label]?.temp || [];
  if (t.length < 4 || arr.length < 4) return 0;
  const lastIdx = t.length - 1;
  const cutoff = t[lastIdx] - 600;
  let firstIdx = lastIdx;
  while (firstIdx > 0 && t[firstIdx] > cutoff) firstIdx--;
  let v0 = null, t0 = null, v1 = null, t1 = null;
  for (let i = firstIdx; i <= lastIdx; i++) {
    if (arr[i] != null) { if (v0 == null) { v0 = arr[i]; t0 = t[i]; } v1 = arr[i]; t1 = t[i]; }
  }
  if (v0 == null || v1 == null || t1 <= t0 + 30) return 0;
  const rate = (v1 - v0) / (t1 - t0); // deg per sec
  if (rate <= 0.002) return 0;
  const eta = (p.target - p.temp) / rate;
  return eta > 0 && eta < 24 * 3600 ? Math.round(eta) : 0;
}

export function renderHistory(view) {
  let minutes = 15; try { minutes = Number(localStorage.getItem('pf.hist.minutes') || 15); } catch {}
  let live = true, showPred = true, plot = null, timer = null, lastHistory = null;
  let viewing = null;
  let cookFiles = [];

  const toolbar = el('div', { class: 'cg-hist-toolbar' });
  const filterBar = el('div', { class: 'cg-chart-filters', role: 'group', 'aria-label': 'Tracked probes' });
  const scrubBar = el('div', { class: 'cg-chart-scrub' }, el('span', { class: 'muted' }, 'Tap or drag chart to inspect values'));
  const chartWrap = el('div', { class: 'cg-chart-wrap' });
  const chartCard = el('div', { class: 'cg-chart-card' }, filterBar, scrubBar, chartWrap);
  const hiddenProbes = new Set();
  const natCmp = (a, b) => String(a || '').localeCompare(String(b || ''), undefined, { numeric: true, sensitivity: 'base' });
  const predStrip = el('div', { class: 'cg-pred-strip' });
  const cookFilesBtn = el('button', { class: 'btn', type: 'button' }, lucide('folder', 'ic btn-ic'), el('span', {}, 'Cook Files'));
  const exportLink = el('a', { class: 'btn' }, lucide('download', 'ic btn-ic'), el('span', {}, 'Export'));
  const clearBtn = el('button', { class: 'btn danger', type: 'button' }, lucide('trash-2', 'ic btn-ic'), el('span', {}, 'Clear'));
  const footBar = el('div', { class: 'cg-hist-foot' }, cookFilesBtn, exportLink, clearBtn);

  const page = el('div', { class: 'cg-hist-page' }, toolbar, chartCard, predStrip, footBar);
  view.append(page);

  const drawToolbar = () => {
    toolbar.innerHTML = '';
    if (viewing) {
      toolbar.append(
        el('div', { class: 'row hist-viewing' },
          el('span', { class: 'pill sm' }, 'COOK'),
          el('span', { class: 'hist-name' }, viewing.name)),
        actionBtn('cancel', 'Live', { size: '', onclick: () => { viewing = null; drawToolbar(); load(); } }, 'refresh-cw'));
      exportLink.href = `/api/v1/cookfiles/${viewing.id}/log`;
      exportLink.download = `cooklog_${String(viewing.name).replace(/[^\w.-]+/g, '_')}.json`;
    } else {
      toolbar.append(
        segmented([[15, '15m'], [60, '1h'], [180, '3h'], [720, '12h'], [1440, '24h']], minutes, (v) => {
          minutes = v; viewing = null;
          try { localStorage.setItem('pf.hist.minutes', v); } catch {}
          load();
        }),
        el('button', {
          class: `cg-pill-toggle${showPred ? ' on' : ''}`, type: 'button',
          title: 'Show predicted probe curves',
          onclick: () => { showPred = !showPred; drawToolbar(); if (lastHistory) render(lastHistory); },
        }, el('span', { class: 'dot' }), 'Predict'),
        el('button', {
          class: `cg-pill-toggle${live ? ' on' : ''}`, type: 'button',
          onclick: () => { live = !live; drawToolbar(); if (live) load(); },
        }, el('span', { class: 'dot' }), 'Live'));
      exportLink.href = '/api/v1/cooklog';
      exportLink.download = 'pifire-cooklog.json';
    }
  };
  drawToolbar();

  clearBtn.onclick = async () => {
    if (await confirmDialog('Clear History?', 'Removes all stored temperature samples.', 'Clear', true)) {
      await api('/history/clear', { body: {} });
      load();
    }
  };

  async function refreshCookList() {
    cookFiles = await api('/cookfiles').catch(() => []);
    cookFilesBtn.lastChild.textContent = cookFiles.length ? `Cooks (${cookFiles.length})` : 'Cook Files';
  }
  refreshCookList();

  cookFilesBtn.onclick = () => pushScreen((close) => {
    const listWrap = el('div', { class: 'ios-list' });
    const paint = () => {
      listWrap.innerHTML = '';
      for (const c of cookFiles) {
        const m = c.metrics || {};
        listWrap.append(itemRow({
          icon: 'chart-line', color: '#38BDF8',
          title: c.name,
          meta: `${(m.duration_s / 3600).toFixed(1)} h · max ${Math.round(m.max_pit || 0)}${degUnit()} · ≈${((m.pellets_g || 0) / 453.6).toFixed(1)} lb`,
          onclick: async () => {
            viewing = await api(`/cookfiles/${c.id}`);
            viewing.id = c.id;
            cookUnits(viewing);
            close();
            drawToolbar();
            render(viewing.history);
          },
          actions: [
            el('a', { class: 'btn icon', href: `/api/v1/cookfiles/${c.id}/log`, download: `cooklog_${c.name.replace(/[^\w.-]+/g, '_')}.json`,
              title: 'Download Analysis Log', 'aria-label': 'Download Analysis Log', onclick: (e) => e.stopPropagation() }, lucide('download', 'ic btn-ic')),
            iconBtn('trash-2', 'Delete', { class: 'danger', onclick: async (e) => {
              e.stopPropagation();
              if (await confirmDialog('Delete Cook File?', c.name, 'Delete', true)) {
                await api(`/cookfiles/${c.id}/delete`, { body: {} });
                await refreshCookList();
                paint();
              }
            } }),
          ],
        }));
      }
      if (!cookFiles.length) listWrap.append(el('p', { class: 'help', style: 'padding:14px' }, 'No cook files yet. Saved automatically at cook end.'));
    };
    paint();
    return el('div', { class: 'sheet' },
      el('div', { class: 'sheet-head' }, el('div', {}, el('h3', {}, 'Saved Cook Files'), el('div', { class: 'help' }, 'Tap a cook to view its chart'))),
      el('div', { class: 'sheet-body' }, listWrap));
  }, { title: 'Cook Files', back: 'Charts' });

  function renderCookSummary(cook) {
    const h = cook?.history || {};
    const m = cook?.metrics || {};
    const u = degUnit();
    const ts = Array.isArray(h.t) ? h.t : [];
    const sp = Array.isArray(h.setpoint) ? h.setpoint : [];
    const probes = Array.isArray(h.probes) ? h.probes : Object.entries(h.probes || {}).map(([label, v]) => ({ label, ...v }));
    const pit = probes.find((p) => p.role === 'Primary') || probes[0];
    const pitArr = pit?.temp || [];
    const durS = m.duration_s || (ts.length > 1 ? ts[ts.length - 1] - ts[0] : 0);
    const tol = PF.units === 'C' ? 1.5 : 3.0;
    let reachedIdx = -1;
    for (let i = 0; i < ts.length; i++) {
      if (sp[i] > 0 && typeof pitArr[i] === 'number' && pitArr[i] >= sp[i] - tol) { reachedIdx = i; break; }
    }
    const tttS = reachedIdx > 0 ? Math.max(0, ts[reachedIdx] - ts[0]) : 0;
    let errSum = 0, errN = 0;
    if (reachedIdx >= 0) {
      for (let i = reachedIdx; i < ts.length; i++) {
        if (sp[i] > 0 && typeof pitArr[i] === 'number') {
          const e = Math.abs(pitArr[i] - sp[i]);
          if (e < (PF.units === 'C' ? 25 : 45)) { errSum += e; errN++; }
        }
      }
    }
    const mae = errN >= 5 ? (errSum / errN) : null;
    const peaks = [];
    for (const p of probes) {
      const arr = p.temp || [];
      let mx = -Infinity;
      for (const v of arr) if (typeof v === 'number' && v > mx && v < (PF.units === 'C' ? 500 : 900)) mx = v;
      if (mx > -Infinity) peaks.push(`${p.name || p.label} ${Math.round(mx)}${u}`);
    }
    const card = el('div', { class: 'card', style: 'grid-column:1 / -1;padding:12px 14px' },
      el('div', { style: 'font-size:11px;font-weight:700;letter-spacing:.06em;text-transform:uppercase;color:var(--muted);margin-bottom:8px' }, 'Cook Summary'),
      el('div', { class: 'kv' },
        el('div', {}, 'Total Time'), el('div', {}, durS > 0 ? fmtEta(Math.round(durS / 60) * 60) : '—'),
        ...(tttS > 0 ? [el('div', {}, 'Time to Temp'), el('div', {}, `~${fmtEta(Math.max(60, Math.round(tttS / 60) * 60))}`)] : []),
        ...(mae != null ? [el('div', {}, 'Pit Stability'), el('div', {}, `±${mae.toFixed(1)}${u}`)] : []),
        ...(m.pellets_g > 0 ? [el('div', {}, 'Est. Pellets'), el('div', {}, PF.units === 'C' ? `≈${(m.pellets_g / 1000).toFixed(2)} kg` : `≈${(m.pellets_g / 453.6).toFixed(1)} lb`)] : []),
        ...(peaks.length ? [el('div', {}, 'Peak Temps'), el('div', {}, peaks.join(' · '))] : [])));
    predStrip.append(card);
  }

  function updatePredictions(h) {
    predStrip.innerHTML = '';
    if (viewing) { renderCookSummary(viewing); return; }
    const s = PF.status;
    if (!s) return;
    const u = degUnit();
    const names = Object.keys(h?.probes || {});
    const primary = s.probes?.find((p) => p.role === 'Primary')?.label;
    names.sort((a, b) => (a === primary ? -1 : b === primary ? 1 : 0));
    const colorOf = (label) => {
      const idx = names.indexOf(label);
      return COLORS[(idx >= 0 ? idx : 1) % COLORS.length];
    };

    const food = (s.probes || []).filter((p) => p.role === 'Food' && p.enabled && !p.companion && (p.target > 0 || p.valid));
    const shown = food.filter((p) => p.target > 0);
    const items = shown.length ? shown : food.slice(0, 2);

    for (const p of items.slice(0, 4)) {
      const col = colorOf(p.label);
      const hit = p.target > 0 && p.valid && p.temp >= p.target;
      const eta = estimateEta(p, h);
      const etaMin = eta > 0 ? Math.max(1, Math.round(eta / 60)) : 0;
      const clock = etaMin > 0 ? fmtTime(Math.round(Date.now() / 60000) * 60 + etaMin * 60) : '';
      const etaLabel = hit ? 'Target reached' : etaMin > 0 ? `~${fmtEta(etaMin * 60)} · ${clock}` : p.target > 0 ? 'Estimating…' : 'No target';
      predStrip.append(el('button', {
        class: 'cg-pred-card', type: 'button', style: 'text-align:left;cursor:pointer',
        onclick: () => openProbe(p.label),
      },
        el('div', { class: 'cg-pred-top' },
          el('span', { style: 'display:flex;align-items:center;min-width:0;overflow:hidden;text-overflow:ellipsis;white-space:nowrap' },
            el('span', { class: 'cg-pred-dot', style: `background:${col}` }), p.name),
          el('span', { class: 'cg-pred-eta' }, etaLabel)),
        el('div', { class: 'cg-pred-nums' },
          el('span', { class: 'cg-pred-temp' },
            p.valid ? fmtTemp(p.temp) : '—',
            p.target > 0 ? el('span', {}, ` → ${fmtTemp(p.target)}${u}`) : el('span', {}, u)),
          p.next_step ? el('span', { class: 'cg-pstep' }, p.next_step) : null)));
    }
    predStrip.hidden = !predStrip.children.length;
  }

  async function load() {
    if (viewing) return;
    let h;
    try { h = await api(`/history?minutes=${minutes}`); } catch { toast('History unavailable', true); return; }
    lastHistory = h;
    render(h);
  }

  function render(h) {
    updatePredictions(h);
    const baseT = Array.isArray(h.t) ? h.t.slice() : [];
    const nowTs = baseT.length ? baseT[baseT.length - 1] : Math.floor(Date.now() / 1000);

    // Collect live probe predictions to project forward on the time axis
    const preds = [];
    if (showPred && !viewing && PF.status?.probes) {
      for (const p of PF.status.probes) {
        if (p.role !== 'Food' || !p.enabled || !p.valid || !(p.target > 0) || p.temp >= p.target) continue;
        const eta = estimateEta(p, h);
        if (eta > 0) preds.push({ p, eta, targetTs: nowTs + eta });
      }
    }

    // Build extended time axis if we have predictions
    const t = baseT.slice();
    let maxFuture = 0;
    if (preds.length) {
      maxFuture = Math.max(...preds.map((x) => x.eta));
      // Cap visual future horizon at 6 hours so history stays readable
      const horizon = Math.min(maxFuture, 6 * 3600);
      const steps = 10;
      for (let i = 1; i <= steps; i++) t.push(Math.round(nowTs + (horizon * i) / steps));
    }

    const histLen = baseT.length;
    const totalLen = t.length;
    const fitHist = (arr) => {
      const a = Array.isArray(arr) ? arr.slice(0, histLen) : [];
      while (a.length < histLen) a.push(null);
      while (a.length < totalLen) a.push(null);
      return a;
    };

    const series = [{ label: 'Time' }];
    const data = [t];
    const sp = fitHist(h.setpoint).map((v) => (v > 0 ? v : null));
    let ci = 0;
    const names = Object.keys(h.probes || {});
    const primary = PF.status?.probes.find((p) => p.role === 'Primary')?.label;
    names.sort((a, b) => {
      if (a === primary) return -1;
      if (b === primary) return 1;
      const na = PF.status?.probes.find((p) => p.label === a)?.name || a;
      const nb = PF.status?.probes.find((p) => p.label === b)?.name || b;
      return natCmp(na, nb) || natCmp(a, b);
    });

    const predEndpoints = [];
    const seriesByKey = new Map();
    const filterItems = [];
    const addSeries = (key, sObj, dArr) => {
      const idx = series.length;
      series.push(sObj);
      data.push(dArr);
      if (!seriesByKey.has(key)) seriesByKey.set(key, []);
      seriesByKey.get(key).push(idx);
    };

    for (const label of names) {
      const color = COLORS[ci++ % COLORS.length];
      const pr = PF.status?.probes.find((p) => p.label === label);
      const shown = !hiddenProbes.has(label);
      filterItems.push({ key: label, name: pr?.name || label, color });
      addSeries(label, {
        label: pr?.name || label,
        stroke: color,
        width: label === primary ? 2.5 : 1.8,
        spanGaps: false,
        show: shown,
        value: (u, v) => (v == null ? '—' : `${v.toFixed(0)}${degUnit()}`),
      }, fitHist(h.probes[label].temp));

      const tg = fitHist(h.probes[label].target).map((v) => (v > 0 ? v : null));
      if (tg.some((v) => v != null)) {
        addSeries(label, {
          label: `${pr?.name || label} goal`,
          stroke: color,
          dash: [3, 4],
          width: 1,
          show: shown,
          value: (u, v) => (v == null ? '—' : `${v.toFixed(0)}`),
        }, tg);
      }

      // Add dashed future prediction curve for this probe
      const pred = preds.find((x) => x.p.label === label);
      if (pred && histLen > 0) {
        const pArr = new Array(totalLen).fill(null);
        const startTemp = pred.p.temp;
        const endTemp = pred.p.target;
        pArr[histLen - 1] = startTemp;
        for (let i = histLen; i < totalLen; i++) {
          const dt = t[i] - nowTs;
          if (dt <= pred.eta) {
            const frac = dt / pred.eta;
            // Gentle thermal curve (slight ease-out as meat approaches equilibrium)
            const eased = 1 - Math.pow(1 - frac, 1.35);
            pArr[i] = startTemp + (endTemp - startTemp) * eased;
          } else {
            pArr[i] = null;
          }
        }
        addSeries(label, {
          label: `${pr?.name || label} pred`,
          stroke: color,
          dash: [6, 4],
          width: 2,
          show: shown,
          value: (u, v) => (v == null ? '—' : `~${v.toFixed(0)}${degUnit()}`),
        }, pArr);
        predEndpoints.push({ key: label, ts: Math.min(pred.targetTs, t[totalLen - 1]), temp: endTemp, color, label: `${fmtTemp(endTemp)}` });
      }
    }

    if (sp.some((v) => v != null)) {
      const spKey = '__setpoint__';
      filterItems.push({ key: spKey, name: 'Set Point', color: 'rgba(247,244,241,0.75)', dashed: true });
      addSeries(spKey, {
        label: 'Set point',
        stroke: 'rgba(247,244,241,0.55)',
        dash: [6, 4],
        width: 1.3,
        show: !hiddenProbes.has(spKey),
        value: (u, v) => (v == null ? '—' : `${v.toFixed(0)}`),
      }, sp);
    }

    /* Clean, tappable probe filter chips above the chart (replaces uPlot's messy legend table) */
    const MODE_META = {
      2: { label: 'Prime', color: '#FFB800' },
      3: { label: 'Startup', color: '#FF7A00' },
      4: { label: 'Relight', color: '#EF4444' },
      5: { label: 'Smoke', color: '#38BDF8' },
      6: { label: 'Hold', color: '#30D158' },
      7: { label: 'Finish', color: '#A855F7' },
      8: { label: 'Manual', color: '#9CA3AF' },
      9: { label: 'Error', color: '#EF4444' },
    };
    const modeMarks = [];
    const modes = h.mode || [];
    for (let i = 0; i < baseT.length && i < modes.length; i++) {
      const m = modes[i];
      if (i > 0 && m === modes[i - 1]) continue;
      const meta = MODE_META[m];
      if (meta) modeMarks.push({ ts: baseT[i], ...meta });
    }
    const modeChipKey = '__modes__';
    const showModes = () => !hiddenProbes.has(modeChipKey);

    const niceYRange = (min, max) => {
      if (min == null || max == null || !Number.isFinite(min) || !Number.isFinite(max)) return [0, 100];
      const span = Math.max(0, max - min);
      if (span < 2) {
        const lo = Math.floor(min - 3);
        const hi = Math.ceil(max + 3);
        return [lo, hi];
      }
      const pad = Math.max(2, span * 0.1);
      const step = span <= 15 ? 1 : span <= 40 ? 2 : span <= 120 ? 5 : 10;
      const lo = Math.floor((min - pad) / step) * step;
      const hi = Math.ceil((max + pad) / step) * step;
      return [lo, hi > lo ? hi : lo + step];
    };

    const visibleXRange = (u) => {
      const xs = u?.data?.[0];
      if (!xs || !xs.length) return null;
      let iMin = Infinity, iMax = -1;
      for (let si = 1; si < u.series.length; si++) {
        if (!u.series[si]?.show) continue;
        const arr = u.data[si];
        if (!arr) continue;
        for (let k = 0; k < arr.length; k++) {
          if (arr[k] != null && Number.isFinite(arr[k])) {
            if (k < iMin) iMin = k;
            if (k > iMax) iMax = k;
          }
        }
      }
      if (iMax < 0 || iMin === Infinity) return { min: xs[0], max: xs[xs.length - 1] };
      let xMin = xs[iMin], xMax = xs[iMax];
      if (xMin === xMax) { xMin -= 30; xMax += 30; }
      return { min: xMin, max: xMax };
    };

    const fitVisibleAxes = (u) => {
      if (!u) return;
      const xr = visibleXRange(u);
      if (xr) u.setScale('x', xr);
    };

    const chips = filterItems.map((it) => {
      const active = !hiddenProbes.has(it.key);
      const chip = el('button', {
        type: 'button',
        class: `cg-cf-chip${active ? ' on' : ''}`,
        style: `--cf-col:${it.color}`,
        'aria-pressed': String(active),
        onclick: () => {
          const nowOn = hiddenProbes.has(it.key);
          if (nowOn) hiddenProbes.delete(it.key); else hiddenProbes.add(it.key);
          chip.classList.toggle('on', nowOn);
          chip.setAttribute('aria-pressed', String(nowOn));
          if (plot) {
            plot.batch(() => {
              for (const idx of seriesByKey.get(it.key) || []) plot.setSeries(idx, { show: nowOn });
              fitVisibleAxes(plot);
            });
          }
        },
      }, el('span', { class: `cg-cf-dot${it.dashed ? ' dash' : ''}` }), el('span', {}, it.name));
      return chip;
    });
    if (modeMarks.length) {
      const active = showModes();
      const mChip = el('button', {
        type: 'button',
        class: `cg-cf-chip${active ? ' on' : ''}`,
        style: '--cf-col:#A855F7',
        'aria-pressed': String(active),
        onclick: () => {
          const nowOn = hiddenProbes.has(modeChipKey);
          if (nowOn) hiddenProbes.delete(modeChipKey); else hiddenProbes.add(modeChipKey);
          mChip.classList.toggle('on', nowOn);
          mChip.setAttribute('aria-pressed', String(nowOn));
          if (plot) plot.redraw();
        },
      }, el('span', { class: 'cg-cf-dot dash' }), el('span', {}, 'Modes'));
      chips.push(mChip);
    }
    filterBar.replaceChildren(...chips);
    filterBar.hidden = !chips.length;

    // Plugin to draw mode-change markers, vertical NOW line, and predicted target endpoint dots
    const predPlugin = {
      hooks: {
        draw: [(u) => {
          const ctx = u.ctx;
          ctx.save();
          const px = window.devicePixelRatio || 1;
          const top = u.bbox.top, bot = u.bbox.top + u.bbox.height;
          if (showModes() && modeMarks.length) {
            const fontPx = Math.round(11 * px);
            const padX = Math.round(5 * px);
            const pillH = Math.round(17 * px);
            const rowStep = Math.round(20 * px);
            const minGap = Math.round(68 * px);
            ctx.font = `700 ${fontPx}px -apple-system, Inter, sans-serif`;
            ctx.textAlign = 'left';
            ctx.textBaseline = 'middle';
            let lastX = -1e9, row = 0;
            for (const mk of modeMarks) {
              const x = u.valToPos(mk.ts, 'x', true);
              if (x < u.bbox.left || x > u.bbox.left + u.bbox.width) continue;
              ctx.strokeStyle = mk.color;
              ctx.globalAlpha = 0.5;
              ctx.lineWidth = 1.5 * px;
              ctx.setLineDash([4 * px, 4 * px]);
              ctx.beginPath();
              ctx.moveTo(x, top);
              ctx.lineTo(x, bot);
              ctx.stroke();
              ctx.setLineDash([]);
              ctx.globalAlpha = 1;
              row = (x - lastX < minGap) ? (row + 1) % 3 : 0;
              lastX = x;
              const tw = ctx.measureText(mk.label).width;
              const pillW = tw + padX * 2;
              const bx = Math.max(u.bbox.left + 2 * px, Math.min(x + 4 * px, u.bbox.left + u.bbox.width - pillW - 2 * px));
              const by = top + 4 * px + row * rowStep;
              ctx.fillStyle = 'rgba(13, 11, 10, 0.90)';
              ctx.strokeStyle = mk.color;
              ctx.lineWidth = 1 * px;
              ctx.beginPath();
              if (ctx.roundRect) ctx.roundRect(bx, by, pillW, pillH, 4 * px);
              else ctx.rect(bx, by, pillW, pillH);
              ctx.fill();
              ctx.stroke();
              ctx.fillStyle = mk.color;
              ctx.fillText(mk.label, bx + padX, by + pillH / 2 + 0.5 * px);
            }
          }
          if (preds.length && histLen > 0) {
            const xNow = u.valToPos(nowTs, 'x', true);
            ctx.strokeStyle = 'rgba(255, 122, 0, 0.45)';
            ctx.lineWidth = 1.5 * px;
            ctx.setLineDash([4 * px, 4 * px]);
            ctx.beginPath();
            ctx.moveTo(xNow, top);
            ctx.lineTo(xNow, bot);
            ctx.stroke();
            ctx.setLineDash([]);
            ctx.fillStyle = '#FF7A00';
            ctx.font = `700 ${Math.round(11 * px)}px -apple-system, Inter, sans-serif`;
            ctx.textAlign = 'left';
            ctx.textBaseline = 'top';
            ctx.fillText('NOW', xNow + 4 * px, top + 4 * px);

            for (const ep of predEndpoints) {
              if (hiddenProbes.has(ep.key)) continue;
              const ex = u.valToPos(ep.ts, 'x', true);
              const ey = u.valToPos(ep.temp, 'y', true);
              ctx.beginPath();
              ctx.arc(ex, ey, 4.5 * px, 0, Math.PI * 2);
              ctx.fillStyle = ep.color;
              ctx.fill();
              ctx.strokeStyle = '#0D0B0A';
              ctx.lineWidth = 1.5 * px;
              ctx.stroke();
            }
          }
          ctx.restore();
        }],
      },
    };

    const paintScrub = (idx) => {
      if (idx == null || idx < 0 || idx >= t.length) {
        scrubBar.replaceChildren(el('span', { class: 'muted' }, 'Tap or drag chart to inspect values'));
        return;
      }
      const ts = t[idx];
      const u = degUnit();
      const dtStr = new Date(ts * 1000).toLocaleTimeString([], { hour: 'numeric', minute: '2-digit', second: '2-digit' });
      const mVal = idx < modes.length ? modes[idx] : 0;
      const mMeta = MODE_META[mVal];
      const items = [
        el('span', { class: 'cg-sc-time' }, dtStr),
        mMeta ? el('span', { class: 'cg-sc-mode', style: `--sc-col:${mMeta.color}` }, mMeta.label) : null,
      ];
      // Show temperatures for every currently selected (visible) probe at this timestamp
      for (const it of filterItems) {
        if (it.key === '__setpoint__' || hiddenProbes.has(it.key)) continue;
        const idxs = seriesByKey.get(it.key) || [];
        // Primary temperature series is always index 0; if null (future), check prediction series
        let val = data[idxs[0]]?.[idx];
        let isPred = false;
        if (val == null && idxs.length > 1) {
          for (let k = 1; k < idxs.length; k++) {
            const sLab = series[idxs[k]]?.label || '';
            if (sLab.endsWith(' pred') && data[idxs[k]]?.[idx] != null) {
              val = data[idxs[k]][idx];
              isPred = true;
              break;
            }
          }
        }
        items.push(el('span', { class: 'cg-sc-item' },
          el('i', { class: 'cg-sc-dot', style: `background:${it.color}` }),
          el('span', { class: 'cg-sc-lbl' }, it.name),
          el('strong', {}, val == null ? '—' : `${isPred ? '~' : ''}${Math.round(val)}${u}`)));
      }
      // Show setpoint whenever Hold mode is engaged at this timestamp (or setpoint is present)
      const spVal = sp[idx];
      if (spVal != null && spVal > 0 && (mVal === 6 || mVal === 0 || !modes.length)) {
        items.push(el('span', { class: 'cg-sc-item sp' },
          el('i', { class: 'cg-sc-dot dash' }),
          el('span', { class: 'cg-sc-lbl' }, 'Set'),
          el('strong', {}, `${Math.round(spVal)}${u}`)));
      }
      scrubBar.replaceChildren(...items.filter(Boolean));
    };
    paintScrub(null);

    let lastScrubIdx = null;
    const scrubPlugin = {
      hooks: {
        setCursor: [(u) => {
          const idx = u.cursor?.idx;
          if (idx === lastScrubIdx) return;
          lastScrubIdx = idx;
          paintScrub(idx);
        }],
        ready: [(u) => {
          const over = u.over;
          if (!over) return;
          const setTouch = (ev) => {
            const touch = ev.touches?.[0];
            if (!touch) return;
            const rect = over.getBoundingClientRect();
            const left = Math.max(0, Math.min(rect.width, touch.clientX - rect.left));
            const top = Math.max(0, Math.min(rect.height, touch.clientY - rect.top));
            u.setCursor({ left, top });
          };
          over.addEventListener('touchstart', setTouch, { passive: true });
          over.addEventListener('touchmove', (ev) => { setTouch(ev); }, { passive: true });
        }],
      },
    };

    const availH = Math.max(180, (chartWrap.clientHeight || 260) - 8);
    const opts = {
      width: chartWrap.clientWidth || 340,
      height: availH,
      series,
      plugins: [predPlugin, scrubPlugin],
      cursor: { drag: { x: true, y: false }, focus: { prox: 30 } },
      axes: [
        { stroke: '#8F8882', grid: { stroke: 'rgba(255,255,255,0.06)' }, values: (u, vals) => vals.map((v) => new Date(v * 1000).toLocaleTimeString([], { hour: 'numeric', minute: '2-digit' })) },
        { stroke: '#8F8882', grid: { stroke: 'rgba(255,255,255,0.06)' }, size: 42, values: (u, vals) => vals.map((v) => `${v}°`) },
      ],
      scales: {
        x: { time: true },
        y: { auto: true, range: (u, min, max) => niceYRange(min, max) },
      },
      legend: { show: false },
    };

    if (plot) { plot.destroy(); plot = null; }
    chartWrap.replaceChildren();
    if (!baseT.length) {
      chartWrap.replaceChildren(el('div', { class: 'muted', style: 'padding:48px 16px;text-align:center;font-size:13px' },
        'No temperature data in this window yet. Recording runs while the grill is active.'));
      return;
    }
    try {
      plot = new uPlot(opts, data, chartWrap);
      fitVisibleAxes(plot);
    } catch (e) {
      plot = null;
      chartWrap.replaceChildren(el('div', { class: 'muted', style: 'padding:32px 0;text-align:center' }, 'Chart render failed. Retrying…'));
      console.error('[history]', e);
    }
  }

  load();
  const ro = new ResizeObserver(() => {
    if (plot && chartWrap.clientWidth > 0) {
      const h = Math.max(180, (chartWrap.clientHeight || 260) - 8);
      plot.setSize({ width: chartWrap.clientWidth, height: h });
    }
  });
  ro.observe(chartWrap);

  const offStatus = onStatus(() => { if (!viewing && lastHistory) updatePredictions(lastHistory); });
  timer = setInterval(() => { if (live && document.visibilityState === 'visible') load(); }, minutes <= 60 ? 10000 : 60000);

  const resume = () => { if (live && !viewing && document.visibilityState === 'visible') load(); };
  document.addEventListener('visibilitychange', resume);
  window.addEventListener('pageshow', resume);
  window.addEventListener('focus', resume);

  return () => {
    clearInterval(timer);
    offStatus();
    document.removeEventListener('visibilitychange', resume);
    window.removeEventListener('pageshow', resume);
    window.removeEventListener('focus', resume);
    ro.disconnect();
    if (plot) plot.destroy();
  };
}

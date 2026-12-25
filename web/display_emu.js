// Client-side ILI9341 external display emulator.
// Renders the exact PiFire ILI9341 layout directly on a Retina <canvas> from live WebSocket
// status (zero HTTP polling, crisp vector text, exact animation & cycle timing).

const THEMES = {
  dark: {
    bg: '#000000',
    text: '#ffffff',
    muted: '#8c929e',
    line: '#343842',
    accent: '#ff9500',
    ok: '#30d158',
    info: '#409cff',
    danger: '#ff453a',
    auger: '#30d158',
    fan: '#409cff',
    igniter: '#ffd60a',
    barOff: '#2b2f38',
    onFillDark: '#000000',
    onFillLight: '#ffffff',
  },
  light: {
    bg: '#f6f7f9',
    text: '#111317',
    muted: '#666c78',
    line: '#c7ccd6',
    accent: '#d96b00',
    ok: '#1b8a3b',
    info: '#0066cc',
    danger: '#cc221a',
    auger: '#1b8a3b',
    fan: '#0066cc',
    igniter: '#c88a00',
    barOff: '#d2d6df',
    onFillDark: '#000000',
    onFillLight: '#ffffff',
  },
};

const FONT = '"Inter", -apple-system, BlinkMacSystemFont, "SF Pro Display", "Segoe UI", Roboto, sans-serif';

function fmtClock(secs) {
  const s = Math.max(0, Math.round(secs || 0));
  const h = Math.floor(s / 3600);
  const m = Math.floor((s % 3600) / 60);
  const r = s % 60;
  if (h > 0) return `${h}:${String(m).padStart(2, '0')}`;
  return `${m}:${String(r).padStart(2, '0')}`;
}

function fmtEta(secs) {
  let m = Math.round((secs || 0) / 60);
  if (m < 1) m = 1;
  if (m >= 60) {
    const h = Math.floor(m / 60);
    const r = m % 60;
    return r ? `${h}h${r}m` : `${h}h`;
  }
  return `${m}m`;
}

function fitFont(ctx, text, maxPx, minPx, maxW, weight = 700) {
  let px = maxPx;
  while (px > minPx) {
    ctx.font = `${weight} ${px}px ${FONT}`;
    if (ctx.measureText(text).width <= maxW) break;
    px -= 1;
  }
  ctx.font = `${weight} ${px}px ${FONT}`;
  return px;
}

function drawTextCenter(ctx, text, cx, cy, color) {
  ctx.fillStyle = color;
  ctx.textAlign = 'center';
  ctx.textBaseline = 'middle';
  ctx.fillText(text, cx, cy);
}

function drawBtRune(ctx, x, y, color) {
  ctx.save();
  ctx.strokeStyle = color;
  ctx.lineWidth = 1.25;
  ctx.lineJoin = 'round';
  ctx.lineCap = 'round';
  ctx.beginPath();
  ctx.moveTo(x + 1, y + 3);
  ctx.lineTo(x + 7, y + 8);
  ctx.lineTo(x + 4, y + 11);
  ctx.lineTo(x + 4, y);
  ctx.lineTo(x + 7, y + 3);
  ctx.lineTo(x + 1, y + 8);
  ctx.stroke();
  ctx.restore();
}

function drawSignalBars(ctx, x, y, bars, onCol, offCol) {
  const heights = [4, 7, 10, 12];
  for (let i = 0; i < 4; i++) {
    const h = heights[i];
    ctx.fillStyle = i < bars ? onCol : offCol;
    ctx.fillRect(x + i * 4, y + (12 - h), 2.6, h);
  }
}

function drawBattery(ctx, x, y, pct, col) {
  ctx.save();
  ctx.fillStyle = col;
  ctx.strokeStyle = col;
  ctx.lineWidth = 1.2;
  // Terminal cap
  ctx.fillRect(x + 2, y, 4, 1.5);
  // Body
  ctx.strokeRect(x + 0.6, y + 2, 6.8, 10.5);
  if (pct >= 0) {
    const clamped = Math.max(0, Math.min(100, pct));
    const fillH = Math.round((clamped / 100) * 8);
    if (fillH > 0) ctx.fillRect(x + 2, y + 11.2 - fillH, 4, fillH);
  }
  ctx.restore();
}

function drawRotateGlyph(ctx, x, y, col) {
  ctx.save();
  ctx.strokeStyle = col;
  ctx.fillStyle = col;
  ctx.lineWidth = 1.6;
  ctx.lineCap = 'round';
  const cx = x + 5.5, cy = y + 5.5, r = 4.2;
  ctx.beginPath();
  ctx.arc(cx, cy, r, -0.5, Math.PI * 1.45, false);
  ctx.stroke();
  // Arrowhead
  ctx.beginPath();
  ctx.moveTo(cx + 3.2, cy - 4.4);
  ctx.lineTo(cx + 5.2, cy - 0.8);
  ctx.lineTo(cx + 1.2, cy - 1.2);
  ctx.closePath();
  ctx.fill();
  ctx.restore();
}

function getFoodProbes(status) {
  const probes = Array.isArray(status?.probes) ? status.probes : [];
  return probes
    .filter((p) => {
      if (p.enabled === false || p.role === 'Primary') return false;
      if (typeof p.display === 'boolean') return p.display;
      const isAmb = p.role !== 'Food' || !!p.companion;
      return isAmb ? false : p.home !== false;
    })
    .sort((a, b) => String(a.name || a.label || '').localeCompare(String(b.name || b.label || ''), undefined, { numeric: true, sensitivity: 'base' }))
    .slice(0, 3);
}

function drawBanner(ctx, th, s, mode, blink, W) {
  const H = 31;
  const cw = Math.floor(W / 3);
  const x1 = cw;
  const x2 = 2 * cw;

  ctx.fillStyle = th.line;
  ctx.fillRect(0, H, W, 1);

  // Col 0: F / A / I output indicators
  const out = s?.outputs || {};
  const tiles = [
    { lbl: 'F', on: !!out.fan, col: th.fan },
    { lbl: 'A', on: !!out.auger, col: th.auger },
    { lbl: 'I', on: !!out.igniter, col: th.igniter },
  ];
  const tw = Math.floor((x1 - 2) / 3);
  for (let i = 0; i < 3; i++) {
    const tx = i * tw;
    const w = i === 2 ? (x1 - tx) : tw;
    if (tiles[i].on) {
      ctx.fillStyle = tiles[i].col;
      ctx.fillRect(tx, 0, w, H);
    }
    ctx.font = `700 17px ${FONT}`;
    drawTextCenter(ctx, tiles[i].lbl, tx + w / 2, H / 2 + 0.5, tiles[i].on ? '#000000' : th.muted);
    if (i < 2) {
      ctx.fillStyle = th.line;
      ctx.fillRect(tx + w - 1, 0, 1, H);
    }
  }
  ctx.fillStyle = th.line;
  ctx.fillRect(x1, 0, 1, H);

  // Col 1: Tuning or Hopper (never overwritten by recipe)
  const col1W = x2 - x1;
  const col1Cx = x1 + col1W / 2;
  const tuning = !!(s?.tuning?.running || s?.autotune?.active);
  const recipe = !!s?.recipe?.active;
  const hop = typeof s?.hopper_pct === 'number' ? s.hopper_pct : -1;

  if (tuning) {
    ctx.fillStyle = th.info;
    ctx.fillRect(x1 + 1, 0, col1W - 1, H);
    ctx.font = `700 15px ${FONT}`;
    drawTextCenter(ctx, 'TUNE', col1Cx, H / 2 + 0.5, '#000000');
  } else if (hop >= 0) {
    const hs = `HOP: ${Math.round(hop)}%`;
    const crit = hop <= 10;
    const low = hop <= 25;
    fitFont(ctx, hs, 16, 11, col1W - 8, 700);
    if (crit && !blink) {
      ctx.fillStyle = th.danger;
      ctx.fillRect(x1 + 1, 0, col1W - 1, H);
      drawTextCenter(ctx, hs, col1Cx, H / 2 + 0.5, '#ffffff');
    } else {
      drawTextCenter(ctx, hs, col1Cx, H / 2 + 0.5, crit ? th.danger : low ? th.accent : th.text);
    }
  }
  ctx.fillStyle = th.line;
  ctx.fillRect(x2, 0, 1, H);

  // Col 2: Cycles between recipe step (when active) and cook clock / active timer with larger readable font
  const col2W = W - x2;
  const col2Cx = x2 + col2W / 2;
  const timerOn = !!s?.timer?.running;
  const cook = s?.cook_elapsed || 0;
  const hasClock = timerOn || (mode !== 'Monitor' && cook > 0);
  const waiting = !!(recipe && s.recipe.waiting);
  const showRecipe = recipe && (!hasClock || waiting || (Math.floor(Date.now() / 3000) % 2 === 1));
  if (showRecipe) {
    const step = (s.recipe.step ?? 0) + 1;
    const n = s.recipe.nsteps || 0;
    const txt = waiting ? `${step}/${n} NEXT` : `STEP ${step}/${n}`;
    fitFont(ctx, txt, 20, 13, col2W - 6, 700);
    drawTextCenter(ctx, txt, col2Cx, H / 2 + 0.5, th.text);
  } else if (timerOn) {
    const clk = fmtClock(s.timer.remaining);
    fitFont(ctx, clk, 21, 14, col2W - 6, 700);
    drawTextCenter(ctx, clk, col2Cx, H / 2 + 0.5, th.text);
  } else if (mode !== 'Monitor' && cook > 0) {
    const clk = fmtClock(cook);
    fitFont(ctx, clk, 21, 14, col2W - 6, 700);
    drawTextCenter(ctx, clk, col2Cx, H / 2 + 0.5, th.text);
  }
}

function drawCountdownGlyph(ctx, x, y, col) {
  ctx.save();
  ctx.strokeStyle = col;
  ctx.fillStyle = col;
  ctx.lineWidth = 1.6;
  ctx.lineJoin = 'round';
  ctx.lineCap = 'round';
  // Top and bottom caps
  ctx.beginPath();
  ctx.moveTo(x + 1, y + 1); ctx.lineTo(x + 11, y + 1);
  ctx.moveTo(x + 1, y + 15); ctx.lineTo(x + 11, y + 15);
  // Hourglass outline
  ctx.moveTo(x + 2, y + 1); ctx.lineTo(x + 2, y + 4); ctx.lineTo(x + 6, y + 8); ctx.lineTo(x + 2, y + 12); ctx.lineTo(x + 2, y + 15);
  ctx.moveTo(x + 10, y + 1); ctx.lineTo(x + 10, y + 4); ctx.lineTo(x + 6, y + 8); ctx.lineTo(x + 10, y + 12); ctx.lineTo(x + 10, y + 15);
  ctx.stroke();
  // Sand in bottom bulb
  ctx.beginPath();
  ctx.moveTo(x + 3.5, y + 14); ctx.lineTo(x + 6, y + 11); ctx.lineTo(x + 8.5, y + 14);
  ctx.closePath();
  ctx.fill();
  ctx.restore();
}

function drawDatablock(ctx, th, s, settings, mode, blink, phase2s, x, y, w, h, compact) {
  const topH = Math.floor(h / 2);
  const botY = y + topH + 1;
  const botH = h - topH - 1;

  ctx.fillStyle = th.line;
  ctx.fillRect(x, y + topH, w, 1);

  const sp = Number(s?.setpoint || 0);
  const remaining = Number(s?.timers?.mode_remaining || 0);
  let mstr = 'Stop';
  let vstr = '';
  let mcol = th.text;
  let vcol = th.text;
  let transMode = false;
  let showCountdown = false;
  let transCol = th.accent;

  if (mode === 'Hold' && sp > 0) {
    const reached = s?.target_reached !== false;
    const spEta = Number(s?.setpoint_eta_s ?? -1);
    const showEta = !reached && spEta > 0 && phase2s;
    if (showEta) {
      const prim = (s?.probes || []).find((p) => p.role === 'Primary');
      const cooling = prim && typeof prim.temp === 'number' && prim.temp > sp + 1.0;
      mstr = cooling ? 'Cooling' : 'Heating';
      mcol = cooling ? th.info : th.accent;
      vstr = fmtClock(spEta);
      vcol = th.text;
      showCountdown = true;
    } else {
      mstr = 'Hold';
      vstr = String(Math.round(sp));
      vcol = th.accent;
    }
  } else if (mode === 'Smoke') {
    mstr = 'Smoke';
    const pm = s?.pmode ?? settings?.cycle_data?.PMode ?? 2;
    vstr = `P-${pm}`;
  } else if (mode === 'Startup' || mode === 'Relight') {
    const proven = !!s?.smart_start?.proven;
    mstr = mode === 'Relight' ? 'Relight' : (proven ? 'Start 2/2' : 'Startup');
    if (remaining > 0) vstr = fmtClock(remaining);
    transMode = true;
    transCol = th.accent;
  } else if (mode === 'Shutdown') {
    mstr = 'Finish';
    if (remaining > 0) vstr = fmtClock(remaining);
    transMode = true;
    transCol = th.info;
  } else if (mode === 'Prime') {
    mstr = 'Prime';
    if (remaining > 0) vstr = fmtClock(remaining);
    transMode = true;
    transCol = th.accent;
  } else if (mode === 'Error') {
    mstr = String(s?.safety?.error_code || 'ERROR').slice(0, 10);
    mcol = th.danger;
    vstr = 'MENU';
    vcol = th.muted;
  } else if (mode === 'Monitor' || mode === 'Manual') {
    mstr = mode;
  }

  const cx = x + w / 2;
  fitFont(ctx, mstr, compact ? 24 : 28, 12, w - 10, 700);
  if (transMode) {
    // Text-only flash on transition modes (Startup, Relight, Finish, Prime)
    if (!blink) drawTextCenter(ctx, mstr, cx, y + topH / 2 + 1, transCol);
  } else {
    drawTextCenter(ctx, mstr, cx, y + topH / 2 + 1, mcol);
  }

  const lidOpen = !!s?.lid_open;
  const lidRec = !!s?.lid_recovering;
  if (lidOpen || lidRec) {
    const col = lidOpen ? th.danger : th.info;
    const lbl = lidOpen ? 'LID OPEN' : 'RECOVER';
    fitFont(ctx, lbl, 16, 11, w - 10, 700);
    if (!blink) {
      ctx.fillStyle = col;
      ctx.fillRect(x, botY, w, botH);
      drawTextCenter(ctx, lbl, cx, botY + botH / 2 + 1, th.onFillLight);
    } else {
      drawTextCenter(ctx, lbl, cx, botY + botH / 2 + 1, col);
    }
  } else if (vstr) {
    const iconW = showCountdown ? 16 : 0;
    fitFont(ctx, vstr, compact ? 36 : 42, 16, w - 10 - iconW, 700);
    if (showCountdown) {
      const tw = ctx.measureText(vstr).width;
      const sx = cx - (iconW + tw) / 2;
      drawCountdownGlyph(ctx, sx, botY + (botH - 16) / 2, mcol);
      ctx.fillStyle = vcol;
      ctx.textAlign = 'left';
      ctx.textBaseline = 'middle';
      ctx.fillText(vstr, sx + iconW, botY + botH / 2 + 1);
    } else {
      drawTextCenter(ctx, vstr, cx, botY + botH / 2 + 1, vcol);
    }
  }
}

function drawProbeCol(ctx, th, p, units, blink, phase2s, x, y, w, h) {
  const valid = p && typeof p.temp === 'number' && !Number.isNaN(p.temp);
  const temp = valid ? p.temp : 0;
  const target = Number(p?.target || 0);
  const overF = units === 'C' ? 3 : 5;
  const critF = units === 'C' ? 6 : 10;
  const done = valid && target > 0 && temp >= target;
  const over = valid && target > 0 && temp >= target + overF;
  const crit = valid && target > 0 && temp >= target + critF;

  let fill = null;
  if (crit) fill = th.danger;
  else if (over) fill = th.accent;
  else if (done) fill = th.ok;

  const filled = !!fill && !blink;
  if (filled) {
    ctx.fillStyle = fill;
    ctx.fillRect(x + 1, y + 1, w - 2, h - 2);
  } else if (fill) {
    ctx.strokeStyle = fill;
    ctx.lineWidth = 2;
    ctx.strokeRect(x + 2, y + 2, w - 4, h - 4);
  }

  const ink = filled ? '#000000' : th.text;
  const dim = filled ? '#000000' : th.muted;
  const tgc = filled ? '#000000' : th.accent;

  const wireless = p?.wireless || typeof p?.rssi === 'number' || typeof p?.battery === 'number';
  const rssi = typeof p?.rssi === 'number' ? p.rssi : -100;
  const sig = !valid ? 0 : rssi >= -60 ? 4 : rssi >= -72 ? 3 : rssi >= -84 ? 2 : 1;
  const bat = typeof p?.battery === 'number' ? Math.round(p.battery) : -2;
  const batStr = bat >= 0 ? `${bat}%` : bat === -1 ? '--' : '';
  const showBatTop = valid && wireless && !!batStr && phase2s;

  const wide = w >= 90;
  const pad = wide ? 5 : 4;
  const batPx = wide ? 12 : 11;
  ctx.font = `700 ${batPx}px ${FONT}`;
  const rightW = !wireless ? 0 : showBatTop ? (10 + ctx.measureText(batStr).width + 4) : 27;

  // Name top-left
  let name = String(p?.name || p?.label || 'Probe').toUpperCase();
  if (!wide && name.length > 6) name = name.slice(0, 6);
  fitFont(ctx, name, wide ? 12 : 10, 9, Math.max(20, w - pad * 2 - rightW), 700);
  ctx.fillStyle = dim;
  ctx.textAlign = 'left';
  ctx.textBaseline = 'top';
  ctx.fillText(name, x + pad, y + 4);

  // Top-right: BT+signal <-> battery %
  if (wireless) {
    if (showBatTop) {
      const batCol = filled ? '#000000' : (bat >= 0 && bat <= 20 ? th.danger : th.text);
      ctx.font = `700 ${batPx}px ${FONT}`;
      const bw = ctx.measureText(batStr).width;
      const bx = x + w - pad - bw;
      drawBattery(ctx, bx - 10, y + 3, bat, batCol);
      ctx.fillStyle = batCol;
      ctx.textAlign = 'left';
      ctx.textBaseline = 'top';
      ctx.fillText(batStr, bx, y + 3.5);
    } else {
      const sx = x + w - pad - 15;
      const runeCol = filled ? '#000000' : (valid ? th.info : th.muted);
      drawBtRune(ctx, sx - 10, y + 4, runeCol);
      drawSignalBars(ctx, sx, y + 3, sig, runeCol, filled ? 'rgba(0,0,0,0.25)' : th.barOff);
    }
  }

  // Center temperature
  const tStr = valid ? String(Math.round(temp)) : '--';
  fitFont(ctx, tStr, wide ? 34 : 28, 18, w - 8, 700);
  drawTextCenter(ctx, tStr, x + w / 2, y + h / 2 + 1, valid ? ink : dim);

  // Bottom row: synchronized 2s cycle between next intermediate step & final target
  const nextStepTemp = Number(p?.next_step_temp || 0);
  const hasStep = nextStepTemp > 0 && target > 0 && Math.abs(nextStepTemp - target) > 0.5;
  const showStep = hasStep && phase2s;

  let tg = '';
  let et = '';
  if (p?.resting) {
    et = p.rest_remaining_s > 0 ? fmtClock(p.rest_remaining_s) : 'REST';
    tg = p.rest_to > 0 ? String(Math.round(p.rest_to)) : (target > 0 ? String(Math.round(target)) : '');
  } else if (showStep) {
    tg = String(Math.round(nextStepTemp));
    if (p.eta_step_s > 0) et = fmtEta(p.eta_step_s);
  } else if (target > 0) {
    tg = String(Math.round(target));
    if (p.eta_s > 0) et = fmtEta(p.eta_s);
  }

  const botPx = wide ? 14 : 12;
  const by = y + h - 4;
  ctx.font = `700 ${botPx}px ${FONT}`;
  if (et) {
    ctx.fillStyle = dim;
    ctx.textAlign = 'left';
    ctx.textBaseline = 'bottom';
    ctx.fillText(et, x + pad, by);
  }
  if (tg) {
    const tw = ctx.measureText(tg).width;
    if (showStep) {
      drawRotateGlyph(ctx, x + w - pad - tw - 13, by - 12, tgc);
    }
    ctx.fillStyle = tgc;
    ctx.textAlign = 'right';
    ctx.textBaseline = 'bottom';
    ctx.fillText(tg, x + w - pad, by);
  }
}

export function renderIliEmulator(canvas, status, settings, { orient = 'auto', themeMode = 'auto', now = performance.now() } = {}) {
  const rot = Number(settings?.display?.rotation ?? 90);
  const landscape = orient === 'landscape' ? true : orient === 'portrait' ? false : (rot === 90 || rot === 270);
  const W = landscape ? 320 : 240;
  const H = landscape ? 240 : 320;
  const dpr = Math.min(window.devicePixelRatio || 2, 3);

  if (canvas.width !== W * dpr || canvas.height !== H * dpr) {
    canvas.width = W * dpr;
    canvas.height = H * dpr;
  }

  const ctx = canvas.getContext('2d');
  ctx.save();
  ctx.scale(dpr, dpr);

  const resolvedTheme = themeMode === 'auto'
    ? (settings?.display?.theme === 'light' ? 'light' : 'dark')
    : themeMode;
  const th = THEMES[resolvedTheme] || THEMES.dark;

  // Clear background
  ctx.fillStyle = th.bg;
  ctx.fillRect(0, 0, W, H);

  const mode = status?.mode || 'Stop';
  const units = status?.units || settings?.globals?.units || 'F';
  const blink = (Math.floor(now / 500) & 1) !== 0;
  const phase2s = (Math.floor(now / 2000) & 1) !== 0;

  drawBanner(ctx, th, status, mode, blink, W);

  const primary = (status?.probes || []).find((p) => p.role === 'Primary');
  const food = getFoodProbes(status);

  const top = H - 86;
  const midTop = 32;
  const midH = (top - 1) - midTop;
  const cw = Math.floor(W / 3);
  const x2 = 2 * cw;

  const stopped = mode === 'Stop';
  const pitValid = primary && typeof primary.temp === 'number' && !Number.isNaN(primary.temp);
  const pitStr = stopped ? '0' : pitValid ? String(Math.round(primary.temp)) : '--';
  const pitCol = pitValid && !stopped ? th.text : th.muted;

  const drawPitBox = (bx, by, bw, bh, maxPx) => {
    const osc = mode === 'Hold' && status?.pit_osc?.valid ? status.pit_osc : null;
    const oscPx = 14;
    const maxVisH = osc ? Math.max(32, bh - 2 * (oscPx + 5)) : bh - 10;
    ctx.textBaseline = 'alphabetic';
    let px = maxPx;
    while (px > 40) {
      ctx.font = `700 ${px}px ${FONT}`;
      const m = ctx.measureText(pitStr);
      const visH = (m.actualBoundingBoxAscent || px * 0.72) + (m.actualBoundingBoxDescent || 0);
      if (m.width <= bw - 12 && visH <= maxVisH) break;
      px -= 2;
    }
    ctx.font = `700 ${px}px ${FONT}`;
    const m = ctx.measureText(pitStr);
    const asc = m.actualBoundingBoxAscent || px * 0.72;
    const desc = m.actualBoundingBoxDescent || 0;
    const visH = asc + desc;
    const baseY = by + (bh - visH) / 2 + asc;
    ctx.fillStyle = pitCol;
    ctx.textAlign = 'center';
    ctx.fillText(pitStr, bx + bw / 2, baseY);

    if (osc) {
      const mVal = Math.round(Math.max(0, Number(osc.minus) || 0));
      const pVal = Math.round(Math.max(0, Number(osc.plus) || 0));
      ctx.font = `700 ${oscPx}px ${FONT}`;
      ctx.fillStyle = th.text;
      ctx.textBaseline = 'top';
      ctx.textAlign = 'left';
      ctx.fillText(`-${mVal}`, bx + 6, by + 4);
      ctx.textAlign = 'right';
      ctx.fillText(`+${pVal}`, bx + bw - 6, by + 4);
    }
  };

  if (landscape) {
    ctx.fillStyle = th.line;
    ctx.fillRect(x2, midTop, 1, midH);
    drawDatablock(ctx, th, status, settings, mode, blink, phase2s, x2 + 1, midTop, W - x2 - 1, midH, true);
    drawPitBox(0, midTop, x2, midH, 108);
    if (food.length === 0) {
      ctx.font = `500 13px ${FONT}`;
      ctx.fillStyle = th.muted;
      ctx.textAlign = 'left';
      ctx.textBaseline = 'top';
      ctx.fillText('No food probes enabled', 8, top + 24);
    }
  } else {
    drawPitBox(0, midTop, W, 177 - midTop, 106);
    ctx.fillStyle = th.line;
    ctx.fillRect(0, 177, W, 1);
    drawDatablock(ctx, th, status, settings, mode, blink, phase2s, 0, 178, W, top - 179, false);
  }

  // Bottom 3-slot probe table
  const tableH = H - top;
  if (food.length > 0) {
    ctx.fillStyle = th.line;
    ctx.fillRect(0, top - 1, W, 1);
    for (let i = 0; i < 3; i++) {
      const cx = i * cw;
      const sw = i === 2 ? (W - cx) : cw;
      if (i < food.length) {
        drawProbeCol(ctx, th, food[i], units, blink, phase2s, cx, top, sw, tableH);
      }
      if (i > 0) {
        ctx.fillStyle = th.line;
        ctx.fillRect(cx, top, 1, tableH);
      }
    }
  }

  ctx.restore();
  return { w: W, h: H, landscape, theme: resolvedTheme };
}

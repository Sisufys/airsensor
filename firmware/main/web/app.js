// Shared helpers for the air monitor pages (no external libraries).
'use strict';

const $ = (id) => document.getElementById(id);

async function getState() {
  const r = await fetch('/api/state', { cache: 'no-store' });
  if (!r.ok) throw new Error(r.status);
  return r.json();
}

// Send a command; admin commands need the config page's password (sent by the browser).
async function sendCmd(cmd, value, admin) {
  const body = 'cmd=' + encodeURIComponent(cmd) + '&value=' + encodeURIComponent(value ?? 'PRESS');
  const r = await fetch(admin ? '/api/admin/cmd' : '/api/cmd', {
    method: 'POST', body,
    headers: { 'Content-Type': 'application/x-www-form-urlencoded', 'X-Airmon': '1' },
  });
  toast(r.ok ? 'Sent' : 'Failed: ' + (await r.text()));
  return r.ok;
}

function toast(msg) {
  const t = $('toast');
  if (!t) return;
  t.textContent = msg;
  t.classList.add('show');
  clearTimeout(toast.timer);
  toast.timer = setTimeout(() => t.classList.remove('show'), 1800);
}

function applyDark(on) {
  document.body.classList.toggle('dark', !!on);
}

const fmt = (v, d = 0, unit = '') => (v === null || v === undefined || Number.isNaN(v)) ? '–' : v.toFixed(d) + unit;

function dewPoint(t, rh) {
  const g = Math.log(Math.max(rh, 1) / 100) + 17.62 * t / (243.12 + t);
  return 243.12 * g / (17.62 - g);
}
function absHumidity(t, rh) { // g/m3
  return 216.7 * (rh / 100) * 6.112 * Math.exp(17.62 * t / (243.12 + t)) / (273.15 + t);
}

function uptime(s) {
  const d = Math.floor(s / 86400), h = Math.floor(s / 3600) % 24, m = Math.floor(s / 60) % 60;
  return (d ? d + ' d ' : '') + h + ' h ' + m + ' min';
}

// ---------------------------------------------------------------------------
// Line chart on a canvas. series: [{label, color (CSS var name), dash, width, t0, step, data}]
// All series share the x range [x0, x1] (unix seconds, or seconds relative to now if relative).
// ---------------------------------------------------------------------------
const charts = [];

function css(name) {
  return getComputedStyle(document.body).getPropertyValue(name).trim();
}

function niceStep(span, target) {
  const raw = span / target, p = Math.pow(10, Math.floor(Math.log10(raw)));
  for (const m of [1, 2, 2.5, 5, 10]) if (m * p >= raw) return m * p;
  return 10 * p;
}

function timeLabel(t, span, relative) {
  if (relative) return Math.round(t / 3600) + ' h';
  const d = new Date(t * 1000);
  if (span <= 2 * 86400) return d.toLocaleTimeString([], { hour: '2-digit', minute: '2-digit' });
  if (span <= 10 * 86400) return d.toLocaleDateString([], { weekday: 'short', day: 'numeric' });
  if (span <= 60 * 86400) return d.toLocaleDateString([], { day: 'numeric', month: 'numeric' });
  return d.toLocaleDateString([], { month: 'short' });
}

function makeChart(canvas, opt) {
  const c = { canvas, opt, series: [], x0: 0, x1: 1, relative: false, hover: null };
  canvas.addEventListener('mousemove', (e) => { c.hover = e.offsetX; drawChart(c); });
  canvas.addEventListener('mouseleave', () => { c.hover = null; drawChart(c); });
  canvas.addEventListener('touchstart', (e) => {
    const r = canvas.getBoundingClientRect(); c.hover = e.touches[0].clientX - r.left; drawChart(c);
  }, { passive: true });
  charts.push(c);
  return c;
}

function setChart(c, series, x0, x1, relative) {
  Object.assign(c, { series, x0, x1, relative });
  drawChart(c);
}

function drawChart(c) {
  const cv = c.canvas, dpr = window.devicePixelRatio || 1;
  const W = cv.clientWidth, H = cv.clientHeight;
  if (cv.width !== Math.round(W * dpr)) { cv.width = Math.round(W * dpr); cv.height = Math.round(H * dpr); }
  const g = cv.getContext('2d');
  g.setTransform(dpr, 0, 0, dpr, 0, 0);
  g.clearRect(0, 0, W, H);
  g.font = '12px system-ui, sans-serif';
  const fg = css('--muted'), grid = css('--grid');
  const L = 46, R = 10, T = 10, B = 30, pw = W - L - R, ph = H - T - B;

  // Y range over visible values
  let lo = Infinity, hi = -Infinity;
  for (const s of c.series) for (const v of s.data) if (v !== null) { lo = Math.min(lo, v); hi = Math.max(hi, v); }
  if (c.opt.fixed) [lo, hi] = c.opt.fixed;
  if (!isFinite(lo)) {
    g.fillStyle = fg; g.textAlign = 'center';
    g.fillText('no data yet', L + pw / 2, T + ph / 2);
    return;
  }
  const minSpan = c.opt.minSpan || 1;
  if (hi - lo < minSpan) { const m = (hi + lo) / 2; lo = m - minSpan / 2; hi = m + minSpan / 2; }
  const ys = niceStep(hi - lo, 5);
  lo = Math.floor(lo / ys) * ys; hi = Math.ceil(hi / ys) * ys;
  const X = (t) => L + (t - c.x0) / (c.x1 - c.x0) * pw;
  const Y = (v) => T + ph - (v - lo) / (hi - lo) * ph;

  // Grid + labels
  g.strokeStyle = grid; g.fillStyle = fg; g.lineWidth = 1; g.textAlign = 'right'; g.textBaseline = 'middle';
  for (let v = lo; v <= hi + ys / 2; v += ys) {
    const y = Math.round(Y(v)) + 0.5;
    g.beginPath(); g.moveTo(L, y); g.lineTo(L + pw, y); g.stroke();
    g.fillText(+v.toFixed(2) + '', L - 6, y);
  }
  const span = c.x1 - c.x0;
  const tick = span <= 2 * 86400 ? 3 * 3600 : span <= 10 * 86400 ? 86400 : span <= 60 * 86400 ? 5 * 86400 : 30 * 86400;
  const tzOff = c.relative ? 0 : -new Date().getTimezoneOffset() * 60;
  g.textAlign = 'center'; g.textBaseline = 'top';
  for (let t = Math.ceil((c.x0 + tzOff) / tick) * tick - tzOff; t <= c.x1; t += tick) {
    const x = Math.round(X(t)) + 0.5;
    g.beginPath(); g.moveTo(x, T); g.lineTo(x, T + ph); g.stroke();
    g.fillText(timeLabel(t, span, c.relative), x, T + ph + 12);
  }
  if (c.opt.marker !== undefined && c.opt.marker > lo && c.opt.marker < hi) {
    g.strokeStyle = css('--bad'); g.setLineDash([3, 4]);
    g.beginPath(); g.moveTo(L, Y(c.opt.marker)); g.lineTo(L + pw, Y(c.opt.marker)); g.stroke();
    g.setLineDash([]);
  }

  // Lines (gaps where data is null or missing for more than 2 steps)
  for (const s of c.series) {
    g.strokeStyle = css(s.color); g.lineWidth = s.width || 2; g.setLineDash(s.dash ? [6, 4] : []);
    g.beginPath();
    let pen = false, lastT = 0;
    s.data.forEach((v, i) => {
      const t = s.t0 + i * s.step;
      if (v === null || t < c.x0 || t > c.x1) { pen = false; return; }
      if (pen && t - lastT <= s.step * 2) g.lineTo(X(t), Y(v)); else g.moveTo(X(t), Y(v));
      pen = true; lastT = t;
    });
    g.stroke();
  }
  g.setLineDash([]);

  // Hover: values of each series nearest to the pointer
  if (c.hover !== null && c.hover >= L && c.hover <= L + pw) {
    const t = c.x0 + (c.hover - L) / pw * span;
    g.strokeStyle = fg; g.lineWidth = 1;
    g.beginPath(); g.moveTo(c.hover + 0.5, T); g.lineTo(c.hover + 0.5, T + ph); g.stroke();
    const lines = [timeLabel(t, Math.min(span, 86400), c.relative) +
                   (span > 2 * 86400 && !c.relative ? ' ' + new Date(t * 1000).toLocaleDateString() : '')];
    for (const s of c.series) {
      const i = Math.round((t - s.t0) / s.step);
      const v = s.data[i];
      if (v !== null && v !== undefined) lines.push(s.label + ': ' + v.toFixed(c.opt.decimals ?? 1) + (c.opt.unit || ''));
    }
    const w = Math.max(...lines.map((l) => g.measureText(l).width)) + 14;
    const bx = c.hover + w + 12 > W ? c.hover - w - 8 : c.hover + 8;
    g.fillStyle = css('--card'); g.strokeStyle = css('--line');
    g.fillRect(bx, T + 4, w, lines.length * 16 + 8); g.strokeRect(bx, T + 4, w, lines.length * 16 + 8);
    g.fillStyle = css('--fg'); g.textAlign = 'left'; g.textBaseline = 'top';
    lines.forEach((l, k) => g.fillText(l, bx + 7, T + 9 + k * 16));
  }
}

window.addEventListener('resize', () => charts.forEach(drawChart));

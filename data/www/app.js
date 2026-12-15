// Wakey web UI – vanilla JS, no build step.
'use strict';
const $ = (s, r = document) => r.querySelector(s);
const $$ = (s, r = document) => [...r.querySelectorAll(s)];
const el = (tag, attrs = {}, ...kids) => {
  const e = document.createElement(tag);
  for (const [k, v] of Object.entries(attrs)) {
    if (k === 'class') e.className = v;
    else if (k.startsWith('on')) e.addEventListener(k.slice(2), v);
    else if (v !== undefined && v !== null && v !== false) e.setAttribute(k, v);
  }
  for (const k of kids.flat()) if (k != null) e.append(k.nodeType ? k : document.createTextNode(k));
  return e;
};
const hex = (n, w) => n.toString(16).toUpperCase().padStart(w, '0');
const idStr = (id, ext) => hex(id, ext ? 8 : 3);

// F-series module lookup. idMap: frame ID -> {n: message, m: module} (from the DBC).
let idMap = {};
fetch('ids.json').then(r => r.json()).then(j => idMap = j).catch(() => { });
const DIAG = { 0x10: 'ZGW', 0x40: 'CAS', 0x60: 'KOMBI', 0x63: 'Head unit', 0x12: 'DME', 0x18: 'EGS', 0x29: 'DSC', 0x01: 'ACSM', 0x72: 'FRM', 0x00: 'JBE', 0x35: 'TCB' };
const diagName = a => DIAG[a] || '0x' + hex(a, 2);
// Returns {m: module label, n: message name, title: tooltip} for a frame.
function moduleFor(f) {
  if (f.id === 0x6F1) { const t = diagName(f.data?.[0] ?? 0); return { m: '→ ' + t, n: 'diagnostic request', title: `UDS request to ${t}` }; }
  if (f.id >= 0x600 && f.id <= 0x6FF) { const t = diagName(f.id - 0x600); return { m: '← ' + t, n: 'diagnostic response', title: `UDS response from ${t}` }; }
  if (f.id >= 0x500 && f.id <= 0x5FF) { const a = f.id - 0x500; const n = diagName(a); return { m: n !== ('0x' + hex(a, 2)) ? n : 'NM node ' + hex(a, 2), n: 'network management', title: 'AUTOSAR NM, node 0x' + hex(a, 2) }; }
  const e = idMap[hex(f.id, 3)];
  if (e) return { m: e.m || '', n: e.n || '', title: e.n ? `${e.n} (${e.m || '?'})` : e.m };
  const pm = profile?.messages?.find(x => x.id === f.id);   // fall back to the loaded profile
  if (pm) return { m: pm.name, n: '', title: pm.name };
  return { m: '', n: '', title: '' };
}

function toast(msg, err = false) {
  const t = el('div', { class: err ? 'err' : '' }, msg);
  $('#toast').append(t);
  setTimeout(() => t.remove(), err ? 6000 : 2500);
}
async function api(path, body, method) {
  const opt = body === undefined ? { method: method || 'GET' } :
    { method: method || 'POST', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify(body) };
  const r = await fetch(path, opt);
  let j = {};
  try { j = await r.json(); } catch { /* not json */ }
  if (!r.ok || j.ok === false) { const m = j.error || r.statusText; toast(m, true); throw new Error(m); }
  return j;
}

// ------------------------------------------------------------------ state
let profile = null, status = null, settings = null;
const busNames = ['A', 'B'];

// ------------------------------------------------------------------ tabs
$$('#tabs button').forEach(b => b.onclick = () => {
  $$('#tabs button').forEach(x => x.classList.toggle('active', x === b));
  $$('.tab').forEach(t => t.classList.toggle('active', t.id === 'tab-' + b.dataset.tab));
  localStorage.setItem('wakey.tab', b.dataset.tab);
  if (b.dataset.tab === 'replay') loadLogs();
  if (b.dataset.tab === 'profile') loadProfiles();
  if (b.dataset.tab === 'settings') loadSettings();
});
try { const t = localStorage.getItem('wakey.tab'); if (t) $(`#tabs button[data-tab="${t}"]`)?.click(); } catch { }

// ------------------------------------------------------------------ profile UI
async function loadProfile() {
  profile = await api('/api/profile');
  $('#profTitle').textContent = profile.title || profile.name;
  $('#profDesc').textContent = profile.description || '';
  buildIgnition();
  buildControls();
  buildMsgTable();
  $('#outCard').hidden = !profile.outputs.length;
  $('#outputs').replaceChildren(...profile.outputs.map(o => el('span', { class: 'outpill' }, el('span', { class: 'dot' }), `${o.name} · GPIO${o.gpio}`)));
}

function updateBanner() {
  const want = profile?.bitrate || [];
  const bad = status.buses.map((b, i) => want[i] && want[i] !== b.bitrate ? i : -1).filter(i => i >= 0);
  const box = $('#banner');
  box.hidden = !bad.length;
  if (!bad.length) return;
  box.replaceChildren(
    el('span', {}, `This profile expects ${bad.map(i => `bus ${'AB'[i]} at ${want[i] / 1000} kbit/s (now ${status.buses[i].bitrate / 1000})`).join(' and ')}.`),
    el('button', { onclick: async () => {
      const s = await api('/api/settings');
      await api('/api/settings', { bus: s.bus.map((b, i) => ({ ...b, bitrate: want[i] || b.bitrate })) });
      toast('Bitrates saved – Wakey is rebooting');
    } }, 'Apply & reboot'));
}

// Warn when Wakey is sending on a bus but nothing answers there — the classic
// "modules on the other channel / A and B swapped" bench mistake.
const wire = { since: 0, base: null };
function updateWiring() {
  const box = $('#wireBanner');
  if (!status.sim || status.sleeping) { wire.base = null; box.hidden = true; return; }
  const now = performance.now();
  if (!wire.base) { wire.base = status.buses.map(b => ({ rx: b.rx, tx: b.tx })); wire.since = now; box.hidden = true; return; }
  if (now - wire.since < 4000) return;                 // grace period after sending starts
  const info = status.buses.map((b, i) => ({
    i, name: b.name,
    txGrew: !b.listen && (b.tx - wire.base[i].tx) > 2, // Wakey is actually sending here
    rxGrew: (b.rx - wire.base[i].rx) > 0,              // something is answering here
  }));
  const silent = info.filter(x => x.txGrew && !x.rxGrew);
  const alive = info.filter(x => x.rxGrew);
  box.hidden = !silent.length;
  if (!silent.length) return;
  const sName = silent.map(x => `bus ${'AB'[x.i]} (${x.name})`).join(' and ');
  let msg = `${sName}: Wakey is sending but nothing is coming back — no module is answering on that channel.`;
  if (alive.length) msg += ` Traffic is arriving on bus ${alive.map(x => 'AB'[x.i]).join('/')} instead, so the modules are on the other channel — swap the CAN wires, or move the frames to that bus.`;
  else msg += ` Check power and wiring: CANH/CANL and SGND to KL31, and that the bus is actually connected.`;
  box.replaceChildren(el('span', {}, msg));
}

function termControl() {
  return profile.controls.findIndex(c => c.key === profile.ignition.control);
}

function buildIgnition() {
  const box = $('#ignition');
  box.innerHTML = '';
  const ti = termControl();
  if (ti < 0) { box.append(el('p', { class: 'hint' }, 'This profile has no ignition control.')); return; }
  profile.controls[ti].options.forEach((name, i) => {
    box.append(el('button', {
      'data-i': i, onclick: () => api('/api/ignition', { state: name, sim: true })
    }, name));
  });
  const ig = profile.ignition;
  $('#ignHint').textContent = (ig.start >= 0 ? `“${profile.controls[ti].options[ig.start]}” cranks for ${ig.crank_ms} ms, then runs.` : '') +
    (ig.sleep_after_s ? ` Bus sleeps ${ig.sleep_after_s} s after off.` : '');
}

function buildControls() {
  const box = $('#controls');
  box.innerHTML = '';
  const groups = new Map();
  const ti = termControl();
  profile.controls.forEach((c, i) => {
    if (i === ti) return;
    const g = c.group || 'Signals';
    if (!groups.has(g)) groups.set(g, []);
    groups.get(g).push([c, i]);
  });
  for (const [g, list] of groups) {
    const card = el('div', { class: 'card' }, el('h3', {}, g));
    for (const [c, i] of list) card.append(controlRow(c, i));
    box.append(card);
  }
}

const sendCtl = (() => {
  const timers = {};
  return (key, value) => {
    clearTimeout(timers[key]);
    timers[key] = setTimeout(() => api('/api/control', { key, value }).catch(() => { }), 60);
  };
})();

function controlRow(c, i) {
  const row = el('div', { class: 'ctl', 'data-i': i });
  if (c.type === 'select' && c.options.length > 6) {
    row.append(el('span', {}, c.label));
    row.append(el('select', { class: 'dd', onchange: e => api('/api/control', { key: c.key, value: +e.target.value }) },
      c.options.map((o, k) => el('option', { value: k }, o))));
  } else if (c.type === 'select') {
    row.append(el('span', {}, c.label));
    row.append(el('span', { class: 'val' }));
    row.append(el('div', { class: 'seg' }, c.options.map((o, k) =>
      el('button', { 'data-k': k, onclick: () => api('/api/control', { key: c.key, value: k }) }, o))));
  } else if (c.type === 'toggle') {
    row.append(el('span', {}, c.label));
    row.append(el('button', { class: 'tog', onclick: e => api('/api/control', { key: c.key, value: e.target.classList.contains('active') ? 0 : 1 }) }, 'OFF'));
  } else {
    const val = el('span', { class: 'val' });
    const r = el('input', { type: 'range', min: c.min, max: c.max, step: c.step, value: c.default });
    r.oninput = () => { val.textContent = fmt(r.value, c); r.dataset.busy = Date.now(); sendCtl(c.key, +r.value); };
    row.append(el('span', {}, c.label), val, r);
  }
  return row;
}
const fmt = (v, c) => `${(+v).toFixed(c.step < 1 ? (c.step < 0.1 ? 2 : 1) : 0)} ${c.unit || ''}`.trim();

function updateControls() {
  if (!profile || !status) return;
  const ti = termControl();
  if (ti >= 0) {
    const cur = status.values[ti];
    $$('#ignition button').forEach(b => {
      b.classList.toggle('active', +b.dataset.i === cur);
      b.classList.toggle('cranking', status.cranking && +b.dataset.i === cur);
    });
  }
  $$('#controls .ctl').forEach(row => {
    const i = +row.dataset.i, c = profile.controls[i], v = status.values[i];
    const dd = $('select.dd', row);
    if (dd) {
      if (document.activeElement !== dd) dd.value = v;
    } else if (c.type === 'select') {
      $$('.seg button', row).forEach(b => b.classList.toggle('active', +b.dataset.k === v));
      $('.val', row).textContent = c.options[v] ?? v;
    } else if (c.type === 'toggle') {
      const b = $('.tog', row);
      b.classList.toggle('active', !!v);
      b.textContent = v ? 'ON' : 'OFF';
    } else {
      const r = $('input', row);
      if (!r.dataset.busy || Date.now() - r.dataset.busy > 800) { r.value = v; $('.val', row).textContent = fmt(v, c); }
    }
  });
}

function buildMsgTable() {
  const tb = $('#msgTable tbody');
  tb.innerHTML = '';
  const ti = termControl();
  profile.messages.forEach((m, i) => {
    const states = ti >= 0 ? profile.controls[ti].options.filter((_, k) => (m.active >>> k) & 1) : [];
    tb.append(el('tr', { 'data-i': i },
      el('td', {}, el('input', { type: 'checkbox', onchange: e => api('/api/message', { index: i, enabled: e.target.checked }) })),
      el('td', { title: states.length ? 'Active in: ' + states.join(', ') : '' }, m.name, m.note ? el('div', { class: 'note' }, m.note) : null),
      el('td', { class: 'mono' }, idStr(m.id, m.ext)),
      el('td', {}, el('select', { onchange: e => api('/api/message', { index: i, bus: +e.target.value }) },
        el('option', { value: 0 }, 'A'), el('option', { value: 1 }, 'B'))),
      el('td', {}, m.event ? el('span', {}, m.period ? `on wake + ${m.period} ms ` : 'on wake ',
        el('button', { class: 'mini', onclick: () => api('/api/message', { index: i, send: true }).then(() => toast('Sent')) }, 'Send')) : m.period + ' ms'),
      el('td', { class: 'mono' }),
      el('td', { class: 'mono' })));
  });
}

function updateMsgTable() {
  if (!$('#tab-frames').classList.contains('active')) return;
  $$('#msgTable tbody tr').forEach(tr => {
    const m = status.msgs[+tr.dataset.i];
    if (!m) return;
    const [en, bus, data, cnt] = m;
    const cb = $('input', tr), sel = $('select', tr);
    if (document.activeElement !== cb) cb.checked = !!en;
    if (document.activeElement !== sel) sel.value = bus;
    tr.children[5].textContent = data;
    tr.children[6].textContent = cnt;
  });
}

// ------------------------------------------------------------------ header
$('#simBtn').onclick = () => api('/api/sim', { on: !status?.sim });
$('#driveEnable').onchange = e => api('/api/drive', { on: e.target.checked });

const rate = { last: 0, prev: null, vals: [[0, 0], [0, 0]] };
function updateHeader() {
  const b = $('#simBtn');
  b.classList.toggle('on', status.sim);
  b.textContent = status.sim ? (status.sleeping ? 'BUS ASLEEP' : 'SENDING ON') : 'SENDING OFF';
  if (!$('#driveEnable').matches(':focus')) $('#driveEnable').checked = !!status.drive;
  const now = performance.now();
  if (rate.prev && now - rate.last > 900) {
    const dt = (now - rate.last) / 1000;
    status.buses.forEach((s, i) => rate.vals[i] = [(s.rx - rate.prev[i].rx) / dt, (s.tx - rate.prev[i].tx) / dt]);
    rate.prev = status.buses.map(s => ({ rx: s.rx, tx: s.tx }));
    rate.last = now;
  } else if (!rate.prev) { rate.prev = status.buses.map(s => ({ rx: s.rx, tx: s.tx })); rate.last = now; }
  $('#busPills').innerHTML = '';
  status.buses.forEach((s, i) => {
    busNames[i] = `${'AB'[i]} ${s.name}`;
    const [rx, tx] = rate.vals[i];
    $('#busPills').append(el('span', { class: 'pill', title: `${s.state}${s.err ? ' – ' + s.err : ''}\nTEC ${s.tec} REC ${s.rec}\nTX errors ${s.txErr}, RX drops ${s.rxDrop}` },
      el('span', { class: 'dot ' + s.state }),
      el('b', { class: 'b' + i }, busNames[i]),
      `${s.bitrate / 1000}k${s.listen ? ' listen' : ''}`,
      el('span', { class: 'hint' }, `rx ${rx.toFixed(0)}/s tx ${tx.toFixed(0)}/s`)));
  });
  ['#snBus option[value="0"]', '#snBus option[value="1"]'].forEach((s, i) => $(s).textContent = busNames[i]);
  $('#selfTestRes').textContent = status.selftest;
  const r = status.replay;
  $('#rpStatus').textContent = r.active ? `▶ ${r.file}: ${r.sent} frames sent, ${r.size ? Math.round(100 * r.pos / r.size) : 0} %`
    : (r.err ? 'Error: ' + r.err : (r.file ? `Finished ${r.file} (${r.sent} frames)` : 'Idle'));
  updatePeriodic();
  updateRdc(status.rdc);
}

// ------------------------------------------------------------------ RDC / TPMS
let rdcInit = false;
function updateRdc(r) {
  if (!r) return;
  if (!rdcInit) {               // populate the form once from the device
    rdcInit = true;
    $('#rdcEnable').checked = !!r.enabled;
    for (let i = 0; i < 4; i++) {
      if (!$(`#rdcP${i}`).matches(':focus')) $(`#rdcP${i}`).value = (r.pressure?.[i] ?? 2.5);
      if (!$(`#rdcT${i}`).matches(':focus')) $(`#rdcT${i}`).value = (r.temp?.[i] ?? 25);
    }
  }
  let s;
  if (!r.enabled) s = 'off';
  else if (!r.served) s = 'on · waiting for the cluster/CID to poll…';
  else s = `on · answered ${r.served} read(s) · last from 0x${(r.lastReq || 0).toString(16).toUpperCase()} ` +
           `(DID 0x${(r.lastDid || 0).toString(16).toUpperCase()}) on bus ${'AB'[r.lastBus] || '?'}`;
  $('#rdcStat').textContent = s;
}
function rdcPayload() {
  const pressure = [], temp = [];
  for (let i = 0; i < 4; i++) { pressure.push(+$(`#rdcP${i}`).value); temp.push(+$(`#rdcT${i}`).value); }
  return { enabled: $('#rdcEnable').checked, pressure, temp };
}
$('#rdcApply').onclick = () => api('/api/rdc', rdcPayload()).then(() => toast('RDC updated'));
$('#rdcEnable').onchange = () => api('/api/rdc', rdcPayload());

// ------------------------------------------------------------------ sniffer
const SN = {
  ids: new Map(), stream: [], paused: false, rec: null, sel: null,
  tsHi: 0, tsLast: 0, total: 0, filter: null,
};
const STREAM_MAX = 3000, REC_MAX = 2_000_000;

function parseFilter(s) {
  const inc = [], exc = [];
  for (let tok of s.split(/[\s,]+/).filter(Boolean)) {
    const neg = tok.startsWith('!');
    if (neg) tok = tok.slice(1);
    const [a, b] = tok.split('-').map(x => parseInt(x, 16));
    if (isNaN(a)) continue;
    (neg ? exc : inc).push([a, isNaN(b) ? a : b]);
  }
  if (!inc.length && !exc.length) return null;
  return id => (!inc.length || inc.some(([a, b]) => id >= a && id <= b)) && !exc.some(([a, b]) => id >= a && id <= b);
}
$('#snFilter').oninput = e => { SN.filter = parseFilter(e.target.value); renderSniffer(true); };
$('#snBus').onchange = $('#snDir').onchange = $('#snMode').onchange = () => renderSniffer(true);
$('#snPause').onclick = e => { SN.paused = !SN.paused; e.target.textContent = SN.paused ? 'Resume' : 'Pause'; };
$('#snClear').onclick = () => { SN.ids.clear(); SN.stream = []; SN.sel = null; $('#snDetail').hidden = true; renderSniffer(true); };

function onFrames(buf) {
  const dv = new DataView(buf);
  const n = buf.byteLength / 20;
  for (let i = 0; i < n; i++) {
    const o = i * 20;
    let ts = dv.getUint32(o, true);
    // unwrap 32-bit microsecond counter
    if (ts < SN.tsLast && SN.tsLast - ts > 0x80000000) SN.tsHi += 0x100000000;
    SN.tsLast = ts;
    const t = (SN.tsHi + ts) / 1e6;
    const f = {
      t, id: dv.getUint32(o + 4, true), bus: dv.getUint8(o + 8), dir: dv.getUint8(o + 9),
      dlc: dv.getUint8(o + 10), flags: dv.getUint8(o + 11),
      data: new Uint8Array(buf.slice(o + 12, o + 12 + Math.min(8, dv.getUint8(o + 10))))
    };
    SN.total++;
    if (SN.rec) recordFrame(f);
    if (SN.paused) continue;
    const key = f.bus * 0x100000000 + f.id + (f.dir ? 0.5 : 0);
    let e = SN.ids.get(key);
    if (!e) { e = { ...f, count: 0, period: 0, chg: new Float64Array(8), prev: null, flips: new Uint8Array(8) }; SN.ids.set(key, e); }
    else {
      const dt = f.t - e.t;
      e.period = e.period ? e.period * 0.8 + dt * 0.2 : dt;
      for (let k = 0; k < f.dlc; k++) if (e.data[k] !== f.data[k]) { e.chg[k] = performance.now(); e.flips[k] |= e.data[k] ^ f.data[k]; }
      e.prev = e.data;
    }
    e.count++; e.t = f.t; e.data = f.data; e.dlc = f.dlc; e.flags = f.flags;
    SN.stream.push(f);
  }
  if (SN.stream.length > STREAM_MAX) SN.stream.splice(0, SN.stream.length - STREAM_MAX);
}

function passes(f) {
  const b = $('#snBus').value, d = $('#snDir').value;
  if (b !== 'all' && f.bus !== +b) return false;
  if (d === 'rx' && f.dir) return false;
  if (d === 'tx' && !f.dir) return false;
  return !SN.filter || SN.filter(f.id);
}
const dataCells = (f, chg) => {
  const td = el('td', { class: 'data' });
  const now = performance.now();
  for (let k = 0; k < 8; k++) {
    const s = el('span', {}, k < f.dlc ? hex(f.data[k], 2) : '');
    if (chg && now - chg[k] < 250) s.className = 'chg';
    td.append(s);
  }
  return td;
};

let lastMode = '';
function renderSniffer(force) {
  if (!$('#tab-sniff').classList.contains('active') && !force) return;
  const mode = $('#snMode').value, thead = $('#snTable thead'), tb = $('#snTable tbody');
  if (mode !== lastMode) {
    thead.innerHTML = mode === 'table'
      ? '<tr><th>Bus</th><th>Dir</th><th>ID</th><th>Module</th><th>DLC</th><th>Data</th><th>Period</th><th>Count</th></tr>'
      : '<tr><th>Time</th><th>Bus</th><th>Dir</th><th>ID</th><th>Module</th><th>DLC</th><th>Data</th></tr>';
    lastMode = mode;
  }
  const dirCell = f => el('td', { class: f.dir ? 'tx' : '', title: f.dir ? 'sent by Wakey' : 'received from the bus' }, f.dir ? 'TX' : 'RX');
  const modCell = f => { const x = moduleFor(f); return el('td', { class: 'mod', title: x.title }, x.m); };
  const rows = [];
  if (mode === 'table') {
    const list = [...SN.ids.entries()].filter(([, e]) => passes(e)).sort((a, b) => a[0] - b[0]);
    for (const [key, e] of list) {
      rows.push(el('tr', { class: SN.sel === key ? 'sel' : '', onclick: () => { SN.sel = key; renderDetail(); renderSniffer(true); } },
        el('td', { class: 'b' + e.bus }, 'AB'[e.bus]), dirCell(e),
        el('td', {}, idStr(e.id, e.flags & 1)), modCell(e), el('td', {}, e.dlc), dataCells(e, e.chg),
        el('td', {}, e.period ? (e.period * 1000).toFixed(0) + ' ms' : ''), el('td', {}, e.count)));
    }
  } else {
    const list = SN.stream.filter(passes).slice(-400).reverse();
    for (const f of list) {
      rows.push(el('tr', {}, el('td', {}, f.t.toFixed(4)), el('td', { class: 'b' + f.bus }, 'AB'[f.bus]),
        dirCell(f), el('td', {}, idStr(f.id, f.flags & 1)), modCell(f),
        el('td', {}, f.dlc), dataCells(f)));
    }
  }
  tb.replaceChildren(...rows);
  $('#snInfo').textContent = `${SN.ids.size} IDs · ${SN.total} frames${status?.drops ? ` · ${status.drops} dropped` : ''}`;
  if (SN.sel !== null) renderDetail();
}

function renderDetail() {
  const e = SN.ids.get(SN.sel), box = $('#snDetail');
  if (!e) { box.hidden = true; return; }
  box.hidden = false;
  const bits = el('div', { class: 'bits' }, el('div', { class: 'h' }, ''), [7, 6, 5, 4, 3, 2, 1, 0].map(b => el('div', { class: 'h' }, b)));
  for (let k = 0; k < e.dlc; k++) {
    bits.append(el('div', { class: 'h' }, 'B' + k));
    for (let b = 7; b >= 0; b--) {
      const one = (e.data[k] >> b) & 1, flip = (e.flips[k] >> b) & 1;
      bits.append(el('div', { class: flip ? 'flip' : one ? 'one' : '' }, one));
    }
  }
  box.replaceChildren(
    el('h3', {}, `${'AB'[e.bus]} ${e.dir ? 'TX' : 'RX'} 0x${idStr(e.id, e.flags & 1)}`),
    (() => { const x = moduleFor(e); return x.m || x.n ? el('div', { class: 'mod' }, `${x.m}${x.n ? ' · ' + x.n : ''}`) : null; })(),
    el('div', {}, `count ${e.count} · period ${e.period ? (e.period * 1000).toFixed(1) : '–'} ms`),
    el('div', {}, 'now:  ' + [...e.data].map(x => hex(x, 2)).join(' ')),
    el('div', {}, 'prev: ' + (e.prev ? [...e.prev].map(x => hex(x, 2)).join(' ') : '–')),
    bits,
    el('p', { class: 'hint' }, 'Orange bits have changed since you selected this ID or last reset.'),
    el('div', { class: 'form' },
      el('button', { onclick: () => { e.flips.fill(0); renderDetail(); } }, 'Reset bit history'),
      el('button', { onclick: () => fillSend(e) }, 'Copy to Send'),
      el('button', { onclick: () => { SN.sel = null; box.hidden = true; renderSniffer(true); } }, 'Close')));
}

function fillSend(e) {
  const f = $('#sendForm');
  f.bus.value = e.bus; f.id.value = idStr(e.id, e.flags & 1);
  f.data.value = [...e.data].map(x => hex(x, 2)).join(' '); f.ext.checked = !!(e.flags & 1);
  $('#tabs button[data-tab="send"]').click();
}

// recording (candump log format, can0 = bus A, can1 = bus B)
$('#snRec').onclick = () => {
  if (SN.rec) { stopRec(); return; }
  SN.rec = { lines: [], start: new Date() };
  $('#snRec').classList.add('on'); $('#snRec').textContent = '■ Stop';
  $('#recBar').hidden = false;
};
function recordFrame(f) {
  if (SN.rec.lines.length >= REC_MAX) { stopRec(); toast('Recording stopped at 2M frames'); return; }
  const unix = SN.rec.start.getTime() / 1000 + (f.t - (SN.rec.t0 ??= f.t));
  const data = f.flags & 2 ? 'R' : [...f.data].map(x => hex(x, 2)).join('');
  SN.rec.lines.push(`(${unix.toFixed(6)}) can${f.bus} ${idStr(f.id, f.flags & 1)}#${data}${f.dir ? ' T' : ''}`);
}
function stopRec() {
  if (!SN.rec) return;
  SN.rec.stopped = true;
  $('#snRec').classList.remove('on'); $('#snRec').textContent = '● Record';
  const r = SN.rec; SN.rec = null; SN.lastRec = r;
}
setInterval(() => {
  const r = SN.rec || SN.lastRec;
  if (r) $('#recInfo').textContent = `${SN.rec ? 'Recording' : 'Recorded'}: ${r.lines.length} frames`;
}, 300);
const recName = () => {
  const r = SN.rec || SN.lastRec, d = r.start;
  const p = n => String(n).padStart(2, '0');
  return `wakey-${d.getFullYear()}${p(d.getMonth() + 1)}${p(d.getDate())}-${p(d.getHours())}${p(d.getMinutes())}${p(d.getSeconds())}.log`;
};
const recBlob = () => new Blob([(SN.rec || SN.lastRec).lines.join('\n') + '\n'], { type: 'text/plain' });
$('#recSave').onclick = () => {
  const a = el('a', { href: URL.createObjectURL(recBlob()), download: recName() });
  document.body.append(a); a.click(); a.remove();
};
$('#recUpload').onclick = async () => {
  stopRec();
  const fd = new FormData();
  fd.append('f', recBlob(), recName());
  const r = await fetch('/api/logs', { method: 'POST', body: fd });
  toast(r.ok ? 'Saved to Wakey – see the Replay tab' : 'Upload failed', !r.ok);
};
$('#recDiscard').onclick = () => { stopRec(); SN.lastRec = null; $('#recBar').hidden = true; };

// ------------------------------------------------------------------ send
$('#sendForm').onsubmit = e => {
  e.preventDefault();
  const f = e.target;
  api('/api/send', { bus: +f.bus.value, id: f.id.value.trim(), data: f.data.value, ext: f.ext.checked, period: +f.period.value })
    .then(() => toast(+f.period.value ? 'Periodic frame added' : 'Sent'));
};
let perSig = '';
function updatePeriodic() {
  const sig = JSON.stringify(status.periodic);
  if (sig === perSig) return;
  perSig = sig;
  $('#perTable tbody').replaceChildren(...status.periodic.map((p, i) => el('tr', {},
    el('td', { class: 'b' + p.bus }, 'AB'[p.bus]), el('td', {}, idStr(p.id, p.ext)), el('td', {}, p.data),
    el('td', {}, p.period + ' ms'), el('td', {}, el('button', { onclick: () => api('/api/periodic/delete', { index: i }) }, 'Remove')))));
}
$('#selfTest').onclick = () => api('/api/selftest', {});

// check-control tester: 0x5C0 = 40 <id_lo> <id_hi> 29/28 FF FF FF FF (set/clear)
const CC = [['Seatbelt', 0x4D], ['Door open', 0x0F], ['Park brake (yellow)', 0x18], ['Park brake (red)', 0x47],
  ['Check engine', 0x22], ['DSC fault', 0x23], ['DSC off', 0x24], ['Tyre pressure', 0x55], ['Washer fluid low', 0x5B],
  ['Brake pad wear', 0x53], ['Battery/charging', 0x30], ['Oil level', 0x2D], ['Airbag', 0x26]];
if ($('#ccSel')) {
  $('#ccSel').replaceChildren(...CC.map(([n, id]) => el('option', { value: id }, `${n} (0x${hex(id, 2)})`)));
  const ccId = () => { const c = $('#ccCustom').value.trim(); return c ? parseInt(c, 16) : +$('#ccSel').value; };
  const ccSend = op => {   // op: 0x29 set, 0x28 clear
    const id = ccId();
    api('/api/send', { bus: +$('#ccBus').value, id: '5C0', data: `40 ${hex(id & 0xFF, 2)} ${hex((id >> 8) & 0xFF, 2)} ${hex(op, 2)} FF FF FF FF` })
      .then(() => toast(`Check-control ${op === 0x29 ? 'set' : 'cleared'}: 0x${hex(id, 2)}`));
  };
  $('#ccSet').onclick = () => ccSend(0x29);
  $('#ccClear').onclick = () => ccSend(0x28);
}

// ------------------------------------------------------------------ diagnosis (UDS)
$('#vinScan').onclick = () => api('/api/uds-scan', {}).then(() => toast('Reading VIN from all modules…'));
$('#udsSend').onclick = () => {
  const bus = $('#udsBus').value;
  api('/api/uds', { ecu: $('#udsEcu').value.trim(), bus: bus === '' ? null : +bus, data: $('#udsReq').value });
};
$('#udsClear').onclick = () => api('/api/uds-clear', {});
$('#vinWriteBtn').onclick = () => {
  const vin = $('#vinWrite').value.trim().toUpperCase();
  if (vin.length !== 17) { toast('VIN must be exactly 17 characters', true); return; }
  const bus = $('#vinBus').value;
  if (!confirm(`Write VIN ${vin} to ECU 0x${$('#vinEcu').value.trim()}?\n\nThis changes the module's stored VIN and cannot be undone from here.`)) return;
  api('/api/uds-write-vin', { vin, ecu: $('#vinEcu').value.trim(), bus: bus === '' ? null : +bus, session: $('#vinSession').checked, confirm: true })
    .then(() => toast('VIN write sent — check the result row'));
};
let udsSig = '';
function updateUds() {
  const u = status.uds;
  if (!u) return;
  $('#udsBusy').textContent = u.busy ? `working… (${u.pending} queued)` : '';
  const sig = JSON.stringify(u.results);
  if (sig === udsSig) return;
  udsSig = sig;
  const hx = n => n.toString(16).toUpperCase().padStart(2, '0');
  $('#udsTable tbody').replaceChildren(...u.results.slice().reverse().map(r => el('tr', {},
    el('td', {}, `${hx(r.ecu)} ${r.name || ''}`),
    el('td', {}, r.bus === 255 ? '–' : 'AB'[r.bus]),
    el('td', { class: 'mono' }, r.req),
    el('td', { class: r.ok ? 'mono' : '', style: r.ok ? '' : 'color:var(--bad)' }, r.ok ? (r.text || '(no text)') : r.err),
    el('td', { class: 'mono', style: 'white-space:normal;max-width:360px' }, r.resp))));
  const vins = [...new Set(u.results.filter(r => r.ok && r.req === '22 F1 90' && r.text.length >= 7).map(r => r.text))];
  const warn = $('#vinWarn');
  warn.hidden = vins.length < 2;
  if (vins.length > 1) warn.textContent = `The modules report ${vins.length} different VINs: ${vins.join(' · ')}`;
}

// ------------------------------------------------------------------ replay
async function loadLogs() {
  const j = await api('/api/logs');
  $('#fsInfo').textContent = `${(j.fsUsed / 1048576).toFixed(1)} / ${(j.fsTotal / 1048576).toFixed(1)} MB used`;
  $('#logTable tbody').replaceChildren(...j.logs.map(l => el('tr', {},
    el('td', { class: 'mono' }, l.name), el('td', {}, (l.size / 1024).toFixed(1) + ' kB'),
    el('td', {},
      el('button', { onclick: () => api('/api/replay', { name: l.name, mode: +$('#rpMode').value, loop: $('#rpLoop').checked, skipSim: $('#rpSkip').checked, speed: +$('#rpSpeed').value }) }, '▶ Replay'), ' ',
      el('a', { href: '/logs/' + l.name, download: l.name }, el('button', {}, 'Download')), ' ',
      el('button', { onclick: async () => { if (confirm('Delete ' + l.name + '?')) { await api('/api/log-delete', { name: l.name }); loadLogs(); } } }, 'Delete')))));
}
$('#upForm').onsubmit = async e => {
  e.preventDefault();
  const file = e.target.f.files[0];
  if (!file) return;
  const fd = new FormData(); fd.append('f', file, file.name);
  const r = await fetch('/api/logs', { method: 'POST', body: fd });
  toast(r.ok ? 'Uploaded' : 'Upload failed', !r.ok);
  loadLogs();
};
$('#rpStop').onclick = () => api('/api/replay-stop', {});

// ------------------------------------------------------------------ profiles
async function loadProfiles() {
  const j = await api('/api/profiles');
  $('#profTable tbody').replaceChildren(...j.profiles.map(p => el('tr', {},
    el('td', { class: 'mono' }, p.name + (p.name === j.active ? '  ✓ active' : '')),
    el('td', {}, (p.size / 1024).toFixed(1) + ' kB'),
    el('td', {},
      el('button', { onclick: async () => { await api('/api/profile/load', { name: p.name }); toast('Loaded ' + p.name); loadProfiles(); loadProfile(); } }, 'Load'), ' ',
      el('button', { onclick: () => editProfile(p.name) }, 'Edit'), ' ',
      el('button', { onclick: async () => { if (confirm('Delete ' + p.name + '?')) { await api('/api/profile/delete', { name: p.name }); loadProfiles(); } } }, 'Delete')))));
  if (!$('#editor').value && j.active) editProfile(j.active);
}
async function editProfile(name) {
  const r = await fetch(`/profiles/${name}.json`, { cache: 'no-store' });
  $('#editor').value = await r.text();
  $('#edName').value = name;
}
$('#edSave').onclick = async () => {
  const name = $('#edName').value.trim();
  try { JSON.parse($('#editor').value); } catch (e) { $('#edMsg').textContent = 'JSON error: ' + e.message; return; }
  const r = await fetch('/api/profile/save?name=' + encodeURIComponent(name), { method: 'POST', body: $('#editor').value });
  const j = await r.json().catch(() => ({}));
  $('#edMsg').textContent = j.ok ? 'Saved ✓' : 'Error: ' + (j.error || r.statusText);
  if (j.ok) { loadProfiles(); if (name === profile.name) loadProfile(); }
};
$('#editor').addEventListener('keydown', e => {
  if (e.key === 'Tab') { e.preventDefault(); document.execCommand('insertText', false, '  '); }
});

// ------------------------------------------------------------------ settings
const BITRATES = [50000, 100000, 125000, 250000, 500000, 800000, 1000000];
async function loadSettings() {
  settings = await api('/api/settings');
  const f = $('#setForm');
  $('#busCfg').replaceChildren(...settings.bus.map((b, i) => el('fieldset', {},
    el('legend', {}, i ? 'Bus B – ESP32 TWAI' : 'Bus A – MCP2518FD'),
    el('label', {}, 'Name ', el('input', { name: `b${i}name`, value: b.name })),
    el('label', {}, 'Bitrate ', el('select', { name: `b${i}br` }, BITRATES.map(r => el('option', { value: r, selected: r === b.bitrate }, r / 1000 + ' kbit/s')))),
    el('label', { class: 'chk' }, el('input', { type: 'checkbox', name: `b${i}lo`, checked: b.listen }), ' Listen-only (sniff without ACK/TX)'))));
  const ti = profile ? termControl() : -1;
  const states = ti >= 0 ? profile.controls[ti].options : [];
  const cur = settings.autoIgnition || '';
  f.autoIgnition.replaceChildren(el('option', { value: '' }, 'profile default'),
    ...states.map(o => el('option', { value: o }, o)),
    ...(cur && !states.some(o => o.toLowerCase() === cur.toLowerCase()) ? [el('option', { value: cur }, cur + ' (not in this profile)')] : []));
  f.autoIgnition.value = states.find(o => o.toLowerCase() === cur.toLowerCase()) || cur;
  for (const k of ['wifiMode', 'apSsid', 'staSsid', 'hostname', 'mcpOscMHz']) f[k].value = settings[k];
  f.autostart.checked = settings.autostart;
  $('#sysInfo').textContent = `Wakey ${settings.version} · ${settings.ip}`;
}
$('#setForm').onsubmit = async e => {
  e.preventDefault();
  const f = e.target;
  const body = {
    wifiMode: +f.wifiMode.value, apSsid: f.apSsid.value, apPass: f.apPass.value, staSsid: f.staSsid.value,
    staPass: f.staPass.value, hostname: f.hostname.value, mcpOscMHz: +f.mcpOscMHz.value,
    autostart: f.autostart.checked, autoIgnition: f.autoIgnition.value,
    bus: [0, 1].map(i => ({ name: f[`b${i}name`].value, bitrate: +f[`b${i}br`].value, listen: f[`b${i}lo`].checked })),
  };
  await api('/api/settings', body);
  toast('Saved – Wakey is rebooting');
};
$('#otaForm').onsubmit = async e => {
  e.preventDefault();
  const file = e.target.f.files[0];
  if (!file) return;
  const fs = e.target.kind.value === 'fs';
  if (fs && !confirm('This replaces the web UI, the profiles and the logs. Continue?')) return;
  const kb = Math.round(file.size / 1024);
  $('#otaMsg').textContent = `Uploading ${kb} kB over Wi-Fi… this can take 1–3 min, don't close or reload.`;
  const fd = new FormData(); fd.append('f', file, file.name);
  try {
    const r = await fetch('/api/update' + (fs ? '?fs=1' : ''), { method: 'POST', body: fd });
    const txt = await r.text();
    // On success the board reboots immediately, so the "OK" may or may not arrive.
    $('#otaMsg').textContent = r.ok ? 'Done — Wakey is rebooting. Reconnect Wi-Fi and reload in ~10 s.'
      : 'Failed: ' + txt;
  } catch {
    // Connection dropped: almost always because the flash finished and the board rebooted.
    $('#otaMsg').textContent = 'Upload finished and Wakey rebooted (or the connection dropped). Reconnect Wi-Fi, reload, and check it came up. If the UI is broken, upload again.';
  }
};

// ------------------------------------------------------------------ faceplate (drawn radio control panel)
// Faceplate + iDrive always talk to the head unit, i.e. the K-CAN bus — pick it automatically.
const kcanBus = () => { const i = status?.buses?.findIndex(b => /k-?can/i.test(b.name || '')); return i >= 0 ? i : 0; };
const fpBus = kcanBus;
function fpSend(id, data) { api('/api/send', { bus: fpBus(), id, data }).catch(() => { }); }
function fpTap(id, pressHex, releaseHex = '00 00') { fpSend(id, pressHex); setTimeout(() => fpSend(id, releaseHex), 60); }
function fpHold(g, press, release) {
  g.addEventListener('pointerdown', e => { e.preventDefault(); press(); });
  g.addEventListener('pointerup', release);
  g.addEventListener('pointerleave', e => { if (e.buttons) release(); });
}
// Reusable rotary knob: grab anywhere and turn it like a real knob (~9° per step),
// plus mouse wheel. step(up) fires one detent; click (no turn) calls onClick.
// Drag tracking lives on window so the pointer can leave the small knob while turning.
function makeKnob(sel, dot, dcx, dcy, step, onClick) {
  const k = $(sel); if (!k) return;
  let ang = 0;
  const detent = up => { step(up); ang += up ? 9 : -9; if (dot) dot.setAttribute('transform', `rotate(${ang} ${dcx} ${dcy})`); };
  k.addEventListener('wheel', e => { e.preventDefault(); detent(e.deltaY < 0); }, { passive: false });
  const center = () => { const r = k.getBoundingClientRect(); return [r.left + r.width / 2, r.top + r.height / 2]; };
  let last = 0, acc = 0, turned = false;
  const onMove = e => {
    const [cx, cy] = center();
    const a = Math.atan2(e.clientY - cy, e.clientX - cx);
    let d = (a - last) * 180 / Math.PI;
    if (d > 180) d -= 360; if (d < -180) d += 360;
    acc += d; last = a;
    while (acc >= 9) { detent(true); acc -= 9; turned = true; }
    while (acc <= -9) { detent(false); acc += 9; turned = true; }
  };
  const onUp = () => {
    window.removeEventListener('pointermove', onMove);
    window.removeEventListener('pointerup', onUp);
    if (!turned && onClick) onClick();
  };
  k.addEventListener('pointerdown', e => {
    if (e.target.closest('[data-idc]')) return;   // let the 5-way stick / OK handle their own presses
    e.preventDefault();
    const [cx, cy] = center();
    last = Math.atan2(e.clientY - cy, e.clientX - cx); acc = 0; turned = false;
    window.addEventListener('pointermove', onMove);
    window.addEventListener('pointerup', onUp);
  });
}
// presets 1..8 (0xA2 MEM, press value = 2^(2N-1), little-endian) drawn into the SVG strip
(() => {
  const pg = $('#fpPresets'); if (!pg) return;
  pg.innerHTML = Array.from({ length: 8 }, (_, k) => {
    const n = k + 1, x = 388 + k * 45;
    return `<g class="hit" data-fp-preset="${n}"><rect class="pbg" x="${x + 1}" y="18" width="43" height="62" rx="6" fill="#cfe4ff" opacity="0"/>` +
      `<line x1="${x}" y1="24" x2="${x}" y2="74" stroke="#14161a" stroke-width="${k ? 1.5 : 0}"/>` +
      `<text x="${x + 22.5}" y="56" text-anchor="middle" class="hw-lbl">${n}</text></g>`;
  }).join('');
  // Presets are touch buttons: hover = preview (0xA2 hover value), click = select (press value).
  // MEM table: button N hover = 2^(2N-2), press = 2^(2N-1).
  $$('[data-fp-preset]', pg).forEach(g => {
    const n = +g.dataset.fpPreset, hover = 1 << (2 * n - 2), press = 1 << (2 * n - 1);
    const send = v => fpSend('A2', `${hex(v & 0xFF, 2)} ${hex(v >> 8, 2)}`);
    g.addEventListener('pointerenter', () => send(hover));
    g.addEventListener('pointerdown', e => { e.preventDefault(); send(press); });
    g.addEventListener('pointerup', () => send(hover));          // released but still hovering
    g.addEventListener('pointerleave', () => send(0));           // left the button
  });
})();
// seek 0xA3: byte0 = 0xFC | dir (1=prev, 2=next), byte1 = 0xFF; idle = FC FF
$('[data-fp="prev"]')?.addEventListener('pointerdown', () => fpTap('A3', 'FD FF', 'FC FF'));
$('[data-fp="next"]')?.addEventListener('pointerdown', () => fpTap('A3', 'FE FF', 'FC FF'));
// eject 0xA1 = 02 FF (mute = 04 FF, sent from the knob click); release = 00 00
$('[data-fp="eject"]')?.addEventListener('pointerdown', () => fpTap('A1', '02 FF'));
// volume knob 0xF1: byte0 = KNOB(1=turning), byte1 = 0xFC | DIRECTION (2=cw/up, 1=ccw/down); click = mute.
// Rotary drag: grab anywhere on the knob and turn it like the real one (every ~9° = one step).
makeKnob('#fpKnob', $('#fpVolDot'), 290, 90,
  up => { fpSend('F1', up ? '01 FE' : '01 FD'); setTimeout(() => fpSend('F1', '00 FC'), 40); },
  () => fpTap('A1', '04 FF'));

// ------------------------------------------------------------------ iDrive controller (ZBE)
const idBus = kcanBus;
const idShow = s => { const m = $('#idMsg'); if (m) m.textContent = s; };
// 0x267: category + select byte, decoded from a real ZBE capture.
// cat C0 = round button (sel = button bit), DE = centre/OK, DD = 5-way stick.
const ID_BTN = {
  media: ['C0', '01'], menu: ['C0', '02'], map: ['C0', '04'], com: ['C0', '08'],
  nav: ['C0', '10'], back: ['C0', '20'], option: ['C0', '40'],
  up: ['DD', '01'], down: ['DD', '02'], left: ['DD', '04'], right: ['DD', '08'], ok: ['DE', '01'],
};
function idBtn(name, down) {
  const m = ID_BTN[name]; if (!m) return;
  api('/api/idrive', { cat: m[0], sel: m[1], down }).catch(() => { });
  if (down) idShow(`button ${name} (cat ${m[0]} sel ${m[1]})`);
}
$$('[data-idc]').forEach(b => {
  const name = b.dataset.idc;
  b.addEventListener('pointerdown', e => { e.preventDefault(); idBtn(name, true); });
  b.addEventListener('pointerup', () => idBtn(name, false));
  b.addEventListener('pointerleave', e => { if (e.buttons) idBtn(name, false); });
});
// rotary 0x264: signed delta (int16 - 0x8000), + = clockwise
function idTurn(up) {
  api('/api/idrive', { rotate: up ? 4 : -4 }).catch(() => { });
  idShow(up ? 'rotate clockwise ↻' : 'rotate counter-clockwise ↺');
}
makeKnob('#idKnob', $('#idRidges'), 230, 416, up => idTurn(up), null);
// Connect: start/stop the controller stream (0x264/0x267 + heartbeat)
$('#idConnect').onchange = e => {
  api('/api/idrive', { enabled: e.target.checked, bus: idBus() });
  idShow(e.target.checked ? 'controller connected (streaming on K-CAN)' : 'disconnected');
};

// ------------------------------------------------------------------ websocket
let ws, wsTimer;
function connect() {
  ws = new WebSocket(`ws://${location.host}/ws`);
  ws.binaryType = 'arraybuffer';
  ws.onopen = () => {
    ws.send(JSON.stringify({ t: 'time', epoch: Math.floor(Date.now() / 1000), tz: -new Date().getTimezoneOffset() }));
  };
  ws.onmessage = ev => {
    if (typeof ev.data !== 'string') { onFrames(ev.data); return; }
    const j = JSON.parse(ev.data);
    if (j.t !== 'status') return;
    status = j;
    if (!profile || profile.rev !== j.rev) { loadProfile().then(() => { updateControls(); }); return; }
    updateHeader(); updateControls(); updateMsgTable(); updateBanner(); updateWiring(); updateUds();
    $$('#outputs .dot').forEach((d, i) => d.classList.toggle('ok', !!status.outputs?.[i]));
  };
  ws.onclose = () => { clearTimeout(wsTimer); wsTimer = setTimeout(connect, 1500); };
}
setInterval(() => renderSniffer(false), 150);
loadProfile().catch(() => { });
connect();

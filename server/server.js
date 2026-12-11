// Quill web server: boots the QNX 8.0 image in QEMU, relays quillnet's snapshots (TCP 7070) and the
// QNX console to browsers with Server-Sent Events, and types a few fixed bench commands on the console.
// This server's CPU is small and shared, so the guest runs only while a visitor is decoding a sentence:
// between runs QEMU is paused (its clock stops with it) and the CPU rests.
// No dependencies beyond Node itself.
'use strict';
const http = require('http');
const net = require('net');
const fs = require('fs');
const path = require('path');
const { spawn } = require('child_process');

const PORT = +process.env.PORT || 8080;
const NET_PORT = +process.env.NET_PORT || 7070;
const SERIAL = process.env.SERIAL_SOCK || '/tmp/quill-serial.sock';
const QEMU = process.env.QEMU_CMD || path.join(__dirname, '../image/run-qemu.sh');
const WEB = path.join(__dirname, '../web');
const MON = process.env.MON_SOCK || '/tmp/quill-mon.sock';
// the shortest sentences (15–31 s of handwriting, 38–78 s at this server's 0.4× pace), in turn
const SHORT = [48, 14, 0, 45, 44, 38, 51, 62, 24, 58];

const clients = new Set();
const st = { live: false, bootAt: 0, liveSince: 0, snap: null, snapAt: 0, console: [], pidin: null, pidinAt: 0, cmds: [], running: false, run: null, nextSent: 0 };
const CONSOLE_KEEP = 80;
function send(c, type, data) { c.write('event: ' + type + '\ndata: ' + JSON.stringify(data) + '\n\n'); }
function broadcast(type, data) { for (const c of clients) send(c, type, data); }

// ---------- QNX in QEMU ----------
let qemu = null;
function startQemu() {
  st.bootAt = Date.now(); st.console = []; st.pidin = null;
  try { fs.unlinkSync(SERIAL); } catch {}
  try { fs.unlinkSync(MON); } catch {}
  qemu = spawn('nice', ['-n', '10', QEMU, SERIAL, String(NET_PORT)], { stdio: ['ignore', 'inherit', 'inherit'],
    env: { ...process.env, QEMU_EXTRA: '-monitor unix:' + MON + ',server=on,wait=off' } });
  st.running = true;
  qemu.on('exit', (code) => { console.log('qemu exited', code); qemu = null; setLive(false); setTimeout(startQemu, 2000); });
  setTimeout(connectSerial, 300);
  setTimeout(connectNet, 1000);
}
function setLive(v) {
  if (v === st.live) return;
  st.live = v; if (v) st.liveSince = Date.now();
  broadcast('live', { live: v, since: st.liveSince });
  if (v) setTimeout(async () => { await runPidin(); if (!st.run) pauseSoon(1500); }, 1500);
}

// ---------- pause and resume (QEMU monitor) ----------
function monitor(cmd) {
  return new Promise((resolve) => {
    const s = net.connect(MON); let done = false;
    const fin = (ok) => { if (!done) { done = true; s.destroy(); resolve(ok); } };
    s.on('connect', () => { s.write(cmd + '\n'); setTimeout(() => fin(true), 150); });
    s.on('error', () => fin(false));
  });
}
let pauseT = null;
async function resume() { clearTimeout(pauseT); pauseT = null; if (!st.running) { await monitor('cont'); st.running = true; broadcast('state', state()); } }
function pauseSoon(ms) {
  clearTimeout(pauseT);
  pauseT = setTimeout(async () => { if (st.run || capture) return pauseSoon(1000); await monitor('stop'); st.running = false; broadcast('state', state()); }, ms);
}
function state() { return { running: st.running, run: st.run && { sent: st.run.sent, owner: st.run.owner, until: st.run.until }, now: Date.now() }; }

// ---------- serial console ----------
let serial = null, sbuf = '', capture = null;
const CONSOLE_RE = /^(cortexd|quilld|quillnet|QUILL |probe:|quillctl|slm: Component 'quill|slm: Error)/;
function pushConsole(line) {
  const e = { t: Date.now(), line };
  st.console.push(e); if (st.console.length > CONSOLE_KEEP) st.console.shift();
  broadcast('console', e);
}
function connectSerial() {
  const s = net.connect(SERIAL);
  s.on('connect', () => { serial = s; });
  s.on('data', (d) => {
    sbuf += d.toString('latin1');
    let i;
    while ((i = sbuf.indexOf('\n')) >= 0) {
      const line = sbuf.slice(0, i).replace(/\x1b\[[0-9;?]*[a-zA-Z]/g, '').replace(/[\x00-\x1f]/g, '').replace(/^# /, '').trim();
      sbuf = sbuf.slice(i + 1);
      if (!line) continue;
      if (capture) {
        if (line.includes(capture.end)) { const c = capture; capture = null; c.done(c.lines); continue; }
        capture.lines.push(line); continue;
      }
      if (CONSOLE_RE.test(line) && !/ Mark active$/.test(line)) pushConsole(line);
      const m = line.match(/^QUILL trial=(\d+) /);
      if (m && st.run && +m[1] === st.run.sent) endRun();
    }
  });
  s.on('error', () => {});
  s.on('close', () => { serial = null; if (qemu) setTimeout(connectSerial, 500); });
}
// fixed commands only: nothing a browser sends is ever typed as text
function typeLine(cmd) { if (serial) serial.write(cmd + '\r'); }
function runCapture(cmd, ms) {
  return new Promise((resolve) => {
    if (!serial || capture) return resolve(null);
    const end = 'END' + Math.random().toString(36).slice(2, 8).toUpperCase();
    const t = setTimeout(() => { if (capture && capture.end === end) capture = null; resolve(null); }, ms || 8000);
    capture = { end, lines: [], done: (l) => { clearTimeout(t); resolve(l); } };
    typeLine(cmd + "; echo " + end.slice(0, 3) + "''" + end.slice(3));
  });
}
async function runPidin() {
  const l = await runCapture('pidin -f an_', 15000);
  if (!l) return;
  const rows = l.filter(x => /^\d+\s/.test(x)).map(x => { const m = x.match(/^(\d+)\s+(\S+)\s+(\S+)/); return m && { pid: +m[1], name: m[2], type: m[3] }; }).filter(Boolean);
  st.pidin = rows; st.pidinAt = Date.now();
  broadcast('pidin', { rows, at: st.pidinAt });
}

// ---------- quillnet ----------
function connectNet() {
  const s = net.connect(NET_PORT, '127.0.0.1');
  let buf = '';
  s.on('data', (d) => {
    buf += d.toString('utf8');
    let i;
    while ((i = buf.indexOf('\n')) >= 0) {
      const line = buf.slice(0, i); buf = buf.slice(i + 1);
      try { st.snap = JSON.parse(line); st.snapAt = Date.now(); } catch { continue; }
      if (!st.live) setLive(true);
    }
  });
  let flushT = setInterval(() => { if (st.snap && Date.now() - st.snapAt < 2000) broadcast('snap', st.snap); }, 200);
  s.on('error', () => {});
  s.on('close', () => { clearInterval(flushT); setLive(false); if (qemu) setTimeout(connectNet, 1000); });
}

// ---------- runs and bench commands from the page ----------
// A visitor starts a run: the guest resumes, decodes one sentence, and pauses again when it is written.
// While it runs, its visitor may disconnect electrodes, switch the guard, or crash or hang the decoder.
const CMDS = {
  cut: 'quillctl cut 12 top',
  restore: 'quillctl restore',
  'guard-on': 'quillctl guard on',
  'guard-off': 'quillctl guard off',
  crash: 'quillctl crash',
  hang: 'quillctl hang',
  probe: 'on -T net_t quillctl probe',
};
const RUN_MAX = 120000;
let lastCmd = 0;
function startRun(owner) {
  if (!st.live || !serial) return { ok: false, error: 'QNX is starting' };
  if (st.run) return { ok: false, error: st.run.owner === owner ? 'already decoding your sentence' : 'another visitor is decoding a sentence; it ends in ' + Math.max(1, Math.round((st.run.until - Date.now()) / 1000)) + ' s' };
  const sent = SHORT[st.nextSent]; st.nextSent = (st.nextSent + 1) % SHORT.length;
  st.run = { owner, sent, until: Date.now() + RUN_MAX, t: Date.now() };
  resume().then(() => { typeLine('quillctl play ' + sent); });
  const e = { t: Date.now(), cmd: 'quillctl play ' + sent, owner }; st.cmds.push(e); if (st.cmds.length > 20) st.cmds.shift(); broadcast('cmd', e);
  broadcast('state', state());
  return { ok: true, sent };
}
function endRun() {
  if (!st.run) return;
  st.run = null; broadcast('state', state());
  // the next visitor starts clean
  // pause before cortexd's rest between sentences ends (about 0.8 s after this line at this pace), so the finished sentence stays on screen
  typeLine('quillctl restore; quillctl guard on'); pauseSoon(300);
}
setInterval(() => { if (st.run && Date.now() > st.run.until) endRun(); }, 1000);
async function doCmd(name, owner) {
  if (name === 'run') return startRun(owner);
  if (!CMDS[name]) return { ok: false, error: 'unknown command' };
  if (!st.live || !serial) return { ok: false, error: 'QNX is starting' };
  if (name !== 'probe') {
    if (!st.run) return { ok: false, error: 'start a sentence first' };
    if (st.run.owner !== owner) return { ok: false, error: 'another visitor is decoding a sentence; it ends in ' + Math.max(1, Math.round((st.run.until - Date.now()) / 1000)) + ' s' };
  }
  if (Date.now() - lastCmd < 800) return { ok: false, error: 'one command at a time' };
  lastCmd = Date.now();
  if (name === 'probe' && !st.run) { await resume(); pauseSoon(4000); }
  typeLine(CMDS[name]);
  const e = { t: Date.now(), cmd: CMDS[name], owner };
  st.cmds.push(e); if (st.cmds.length > 20) st.cmds.shift();
  broadcast('cmd', e);
  return { ok: true, cmd: CMDS[name] };
}
setInterval(() => { if (st.live && st.running && clients.size && Date.now() - st.pidinAt > 60000) runPidin(); }, 5000);

// ---------- http ----------
const TYPES = { '.html': 'text/html; charset=utf-8', '.js': 'text/javascript', '.css': 'text/css', '.json': 'application/json', '.svg': 'image/svg+xml', '.png': 'image/png', '.jpg': 'image/jpeg', '.woff2': 'font/woff2', '.bin': 'application/octet-stream', '.gz': 'application/gzip', '.txt': 'text/plain; charset=utf-8' };
const server = http.createServer((req, res) => {
  const u = new URL(req.url, 'http://x');
  if (u.pathname === '/healthz') { res.writeHead(200); return res.end('ok'); }
  if (u.pathname === '/events') {
    res.writeHead(200, { 'Content-Type': 'text/event-stream', 'Cache-Control': 'no-cache', Connection: 'keep-alive', 'X-Accel-Buffering': 'no' });
    res.flushHeaders();
    res.write(':' + ' '.repeat(2048) + '\nretry: 2000\n\n');   // padding so proxies pass the stream on at once
    clients.add(res);
    send(res, 'hello', { live: st.live, since: st.liveSince, bootAt: st.bootAt, console: st.console, pidin: st.pidin, pidinAt: st.pidinAt, cmds: st.cmds, snap: st.snap, state: state(), now: Date.now() });
    const ka = setInterval(() => res.write(': k\n\n'), 15000);
    req.on('close', () => { clearInterval(ka); clients.delete(res); });
    return;
  }
  if (u.pathname === '/api/cmd' && req.method === 'POST') {
    let body = '';
    req.on('data', (d) => { body += d; if (body.length > 200) req.destroy(); });
    req.on('end', async () => { let name = '', owner = ''; try { const j = JSON.parse(body); name = j.cmd; owner = String(j.id || '').slice(0, 40); } catch {} const r = await doCmd(String(name), owner); res.writeHead(r.ok ? 200 : 409, { 'Content-Type': 'application/json' }); res.end(JSON.stringify(r)); });
    return;
  }
  if (u.pathname === '/api/state') { res.writeHead(200, { 'Content-Type': 'application/json' }); return res.end(JSON.stringify({ live: st.live, since: st.liveSince, snap: st.snap, pidin: st.pidin, state: state() })); }
  let p = decodeURIComponent(u.pathname); if (p === '/') p = '/index.html';
  const f = path.join(WEB, path.normalize(p).replace(/^(\.\.[\/\\])+/, ''));
  if (!f.startsWith(WEB)) { res.writeHead(403); return res.end(); }
  fs.readFile(f, (err, data) => {
    if (err) { res.writeHead(404); return res.end('not found'); }
    const ext = path.extname(f);
    res.writeHead(200, { 'Content-Type': TYPES[ext] || 'application/octet-stream', 'Cache-Control': ext === '.html' ? 'no-cache' : 'public, max-age=300' });
    res.end(data);
  });
});
server.listen(PORT, () => console.log('quill web on', PORT));
if (process.env.NO_QEMU !== '1') startQemu();

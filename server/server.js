// Quill web server: boots the QNX 8.0 image in QEMU, relays quillnet's snapshots (TCP 7070) and the
// QNX console to browsers with Server-Sent Events, and types a few fixed bench commands on the console.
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

const clients = new Set();
const st = { live: false, bootAt: 0, liveSince: 0, snap: null, snapAt: 0, console: [], pidin: null, pidinAt: 0, cmds: [], cutUntil: 0 };
const CONSOLE_KEEP = 80;
function send(c, type, data) { c.write('event: ' + type + '\ndata: ' + JSON.stringify(data) + '\n\n'); }
function broadcast(type, data) { for (const c of clients) send(c, type, data); }

// ---------- QNX in QEMU ----------
let qemu = null;
function startQemu() {
  st.bootAt = Date.now(); st.console = []; st.pidin = null;
  try { fs.unlinkSync(SERIAL); } catch {}
  qemu = spawn('nice', ['-n', '10', QEMU, SERIAL, String(NET_PORT)], { stdio: ['ignore', 'inherit', 'inherit'] });
  qemu.on('exit', (code) => { console.log('qemu exited', code); qemu = null; setLive(false); setTimeout(startQemu, 2000); });
  setTimeout(connectSerial, 300);
  setTimeout(connectNet, 1000);
}
function setLive(v) {
  if (v === st.live) return;
  st.live = v; if (v) st.liveSince = Date.now();
  broadcast('live', { live: v, since: st.liveSince });
  if (v) setTimeout(runPidin, 1500);
}

// ---------- serial console ----------
let serial = null, sbuf = '', capture = null;
const CONSOLE_RE = /^(cortexd|quilld|quillnet|QUILL |probe:|slm: Component 'quill|slm: Error)/;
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

// ---------- bench commands from the page ----------
const CMDS = {
  cut: 'quillctl cut 12 top',
  restore: 'quillctl restore',
  'guard-on': 'quillctl guard on',
  'guard-off': 'quillctl guard off',
  probe: 'on -T net_t quillctl probe',
};
let lastCmd = 0;
function doCmd(name) {
  if (!CMDS[name]) return { ok: false, error: 'unknown command' };
  if (!st.live || !serial) return { ok: false, error: 'QNX is starting' };
  if (Date.now() - lastCmd < 1500) return { ok: false, error: 'one command at a time' };
  lastCmd = Date.now();
  typeLine(CMDS[name]);
  const e = { t: Date.now(), cmd: CMDS[name] };
  st.cmds.push(e); if (st.cmds.length > 20) st.cmds.shift();
  broadcast('cmd', e);
  if (name === 'cut') st.cutUntil = Date.now() + 30000;
  if (name === 'restore') st.cutUntil = 0;
  return { ok: true, cmd: CMDS[name] };
}
setInterval(() => { if (st.cutUntil && Date.now() > st.cutUntil) { st.cutUntil = 0; lastCmd = 0; doCmd('restore'); } }, 1000);
setInterval(() => { if (st.live && clients.size && Date.now() - st.pidinAt > 60000) runPidin(); }, 5000);

// ---------- http ----------
const TYPES = { '.html': 'text/html; charset=utf-8', '.js': 'text/javascript', '.css': 'text/css', '.json': 'application/json', '.svg': 'image/svg+xml', '.png': 'image/png', '.jpg': 'image/jpeg', '.woff2': 'font/woff2', '.bin': 'application/octet-stream', '.gz': 'application/gzip', '.txt': 'text/plain; charset=utf-8' };
const server = http.createServer((req, res) => {
  const u = new URL(req.url, 'http://x');
  if (u.pathname === '/healthz') { res.writeHead(200); return res.end('ok'); }
  if (u.pathname === '/events') {
    res.writeHead(200, { 'Content-Type': 'text/event-stream', 'Cache-Control': 'no-cache', Connection: 'keep-alive', 'X-Accel-Buffering': 'no' });
    res.write('retry: 2000\n\n');
    clients.add(res);
    send(res, 'hello', { live: st.live, since: st.liveSince, bootAt: st.bootAt, console: st.console, pidin: st.pidin, pidinAt: st.pidinAt, cmds: st.cmds, snap: st.snap, now: Date.now() });
    const ka = setInterval(() => res.write(': k\n\n'), 15000);
    req.on('close', () => { clearInterval(ka); clients.delete(res); });
    return;
  }
  if (u.pathname === '/api/cmd' && req.method === 'POST') {
    let body = '';
    req.on('data', (d) => { body += d; if (body.length > 200) req.destroy(); });
    req.on('end', () => { let name = ''; try { name = JSON.parse(body).cmd; } catch {} const r = doCmd(String(name)); res.writeHead(r.ok ? 200 : 409, { 'Content-Type': 'application/json' }); res.end(JSON.stringify(r)); });
    return;
  }
  if (u.pathname === '/api/state') { res.writeHead(200, { 'Content-Type': 'application/json' }); return res.end(JSON.stringify({ live: st.live, since: st.liveSince, snap: st.snap, pidin: st.pidin })); }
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

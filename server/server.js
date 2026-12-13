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
const https = require('https');
const { spawn } = require('child_process');

const PORT = +process.env.PORT || 8080;
const NET_PORT = +process.env.NET_PORT || 7070;
const SERIAL = process.env.SERIAL_SOCK || '/tmp/quill-serial.sock';
const QEMU = process.env.QEMU_CMD || path.join(__dirname, '../image/run-qemu.sh');
const WEB = path.join(__dirname, '../web');
const MON = process.env.MON_SOCK || '/tmp/quill-mon.sock';
// the shortest sentences (15–31 s of handwriting, 38–78 s at this server's 0.4× pace), in turn
// sentence 8 first: there the dead-electrode guard makes the clearest difference
const SHORT = [7, 48, 14, 0, 45, 44, 38, 51, 62, 24, 58];

const clients = new Set();
const st = { live: false, bootAt: 0, liveSince: 0, snap: null, snapAt: 0, console: [], pidin: null, pidinAt: 0, cmds: [], running: false, run: null, nextSent: 0 };
const CONSOLE_KEEP = 80;
function send(c, type, data) { c.write('event: ' + type + '\ndata: ' + JSON.stringify(data) + '\n\n'); }
function broadcast(type, data, fromRelay) {
  if (relay && !fromRelay) return;                 // a KVM machine serves the demo: this server's own guest stays quiet
  for (const c of clients) send(c, type, data);
  if (up) up.write(JSON.stringify({ type, data }) + '\n');
}

// ---------- QNX in QEMU ----------
let qemu = null;
function startQemu() {
  st.bootAt = Date.now(); st.console = []; st.pidin = null;
  try { fs.unlinkSync(SERIAL); } catch {}
  try { fs.unlinkSync(MON); } catch {}
  qemu = spawn('nice', ['-n', process.env.QEMU_NICE || '10', QEMU, SERIAL, String(NET_PORT)], { stdio: ['ignore', 'inherit', 'inherit'],
    env: { ...process.env, QEMU_EXTRA: '-monitor unix:' + MON + ',server=on,wait=off' } });
  st.running = true;
  // ON_QEMU (tools/live/vcpu.sh): a command run with the guest's PID once its vCPU thread exists, to pin it
  if (process.env.ON_QEMU) { const pid = qemu.pid; setTimeout(() => spawn('sh', ['-c', process.env.ON_QEMU + ' ' + pid], { stdio: 'inherit' }), 1500); }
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
async function resume() { clearTimeout(pauseT); pauseT = null; if (relay) return; if (!st.running) { await monitor('cont'); st.running = true; broadcast('state', state()); } }
const NO_PAUSE = process.env.NO_PAUSE === '1';   // a KVM host has CPU to spare: its guest decodes all the time
function pauseSoon(ms) {
  clearTimeout(pauseT); if (NO_PAUSE) return;
  pauseT = setTimeout(async () => { if (st.run || capture) return pauseSoon(1000); await monitor('stop'); st.running = false; broadcast('state', state()); }, ms);
}
function state() { return { running: st.running, run: st.run && { sent: st.run.sent, owner: st.run.owner, until: st.run.until, demo: st.run.demo || null }, now: Date.now() }; }

// ---------- serial console ----------
let serial = null, sbuf = '', capture = null;
const CONSOLE_RE = /^(cortexd|quilld|quillnet|QUILL |probe:|hog:|quillctl|slm: Component 'quill|slm: Error)/;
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
        capture.lines.push(line);   // and fall through: a sentence may end while pidin prints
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
      // a recovery forks a new standby: refresh the process table so its new pid shows
      if (st.snap.restarts !== st.lastRestarts) { const first = st.lastRestarts === undefined; st.lastRestarts = st.snap.restarts; if (!first) setTimeout(runPidin, 1500); }
      if (!st.live) setLive(true);
    }
  });
  let flushT = setInterval(() => { if (st.snap && Date.now() - st.snapAt < 2000) broadcast('snap', st.snap); }, 200);
  s.on('error', () => {});
  s.on('close', () => { clearInterval(flushT); setLive(false); if (qemu) setTimeout(connectNet, 1000); });
}

// ---------- runs and bench commands from the page ----------
// A visitor starts a run: the guest resumes, decodes one sentence, and pauses again when it is written.
// The guest is shared: every visitor sees the same sentence, but only the visitor who started it may disconnect electrodes,
// switch the guard, or crash or hang the decoder while it runs; the others watch. A fault button pressed while QNX is paused starts a sentence first.
const CMDS = {
  cut: 'quillctl cut 12 top',
  restore: 'quillctl restore',
  'guard-on': 'quillctl guard on',
  'guard-off': 'quillctl guard off',
  crash: 'quillctl crash',
  hang: 'quillctl hang',
  probe: 'on -T net_t quillctl probe',
  // a runaway above the decoder: as SCHED_FIFO it takes the CPU for 1 s; as SCHED_SPORADIC it gets 1 ms of every 20 ms
  'runaway-fifo': 'hog r 58 1000 &',
  'runaway-ss': 'hog r 58 5000 1000 20000 &',
};
// the dead-electrode demo: sentence 8 again, 12 electrodes cut halfway through it (as benches D and E cut every sentence)
const DEMOS = { 'demo-off': 'off', 'demo-mean': 'mean', 'demo-on': 'on' };
const DEMO_SENT = 7;
const RUN_MAX = 120000;
let lastCmd = 0, lastRunaway = 0, dirty = false; // dirty: electrodes or the guard were changed, so the next run needs a reset
function startRun(owner, demo) {
  if (!st.live || !serial) return { ok: false, error: 'QNX is starting' };
  if (st.run) return st.run.owner === owner ? { ok: true, sent: st.run.sent, mine: true } : { ok: true, sent: st.run.sent, joined: true };
  let sent, pre = '';
  if (demo) { dirty = true; sent = DEMO_SENT; pre = 'quillctl guard ' + demo + '; quillctl autocut 12 top 1 500'; }
  else { sent = SHORT[st.nextSent]; st.nextSent = (st.nextSent + 1) % SHORT.length; }
  st.run = { owner, sent, until: Date.now() + RUN_MAX, t: Date.now(), demo: demo || null };
  if (pre) { const e = { t: Date.now(), cmd: pre, owner }; st.cmds.push(e); if (st.cmds.length > 20) st.cmds.shift(); broadcast('cmd', e); }
  // type once the guest runs again; if its echo does not come back, type it again
  const t0 = Date.now(), seen = () => st.console.some((e) => e.t >= t0 && e.line === 'quillctl play ' + sent);
  resume().then(() => setTimeout(() => { if (pre) typeLine(pre); typeLine('quillctl play ' + sent); setTimeout(() => { if (!seen() && st.run && st.run.sent === sent) typeLine('quillctl play ' + sent); }, 2500); }, 400));
  const e = { t: Date.now(), cmd: 'quillctl play ' + sent, owner }; st.cmds.push(e); if (st.cmds.length > 20) st.cmds.shift(); broadcast('cmd', e);
  broadcast('state', state());
  return { ok: true, sent };
}
function endRun() {
  if (!st.run) return;
  st.run = null; broadcast('state', state());
  // the next visitor starts clean
  // pause before cortexd's rest between sentences ends (about 0.8 s after this line at this pace), so the finished sentence stays on screen
  if (dirty) { dirty = false; typeLine('quillctl autocut 0; quillctl restore; quillctl guard on'); }
  pauseSoon(300);
}
setInterval(() => { if (st.run && Date.now() > st.run.until) endRun(); }, 1000);
async function doCmd(name, owner) {
  if (name === 'run') return startRun(owner);
  if (DEMOS[name]) {
    if (st.run) return { ok: false, error: 'Sentence ' + (st.run.sent + 1) + ' is still running; press again when it ends.' };
    return startRun(owner, DEMOS[name]);
  }
  if (!CMDS[name]) return { ok: false, error: 'unknown command' };
  // a sentence belongs to the visitor who started it: while it runs, only their crash, hang or runaway acts on it (one command a second, one runaway at a time)
  if (name !== 'probe' && st.run && st.run.owner && owner !== st.run.owner)
    return { ok: false, error: 'Another visitor started sentence ' + (st.run.sent + 1) + ', so only they can break it. Watch it here; your own sentence can start when it ends (within ' + Math.max(1, Math.ceil((st.run.until - Date.now()) / 1000)) + ' s).' };
  if (!st.live || !serial) return { ok: false, error: 'QNX is starting' };
  if (Date.now() - lastCmd < 800) return { ok: false, error: 'Not sent: one command per second, and another one just went.' };
  if (name.startsWith('runaway') && Date.now() - lastRunaway < 6000) return { ok: false, error: 'Not sent: a runaway is still spinning.' };
  lastCmd = Date.now(); if (name.startsWith('runaway')) lastRunaway = Date.now();
  if (name !== 'probe' && !st.run) {
    const r = startRun(owner); if (!r.ok) return r;
    await new Promise((ok) => setTimeout(ok, 3000));   // let the sentence start, then apply the command to it
  }
  if (name === 'probe' && !st.run) { await resume(); pauseSoon(4000); }
  if (['cut', 'restore', 'guard-on', 'guard-off'].includes(name)) dirty = true;
  typeLine(CMDS[name]);
  const e = { t: Date.now(), cmd: CMDS[name], owner };
  st.cmds.push(e); if (st.cmds.length > 20) st.cmds.shift();
  broadcast('cmd', e);
  return { ok: true, cmd: CMDS[name] };
}
setInterval(() => { if (st.live && (clients.size || up) && Date.now() - st.pidinAt > 20000) runPidin(); }, 5000);   // up: a KVM machine whose visitors are on the relay

// ---------- relay ----------
// The demo can be served by the same image on a real CPU core under KVM, on another machine. That machine runs this
// file with UPSTREAM set to this server's URL: it streams its events here (POST /relay/up) and long-polls for the
// visitors' commands (GET /relay/cmd). While it is connected, this server's own emulated guest stays paused.
// Every message carries RELAY_TOKEN; without one, relaying is off.
const RELAY_TOKEN = process.env.RELAY_TOKEN || '';
const UPSTREAM = process.env.UPSTREAM || '';
const HOST_KIND = process.env.HOST_KIND || (UPSTREAM ? 'kvm' : 'emulated');
let relay = null;          // on this server: { req, at, m: mirror of the KVM machine's state }
let up = null;             // on the KVM machine: the open upload stream
const relayQ = [], relayWait = [], relayPending = new Map();
function hello() {
  if (relay) return { ...relay.m, now: Date.now() };
  if (!qemu) return { live: false, since: 0, console: [], cmds: [], state: { running: false, run: null, now: Date.now() }, now: Date.now(), host: 'connecting' };
  return { live: st.live, since: st.liveSince, bootAt: st.bootAt, console: st.console, pidin: st.pidin, pidinAt: st.pidinAt, cmds: st.cmds, snap: st.snap, state: state(), now: Date.now(), host: HOST_KIND };
}
function relayOk(req) { return RELAY_TOKEN && req.headers['x-relay-token'] === RELAY_TOKEN; }
function relayIn(req, res) {
  if (relay) { try { relay.req.destroy(); } catch {} }
  const me = { req, at: Date.now(), m: null }; relay = me;
  monitor('stop').then(() => { st.running = false; });
  let buf = '';
  req.on('data', (d) => {
    me.at = Date.now(); buf += d.toString('utf8'); let i;
    while ((i = buf.indexOf('\n')) >= 0) {
      const line = buf.slice(0, i); buf = buf.slice(i + 1); let e; try { e = JSON.parse(line); } catch { continue; }
      if (relay !== me) return;
      if (e.type === 'sync') { me.m = e.data; for (const c of clients) send(c, 'hello', hello()); continue; }
      if (!me.m || e.type === 'ping') continue;
      const m = me.m, d2 = e.data;
      if (e.type === 'console') { m.console.push(d2); if (m.console.length > CONSOLE_KEEP) m.console.shift(); }
      else if (e.type === 'cmd') { m.cmds.push(d2); if (m.cmds.length > 20) m.cmds.shift(); }
      else if (e.type === 'snap') m.snap = d2;
      else if (e.type === 'pidin') { m.pidin = d2.rows; m.pidinAt = d2.at; }
      else if (e.type === 'state') m.state = d2;
      else if (e.type === 'live') { m.live = d2.live; m.since = d2.since; }
      broadcast(e.type, d2, true);
    }
  });
  // a dropped upload stream usually comes back within seconds: keep serving the KVM machine's last state for 20 s
  // before this server falls back to its own emulated guest
  const end = () => { if (relay !== me || me.gone) return; me.gone = Date.now(); try { res.end(); } catch {}
    setTimeout(() => { if (relay !== me) return; relay = null; if (!qemu && process.env.NO_QEMU !== '1') startQemu(); for (const c of clients) send(c, 'hello', hello()); }, 20000); };
  req.on('close', end); req.on('error', end);
}
setInterval(() => { if (relay && Date.now() - relay.at > 30000) { try { relay.req.destroy(); } catch {} } }, 5000);
function relayCmd(name, owner) {
  return new Promise((resolve) => {
    const id = Math.random().toString(36).slice(2, 10);
    const t = setTimeout(() => { relayPending.delete(id); resolve({ ok: false, error: 'the QNX machine did not answer' }); }, 15000);
    relayPending.set(id, (r) => { clearTimeout(t); resolve(r); });
    relayQ.push({ id, name, owner }); while (relayWait.length) relayWait.shift()();
  });
}
function readBody(req, max) { return new Promise((ok) => { let b = ''; req.on('data', (d) => { b += d; if (b.length > max) req.destroy(); }); req.on('end', () => ok(b)); req.on('error', () => ok('')); }); }
// on the KVM machine
function connectUp() {
  const u = new URL('/relay/up', UPSTREAM);
  const r = https.request(u, { method: 'POST', headers: { 'x-relay-token': RELAY_TOKEN, 'Content-Type': 'application/x-ndjson' } });
  r.on('error', () => {}); r.on('response', (res) => { res.resume(); });
  r.on('close', () => { if (up === r) up = null; clearInterval(ping); setTimeout(connectUp, 1000); });
  r.write(JSON.stringify({ type: 'sync', data: hello() }) + '\n'); up = r;
  const ping = setInterval(() => { if (up === r) r.write(JSON.stringify({ type: 'ping', data: Date.now() }) + '\n'); }, 10000);
}
async function pollCmds() {
  for (;;) {
    try {
      const list = await new Promise((ok, bad) => {
        const r = https.request(new URL('/relay/cmd', UPSTREAM), { method: 'GET', headers: { 'x-relay-token': RELAY_TOKEN }, timeout: 40000 }, (res) => {
          let b = ''; res.on('data', (d) => b += d); res.on('end', () => { try { ok(JSON.parse(b)); } catch { ok([]); } });
        });
        r.on('timeout', () => r.destroy(new Error('timeout'))); r.on('error', bad); r.end();
      });
      for (const c of list) {
        doCmd(String(c.name), String(c.owner || '')).then((result) => {
          const r = https.request(new URL('/relay/res', UPSTREAM), { method: 'POST', headers: { 'x-relay-token': RELAY_TOKEN, 'Content-Type': 'application/json' } });
          r.on('error', () => {}); r.end(JSON.stringify({ id: c.id, result }));
        });
      }
    } catch { await new Promise((ok) => setTimeout(ok, 3000)); }
  }
}
if (UPSTREAM && RELAY_TOKEN) { setTimeout(connectUp, 3000); setTimeout(pollCmds, 3000); }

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
    send(res, 'hello', hello());
    const ka = setInterval(() => res.write(': k\n\n'), 15000);
    req.on('close', () => { clearInterval(ka); clients.delete(res); });
    return;
  }
  if (u.pathname === '/relay/up' && req.method === 'POST') { if (!relayOk(req)) { res.writeHead(403); return res.end(); } res.writeHead(200); return relayIn(req, res); }
  if (u.pathname === '/relay/cmd') {
    if (!relayOk(req)) { res.writeHead(403); return res.end(); }
    const give = () => { res.writeHead(200, { 'Content-Type': 'application/json' }); res.end(JSON.stringify(relayQ.splice(0))); };
    if (relayQ.length) return give();
    let done = false; const w = () => { if (!done) { done = true; clearTimeout(t); give(); } };
    const t = setTimeout(() => { const i = relayWait.indexOf(w); if (i >= 0) relayWait.splice(i, 1); w(); }, 25000);
    relayWait.push(w); return;
  }
  if (u.pathname === '/relay/res' && req.method === 'POST') {
    if (!relayOk(req)) { res.writeHead(403); return res.end(); }
    readBody(req, 4000).then((b) => { try { const j = JSON.parse(b); const f = relayPending.get(j.id); if (f) { relayPending.delete(j.id); f(j.result); } } catch {} res.writeHead(204); res.end(); });
    return;
  }
  if (u.pathname === '/api/cmd' && req.method === 'POST') {
    let body = '';
    req.on('data', (d) => { body += d; if (body.length > 200) req.destroy(); });
    req.on('end', async () => { let name = '', owner = ''; try { const j = JSON.parse(body); name = j.cmd; owner = String(j.id || '').slice(0, 40); } catch {} const r = relay ? await relayCmd(String(name), owner) : await doCmd(String(name), owner); res.writeHead(r.ok ? 200 : 409, { 'Content-Type': 'application/json' }); res.end(JSON.stringify(r)); });
    return;
  }
  if (u.pathname === '/api/state') { const h = hello(); res.writeHead(200, { 'Content-Type': 'application/json' }); return res.end(JSON.stringify({ live: h.live, since: h.since, snap: h.snap, pidin: h.pidin, state: h.state, host: h.host })); }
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
server.listen(PORT, process.env.BIND || undefined, () => console.log('quill web on', PORT));
// a server that takes a relay waits 25 s for the KVM machine before it boots its own emulated guest, so a cold start does not show the fallback first
if (process.env.NO_QEMU !== '1') { if (RELAY_TOKEN && !UPSTREAM) setTimeout(() => { if (!relay && !qemu) startQemu(); }, 25000); else startQemu(); }

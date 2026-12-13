'use strict';
// Quill page: plays recorded QNX runs (text, timing) over T5's real electrode activity, and shows the live QNX guest.
const $ = (id) => document.getElementById(id);
const NCH = 192;
let IDX = null, run = 'A', cur = 0, playing = null;
const cache = new Map();

async function getJSON(u) { const r = await fetch(u); if (!r.ok) throw new Error(u + ' ' + r.status); return r.json(); }
async function getBin(u) { const r = await fetch(u); if (!r.ok) throw new Error(u); return new Uint8Array(await r.arrayBuffer()); }
function load(k, f) { if (!cache.has(k)) cache.set(k, f()); return cache.get(k); }
const clean = (s) => s.replace(/>/g, ' ').replace(/~/g, '.');
const words = (t) => { const k = t.lastIndexOf(' '); return k < 0 ? '' : t.slice(0, k); };   // while a sentence is written: the words already finished
const fmtInt = (n) => n.toLocaleString('en-US');
const ms = (us) => us >= 100000 ? (us / 1e6).toFixed(1) + ' s' : (us / 1000).toFixed(1) + ' ms';

// ---------- alignment: which written characters differ from the prompt ----------
function marks(text, truth) {
  const n = text.length, m = truth.length, W = m + 1;
  const d = new Uint16Array((n + 1) * W);
  for (let i = 0; i <= n; i++) d[i * W] = i;
  for (let j = 0; j <= m; j++) d[j] = j;
  for (let i = 1; i <= n; i++) for (let j = 1; j <= m; j++)
    d[i * W + j] = Math.min(d[(i - 1) * W + j] + 1, d[i * W + j - 1] + 1, d[(i - 1) * W + j - 1] + (text[i - 1] === truth[j - 1] ? 0 : 1));
  // the prompt prefix the text best matches (the sentence is still being written)
  let bj = 0; for (let j = 0; j <= m; j++) if (d[n * W + j] < d[n * W + bj]) bj = j;
  const bad = new Array(n).fill(false); let i = n, j = bj;
  while (i > 0) {
    if (j > 0 && d[i * W + j] === d[(i - 1) * W + j - 1] + (text[i - 1] === truth[j - 1] ? 0 : 1)) { bad[i - 1] = text[i - 1] !== truth[j - 1]; i--; j--; }
    else if (d[i * W + j] === d[(i - 1) * W + j] + 1) { bad[i - 1] = true; i--; }
    else j--;
  }
  return bad;
}
let shownText = '';
function renderText(text, truth) {
  if (text === shownText) return;
  const bad = marks(text, truth), el = $('written');
  let h = '';
  for (let i = 0; i < text.length; i++) {
    const c = text[i] === ' ' ? ' ' : text[i].replace(/[&<>]/g, (x) => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;' })[x]);
    const cls = (bad[i] ? 'bad ' : '') + (i >= shownText.length ? 'new' : '');
    h += cls ? '<span class="' + cls.trim() + '">' + c + '</span>' : c;
  }
  el.innerHTML = h + '<span class="caret"></span>';
  shownText = text;
}

let shownSaid = null;
function renderSaid(text, truth) {
  if (text === shownSaid) return;
  shownSaid = text; const el = $('said');
  if (text == null) { el.textContent = '…'; return; }
  const bad = marks(text, truth); let h = '';
  for (let i = 0; i < text.length; i++) {
    const c = text[i].replace(/[&<>]/g, (x) => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;' })[x]);
    h += bad[i] ? '<span class="bad">' + c + '</span>' : c;
  }
  el.innerHTML = h || '…';
}

// ---------- electrode raster ----------
const rc = $('raster'), rx = rc.getContext('2d');
const glow = new Float32Array(NCH);
// two 96-electrode arrays drawn as 10 x 10 grids without corners (channel order, not the physical map)
const cells = []; {
  const pos = []; for (let r = 0; r < 10; r++) for (let c = 0; c < 10; c++) if (!((r === 0 || r === 9) && (c === 0 || c === 9))) pos.push([r, c]);
  for (let a = 0; a < 2; a++) for (let k = 0; k < 96; k++) cells.push({ a, r: pos[k][0], c: pos[k][1] });
}
function drawRaster(dead, cutSet) {
  const W = rc.width, H = rc.height, g = 26, s = 22, ox = [20, W / 2 + 10], oy = 24;
  rx.clearRect(0, 0, W, H);
  rx.font = '500 12px ' + getComputedStyle(document.body).fontFamily; rx.fillStyle = '#6b6f78';
  rx.fillText('array 1', ox[0], 14); rx.fillText('array 2', ox[1], 14);
  for (let ch = 0; ch < NCH; ch++) {
    const p = cells[ch], x = ox[p.a] + p.c * g, y = oy + p.r * g, v = glow[ch];
    const isCut = cutSet && cutSet.has(ch);
    rx.fillStyle = isCut ? '#f6dcda' : 'rgb(' + Math.round(233 - 197 * v) + ',' + Math.round(236 - 164 * v) + ',' + Math.round(243 - 27 * v) + ')';
    rx.beginPath(); rx.roundRect(x, y, s, s, 5); rx.fill();
    if (isCut) { rx.strokeStyle = '#c4312b'; rx.lineWidth = 2; rx.beginPath(); rx.moveTo(x + 6, y + 6); rx.lineTo(x + s - 6, y + s - 6); rx.moveTo(x + s - 6, y + 6); rx.lineTo(x + 6, y + s - 6); rx.stroke(); }
  }
}
function stepGlow(bits, step) {
  for (let ch = 0; ch < NCH; ch++) glow[ch] *= 0.80;
  if (!bits || step < 0 || (step + 1) * 24 > bits.length) return;
  const o = step * 24;
  for (let ch = 0; ch < NCH; ch++) if (bits[o + (ch >> 3)] & (1 << (ch & 7))) glow[ch] = Math.min(1, glow[ch] + 0.75);
}

drawRaster(null, null);   // the empty arrays on first paint, before a sentence loads

// ---------- latency strip ----------
const lc = $('lat'), lx = lc.getContext('2d');
function drawLat(lat, upto, nb, mark) {
  const W = lc.width, H = lc.height, top = 25000;
  lx.clearRect(0, 0, W, H);
  if (mark) {   // where this run's fault happens: a crash, a hang or the electrodes cut
    const x = Math.round((mark.at / nb) * W) + 0.5;
    lx.strokeStyle = '#6b6f78'; lx.lineWidth = 1; lx.beginPath(); lx.moveTo(x, 12); lx.lineTo(x, H); lx.stroke();
    lx.fillStyle = '#6b6f78'; lx.font = '11px ' + getComputedStyle(document.body).fontFamily;
    lx.textAlign = x > W - 90 ? 'right' : 'left'; lx.fillText(mark.label, x + (x > W - 90 ? -4 : 4), 10); lx.textAlign = 'left';
  }
  const y20 = H - (20000 / top) * (H - 6);
  lx.strokeStyle = '#c4312b'; lx.setLineDash([4, 4]); lx.lineWidth = 1; lx.beginPath(); lx.moveTo(0, y20); lx.lineTo(W, y20); lx.stroke(); lx.setLineDash([]);
  lx.fillStyle = '#c4312b'; lx.font = '11px ' + getComputedStyle(document.body).fontFamily; lx.fillText('20 ms', W - 36, y20 - 3);
  for (const [bin, us] of lat) {
    if (bin > upto) break;
    const x = (bin / nb) * W, h = Math.min(us, top) / top * (H - 6);
    lx.fillStyle = us > 20000 ? '#c4312b' : '#2448d8';
    lx.fillRect(x, H - h, Math.max(1.5, W / (nb / 10) - 0.5), h);
  }
}

// ---------- playback ----------
async function show(i, autoplay = true, dir = 1) {
  const N = IDX.sentences.length, done = IDX.runs[run] && IDX.runs[run].done;
  cur = (i + N) % N;
  // a run that ran out of time (run B) decoded only some sentences: go to the next one it did decode
  if (done && done.length) for (let k = 0; k < N && !done.includes(cur); k++) cur = (cur + dir + N) % N;
  const s = IDX.sentences[cur];
  $('prompt').textContent = s.truth;
  $('sentLabel').innerHTML = 'Sentence ' + (cur + 1) + ' of ' + IDX.sentences.length + '<span class="day"> · ' + s.day + '</span>';
  shownText = null; renderText('', s.truth); shownSaid = undefined; renderSaid(null, s.truth);
  const [d, bits] = await Promise.all([load(run + '/' + cur, () => getJSON('runs/' + run + '/' + cur + '.json')), load('r' + cur, () => getBin('raster/' + cur + '.bin'))]);
  if (autoplay) play(d, bits, s);
}
function play(d, bits, s) {
  if (playing) cancelAnimationFrame(playing.raf);
  glow.fill(0);
  const at = (e) => e[0] + (e[2] || 0);   // when a text change reached the screen (late runs: bin + lag)
  const end = Math.max(d.nb + 120, d.text.length ? at(d.text[d.text.length - 1]) : 0) + 20;
  // runs with a fault start 3 s before it, so the fault is on screen at once (the clock shows the real time)
  const ev = d.fault_at != null ? d.fault_at : d.cut_at, skip = ev != null ? Math.max(0, ev - 300) : 0;
  const p = { t0: performance.now() - skip * 10, raf: 0 };
  playing = p;
  let ti = 0, li = 0, si = -1, lastStep = -1;
  $('saidBox').hidden = !d.lm;
  const cutSet = d.cut_ch ? new Set(d.cut_ch) : null;
  const mark = d.fault_at != null ? { at: d.fault_at, label: d.recover && d.recover.mode === 2 ? 'decoder hangs' : 'decoder killed' } : d.cut_at != null ? { at: d.cut_at, label: '12 electrodes cut' } : null;
  const frame = (now) => {
    if (playing !== p) return;
    const bin = Math.floor((now - p.t0) / 10);
    const step = Math.floor(bin / 2);
    for (let k = lastStep + 1; k <= step; k++) stepGlow(bits, k < d.nb / 2 ? k : -1);
    lastStep = step;
    while (ti + 1 < d.text.length && at(d.text[ti + 1]) <= bin) ti++;
    renderText(d.text.length && at(d.text[0]) <= bin ? clean(d.text[ti][1]) : '', s.truth);
    if (d.lm) {
      while (si + 1 < d.lm.length && d.lm[si + 1][0] <= bin) si++;
      const done = d.lm_final && d.text.length && bin >= at(d.text[d.text.length - 1]) + 10;
      renderSaid(done ? clean(d.lm_final) : si >= 0 ? words(clean(d.lm[si][1])) : null, s.truth);
    }
    while (li + 1 < d.lat.length && d.lat[li + 1][0] <= bin) li++;
    const L = d.lat[li] && d.lat[li][0] <= bin ? d.lat[li] : [0, 0, 0, 0, 0];
    const steps = L[3], late = Math.min(L[2], L[3]);
    $('onTime').textContent = fmtInt(steps - late) + ' / ' + fmtInt(steps);
    $('onTime').className = late ? 'late' : '';
    $('worst').textContent = ms(L[4]);
    $('worst').className = L[4] > 20000 ? 'late' : '';
    const cutOn = cutSet && d.cut_at != null && bin >= d.cut_at && bin < d.nb;
    $('deadNote').textContent = cutOn ? '12 electrodes disconnected' + (run === 'D' ? '; the guard rebuilds each one from the live electrodes.' : '.') : '';
    if (skip && bin < ev) $('deadNote').textContent = 'Starting 3 s before ' + (d.fault_at == null ? '12 electrodes are disconnected.' : d.recover && d.recover.mode === 2 ? 'the decoder hangs.' : 'the decoder is killed.');
    if (d.recover && d.fault_at != null && bin >= d.fault_at) { const R = d.recover;
      $('deadNote').textContent = (R.mode === 2 ? 'The decoder hung; its watchdog killed it.' : 'The decoder was killed (SIGKILL).') + ' The warm standby took over ' + ms(R.restart_us) + ' later and was on time again after ' + ms(R.ontime_us) + '; ' + R.late + ' late ' + (R.late === 1 ? 'step' : 'steps') + '.'; }
    if (!d.final) $('deadNote').textContent = 'This run ran out of time before this sentence was decoded.';
    drawRaster(null, cutOn ? cutSet : null);
    drawLat(d.lat, bin, end, mark);
    $('clock').textContent = (Math.min(bin, end) / 100).toFixed(1) + '\u2009s';
    if (bin < end + 300) p.raf = requestAnimationFrame(frame);
    else setTimeout(() => { if (playing === p) show(cur + 1); }, 1200);
  };
  p.raf = requestAnimationFrame(frame);
}
function setRun(r) {
  run = r;
  for (const b of document.querySelectorAll('.runs button')) b.classList.toggle('on', b.dataset.run === r);
  const R = IDX.runs[r];
  $('runNote').textContent = R.note;
  $('runBadge').textContent = R.badge;
  if ((r === 'D' || r === 'E') && cur === 0) cur = 7;   // sentence 8: where losing 12 electrodes changes the most
  show(cur);
}

// ---------- live QNX ----------
// who did what to the shared run in this sentence, in plain words, shown on the live card (the console has the raw commands)
const WHO = []; let whoTrial = null;
function whatCmd(t) {
  if (/quillctl crash/.test(t)) return 'crashed the decoder';
  if (/quillctl hang/.test(t)) return 'hung the decoder';
  if (/hog r 58 \d+ \d+ \d+/.test(t)) return 'started a runaway under SCHED_SPORADIC';   // hog r PRIO MS BUDGET PERIOD
  if (/hog r 58/.test(t)) return 'started a runaway under SCHED_FIFO';
  if (/hog /.test(t)) return 'started a runaway';
  if (/autocut 12/.test(t) || /quillctl cut/.test(t)) return 'cut 12 electrodes';
  if (/quillctl guard on/.test(t)) return 'switched the guard on (rebuild)';
  if (/quillctl guard mean/.test(t)) return 'switched the guard to the calibration mean';
  if (/quillctl guard off/.test(t)) return 'switched the guard off';
  return null;
}
function noteWho(c) {
  const w = whatCmd(c.cmd || ''); if (!w) return;
  WHO.push({ mine: c.owner === ME, w }); if (WHO.length > 6) WHO.shift(); showWho();
}
function showWho() {
  const el = document.getElementById('liveWho'); if (!el) return;
  el.textContent = WHO.length ? 'In this sentence: ' + WHO.map((x) => (x.mine ? 'you ' : 'another visitor ') + x.w).join(' · ') + '.' : '';
}
const ME = (() => { try { let v = localStorage.getItem('quill-id'); if (!v) { v = Math.random().toString(36).slice(2, 12); localStorage.setItem('quill-id', v); } return v; } catch { return Math.random().toString(36).slice(2, 12); } })();
let LS = { running: false, run: null }, skew = 0;
function live() {
  const es = new EventSource('/events');
  const pill = $('livePill');
  const setLive = (v) => { pill.textContent = v ? 'live' : 'starting…'; pill.className = 'pill' + (v ? ' on' : ''); runUI(); };
  const con = $('console');
  const echoes = [];   // a command this page typed is shown once as "# cmd"; QNX's own echo of it is not repeated
  // the guard also rebuilds electrodes that were only quiet for a while (tens of times a sentence): with nothing cut, those lines fold into one counter
  let quiet = 0;
  const addLine = (l) => {
    const k = echoes.indexOf(l.trim()); if (k >= 0) { echoes.splice(k, 1); return; }
    let lines = con.textContent.split('\n'); if (lines[lines.length - 1] === '') lines.pop();
    if (/^quilld: rebuild: [12] dead electrodes?, /.test(l) && !(lastSnap && lastSnap.cut)) {
      quiet++; const s = '… quilld: ' + quiet + (quiet === 1 ? ' rebuild' : ' rebuilds') + ' of 1 or 2 electrodes that were only quiet for a while (folded into this line)';
      if (lines.length && lines[lines.length - 1].startsWith('… quilld: ')) lines[lines.length - 1] = s; else lines.push(s);
    } else { quiet = 0; lines.push(l); }
    if (lines.length > 120) lines = lines.slice(-120);
    con.textContent = lines.join('\n') + '\n'; con.scrollTop = con.scrollHeight;
  };
  es.addEventListener('hello', (m) => { const h = JSON.parse(m.data); hostText(h.host); skew = Date.now() - h.now; LIVE = h.live; setLive(h.live); con.textContent = ''; for (const e of h.console || []) addLine(e.line); if (h.pidin) procs(h.pidin, h.pidinAt); if (h.snap) snap(h.snap); if (h.state) state(h.state); });
  es.addEventListener('live', (m) => { LIVE = JSON.parse(m.data).live; setLive(LIVE); });
  es.addEventListener('console', (m) => addLine(JSON.parse(m.data).line));
  es.addEventListener('pidin', (m) => { const d = JSON.parse(m.data); procs(d.rows, d.at); });
  es.addEventListener('cmd', (m) => { const c = JSON.parse(m.data); noteWho(c); addLine('# ' + c.cmd); echoes.push(c.cmd.trim()); if (echoes.length > 6) echoes.shift(); if (c.owner && c.owner !== ME && Date.now() - skew - c.t < 5000) ack('Another visitor sent: ' + c.cmd); });
  es.addEventListener('snap', (m) => snap(JSON.parse(m.data)));
  es.addEventListener('state', (m) => state(JSON.parse(m.data)));
  setInterval(runUI, 1000);
}
let LIVE = false;
const HOST_TEXT = {
  kvm: 'The same QNX image runs right now under KVM on the Intel laptop the benches ran on, on a CPU core of its own at real-time priority, at T5\'s real pace: a step every 20 ms, a 20 ms deadline, and a watchdog that kills a decoder whose step stops moving. That core is not fenced as tightly as the bench cores, so a step can be late now and then; the page counts every one. This web server relays its console and its decoder. Press the button and QNX decodes one of T5\'s sentences while you watch; then crash or hang the decoder and see it come back. If that machine is offline, this server boots the image itself on an emulated CPU instead.',
  emulated: "The same QNX image boots on this web server. Press the button and QNX decodes one of T5's sentences while you watch; then crash or hang the decoder and see it come back. The CPU here is emulated in software (QEMU, no KVM), several times slower than real hardware, so cortexd plays the signals at 0.4× speed, each step's deadline stretches from 20 ms to 50 ms, and the watchdog kills a hung decoder only after 400 ms without a step. Between visitors the emulator is paused, and QNX's clock stops with it. The real-time results above come from a real CPU core.",
};
let SUB0 = null;
function hostText(h) { const p = $('liveSub'); if (SUB0 === null) SUB0 = p.textContent; p.textContent = HOST_TEXT[h] || SUB0; }
let lastSnap = null;
function state(s) { LS = s; runUI(); if (lastSnap) snap(lastSnap); }
function runUI() {
  $('bRun').disabled = !LIVE || !!LS.run;
  $('bRun').textContent = LS.run ? 'Decoding sentence ' + (LS.run.sent + 1) + '…' : 'Decode a sentence live';
  const theirs = !!(LS.run && LS.run.owner && LS.run.owner !== ME);
  for (const id of ['bCrash', 'bHang', 'bRunFifo', 'bRunSS']) { $(id).disabled = !LIVE || theirs; $(id).title = theirs ? 'Another visitor started this sentence; you can break your own when it ends.' : ''; }
  for (const id of ['bDemoOff', 'bDemoMean', 'bDemoOn']) $(id).disabled = !LIVE || !!LS.run;
  $('runState').textContent = !LIVE ? 'QNX is booting.' : LS.run ? 'QNX is decoding sentence ' + (LS.run.sent + 1) + ' of 63' + (LS.run.demo ? ', with 12 electrodes cut halfway and ' + ({ on: 'the guard rebuilding them from the live ones', mean: 'the guard feeding them their calibration mean', off: 'the guard off' }[LS.run.demo] || 'the guard ' + LS.run.demo) : '') + (theirs ? '. Another visitor started it: you are watching their run, and only they can break it. Yours can start when it ends.' : '. You started it: the buttons below act on it. Anyone else on the page watches the same run.')
    : 'QNX is paused. Any button starts a sentence.';
}

// The language model's changes to the decoder's words, as "canrof → cannot" (word-level LCS alignment).
// While a sentence is being written, a differing run at the end is left out: one side may simply be ahead.
function lmFixes(raw, lm, writing) {
  const tok = (t) => (t || '').trim().split(/\s+/).filter(Boolean), key = (w) => w.toLowerCase().replace(/[^a-z']/g, '');
  const a = tok(raw), b = tok(lm), n = a.length, m = b.length;
  const L = Array.from({ length: n + 1 }, () => new Array(m + 1).fill(0));
  for (let i = n - 1; i >= 0; i--) for (let j = m - 1; j >= 0; j--) L[i][j] = key(a[i]) === key(b[j]) ? L[i + 1][j + 1] + 1 : Math.max(L[i + 1][j], L[i][j + 1]);
  const out = []; let i = 0, j = 0, ra = [], rb = [];
  const show = (r) => r.map((w) => w.replace(/[^A-Za-z']/g, '')).filter(Boolean).join(' ');
  const flush = (end) => { const x = show(ra), y = show(rb); if ((x || y) && x.toLowerCase() !== y.toLowerCase() && !(end && writing)) out.push(x ? x + ' → ' + (y || '(dropped)') : 'added “' + y + '”'); ra = []; rb = []; };
  while (i < n || j < m) {
    if (i < n && j < m && key(a[i]) === key(b[j])) { flush(false); i++; j++; }
    else if (j < m && (i >= n || L[i][j + 1] >= L[i + 1][j])) rb.push(b[j++]);
    else ra.push(a[i++]);
  }
  flush(true);
  return out;
}
// the live electrode map: which of the 192 channels the decoder's guard has found silent, and whether it is rebuilding them
let arrCells = null;
function liveArr(s) {
  const box = $('liveArr'); if (!box) return;
  if (!arrCells) { arrCells = []; for (let i = 0; i < 192; i++) { const c = document.createElement('i'); box.appendChild(c); arrCells.push(c); } }
  const dead = new Set(s.dead_ch || []), rb = s.guard === 2;
  arrCells.forEach((c, i) => { c.className = dead.has(i) ? (rb ? 'rb' : 'dead') : ''; });
  const n = dead.size, g = s.guard === 2 ? 'rebuild' : s.guard === 1 ? 'mean' : 'off';
  $('liveArrNote').textContent = !n ? '192 electrodes' + (s.cut ? ', ' + s.cut + ' disconnected' + (g === 'off' ? '; guard off, so the decoder reads their silence as signal.' : '; the guard flags a channel once it stays silent far longer than its own firing rate allows.') : ': none found dead right now.')
    : n + ' of 192 electrodes found silent' + (s.cut ? ' (' + s.cut + ' disconnected)' : '') + ': ' + (g === 'rebuild' ? 'the guard rebuilds each one (green ring) from the ' + (192 - n) + ' live ones.' : g === 'mean' ? 'the guard feeds each one its calibration mean.' : 'guard off, so the decoder reads their silence as signal.');
}
function snap(s) {
  if (!s || s.error) { if (s && s.error) $('liveRec').textContent = 'quilld is not running: ' + s.error + ' (the standby decoder is taking over)'; return; }
  lastSnap = s;
  if (s.trial !== whoTrial) { whoTrial = s.trial; WHO.length = 0; showWho(); }
  const cl = (t) => (t || '').replace(/>/g, ' ').replace(/~/g, '.');
  const last = !LS.run && s.done && s.done[0];   // between visitors: show the last finished sentence, not the one QNX paused in
  $('liveText').textContent = cl(last ? last.text : s.writing ? s.text : (s.done && s.done[0] ? s.done[0].text : '')) || '…';
  // while QNX writes, the prompt stays hidden so the page shows only what the decoder wrote; it appears when the sentence ends
  $('liveTruth').textContent = LS.run && s.writing ? 'The sentence T5 was asked to write appears here when QNX finishes it.' + (s.done && s.done[0] ? ' Last one finished: "' + cl(s.done[0].truth) + '"' : '') : (last ? 'Last sentence decoded. ' : '') + 'Prompt: ' + cl(last ? last.truth : s.writing ? s.truth : (s.done && s.done[0] ? s.done[0].truth : ''));
  // the language model (quillsay) is shown by what it changed, not as a second copy of the sentence
  const L = s.lm; let said = null, rawNow = '', live = false;
  if (L && L.done) {
    const want = last ? last.trial : s.writing ? s.trial : (s.done && s.done[0] ? s.done[0].trial : -1);
    if (!last && s.writing && L.trial === s.trial) { said = words(cl(L.text)); rawNow = words(cl(s.text)); live = true; }
    else { const f = L.done.find((x) => x.trial === want); if (f) { said = cl(f.text); rawNow = cl(last ? last.text : s.done && s.done[0] && s.done[0].trial === want ? s.done[0].text : s.text); } }
  }
  let saidTxt = '';
  if (said != null && (said || !live)) {   // the language model's words, in full, with what it changed from the decoder's letters
    const fx = lmFixes(rawNow, said, live);
    saidTxt = 'In words (language model): ' + (said ? '“' + said.trim() + (live ? ' …' : '') + '”' : '…') + (fx.length ? '   changed: ' + fx.join('  ·  ') : '');
  }
  $('liveSaid').textContent = L ? saidTxt : '';
  liveArr(s);
  const tl = last ? last.late : s.trial_late != null ? s.trial_late : s.late, tw = last ? last.worst_us : s.trial_worst_us != null ? s.trial_worst_us : s.worst_us;
  if (last || s.trial_steps != null || s.steps != null) {
    const n = last ? last.steps : s.trial_steps != null ? s.trial_steps : s.steps;
    $('liveDl').textContent = (n - tl).toLocaleString() + ' of ' + n.toLocaleString() + ' steps on time in ' + (last ? 'the last sentence' : 'this sentence') + ' · slowest ' + (tw / 1000).toFixed(1) + ' ms · deadline ' + Math.round((s.deadline_us || 20000) / 1000) + ' ms here' + (s.cut ? ' · ' + s.cut + ' electrodes disconnected' : '');
  }
  const r = $('liveRec');
  if (s.recovering) { r.className = 'live-rec bad'; r.textContent = 'The standby decoder took over from the checkpoint; catching up on the bins it missed…'; }
  else if (s.restarts) { r.className = 'live-rec'; r.textContent = 'quilld has recovered ' + s.restarts + (s.restarts === 1 ? ' time' : ' times') + ' since boot (by every visitor). Last ' + (s.fault_mode === 2 ? 'hang' : s.fault_mode === 3 ? 'stall' : 'crash') + ': the standby took over in ' + (s.restart_us / 1000).toFixed(1) + ' ms, on time again in ' + (s.ontime_us / 1000).toFixed(1) + ' ms, ' + s.recover_late + ' late ' + (s.recover_late === 1 ? 'step' : 'steps') + ' in between.'; }
  else r.textContent = '';
  if (s.net_probe) $('deny').textContent = 'quillnet (net_t): open("/dev/cortex") → ' + (s.net_probe.errno ? 'errno ' + s.net_probe.errno + ', ' + s.net_probe.result : s.net_probe.result);
}
function procs(rows, at) {
  if (at) $('procsAt').textContent = 'pidin -f an_ on QNX at ' + new Date(at + skew).toLocaleTimeString([], { hour12: false }) + '; it runs again every 20 s and after each recovery.';
  const ours = { cortexd: 1, quilld: 1, quillsay: 1, quillnet: 1 };
  const t = $('procs'); t.innerHTML = '';
  const sorted = rows.slice().sort((a, b) => (ours[b.name.split('/').pop()] || 0) - (ours[a.name.split('/').pop()] || 0));
  for (const r of sorted.slice(0, 9)) {
    const n = r.name.split('/').pop(), tr = document.createElement('tr');
    if (ours[n]) tr.className = 'ours';
    tr.innerHTML = '<td>' + r.pid + '</td><td>' + n + '</td><td>' + r.type + '</td>';
    t.appendChild(tr);
  }
}
let ackT = null;
function ack(t, bad) { const n = $('cmdAck'); n.textContent = t; n.className = 'note' + (bad ? ' bad' : ''); clearTimeout(ackT); ackT = setTimeout(() => { n.textContent = ''; }, 6000); }
async function cmd(c) {
  try { const r = await fetch('/api/cmd', { method: 'POST', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify({ cmd: c, id: ME }) }); const j = await r.json(); if (!j.ok) ack(j.error, true); else if (j.cmd) ack('Sent to QNX: ' + j.cmd); else if (j.mine) ack('Your sentence is still running.'); else if (j.joined) ack('Another visitor\'s sentence is running; you are watching it.'); }
  catch { ack('The server is not reachable.', true); }
}

// ---------- start ----------
(async () => {
  IDX = await getJSON('runs/index.json');
  cur = IDX.default || 0;
  $('facts').innerHTML = IDX.facts.map((f) => '<div class="fact"><b>' + f.big + '</b><span>' + f.label + '</span></div>').join('');
  for (const b of document.querySelectorAll('.runs button')) { b.hidden = !IDX.runs[b.dataset.run]; b.onclick = () => setRun(b.dataset.run); }
  $('prev').onclick = () => show(cur - 1, true, -1); $('next').onclick = () => show(cur + 1); $('replay').onclick = () => show(cur);
  $('bRun').onclick = () => cmd('run'); $('bCrash').onclick = () => cmd('crash'); $('bHang').onclick = () => cmd('hang');
  $('bRunFifo').onclick = () => cmd('runaway-fifo'); $('bRunSS').onclick = () => cmd('runaway-ss'); $('bDemoOff').onclick = () => cmd('demo-off'); $('bDemoOn').onclick = () => cmd('demo-on'); $('bDemoMean').onclick = () => cmd('demo-mean'); $('bProbe').onclick = () => cmd('probe');
  setRun('A');
  live();
})();

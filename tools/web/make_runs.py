#!/usr/bin/env python3
"""Turn the recorded KVM bench sessions into the page's replay data and a summary.
   make_runs.py DATA_DIR BENCH_DIR WEB_DIR EVIDENCE_JSON
   BENCH_DIR holds bench-X.serial and bench-X.stream.jsonl (tools/kvm/session.py) for X in A B C D E F G."""
import json, os, re, sys
import numpy as np
data, bench, web, evid = sys.argv[1:5]
man = json.load(open(os.path.join(data, 'manifest.json')))
S = man['sentences']
RUNS = {
  'A': dict(badge='Recorded on QNX 8.0 · CPU flooded', note='quilld decodes at SCHED_FIFO 50. On the same single core, a spin loop and a 32 MB memory streamer run at priority 10 the whole time. Recorded on QNX 8.0 under KVM, the guest\'s one vCPU pinned to its own core of an Intel i7 laptop.'),
  'B': dict(badge='Recorded on QNX 8.0 · decoder demoted', note='The same decoder at SCHED_RR 10, the load\'s own priority. Each read of /dev/cortex now waits its turn behind the load, steps end late, and the text falls behind the hand. Same binary, same data: only the priority changed.'),
  'C': dict(badge='Recorded on QNX 8.0 · idle', note='No load.'),
  'D': dict(badge='Recorded on QNX 8.0 · 12 electrodes lost, rebuilt', note='Halfway through every sentence the 12 busiest electrodes go silent, as if their connector failed. Silence looks like a strong signal to the network. The guard spots a channel that stays silent far longer than its own firing rate allows, and rebuilds it from the live electrodes: a ridge regression on what all of them did together earlier in the sentence, solved by a thread below the decoder and used 100 ms after the failure.'),
  'E': dict(badge='Recorded on QNX 8.0 · 12 lost, no guard', note='The same failure with the guard switched off: the network reads the dead electrodes as a strong signal and the letters go wrong.'),
  'F': dict(badge='Recorded on QNX 8.0 · decoder crashes', note='As the flooded run, and halfway through every sentence the decoder process is killed (SIGKILL). A warm standby decoder, already loaded and waiting, takes over; it restores the checkpoint written after the last step and asks cortexd to replay the bins it missed. The text comes out letter for letter the same as without the crash.'),
  'G': dict(badge='Recorded on QNX 8.0 · decoder hangs', note='As the flooded run, and halfway through every sentence the decoder stops stepping (it spins forever). Its watchdog thread, above it in priority, checks every millisecond that the step is still moving and kills the stuck process within a few milliseconds; the warm standby takes over, restores the checkpoint and redoes the step, in most hangs inside the same deadline. The text comes out letter for letter the same.'),
  'H': dict(badge='Recorded on QNX 8.0 · runaway above it', note='As the flooded run, plus a thread at priority 58, above the decoder, its watchdog and its supervisor, that never stops spinning. It runs under SCHED_SPORADIC: at 58 for at most 1 ms of every 20 ms, then at priority 5. QNX enforces that budget, so the decoder keeps its pace: in this run {late} of {steps:,} steps ended late, the slowest {worst:.1f} ms after its tick. Under plain SCHED_FIFO the same thread takes the core: one second of it made 51 steps late (evidence/kvm/runaway).'),
}
RL = re.compile(r'QUILL recover n=(\d+) mode=(\d+) restart_us=(\d+) ontime_us=(\d+) late=(\d+) trial=(\d+)')
SL = re.compile(r'QUILLSAY trial=(\d+) letters=(\d+) mean_us=(\d+) worst_us=(\d+) text=(.*)')
QL = re.compile(r'QUILL trial=(\d+) name=(\S+) steps=(\d+) late=(\d+) worst_us=(\d+) guard=(\d) cut=(\d+) dead_events=(\d+)(?: rebuilds=\d+ fix_inline=\d+)? text=(.*)')
def lev(a, b):
    d = list(range(len(b) + 1))
    for i in range(1, len(a) + 1):
        p, d[0] = d[0], i
        for j in range(1, len(b) + 1):
            p, d[j] = d[j], min(d[j] + 1, d[j - 1] + 1, p + (a[i - 1] != b[j - 1]))
    return d[len(b)]
summary = {}
os.makedirs(os.path.join(web, 'raster'), exist_ok=True)
nbs = []
for i, s in enumerate(S):
    u8 = np.fromfile(os.path.join(data, 'sent', s['name'] + '.u8'), dtype=np.uint8).reshape(-1, 192)
    nbs.append(len(u8))
    T = len(u8) // 2
    fired = (u8[:2 * T:2] > 0) | (u8[1:2 * T:2] > 0)
    np.packbits(fired, axis=1, bitorder='little').tofile(os.path.join(web, 'raster', f'{i}.bin'))
for X in RUNS:
    ser = os.path.join(bench, f'bench-{X}.serial'); stp = os.path.join(bench, f'bench-{X}.stream.jsonl')
    if not os.path.exists(ser): continue
    txt = open(ser, encoding='utf-8', errors='replace').read().replace('\r', '')
    txt = txt[txt.find('BENCHSTART'):]
    q = {}
    for m in QL.finditer(txt):
        t = int(m.group(1))
        q[t] = dict(   # the last line per sentence: the bench pass (the sentence in progress at the start prints first)
name=m.group(2), steps=int(m.group(3)), late=int(m.group(4)), worst_us=int(m.group(5)), guard=int(m.group(6)), cut=int(m.group(7)), dead_events=int(m.group(8)), text=m.group(9).strip())
    say = {}   # the language model's final reading of each sentence (quillsay, RR 10)
    for m in SL.finditer(txt):
        say[int(m.group(1))] = dict(letters=int(m.group(2)), mean_us=int(m.group(3)), worst_us=int(m.group(4)), text=m.group(5).strip())
    rec = {}
    for m in RL.finditer(txt):   # one per restart: how long until the new process ran, and until a step was on time again
        rec[int(m.group(6))] = dict(mode=int(m.group(2)), restart_us=int(m.group(3)), ontime_us=int(m.group(4)), late=int(m.group(5)))
    groups = {}
    for line in open(stp):
        try: r = json.loads(line)['s']
        except Exception: continue
        if 'trial' not in r or r.get('trial', -1) < 0: continue
        groups.setdefault((r['trial'], r['seq0']), []).append(r)
    best = {}
    for (t, s0), g in groups.items():
        if t not in best or s0 > best[t][0]: best[t] = (s0, g)
    os.makedirs(os.path.join(web, 'runs', X), exist_ok=True)
    errs = chars = 0; per = []
    for i, s in enumerate(S):
        truth = s['true']
        out = dict(nb=nbs[i] // 2 * 2, text=[], lat=[], final=q.get(i))
        if say: out['lm'] = []; out['lm_final'] = say.get(i, {}).get('text')
        prevl = None
        if i in rec: out['recover'] = rec[i]
        if i in best and i in q:   # a sentence the run did not finish (run B ran out of time) is left out
            s0, g = best[i]; prevt = None; prevh = None; prevr = g[0].get('restarts', 0)
            base = g[0]['steps'] - max(0, g[0]['seq'] - s0) // 2   # the run's step counter when this sentence began
            for r in g:
                b = r['seq'] - s0
                if b < 0: continue
                t = r['text'] if r['writing'] else (q[i]['text'] if i in q else r['text'])
                # when the decoder is behind (run B), its text reaches the screen later than the bin it decoded:
                # shown at bin + the worst step latency so far, which in a falling-behind run is the current lag
                if t != prevt: out['text'].append([b, t, round(r['trial_worst_us'] / 10000) if r['trial_late'] else 0]); prevt = t
                L = r.get('lm')
                if say and L and L.get('trial') == i and L.get('text') != prevl: out['lm'].append([b, L['text']]); prevl = L['text']
                h = r['hist']; win = 0
                if prevh is not None:
                    for k in range(63, -1, -1):
                        if h[k] > prevh[k]: win = (k + 1) * 500 if k < 63 else max(32000, r['trial_worst_us']); break
                prevh = h
                out['lat'].append([b, win, r['trial_late'], min(q[i]['steps'], max(0, r['steps'] - base)), r['trial_worst_us']])
                if r.get('restarts', 0) > prevr and 'fault_at' not in out: out['fault_at'] = b
                prevr = r.get('restarts', 0)
        if X in ('D', 'E'):
            norm = np.fromfile(os.path.join(data, 'sent', s['name'] + '.norm'), dtype=np.float32)[:192]
            order = sorted(range(192), key=lambda c: -norm[c])
            out['cut_ch'] = order[:12]; out['cut_at'] = int(nbs[i] * 0.5)
        if i in q:
            e = lev(q[i]['text'], truth); errs += e; chars += len(truth)
            p = dict(i=i, name=s['name'], text=q[i]['text'], truth=truth, errors=e, steps=q[i]['steps'], late=q[i]['late'], worst_us=q[i]['worst_us'], dead_events=q[i]['dead_events'], recover=rec.get(i))
            if i in say: p['lm_text'] = say[i]['text']; p['lm_errors'] = lev(say[i]['text'], truth)
            per.append(p)
        json.dump(out, open(os.path.join(web, 'runs', X, f'{i}.json'), 'w'), separators=(',', ':'))
    summary[X] = dict(sentences=len(per), steps=sum(p['steps'] for p in per), late=sum(p['late'] for p in per),
                      worst_us=max([p['worst_us'] for p in per] or [0]), errors=errs, chars=chars, cer=round(errs / chars, 4) if chars else None,
                      dead_events=sum(p['dead_events'] for p in per), per=per)
    lp = [p for p in per if 'lm_text' in p]
    if lp:
        le = sum(p['lm_errors'] for p in lp); lc = sum(len(p['truth']) for p in lp)
        summary[X]['lm'] = dict(sentences=len(lp), errors=le, chars=lc, cer=round(le / lc, 4), raw_errors=sum(p['errors'] for p in lp),
                                letters=sum(say[p['i']]['letters'] for p in lp), worst_us=max(say[p['i']]['worst_us'] for p in lp),
                                mean_us=round(sum(say[p['i']]['mean_us'] * say[p['i']]['letters'] for p in lp) / max(1, sum(say[p['i']]['letters'] for p in lp))))
    if rec:
        rs = sorted(v['restart_us'] for v in rec.values()); os_ = sorted(v['ontime_us'] for v in rec.values())
        summary[X]['recovery'] = dict(n=len(rec), restart_us=dict(min=rs[0], median=rs[len(rs) // 2], max=rs[-1]),
                                      ontime_us=dict(min=os_[0], median=os_[len(os_) // 2], max=os_[-1]),
                                      late=sum(v['late'] for v in rec.values()), late_max=max(v['late'] for v in rec.values()))
json.dump(summary, open(evid, 'w'), indent=1)

# the page's index: sentences, run labels, the default sentence and the headline facts
clean = lambda t: t.replace('>', ' ').replace('~', '.')
day = lambda ses: '{2}.{1}.{0}'.format(*ses[3:].split('.')).replace('.0', '.').lstrip('0')
off = json.load(open(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'evidence', 'offline', 'results.tsv.json')))
facts = []
if 'A' in summary:
    a = summary['A']
    facts.append(dict(big=f"{a['late']} of {a['steps']:,}", label='decoder steps late with the CPU flooded (deadline 20 ms)'))
    facts.append(dict(big=f"{a['worst_us'] / 1000:.1f} ms", label='slowest step in that run, from its 10 ms tick to text'))
if 'B' in summary:
    b = summary['B']
    facts.append(dict(big=f"{b['late']:,}", label='late steps once the decoder shares the load\'s priority'))
rv, rg = summary.get('F', {}).get('recovery'), summary.get('G', {}).get('recovery')
if rv and rg:
    facts.append(dict(big=f"{rv['restart_us']['median'] / 1000:.1f} / {rg['restart_us']['median'] / 1000:.1f} ms",
                      label=f"median time from a decoder crash / a hang to a new decoder running ({rv['n']} crashes and {rg['n']} hangs with the CPU flooded; late steps while recovering: {rv['late']} after crashes, {rg['late']} after hangs)"))
elif rv:
    facts.append(dict(big=f"{rv['restart_us']['median'] / 1000:.1f} ms", label=f"median time from a decoder crash to a new decoder running ({rv['n']} crashes with the CPU flooded, {rv['late']} steps late)"))
facts.append(dict(big=f"{off['top12r']['cer'] * 100:.1f}% vs {off['top12']['cer'] * 100:.1f}%", label=f"letters wrong with the 12 busiest electrodes lost: rebuilt from the live ones vs guard off ({off['top12g']['cer'] * 100:.1f}% fed the calibration mean; 63 sentences, offline)"))
if summary.get('A', {}).get('lm'):
    a = summary['A']; L = a['lm']
    facts.append(dict(big=f"{a['cer'] * 100:.1f}% → {L['cer'] * 100:.1f}%", label=f"letters wrong on QNX, before and after the language model (quillsay at RR 10, below the decoder), {L['sentences']} held-out sentences, CPU flooded"))
elif summary.get('A', {}).get('cer') is not None:
    facts.append(dict(big=f"{summary['A']['cer'] * 100:.1f}%", label='character error rate on QNX with the guard on, 63 held-out sentences, no language model'))
# what only Quill has first: the dead-electrode rebuild, then the words
for key in ('language model', 'electrodes lost'):
    i = next((k for k, f in enumerate(facts) if key in f['label']), None)
    if i is not None: facts.insert(0, facts.pop(i))
default = int(os.environ.get('QUILL_DEFAULT', '0'))
def run_info(X):   # the label, the note with this run's own numbers, and the sentences it decoded (run B ran out of time on some)
    r = dict(RUNS[X]); v = summary[X]
    if X == 'H': r['note'] = r['note'].format(late='none' if v['late'] == 0 else v['late'], steps=v['steps'], worst=v['worst_us'] / 1000)
    r['done'] = [p['i'] for p in v['per']]
    return r
json.dump(dict(
    sentences=[dict(truth=clean(s['true']), day=day(s['session'])) for s in S],
    runs={X: run_info(X) for X in summary}, default=default, facts=facts,
), open(os.path.join(web, 'runs', 'index.json'), 'w'), separators=(',', ':'))
for X, v in summary.items():
    print(X, v['sentences'], 'sent', v['steps'], 'steps', v['late'], 'late', 'worst', v['worst_us'], 'us', 'CER', v['errors'], '/', v['chars'], v['cer'], v.get('recovery', ''))

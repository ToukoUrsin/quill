#!/usr/bin/env python3
"""Turn the recorded KVM bench sessions into the page's replay data and a summary.
   make_runs.py DATA_DIR BENCH_DIR WEB_DIR EVIDENCE_JSON
   BENCH_DIR holds bench-X.serial and bench-X.stream.jsonl (tools/kvm/session.py) for X in A B C D E."""
import json, os, re, sys
import numpy as np
data, bench, web, evid = sys.argv[1:5]
man = json.load(open(os.path.join(data, 'manifest.json')))
S = man['sentences']
RUNS = {
  'A': dict(badge='Recorded on QNX 8.0 · CPU flooded', note='quilld decodes at SCHED_FIFO 50. On the same single core, a spin loop and a 32 MB memory streamer run at priority 10 the whole time. Recorded on QNX 8.0 under KVM, the guest\'s one vCPU pinned to its own core of an Intel i7 laptop.'),
  'B': dict(badge='Recorded on QNX 8.0 · decoder demoted', note='The same decoder at SCHED_RR 10, the load\'s own priority. Each read of /dev/cortex now waits its turn behind the load, steps end late, and the text falls behind the hand. Same binary, same data: only the priority changed.'),
  'C': dict(badge='Recorded on QNX 8.0 · idle', note='No load.'),
  'D': dict(badge='Recorded on QNX 8.0 · 12 electrodes lost', note='Halfway through every sentence the 12 busiest electrodes go silent, as if their connector failed. Silence looks like a strong signal to the network; the guard spots a channel that stays silent far longer than its own firing rate allows and feeds it its calibration mean.'),
  'E': dict(badge='Recorded on QNX 8.0 · 12 lost, no guard', note='The same failure with the guard switched off: the network reads the dead electrodes as a strong signal and the letters go wrong.'),
}
QL = re.compile(r'QUILL trial=(\d+) name=(\S+) steps=(\d+) late=(\d+) worst_us=(\d+) guard=(\d) cut=(\d+) dead_events=(\d+) text=(.*)')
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
    base = 0; errs = chars = 0; per = []
    for i, s in enumerate(S):
        truth = s['true']
        out = dict(nb=nbs[i] // 2 * 2, text=[], lat=[], final=q.get(i))
        if i in best:
            s0, g = best[i]; prevt = None; prevh = None
            for r in g:
                b = r['seq'] - s0
                if b < 0: continue
                t = r['text'] if r['writing'] else (q[i]['text'] if i in q else r['text'])
                # when the decoder is behind (run B), its text reaches the screen later than the bin it decoded:
                # shown at bin + the worst step latency so far, which in a falling-behind run is the current lag
                if t != prevt: out['text'].append([b, t, round(r['trial_worst_us'] / 10000) if r['trial_late'] else 0]); prevt = t
                h = r['hist']; win = 0
                if prevh is not None:
                    for k in range(63, -1, -1):
                        if h[k] > prevh[k]: win = (k + 1) * 500 if k < 63 else max(32000, r['trial_worst_us']); break
                prevh = h
                out['lat'].append([b, win, r['trial_late'], max(0, r['steps'] - base), r['trial_worst_us']])
        if X in ('D', 'E'):
            norm = np.fromfile(os.path.join(data, 'sent', s['name'] + '.norm'), dtype=np.float32)[:192]
            order = sorted(range(192), key=lambda c: -norm[c])
            out['cut_ch'] = order[:12]; out['cut_at'] = int(nbs[i] * 0.5)
        if i in q:
            base += q[i]['steps']
            e = lev(q[i]['text'], truth); errs += e; chars += len(truth)
            per.append(dict(i=i, name=s['name'], text=q[i]['text'], truth=truth, errors=e, steps=q[i]['steps'], late=q[i]['late'], worst_us=q[i]['worst_us'], dead_events=q[i]['dead_events']))
        json.dump(out, open(os.path.join(web, 'runs', X, f'{i}.json'), 'w'), separators=(',', ':'))
    summary[X] = dict(sentences=len(per), steps=sum(p['steps'] for p in per), late=sum(p['late'] for p in per),
                      worst_us=max([p['worst_us'] for p in per] or [0]), errors=errs, chars=chars, cer=round(errs / chars, 4) if chars else None,
                      dead_events=sum(p['dead_events'] for p in per), per=per)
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
facts.append(dict(big=f"{off['top12g']['cer'] * 100:.1f}% vs {off['top12']['cer'] * 100:.1f}%", label='errors with 12 electrodes lost: guard on vs off (63 sentences)'))
facts.append(dict(big=f"{off['intact']['cer'] * 100:.1f}%", label='character error rate, 63 held-out sentences, no language model'))
default = int(os.environ.get('QUILL_DEFAULT', '0'))
json.dump(dict(
    sentences=[dict(truth=clean(s['true']), day=day(s['session'])) for s in S],
    runs={X: RUNS[X] for X in summary}, default=default, facts=facts,
), open(os.path.join(web, 'runs', 'index.json'), 'w'), separators=(',', ':'))
for X, v in summary.items():
    print(X, v['sentences'], 'sent', v['steps'], 'steps', v['late'], 'late', 'worst', v['worst_us'], 'us', 'CER', v['errors'], '/', v['chars'], v['cer'])

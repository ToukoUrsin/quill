#!/usr/bin/env python3
"""Collect every published number into web/numbers.json from the raw logs in evidence/.
   collect_numbers.py  (run from the repo root)"""
import json, re
QL = re.compile(r'QUILL trial=(\d+) name=(\S+) steps=(\d+) late=(\d+) worst_us=(\d+) guard=(\d) cut=(\d+) dead_events=(\d+) text=(.*)')

def bench(path):
    t = open(path, encoding='utf-8', errors='replace').read().replace('\r', '')
    t = t[t.find('BENCHSTART'):]
    q = {}
    for m in QL.finditer(t):
        q[int(m.group(1))] = dict(name=m.group(2), steps=int(m.group(3)), late=int(m.group(4)), worst_us=int(m.group(5)), text=m.group(9).strip())
    return q

def tot(q):
    return dict(sentences=len(q), steps=sum(r['steps'] for r in q.values()), late=sum(r['late'] for r in q.values()),
                sentences_with_late=sum(1 for r in q.values() if r['late']), worst_ms=round(max(r['worst_us'] for r in q.values()) / 1000, 1))

off = {}
for ln in open('evidence/offline/results.tsv'):
    p = ln.rstrip('\n').split('\t')
    if len(p) >= 3: off.setdefault(p[0], {})[p[1].split('/')[-1]] = p[2].rstrip('~')
offj = json.load(open('evidence/offline/results.tsv.json'))
summ = json.load(open('evidence/kvm/pinned/summary.json'))
CFG = dict(A='intactg', B='intactg', C='intactg', D='top12g', E='top12')
WHAT = dict(A='decoder at SCHED_FIFO 50, spin loop + 32 MB memory streamer at priority 10 on the same core',
            B='decoder demoted to SCHED_RR 10, the load\'s own priority, same load',
            C='no load', D='load as A; the 12 busiest electrodes go silent halfway through every sentence; guard on',
            E='as D with the guard off')
def parity(q, X):
    o = off[CFG[X]]
    return sum(1 for v in q.values() if o.get(v['name']) == v['text'].rstrip('~'))
runs, same, total = {}, 0, 0
for X in 'ABCDE':
    q = bench(f'evidence/kvm/pinned/bench-{X}.serial')
    r = tot(q); r['setup'] = WHAT[X]
    r['char_errors'] = summ[X]['errors']; r['chars'] = summ[X]['chars']; r['cer'] = summ[X]['cer']
    r['identical_to_offline'] = parity(q, X)
    if X != 'B': same += r['identical_to_offline']; total += len(q)
    runs[X] = r
runs['B']['note'] = ('the demoted decoder fell up to 5 s behind, so the bench window closed after 55 of 63 sentences; '
                     'steps that end that late also lose bins, so its text differs from the offline decoder')
runs['D']['note'] = ('the 20 late steps fall in 9 sentences in the last third of the run (trials 39-62); in each one the step '
                     'started late, while the decode itself never took longer than the deadline (late_decode_only = 0 in the stream). Run again with only two guests '
                     '(below, "pair"), D had none')
def extra(d, Xs):
    out = {}
    for X in Xs:
        q = bench(f'evidence/kvm/{d}/bench-{X}.serial')
        out[X] = dict(tot(q), identical_to_offline=parity(q, X))
    return out
out = {
  'machine': 'QNX 8.0 x86_64 guest under KVM, 1 vCPU, on a Dell XPS 15 7590 laptop (Intel Core i7-9750H, 6 cores)',
  'data': '63 held-out sentences of participant T5 (Willett et al. 2021, Dryad doi:10.5061/dryad.wh70rxwmv), 3484 characters',
  'deadline_ms': 20,
  'late_means': 'a decoding step that ends more than 20 ms after the tick of its bin',
  'batch': ('main run: all five benches at once as five single-vCPU guests, each guest\'s vCPU thread pinned to its own '
            'laptop core at SCHED_FIFO 20 on Linux, the CPU governor on performance (tools/kvm/run-pinned.sh)'),
  'runs': runs,
  'parity': {'sentences': total, 'identical_to_offline_decoder': same,
             'note': 'final QNX text of runs A, C, D and E compared with the same C decoder run offline on Linux'},
  'other_runs': {
    'pair': {'note': 'D and A again, only these two guests, pinned as above (tools/kvm/run-pair.sh)', **extra('pair', 'AD')},
    'solo': {'note': 'each bench alone on the laptop, not pinned', **extra('solo', 'ACDE')},
    'shared': {'note': 'A, D and E side by side, then B and C, not pinned, normal power settings: the host\'s own scheduler '
                       'delayed a few steps even in the idle run', **extra('shared', 'ACDE')},
  },
  'guard_offline': {k: dict(errors=offj[k]['errors'], cer=offj[k]['cer'], ci95=offj[k]['ci95']) for k in
                    ('intact', 'intactg', 'top12', 'top12g', 'top24', 'top24g', 'rand24s1', 'rand24s1g', 'rand48s1', 'rand48s1g')},
}
json.dump(out, open('web/numbers.json', 'w'), indent=1)
print(json.dumps({k: (v['late'], v['worst_ms'], v['identical_to_offline']) for k, v in runs.items()}))
print(json.dumps({d: {k: (v['late'], v['worst_ms'], v['sentences'], v['identical_to_offline']) for k, v in r.items() if k != 'note'} for d, r in out['other_runs'].items()}))

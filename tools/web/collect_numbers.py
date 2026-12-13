#!/usr/bin/env python3
"""Collect every published number into web/numbers.json from the raw logs in evidence/.
   collect_numbers.py  (run from the repo root, after tools/web/make_runs.py has written evidence/kvm/main/summary.json)"""
import json, re
QL = re.compile(r'QUILL trial=(\d+) name=(\S+) steps=(\d+) late=(\d+) worst_us=(\d+) guard=(\d) cut=(\d+) dead_events=(\d+)(?: rebuilds=\d+ fix_inline=\d+)? text=(.*)')
RB = re.compile(r'QUILL trial=\d+ .*? rebuilds=(\d+) fix_inline=(\d+) text=')
RS = re.compile(r'quilld: rebuild: (\d+) dead electrodes?, rebuilt from the \d+ live ones; weights solved in ([\d.]+) ms')
RL = re.compile(r'QUILL recover n=(\d+) mode=(\d+) restart_us=(\d+) ontime_us=(\d+) late=(\d+) trial=(\d+)')

def read(path):
    t = open(path, encoding='utf-8', errors='replace').read().replace('\r', '')
    return t[t.find('BENCHSTART'):]

def bench(path):
    q = {}
    for m in QL.finditer(read(path)):
        q[int(m.group(1))] = dict(name=m.group(2), steps=int(m.group(3)), late=int(m.group(4)), worst_us=int(m.group(5)), text=m.group(9).strip())
    return q

def tot(q):
    return dict(sentences=len(q), steps=sum(r['steps'] for r in q.values()), late=sum(r['late'] for r in q.values()),
                sentences_with_late=sum(1 for r in q.values() if r['late']), worst_ms=round(max(r['worst_us'] for r in q.values()) / 1000, 1))

def recovery(path):
    rec = [dict(mode=int(m.group(2)), restart_us=int(m.group(3)), ontime_us=int(m.group(4)), late=int(m.group(5))) for m in RL.finditer(read(path))]
    if not rec: return None
    ms = lambda k: (lambda v: dict(min=v[0] / 1000, median=v[len(v) // 2] / 1000, max=v[-1] / 1000))(sorted(r[k] for r in rec))
    return dict(faults=len(rec), restart_ms=ms('restart_us'), back_on_time_ms=ms('ontime_us'),
                late_steps_during_recovery=sum(r['late'] for r in rec), most_late_in_one_recovery=max(r['late'] for r in rec),
                watchdog_kills=read(path).count('quilld: watchdog:'))

off = {}
for ln in open('evidence/offline/results.tsv'):
    p = ln.rstrip('\n').split('\t')
    if len(p) >= 3: off.setdefault(p[0], {})[p[1].split('/')[-1]] = p[2].rstrip('~')
offj = json.load(open('evidence/offline/results.tsv.json'))
summ = json.load(open('evidence/kvm/main/summary.json'))
CFG = dict(A='intactr', B='intactr', C='intactr', D='top12r', E='top12', F='intactr', G='intactr', H='intactr')
WHAT = dict(A='decoder at SCHED_FIFO 50, spin loop + 32 MB memory streamer at priority 10 on the same core',
            B='decoder demoted to SCHED_RR 10, the load\'s own priority, same load',
            C='no load', D='load as A; the 12 busiest electrodes go silent halfway through every sentence; guard on: each dead electrode is rebuilt from the live ones',
            E='as D with the guard off',
            F='as A, and halfway through every sentence the decoder process is killed (SIGKILL)',
            G='as A, and halfway through every sentence the decoder hangs (spins without stepping); its watchdog sees the step stop moving and kills it within milliseconds',
            H='as A, plus a runaway thread at priority 58, above the decoder, its watchdog and its supervisor, that never stops spinning; it runs under SCHED_SPORADIC: at 58 for at most 1 ms of every 20 ms, at priority 5 otherwise')
def parity(q, X):
    o = off[CFG[X]]
    return sum(1 for v in q.values() if o.get(v['name']) == v['text'].rstrip('~'))
runs, same, total = {}, 0, 0
for X in 'ABCDEFGH':
    p = f'evidence/kvm/main/bench-{X}.serial'
    q = bench(p)
    r = tot(q); r['setup'] = WHAT[X]
    txt = read(p); rb = [(int(a), int(b)) for a, b in RB.findall(txt)]; sv = sorted(float(t) for _, t in RS.findall(txt))
    if rb: r['rebuild'] = dict(rebuilds=sum(a for a, _ in rb), solved_by_decoder=sum(b for _, b in rb),
                               solve_ms_logged=dict(n=len(sv), median=sv[len(sv) // 2], max=sv[-1]) if sv else None)
    r['char_errors'] = summ[X]['errors']; r['chars'] = summ[X]['chars']; r['cer'] = summ[X]['cer']
    r['identical_to_offline'] = parity(q, X)
    rc = recovery(p)
    if rc: r['recovery'] = rc; r['late_outside_recovery'] = r['late'] - rc['late_steps_during_recovery']
    if X != 'B': same += r['identical_to_offline']; total += len(q)
    runs[X] = r
if runs['B']['sentences'] < 63: runs['B']['note'] = (f"the demoted decoder fell seconds behind; {63 - runs['B']['sentences']} of the 63 sentences have no result line in the console log, so B counts {runs['B']['sentences']}; "
                     'steps that end that late also lose bins, so its text differs from the offline decoder')
def extra(d, Xs):
    out = {}
    for X in Xs:
        q = bench(f'evidence/kvm/{d}/bench-{X}.serial')
        out[X] = dict(tot(q), identical_to_offline=parity(q, X))
        rc = recovery(f'evidence/kvm/{d}/bench-{X}.serial')
        if rc: out[X]['recovery'] = rc
    return out
EARLY = 'earlier binary, before the checkpoint and the supervisor: '
HR = re.compile(r'# hog: runaway at (.*?) for (\d+) ms')
def smoke(*paths):
    out = []
    for p in paths:
        t = read(p) if 'BENCHSTART' in open(p, errors='replace').read() else open(p, errors='replace').read().replace('\r', '')
        for m in HR.finditer(t):
            q = QL.search(t, m.end())
            if q: out.append(dict(runaway=m.group(1), ms=int(m.group(2)), late=int(q.group(4)), worst_ms=round(int(q.group(5)) / 1000, 1), steps=int(q.group(3)),
                                  watchdog_kills=t[m.end():q.start()].count('quilld: watchdog:')))
    return out
out = {
  'machine': 'QNX 8.0 x86_64 guest under KVM, 1 vCPU, on a Dell XPS 15 7590 laptop (Intel Core i7-9750H, 6 cores)',
  'data': '63 held-out sentences of participant T5 (Willett et al. 2021, Dryad doi:10.5061/dryad.wh70rxwmv), 3484 characters',
  'deadline_ms': 20,
  'late_means': 'a decoding step that ends more than 20 ms after the tick of its bin',
  'batch': ('main run: A, F, G and C at once as four single-vCPU guests, then D, E, B and H; each guest\'s vCPU thread pinned to its own '
            'laptop core at SCHED_FIFO 20 on Linux, its other QEMU threads on that core\'s hyperthread sibling, guest RAM locked; '
            'the guests run in a systemd slice that owns cores 1-4 and their siblings, every other process on the laptop is held on '
            'the remaining two cores, the CPU governor on performance (tools/kvm/run-v13.sh, run-set.sh); image v13: v12 plus the dead-electrode rebuild (guard 2, on by default); the language model '
            '(quillsay, SCHED_RR 10) runs through every sentence of every bench. C and H are from a second batch of their own on host CPUs 1 and 2 '
            '(tools/kvm/run-v13c.sh): in the first batch, on host CPU 4 while the laptop was short of memory, C had a 158 ms stall and H 75 late steps '
            '(evidence/kvm/main-v13-pass1). In the second batch C and H were late in the same sentence (sentence 9) at the same time; they are separate guests, so that points at the host'),
  'runs': runs,
  'parity': {'sentences': total, 'identical_to_offline_decoder': same,
             'note': 'final QNX text of runs A, C, D, E, F, G and H compared with the same C decoder run offline on Linux'},
  'other_runs': {
    'main-v13-pass1': {'note': 'C and H in the first v13 batch, on host CPU 4 beside other guests, while the laptop was short of memory (swap about 7 GB used) and other jobs ran on the held cores', **extra('main-v13-pass1', 'CH')},
    'main-v12': {'note': 'the same benches A-H on image v12, before the rebuild (the guard fed dead electrodes their calibration mean)', **extra('main-v12', 'ACDEFGH')},
    'main-v12-pass2': {'note': 'A, F, G and C again on the same v12 image right after the main run, while the laptop was short of memory (its 12 GB of swap nearly full, load average about 40, another job encoding video on the held cores): stalls of the host hit all four guests in the same sentences', **extra('main-v12-pass2', 'ACFG')},
    'main-v11': {'note': 'the same benches A-H on image v11, whose language model kept 2.28 million word pairs (v12 keeps the 721,705 seen at least 10 times)', **extra('main-v11', 'ACDEFGH')},
    'main-v10': {'note': 'the same benches A-H on image v10, the same decoder without the language model', **extra('main-v10', 'ACDEFGH')},
    'main-v7': {'note': 'the same benches A-H on the previous image (v7), where the watchdog killed a decoder only after 50 ms without a step and the standby waited on a semaphore', **extra('main-v7', 'ACDEFGH')},
    'main-v6': {'note': 'the same benches A-H on image v6, where the supervisor forked a new decoder after a crash instead of waking a warm standby', **extra('main-v6', 'ACDEFGH')},
    'ab': {'note': 'D and H again, images v6 and v7 side by side as four guests, after the main run', 'v6': extra('ab/v6', 'DH'), 'v7': extra('ab/v7', 'DH')},
    'main-v5': {'note': 'benches A-G on the image before that (before hog\'s runaway mode and the live demo\'s reset fixes)', **extra('main-v5', 'ACDEFG')},
    'unfenced': {'note': 'image v7, same layout, A, F, G and C at once, before the laptop\'s other processes (desktop, browser) were fenced '
                         'off the bench cores and their siblings: they could still run beside the guests', **extra('unfenced', 'ACFG')},
    'pinned': {'note': EARLY + 'all five benches at once, pinned', **extra('pinned', 'ACDE')},
    'pair': {'note': EARLY + 'D and A again, only these two guests, pinned', **extra('pair', 'AD')},
    'solo': {'note': EARLY + 'each bench alone on the laptop, not pinned', **extra('solo', 'ACDE')},
    'shared': {'note': EARLY + 'A, D and E side by side, then B and C, not pinned, normal power settings: the host\'s own scheduler '
                       'delayed a few steps even in the idle run', **extra('shared', 'ACDE')},
  },
  'runaway_smoke': {'note': 'one sentence (trial 7) with the CPU flooded while hog r runs a thread at priority 58 (evidence/kvm/runaway)',
                    'v10': smoke('evidence/kvm/runaway/runaway-smoke-v10.serial', 'evidence/kvm/runaway/runaway-smoke2-v10.serial'),
                    'v7': smoke('evidence/kvm/runaway/runaway-smoke.serial', 'evidence/kvm/runaway/runaway-smoke2.serial')},
  'guard_offline': {k: dict(errors=offj[k]['errors'], cer=offj[k]['cer'], ci95=offj[k]['ci95']) for k in
                    ('intact', 'intactg', 'intactr', 'top12', 'top12g', 'top12r', 'top24', 'top24g', 'top24r', 'rand24s1', 'rand24s1g', 'rand24s1r', 'rand48s1', 'rand48s1g', 'rand48s1r')},
}
# the language model (quillsay) on QNX: its words for every sentence of every bench, scored against the prompts (tools/web/make_runs.py)
_sm = json.load(open('evidence/kvm/main/summary.json'))
out['language_model'] = {
  'what': 'quillsay, SCHED_RR 10, type lm_t: reads the decoder\'s per-letter scores (shared memory, read-only) and picks words with a '
          '65,000-word vocabulary and the 721,705 word pairs seen at least 10 times in WikiText-103; tuned on the odd-numbered sentences of a separate '
          'offline run, evidence/lm/README.md',
  'benches': {X: dict(letters_wrong_before=_sm[X]['lm']['raw_errors'], letters_wrong_after=_sm[X]['lm']['errors'], chars=_sm[X]['lm']['chars'],
                      cer_before=round(_sm[X]['lm']['raw_errors'] / _sm[X]['lm']['chars'], 4), cer_after=round(_sm[X]['lm']['errors'] / _sm[X]['lm']['chars'], 4),
                      mean_ms_per_letter=round(_sm[X]['lm']['mean_us'] / 1000, 1), worst_ms_per_letter=round(_sm[X]['lm']['worst_us'] / 1000, 1))
              for X in 'ACDEFGH' if _sm.get(X, {}).get('lm')},
}
json.dump(out, open('web/numbers.json', 'w'), indent=1)
print(json.dumps({k: (v['late'], v['worst_ms'], v['identical_to_offline'], v.get('recovery')) for k, v in runs.items()}, indent=0))
print(json.dumps({d: {k: (v['late'], v['worst_ms'], v['sentences'], v['identical_to_offline']) for k, v in r.items() if k not in ('note', 'v6', 'v7')} for d, r in out['other_runs'].items()}))
print(json.dumps({k: {X: (v['late'], v['worst_ms']) for X, v in out['other_runs']['ab'][k].items()} for k in ('v6', 'v7')}))

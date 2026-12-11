# Character error rate per condition with a sentence-level bootstrap 95% CI.  python3 score.py manifest.json results.tsv
import json, sys, random, collections
m = json.load(open(sys.argv[1])); true = {x['name']: x['true'] for x in m['sentences']}
def ed(a, b):
    p = list(range(len(b) + 1))
    for i, ca in enumerate(a, 1):
        q = [i]
        for j, cb in enumerate(b, 1): q.append(min(p[j] + 1, q[j - 1] + 1, p[j - 1] + (ca != cb)))
        p = q
    return p[-1]
R = collections.defaultdict(dict)
for line in open(sys.argv[2]):
    c, path, dec, dead = line.rstrip('\n').split('\t'); name = path.split('/')[-1]
    R[c][name] = (ed(dec, true[name]), len(true[name]), int(dead))
out = {}
rng = random.Random(7)
for c, d in sorted(R.items()):
    names = sorted(d); E = sum(d[n][0] for n in names); N = sum(d[n][1] for n in names)
    bs = []
    for _ in range(2000):
        smp = [rng.choice(names) for _ in names]; bs.append(sum(d[n][0] for n in smp) / sum(d[n][1] for n in smp))
    bs.sort()
    out[c] = {'sentences': len(names), 'errors': E, 'chars': N, 'cer': round(E / N, 4), 'ci95': [round(bs[49], 4), round(bs[1949], 4)],
              'dead_events': sum(d[n][2] for n in names)}
    print(f"{c:12s} {len(names):3d} sent  {E:4d}/{N} = {100*E/N:5.2f}%  CI [{100*bs[49]:.2f}, {100*bs[1949]:.2f}]  dead_events {out[c]['dead_events']}")
json.dump(out, open(sys.argv[2] + '.json', 'w'), indent=1)

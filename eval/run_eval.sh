#!/bin/bash
# Offline accuracy of the Quill core on every held-out test sentence of the published HeldOutTrials split,
# intact and with electrodes lost mid-sentence: raw (suffix none), guard feeding the calibration mean (g), guard rebuilding
# dead electrodes from live ones (r). Uses every core of the machine it runs on.
#   eval/run_eval.sh DATA_DIR OUT.tsv
set -e
D=$1; OUT=$2; here=$(cd "$(dirname "$0")" && pwd)
gcc -O3 -ffast-math -o /tmp/quill_eval "$here/quill_eval.c" "$here/../src/quill_core.c" -lm
python3 - "$D" > /tmp/jobs.txt <<'EOF'
import json,sys
D=sys.argv[1]; m=json.load(open(D+'/manifest.json'))
conds=[('intact',0,0,1,0),('top12',12,1,1,0),('top12g',12,1,1,1),('top12r',12,1,1,2),('top24',24,1,1,0),('top24g',24,1,1,1),('top24r',24,1,1,2)]
for s in (1,2,3):
    conds+= [(f'rand24s{s}',24,0,s,0),(f'rand24s{s}g',24,0,s,1),(f'rand24s{s}r',24,0,s,2),(f'rand48s{s}',48,0,s,0),(f'rand48s{s}g',48,0,s,1),(f'rand48s{s}r',48,0,s,2)]
conds.append(('intactg',0,0,1,1)); conds.append(('intactr',0,0,1,2))
for x in m['sentences']:
    for c in conds: print(c[0], x['name'], x['session'], *c[1:])
EOF
cat /tmp/jobs.txt | xargs -P "${JOBS:-$(nproc)}" -L 1 sh -c '/tmp/quill_eval '"$D"'/base.f32 '"$D"'/days/$2.f32 '"$D"'/sent/$1 $3 $4 $5 $6 0.5 | sed "s|^|$0\t|"' > "$OUT"
wc -l "$OUT"

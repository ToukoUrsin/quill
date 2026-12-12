#!/bin/bash
# Per-letter probabilities for the language model, offline: every held-out sentence through eval/quill_eval with QE_LP set.
# Run from a directory holding data/ (the export: manifest.json, base.f32, days/, sent/) and copies of quill_eval.c and the core.
#   lp/   all electrodes, guard on      lp12/  the 12 busiest lost halfway, guard on
set -e
gcc -O3 -ffast-math -o qe quill_eval.c quill_core.c -lm
python3 -c "import json; [print(x['name'], x['session']) for x in json.load(open('data/manifest.json'))['sentences']]" > jobs.txt
while read n s; do QE_LP=lp ./qe data/base.f32 data/days/$s.f32 data/sent/$n 0 1 1 1 0.5; done < jobs.txt > intactg.tsv
while read n s; do QE_LP=lp12 ./qe data/base.f32 data/days/$s.f32 data/sent/$n 12 1 1 1 0.5; done < jobs.txt > top12g.tsv

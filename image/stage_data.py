#!/usr/bin/env python3
"""Copy the exported recordings into the image's data partition: the network, one input layer per
recording day, and every held-out sentence (.u8 bins, .norm calibration, .txt what T5 was asked to write),
plus playlist.txt (sentence and day, in the order cortexd plays them)."""
import json, shutil, sys, os
src, dst = sys.argv[1], sys.argv[2]
man = json.load(open(os.path.join(src, 'manifest.json')))
shutil.copy(os.path.join(src, 'base.f32'), dst)
for d in man['days']:
    shutil.copy(os.path.join(src, 'days', d + '.f32'), os.path.join(dst, 'days'))
with open(os.path.join(dst, 'playlist.txt'), 'w') as pl:
    for s in man['sentences']:
        for ext in ('u8', 'norm'):
            shutil.copy(os.path.join(src, 'sent', f"{s['name']}.{ext}"), os.path.join(dst, 'sent'))
        open(os.path.join(dst, 'sent', s['name'] + '.txt'), 'w').write(s['true'] + '\n')
        pl.write(f"{s['name']} {s['session']}\n")
print('staged', len(man['sentences']), 'sentences over', len(man['days']), 'days')

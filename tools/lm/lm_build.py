# Builds Quill's word language model from WikiText-103 (Merity et al. 2016, CC BY-SA 3.0): a 65,000-word vocabulary,
# unigram counts and bigram counts (kept when seen at least MINC times: 10 keeps 721,705 pairs, 6.6 MB, as good as 3's 2.3 million). Writes lm.bin + lm.txt.
import re, struct, collections, urllib.request, os, sys
import pyarrow.parquet as pq
V, MINC = 65000, 10
base = 'https://huggingface.co/datasets/Salesforce/wikitext/resolve/main/wikitext-103-raw-v1/'
files = ['train-00000-of-00002.parquet', 'train-00001-of-00002.parquet']
os.makedirs('dl', exist_ok=True)
for f in files:
    if not os.path.exists('dl/' + f): urllib.request.urlretrieve(base + f, 'dl/' + f)
W = re.compile(r"[a-z]+(?:'[a-z]+)?")
def sents():
    for f in files:
        for line in pq.read_table('dl/' + f).column('text').to_pylist():
            line = line.strip().lower()
            if not line or line.startswith('='): continue
            line = line.replace(' @-@ ', '-').replace(" 's", "'s").replace(" n't", "n't").replace(" 'm", "'m").replace(" 're", "'re").replace(" 've", "'ve").replace(" 'll", "'ll").replace(" 'd", "'d").replace(" 't", "'t")
            for s in re.split(r'[.?!;:]\s', line):
                w = W.findall(s)
                if w: yield w
uni = collections.Counter()
for w in sents(): uni.update(w)
vocab = [w for w, _ in uni.most_common(V)]
idx = {w: i + 1 for i, w in enumerate(vocab)}   # 0 = <s>/<unk>
bi = collections.Counter(); n_tok = 0
for w in sents():
    p = 0
    for x in w:
        q = idx.get(x, 0); n_tok += 1
        if q: bi[(p, q)] += 1
        p = q
bi = sorted((k, c) for k, c in bi.items() if c >= MINC and not (k[0] == 0 and False))
with open('lm.bin', 'wb') as o:
    o.write(b'QLM1'); o.write(struct.pack('<III', len(vocab), len(bi), n_tok))
    for w in vocab: b = w.encode(); o.write(struct.pack('<B', len(b)) + b)
    o.write(struct.pack('<%dI' % len(vocab), *[uni[w] for w in vocab]))
    # unigram count of <s> (number of sentences) is the sum of bigrams from 0
    for (a, b), c in bi: o.write(struct.pack('<HHI', a, b, c))
print('vocab', len(vocab), 'bigrams', len(bi), 'tokens', n_tok, 'bytes', os.path.getsize('lm.bin'))
open('lm.txt', 'w').write('WikiText-103 (Merity et al. 2016, CC BY-SA 3.0), lowercased words, contractions joined; %d words, %d bigrams seen at least %d times, %d tokens\n' % (len(vocab), len(bi), MINC, n_tok))
import shutil; shutil.rmtree('dl')

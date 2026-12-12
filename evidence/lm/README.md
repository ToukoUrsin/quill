# The language model, offline

quilld writes letters; quillsay (`qnx/quillsay.c`, `src/quill_lm.c`) reads them as words. For each letter, the decoder
passes on its 31 log-probabilities. quillsay searches a word lattice over them: any word of a 65,000-word vocabulary may
cover a span of written letters, with letters swapped (priced by the network's own probabilities), dropped or added (a
fixed price each); words are separated by a space or a mark, or run together (a price); a bigram model of English,
counted in WikiText-103 (Merity et al. 2016, CC BY-SA 3.0; `tools/lm/lm_build.py`, `lm.txt`), scores each word after
the one before. A word the vocabulary lacks can stand as written. 12 hypotheses per letter position.

Same 63 held-out sentences and the same network as `evidence/offline` (this build's quill_eval matches its text letter for
letter). The six prices were tuned on the odd-numbered sentences (1st, 3rd, ...); the even-numbered ones were never used to
tune.

| Letters in | Sentences | Letters wrong, raw → with the model | Words wrong, raw → with the model | Sentences exactly right |
|---|---|---|---|---|
| guard on, all electrodes | all 63 | 3.4% → 1.0% | 15.6% → 4.4% | 15 → 44 |
| guard on, all electrodes | 31 never used to tune | 3.3% → 1.0% | 14.8% → 4.5% | 7 → 21 |
| 12 busiest electrodes lost, guard on | all 63 | 6.5% → 3.5% | 23.3% → 9.6% | 9 → 31 |
| 12 busiest electrodes lost, guard on | 31 never used to tune | 6.2% → 3.3% | 22.3% → 9.3% | 5 → 17 |

The model keeps the 721,705 word pairs seen at least 10 times (6.6 MB). Keeping every pair seen 3 times (2.28 million,
image v11) scored the same within 0.1 point (1.0% and 3.5% on all 63) and its tables were three times larger in memory.
A smaller vocabulary did worse: 30,000 words, 1.4% and 4.0%; 10,000 words, 3.4% and 5.9%.

Words wrong: word-level edit distance, with each mark counted as a word. Per sentence (truth, raw, with the model):
`sentences-guard-on.tsv`, `sentences-12-lost.tsv` (columns: sentence, raw errors, model errors, truth, raw, model;
`>` is a space, `~` a period). On QNX the same code runs as quillsay; bench A's serial log has its reading of every
sentence (`QUILLSAY` lines), scored in `evidence/kvm/main/summary.json`.

Where it fails: words outside its vocabulary or its pairs ("alla's" becomes "all a's"), and a strong pair over a
right word ("cat fold" becomes "cat food").

Reproduce: `tools/lm/lm_lp.sh` (per-letter probabilities), `python3 tools/lm/lm_build.py` (lm.bin),
`make host`, then `SPC=-0.3 V=1 eval/lm_eval lm.bin truths.tsv lp 0.3 4.5 4.5 3 9 0` and `python3 tools/lm/lm_score.py OUT`.

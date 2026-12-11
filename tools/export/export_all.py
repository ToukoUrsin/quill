# Export the published CC0 handwriting-BCI checkpoint (Willett et al. 2021, Dryad doi:10.5061/dryad.wh70rxwmv,
# HeldOutTrials) to flat float32 for Quill's C decoder, plus every held-out test sentence as raw 10 ms bins.
# Our own code; it reads only the CC0 data and checkpoint.  Usage: python export_all.py UNPACKED_ROOT OUT_DIR
import sys, os, pickle, json, numpy as np, scipy.io as sio, tensorflow as tf
R = sys.argv[1] + '/handwritingBCIData'; OUT = sys.argv[2]
ck = R + '/RNNTrainingSteps/Step4_RNNTraining/HeldOutTrials/'
args = pickle.load(open(ck + 'args.p', 'rb')); V = tf.train.load_checkpoint(ck + 'model.ckpt-100000').get_tensor
ndays = sum(1 for k in args if k.startswith('sessionName_'))
days = [args['sessionName_%d' % i] for i in range(ndays)]
os.makedirs(OUT + '/days', exist_ok=True); os.makedirs(OUT + '/sent', exist_ok=True)
def cell(p):
    p = p + 'rnn/multi_rnn_cell/cell_0/cudnn_compatible_gru_cell/'
    return [V(p + 'gates/kernel'), V(p + 'gates/bias'), V(p + 'candidate/input_projection/kernel'), V(p + 'candidate/input_projection/bias'),
            V(p + 'candidate/hidden_projection/kernel'), V(p + 'candidate/hidden_projection/bias')]
with open(OUT + '/base.f32', 'wb') as f:
    for a in cell('') + cell('layer2/') + [V('RNN_layer0/startState').reshape(-1), V('readout_W'), V('readout_b')]:
        f.write(a.astype(np.float32).tobytes()); print('BASE', a.shape)
for i, s in enumerate(days):
    with open(f'{OUT}/days/{s}.f32', 'wb') as f:
        for a in [V('inputFactors_W_%d' % i), V('inputFactors_b_%d' % i)]: f.write(a.astype(np.float32).tobytes())
P = sio.loadmat(R + '/RNNTrainingSteps/trainTestPartitions_HeldOutTrials.mat')
man = []
for s in days:
    d = f'{R}/Datasets/{s}'
    if not os.path.exists(d + '/sentences.mat'): print('MISSING', s); continue
    sd = sio.loadmat(d + '/sentences.mat'); sl = sio.loadmat(d + '/singleLetters.mat')
    te = [int(x) for x in np.array(P[s + '_test']).ravel().tolist()] if (s + '_test') in P else []
    cond = [str(np.squeeze(c)) for c in sd['sentenceCondition'].ravel()]
    for i in te:
        nb = int(sd['numTimeBinsPerSentence'][i, 0]); X = sd['neuralActivityCube'][i, :nb]
        bi = np.argmin(np.abs(sl['blockList'].ravel().astype(int) - int(sd['sentenceBlockNums'][i, 0])))
        name = f'{s}_{i}'
        X.astype(np.uint8).tofile(f'{OUT}/sent/{name}.u8')
        np.concatenate([sl['meansPerBlock'][bi].ravel(), sl['stdAcrossAllData'].ravel()]).astype(np.float32).tofile(f'{OUT}/sent/{name}.norm')
        rt = sd['rnn_decodedText'].ravel()[i] if 'rnn_decodedText' in sd and np.size(sd['rnn_decodedText']) > i else ''
        man.append({'name': name, 'session': s, 'i': i, 'cond': cond[i], 'excluded': int(sd['excludedSentences'].ravel()[i]),
                    'true': str(np.squeeze(sd['intendedText'][i, 0])), 'bins': nb, 'paper_realtime': str(np.squeeze(rt)) if np.size(rt) else ''})
json.dump({'days': days, 'sentences': man}, open(OUT + '/manifest.json', 'w'), indent=0)
print('EXPORTED', len(man), 'test sentences over', len(days), 'days')

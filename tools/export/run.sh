#!/bin/bash
# Export the CC0 release of Willett et al. 2021 for Quill:  ./run.sh path/to/dryad-archive.tar.gz
# (the dataset archive from doi:10.5061/dryad.wh70rxwmv). Writes tools/export/out.
set -e
TAR=${1:?usage: ./run.sh path/to/dryad-archive.tar.gz}
mkdir -p /tmp/x && tar xzf "$TAR" -C /tmp/x --wildcards '*/Datasets/*' '*trainTestPartitions*' '*Step4_RNNTraining/HeldOutTrials/*'
uv run -q --python 3.11 --with 'tensorflow-cpu==2.15.*' --with numpy --with scipy python -I export_all.py /tmp/x out 2>&1 | grep -vE 'oneDNN|cpu_feature|rebuild TensorFlow|^W0000|tensorflow/core'
du -sh out

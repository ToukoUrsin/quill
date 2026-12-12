# Quill. make qnx: the QNX 8.0 programs (needs qcc from the QNX SDP). make host: the offline evaluator.
QNX_CC ?= qcc -Vgcc_ntox86_64
B = build/qnx
QNX = $(B)/cortexd $(B)/quilld $(B)/quillnet $(B)/quillctl $(B)/hog $(B)/quillsay
qnx: $(QNX)
$(B)/%: qnx/%.c qnx/quill.h
	mkdir -p $(B) && $(QNX_CC) -O2 -Wall -o $@ $<
$(B)/quillnet: qnx/quillnet.c
	mkdir -p $(B) && $(QNX_CC) -O2 -Wall -o $@ $< -lsocket
$(B)/quilld: qnx/quilld.c qnx/quill.h src/quill_core.c src/quill_core.h
	mkdir -p $(B) && $(QNX_CC) -O3 -Wall -o $@ qnx/quilld.c src/quill_core.c -lm
$(B)/quillsay: qnx/quillsay.c qnx/quill.h src/quill_lm.c src/quill_lm.h
	mkdir -p $(B) && $(QNX_CC) -O2 -Wall -o $@ qnx/quillsay.c src/quill_lm.c -lm
host: eval/quill_eval eval/lm_eval
eval/lm_eval: eval/lm_eval.c src/quill_lm.c src/quill_lm.h
	gcc -O2 -Wall -o $@ eval/lm_eval.c src/quill_lm.c -lm
eval/quill_eval: eval/quill_eval.c src/quill_core.c src/quill_core.h
	gcc -O3 -Wall -o $@ eval/quill_eval.c src/quill_core.c -lm
clean:
	rm -rf build eval/quill_eval eval/lm_eval
.PHONY: qnx host clean

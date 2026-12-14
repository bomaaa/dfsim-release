# Vanilla CGRA-ME whole-fabric check (see README.md).
#   make check  simulate mapped.dot under --primitives cgrame-vanilla and
#               compare with golden_rtl.txt, recorded from the RTL (no RTL needed)
DFSIM := ../..
BUILD := $(abspath $(DFSIM))/tmp/calib-cgrame-vanilla-fabric
PRESET ?= cgrame-vanilla
# Mapped IO pins in RTL port order (mapped.dot: a, b in; y, z out).
INS := 0:io_top_1.IOPin.io,0:io_top_2.IOPin.io
OUTS := 0:io_left_1.IOPin.io,0:io_top_3.IOPin.io

.PHONY: check
check:
	mkdir -p $(BUILD)
	python3 dfsim_side.py --dfsim $(DFSIM)/dfsim --preset $(PRESET) --ins $(INS) --outs $(OUTS) \
	  --hex a.hex,b.hex --files a.hex,b.hex --gates a,b,y,z --no-data -- --graph mapped.dot --mapped --orig-graph dfg.dot > $(BUILD)/dfsim.txt
	diff golden_rtl.txt $(BUILD)/dfsim.txt > $(BUILD)/diff.txt \
	  && echo "cgrame-vanilla fabric check: $$(wc -l < golden_rtl.txt) transfers identical" \
	  || { head -20 $(BUILD)/diff.txt; echo "($$(grep -c '^<' $(BUILD)/diff.txt) of $$(wc -l < golden_rtl.txt) RTL transfer lines differ)"; exit 1; }

# cgrame-vanilla primitive calibration (see ../README.md).
#   make check  compare dfsim's cgrame-vanilla primitives against golden_rtl.txt,
#               the traces recorded from the fabric's RTL (no RTL needed)
DFSIM := ../..
BUILD := $(DFSIM)/tmp/calib-cgrame-vanilla

.PHONY: check
check: $(BUILD)/dfsim_side
	$(BUILD)/dfsim_side > $(BUILD)/dfsim.txt
	diff golden_rtl.txt $(BUILD)/dfsim.txt && echo "cgrame-vanilla calibration: $$(wc -l < golden_rtl.txt) traces identical"

$(BUILD)/dfsim_side: dfsim_side.cpp ../scenarios.h $(wildcard $(DFSIM)/build/default/*.o)
	mkdir -p $(BUILD)
	g++ -std=c++17 -O1 -o $@ dfsim_side.cpp $(filter-out %/main.o,$(wildcard $(DFSIM)/build/default/*.o))

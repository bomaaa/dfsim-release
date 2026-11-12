CXX := g++
CXXFLAGS := -std=c++17 -Wall -Wextra -O2 -g -MMD -MP
LDFLAGS :=
SRC_DIR := src
BUILD_DIR := build
BIN := dfsim
RAMULATOR_DIR := thirdparty/ramulator2
PYTHON ?= python3

# ramulator_timing_model.cpp (the real Ramulator2-backed implementation)
# and ramulator_timing_model_stub.cpp (the always-safe default stub) are
# mutually exclusive -- exactly one is ever compiled. Default build:
# the stub, zero Ramulator2 dependency. `make WITH_RAMULATOR=1`: the real
# implementation, linked against thirdparty/ramulator2/libramulator.so
# (build it first with `make ramulator`). See src/ramulator_timing_model.h.
SRCS := $(filter-out $(SRC_DIR)/ramulator_timing_model.cpp $(SRC_DIR)/ramulator_power_plugin.cpp,$(wildcard $(SRC_DIR)/*.cpp))
ifeq ($(WITH_RAMULATOR),1)
SRCS := $(filter-out $(SRC_DIR)/ramulator_timing_model_stub.cpp,$(SRCS)) \
        $(SRC_DIR)/ramulator_timing_model.cpp $(SRC_DIR)/ramulator_power_plugin.cpp
CXXFLAGS += -DWITH_RAMULATOR -I$(RAMULATOR_DIR)/src
LDFLAGS += -L$(RAMULATOR_DIR) -lramulator -Wl,-rpath,$(abspath $(RAMULATOR_DIR))
endif

# Both modes write the same ./dfsim, so switching modes must force a
# relink even when every object is older than the binary -- otherwise
# `make WITH_RAMULATOR=1` after a default build (or vice versa) reports
# "Nothing to be done" and silently leaves the other mode's binary in
# place. Each mode gets its own object dir so flag differences can never
# leak between them, and MODE_STAMP is rewritten only when the mode
# actually changes, so same-mode rebuilds stay incremental.
BUILD_MODE := $(if $(filter 1,$(WITH_RAMULATOR)),ramulator,default)
OBJ_DIR := $(BUILD_DIR)/$(BUILD_MODE)
MODE_STAMP := $(BUILD_DIR)/.mode
$(shell mkdir -p $(BUILD_DIR); [ "$$(cat $(MODE_STAMP) 2>/dev/null)" = "$(BUILD_MODE)" ] || echo $(BUILD_MODE) > $(MODE_STAMP))
OBJS := $(patsubst $(SRC_DIR)/%.cpp,$(OBJ_DIR)/%.o,$(SRCS))

.PHONY: all clean test ramulator-configs

all: $(BIN)

$(BIN): $(OBJS) $(MODE_STAMP)
	$(CXX) $(CXXFLAGS) -o $@ $(OBJS) $(LDFLAGS)

$(OBJ_DIR)/%.o: $(SRC_DIR)/%.cpp | $(OBJ_DIR)
	$(CXX) $(CXXFLAGS) -c -o $@ $<

$(OBJ_DIR):
	mkdir -p $(OBJ_DIR)

clean:
	rm -rf $(BUILD_DIR) $(BIN)

test: all
	bash tests/run_tests.sh

# Builds the Ramulator2 submodule (libramulator.so plus its Python
# bindings, used by `make ramulator-configs`) with its own CMake build.
# Needs a C++20 compiler and CMake >= 3.14; fetch the submodule first with
# `git submodule update --init`.
.PHONY: ramulator
ramulator:
	@if [ ! -f $(RAMULATOR_DIR)/CMakeLists.txt ]; then \
		echo "ramulator: $(RAMULATOR_DIR) is empty -- run 'git submodule update --init' first"; \
		exit 1; \
	fi
	cmake -S $(RAMULATOR_DIR) -B $(RAMULATOR_DIR)/build -DCMAKE_BUILD_TYPE=Release
	cmake --build $(RAMULATOR_DIR)/build --parallel

# Regenerates every configs/ramulator_<std>.yaml from its .py authoring script.
# Not part of `make test`/`all` -- the exported YAML is checked in, so
# this only needs to run again if the authoring script itself changes.
# Needs the Python bindings `make ramulator` builds; PYTHON selects the
# interpreter.
.PHONY: ramulator-configs
ramulator-configs:
	for py in configs/ramulator_*.py; do \
	  PYTHONPATH=$(RAMULATOR_DIR)/python $(PYTHON) \
	    -m ramulator export $$py -o $${py%.py}.yaml || exit 1; \
	done

# Not part of `make test` -- requires an explicit opt-in (WITH_RAMULATOR=1)
# plus a built thirdparty/ramulator2/libramulator.so; skips gracefully
# (exit 0) otherwise.
.PHONY: test-ramulator
test-ramulator:
	@if [ "$(WITH_RAMULATOR)" != "1" ]; then \
		echo "test-ramulator: skipping, run as 'make WITH_RAMULATOR=1 test-ramulator'"; \
		exit 0; \
	fi
	@if [ ! -f $(RAMULATOR_DIR)/libramulator.so ]; then \
		echo "test-ramulator: skipping, $(RAMULATOR_DIR)/libramulator.so not found"; \
		exit 0; \
	fi
	$(MAKE) WITH_RAMULATOR=1 all
	bash tests/run_ramulator_tests.sh

-include $(OBJS:.o=.d)

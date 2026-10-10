# Runs dfsim on every kernel's baseline (non-unrolled) DFG, <kernel>/kernel_dfg.dot,
# writing each run's results into <kernel>/dfsim_out/:
#
#   dfsim.log     dfsim's stdout+stderr (the --stats summary, or the error)
#   stats.csv     per-node --stats-out table
#   exit_code     dfsim's exit status: 0 drained, 1 load error,
#                 2 --max-cycles reached (likely deadlock), 3 runtime error
#   n<id>.hex     the generated input streams and the simulated output streams
#   trace.vcd     only with VCD=1
#
# Kernels are discovered in the current directory: any subfolder holding a
# kernel_dfg.dot is one kernel. Run it from that folder:
#   cd <kernel-collection> && make -f <dfsim>/scripts/kernel_collection.mk
#
# Usage:
#   make                  simulate every kernel (incremental), then summarize
#   make -j8              same, in parallel
#   make gelu fir_filter  simulate just these kernels
#   make summary          rebuild dfsim_summary.csv from existing results
#   make clean            remove every dfsim_out/ and the summary
#
# Knobs (changing any of them reruns every kernel):
#   N=100 SEED=1          --random-inputs count and seed (the DFGs ship no .hex)
#   MAX_CYCLES=<n>        pass --max-cycles (default: dfsim's own default)
#   VCD=1                 also dump trace.vcd
#   DFSIM_FLAGS='...'     any extra dfsim flags, e.g. --fu-config ../../configs/x.txt
#   DFSIM=/path/to/dfsim  use a different binary (default: the one in the dfsim
#                         repo, rebuilt there first if its sources changed)
#
# Mapping onto a CGRA with CGRA-ME, then simulating the mapped netlist
# (opt-in; plain `make` never maps). Results go into
# <kernel>/cgrame_out/<MAP_TAG>/, MAP_TAG naming the arch/options/mapper:
#
#   dfg.dot       the DFG actually handed to cgrame (kernel_dfg.dot with the
#                 operand tags on output edges removed -- ClusteredMapper
#                 can't route them; see scripts/strip_output_operand_tags.py)
#   mapped.dot    cgrame's mapped netlist (only if mapping succeeded)
#   cgrame.log    cgrame's stdout+stderr; exit_code is cgrame's exit status
#   dfsim_out/    dfsim --mapped run fed the *same* input .hex files as the
#                 raw run in <kernel>/dfsim_out/ (not freshly generated ones,
#                 so outputs are directly comparable); outputs_match records
#                 whether every output stream is bit-identical to the raw run
#                 (n/a if the raw run failed or the DFG has no outputs)
#
#   make mapped           map every kernel, simulate the mapped ones, summarize
#                         into mapped_summary_<MAP_TAG>.csv
#   make map              only map (plus the summary)
#   make gelu.mapped      map + simulate just one kernel
#   make clean-mapped     remove this MAP_TAG's results and summary
#
#   ARCH=elastic_RIKEN ARCH_OPTS='rows=8 cols=8 fu_type=full'
#   MAPPER=ClusteredMapper MAP_TIMELIMIT=600
#   MAPPER_OPTS='ClusteredMapper.seed=3'   cgrame --mapper-opts, as one string
#   CGRAME=/path/to/cgrame  default: cgrame from PATH

# Resolved from this Makefile's own location (not the current directory),
# so `make -f <dfsim>/scripts/kernel_collection.mk` finds dfsim from any
# collection folder -- the repo root is one level up from scripts/.
DFSIM_DIR ?= $(abspath $(dir $(lastword $(MAKEFILE_LIST)))..)
DFSIM ?= $(DFSIM_DIR)/dfsim
N ?= 100
SEED ?= 1
MAX_CYCLES ?=
VCD ?=
DFSIM_FLAGS ?=

KERNELS := $(patsubst %/kernel_dfg.dot,%,$(wildcard */kernel_dfg.dot))
RESULTS := $(addsuffix /dfsim_out/exit_code,$(KERNELS))
SUMMARY := dfsim_summary.csv

RUN_FLAGS := --random-inputs $(N) --seed $(SEED) --stats --stats-out stats.csv \
             $(if $(MAX_CYCLES),--max-cycles $(MAX_CYCLES)) \
             $(if $(filter 1,$(VCD)),--vcd trace.vcd) $(DFSIM_FLAGS)

# Every result depends on this stamp, which is rewritten only when the
# run flags actually change -- so `make N=500` reruns everything, while a
# plain repeated `make` stays a no-op.
PARAMS_STAMP := .dfsim_params
$(shell [ "$$(cat $(PARAMS_STAMP) 2>/dev/null)" = "$(DFSIM) $(RUN_FLAGS)" ] || \
        echo "$(DFSIM) $(RUN_FLAGS)" > $(PARAMS_STAMP))

CGRAME ?= $(or $(shell command -v cgrame 2>/dev/null),cgrame)
ARCH ?= elastic_RIKEN
ARCH_OPTS ?= rows=8 cols=8 fu_type=full
MAPPER ?= ClusteredMapper
MAP_TIMELIMIT ?= 600
MAPPER_OPTS ?=

empty :=
space := $(empty) $(empty)
# '=' would make the tag unusable in a make target, hence '-'.
MAP_TAG ?= $(ARCH)_$(subst $(space),_,$(subst =,-,$(strip $(ARCH_OPTS))))_$(MAPPER)
MAP_DIR = $*/cgrame_out/$(MAP_TAG)
MAP_RESULTS := $(addsuffix /cgrame_out/$(MAP_TAG)/exit_code,$(KERNELS))
MAPPED_RESULTS := $(addsuffix /cgrame_out/$(MAP_TAG)/dfsim_out/exit_code,$(KERNELS))
MAPPED_SUMMARY := mapped_summary_$(MAP_TAG).csv
STRIP_TAGS := $(DFSIM_DIR)/scripts/strip_output_operand_tags.py

MAP_CMD := $(CGRAME) -c $(ARCH) --arch-opts "$(ARCH_OPTS)" -m $(MAPPER) \
           -t $(MAP_TIMELIMIT) $(if $(strip $(MAPPER_OPTS)),--mapper-opts "$(MAPPER_OPTS)")
# Same flags as the raw run minus input generation: the mapped run reuses
# the raw run's inputs instead.
MAPPED_RUN_FLAGS := --stats --stats-out stats.csv \
                    $(if $(MAX_CYCLES),--max-cycles $(MAX_CYCLES)) \
                    $(if $(filter 1,$(VCD)),--vcd trace.vcd) $(DFSIM_FLAGS)

# Same idea as PARAMS_STAMP, one per MAP_TAG: the tag already separates
# different architectures, so this only catches the knobs it doesn't name
# (time limit, mapper options, a different cgrame binary).
MAP_STAMP := .cgrame_params_$(MAP_TAG)
$(shell [ "$$(cat $(MAP_STAMP) 2>/dev/null)" = '$(MAP_CMD)' ] || \
        echo '$(MAP_CMD)' > $(MAP_STAMP))

# A DFG's input/output node ids, which dfsim also uses as the .hex file
# names (none of the collection's DFGs set file= explicitly).
dfg_ids = $$(sed -nE '/->/!s/^[[:space:]]*"?([A-Za-z0-9_.]+)"?[[:space:]]*\[.*opcode="?$(1)"?[],[:space:]].*/\1/p' $(2))

.PHONY: all summary clean list FORCE $(KERNELS) map mapped map-summary \
        mapped-summary clean-mapped $(addsuffix .mapped,$(KERNELS))

all: summary

list:
	@printf '%s\n' $(KERNELS)

$(KERNELS): %: %/dfsim_out/exit_code

# The recipe always succeeds, recording dfsim's exit status instead of
# propagating it: a deadlock (exit 2) is a legitimate simulation result,
# and one broken DFG shouldn't stop the remaining kernels or force them to
# be rerun next time. Failures are reported by the summary.
%/dfsim_out/exit_code: %/kernel_dfg.dot $(DFSIM) $(PARAMS_STAMP)
	@rm -rf $*/dfsim_out && mkdir -p $*/dfsim_out
	@cd $*/dfsim_out && { $(DFSIM) --graph ../kernel_dfg.dot $(RUN_FLAGS) \
	    > dfsim.log 2>&1; echo $$? > exit_code.tmp; }
	@mv $*/dfsim_out/exit_code.tmp $@
	@printf '%-32s exit %s\n' $* "$$(cat $@)"

# Only for the default binary: let the parent repo's own Makefile decide
# whether dfsim needs rebuilding. FORCE makes make consult it every time;
# the kernels rerun only if that actually produced a newer binary.
ifeq ($(DFSIM),$(DFSIM_DIR)/dfsim)
$(DFSIM): FORCE
	@$(MAKE) -q --no-print-directory -C $(DFSIM_DIR) dfsim || \
	  $(MAKE) --no-print-directory -C $(DFSIM_DIR) dfsim
endif

summary: $(RESULTS)
	@{ echo "kernel,exit_code,status,cycles"; \
	  for k in $(KERNELS); do \
	    d=$$k/dfsim_out; [ -f $$d/exit_code ] || continue; \
	    rc=$$(cat $$d/exit_code); \
	    case $$rc in 0) s=drained;; 1) s=load_error;; 2) s=max_cycles;; \
	                 3) s=runtime_error;; *) s=unknown;; esac; \
	    cyc=$$(sed -n 's/^Cycles to drain[^:]*: *//p' $$d/dfsim.log); \
	    echo "$$k,$$rc,$$s,$$cyc"; \
	  done; } > $(SUMMARY)
	@column -s, -t $(SUMMARY) 2>/dev/null || cat $(SUMMARY)
	@fails=$$(awk -F, 'NR>1 && $$2!=0' $(SUMMARY) | wc -l); \
	 total=$$(($$(wc -l < $(SUMMARY)) - 1)); \
	 echo; echo "$$((total - fails))/$$total kernels drained; results in <kernel>/dfsim_out/, table in $(SUMMARY)"; \
	 awk -F, 'NR>1 && $$2!=0 {print "  " $$1 " (" $$3 "): see " $$1 "/dfsim_out/dfsim.log"}' $(SUMMARY)

clean:
	rm -rf $(addsuffix /dfsim_out,$(KERNELS)) $(SUMMARY) $(PARAMS_STAMP)

$(CGRAME):
	@echo "cgrame not found at $@ -- build CGRA-ME first, or pass CGRAME=/path/to/cgrame"; exit 1

# Like the raw run, records cgrame's exit status rather than failing:
# a kernel that doesn't fit the array is a result, not a build error.
# cgrame drops a placement_<iteration>.dot debug dump per placer
# iteration (up to ~1000) into its working directory; they're deleted.
%/cgrame_out/$(MAP_TAG)/exit_code: %/kernel_dfg.dot $(STRIP_TAGS) $(CGRAME) $(MAP_STAMP)
	@rm -rf $(MAP_DIR) && mkdir -p $(MAP_DIR)
	@python3 $(STRIP_TAGS) $*/kernel_dfg.dot $(MAP_DIR)/dfg.dot 2>/dev/null
	@cd $(MAP_DIR) && { $(MAP_CMD) -g dfg.dot -o mapped.dot > cgrame.log 2>&1; \
	    echo $$? > exit_code.tmp; rm -f placement_*.dot; }
	@mv $(MAP_DIR)/exit_code.tmp $@
	@printf '%-32s map  %s\n' $* "$$([ -f $(MAP_DIR)/mapped.dot ] && echo mapped || echo FAILED)"

# Runs only if mapping produced a netlist (exit_code '-' otherwise). Copies
# exactly the DFG's input files from the raw run -- never its outputs, so a
# mapped run that fails can't leave the raw outputs behind to "match".
%/cgrame_out/$(MAP_TAG)/dfsim_out/exit_code: %/cgrame_out/$(MAP_TAG)/exit_code \
                                             %/dfsim_out/exit_code $(DFSIM) $(PARAMS_STAMP)
	@rm -rf $(MAP_DIR)/dfsim_out && mkdir -p $(MAP_DIR)/dfsim_out
	@cd $(MAP_DIR)/dfsim_out && if [ ! -f ../mapped.dot ]; then echo - > exit_code.tmp; else \
	  for i in $(call dfg_ids,input,../../../kernel_dfg.dot); do \
	    cp ../../../dfsim_out/$$i.hex . 2>/dev/null; done; \
	  $(DFSIM) --graph ../mapped.dot --mapped --orig-graph ../../../kernel_dfg.dot \
	    $(MAPPED_RUN_FLAGS) > dfsim.log 2>&1; echo $$? > exit_code.tmp; \
	  outs="$(call dfg_ids,output,../../../kernel_dfg.dot)"; \
	  if [ -z "$$outs" ] || [ "$$(cat ../../../dfsim_out/exit_code)" != 0 ]; then match=n/a; \
	  else match=yes; for o in $$outs; do \
	    cmp -s $$o.hex ../../../dfsim_out/$$o.hex || match=no; done; fi; \
	  echo $$match > outputs_match; fi
	@mv $(MAP_DIR)/dfsim_out/exit_code.tmp $@
	@printf '%-32s sim  exit %s\n' $* "$$(cat $@)"

$(addsuffix .mapped,$(KERNELS)): %.mapped: %/cgrame_out/$(MAP_TAG)/dfsim_out/exit_code

map: $(MAP_RESULTS)
	@$(MAKE) --no-print-directory -f $(firstword $(MAKEFILE_LIST)) map-summary

mapped: $(MAPPED_RESULTS)
	@$(MAKE) --no-print-directory -f $(firstword $(MAKEFILE_LIST)) map-summary

# Tolerates kernels that haven't been simulated (or even mapped) yet, so
# `make map` reports the mapping half on its own. map_note is cgrame's
# exception message (e.g. "Impossible to place op n60(output)" when the
# array runs out of PEs or IO pins), or the router's verdict.
map-summary:
	@{ echo "kernel,map_status,raw_cycles,mapped_cycles,outputs_match,map_note"; \
	  for k in $(KERNELS); do \
	    d=$$k/cgrame_out/$(MAP_TAG); [ -f $$d/exit_code ] || continue; \
	    if [ -f $$d/mapped.dot ]; then ms=mapped; note=; \
	    else ms=failed; \
	      note=$$(sed -n 's/.*\.what(): *//p' $$d/cgrame.log | head -1 | tr -d ,); \
	      [ -n "$$note" ] || note=$$(grep -q 'Mapping Success: 0' $$d/cgrame.log && echo 'no routable placement found'); \
	    fi; \
	    raw=$$(sed -n 's/^Cycles to drain[^:]*: *//p' $$k/dfsim_out/dfsim.log 2>/dev/null); \
	    mc=; om=; \
	    if [ -f $$d/dfsim_out/exit_code ] && [ "$$(cat $$d/dfsim_out/exit_code)" != - ]; then \
	      if [ "$$(cat $$d/dfsim_out/exit_code)" = 0 ]; then \
	        mc=$$(sed -n 's/^Cycles to drain[^:]*: *//p' $$d/dfsim_out/dfsim.log); \
	        om=$$(cat $$d/dfsim_out/outputs_match); \
	      else mc="dfsim exit $$(cat $$d/dfsim_out/exit_code)"; fi; \
	    fi; \
	    echo "$$k,$$ms,$$raw,$$mc,$$om,$$note"; \
	  done; } > $(MAPPED_SUMMARY)
	@column -s, -t $(MAPPED_SUMMARY) 2>/dev/null || cat $(MAPPED_SUMMARY)
	@echo; echo "$$(awk -F, 'NR>1 && $$2=="mapped"' $(MAPPED_SUMMARY) | wc -l)/$$(($$(wc -l < $(MAPPED_SUMMARY)) - 1)) kernels mapped onto $(MAP_TAG);" \
	  "$$(awk -F, '$$5=="yes"' $(MAPPED_SUMMARY) | wc -l) simulate with outputs identical to the raw DFG; table in $(MAPPED_SUMMARY)"

clean-mapped:
	rm -rf $(addsuffix /cgrame_out/$(MAP_TAG),$(KERNELS)) $(MAPPED_SUMMARY) $(MAP_STAMP)

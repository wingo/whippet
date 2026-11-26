TESTS = quads mt-gcbench ephemerons finalizers lospace
COLLECTORS = \
	bdw \
	semi \
	\
	pcc \
	generational-pcc \
	\
	mmc \
	stack-conservative-mmc \
	heap-conservative-mmc \
	\
	parallel-mmc \
	stack-conservative-parallel-mmc \
	heap-conservative-parallel-mmc \
	\
	generational-mmc \
	stack-conservative-generational-mmc \
	heap-conservative-generational-mmc \
	\
	parallel-generational-mmc \
	stack-conservative-parallel-generational-mmc \
	heap-conservative-parallel-generational-mmc

DEFAULT_BUILD := opt

BUILD_CFLAGS_opt      = -O2 -g
BUILD_CFLAGS_optdebug = -Og -g
BUILD_CFLAGS_debug    = -O0 -g

BUILD_CPPFLAGS_opt      = -DNDEBUG
BUILD_CPPFLAGS_optdebug = -DGC_DEBUG=1
BUILD_CPPFLAGS_debug    = -DGC_DEBUG=1

BUILD_CFLAGS = $(BUILD_CFLAGS_$(or $(BUILD),$(DEFAULT_BUILD)))
BUILD_CPPFLAGS = $(BUILD_CPPFLAGS_$(or $(BUILD),$(DEFAULT_BUILD)))

USE_LTTNG_0 :=
USE_LTTNG_1 := 1
USE_LTTNG := $(shell pkg-config --exists lttng-ust && echo 1 || echo 0)
LTTNG_CPPFLAGS := $(if $(USE_LTTNG_$(USE_LTTNG)), $(shell pkg-config --cflags lttng-ust),)
LTTNG_LIBS := $(if $(USE_LTTNG_$(USE_LTTNG)), $(shell pkg-config --libs lttng-ust),)
TRACEPOINT_CPPFLAGS = $(if $(USE_LTTNG_$(USE_LTTNG)),$(LTTNG_CPPFLAGS) -DGC_TRACEPOINT_LTTNG=1,)
TRACEPOINT_LIBS = $(LTTNG_LIBS)

LTO_CFLAGS_GCC_0 :=
LTO_CFLAGS_GCC_1 := -flto -fno-fat-lto-objects
LTO_LDFLAGS_GCC_0 :=
LTO_LDFLAGS_GCC_1 := -flto=auto

LTO_CFLAGS_CLANG_0 :=
LTO_CFLAGS_CLANG_1 := -flto=thin
LTO_LDFLAGS_CLANG_0 :=
LTO_LDFLAGS_CLANG_1 := -flto=thin

CC       = gcc
GCC      = $(if $(findstring gcc,$(shell $(CC) --version)),1,0)
CLANG    = $(if $(findstring clang,$(shell $(CC) --version)),1,0)
LTO_CFLAGS = $(LTO_CFLAGS_GCC_$(GCC)) $(LTO_CFLAGS_CLANG_$(CLANG))
LTO_LDFLAGS = $(LTO_LDFLAGS_GCC_$(GCC)) $(LTO_LDFLAGS_CLANG_$(CLANG))
CFLAGS   = -Wall $(LTO_CFLAGS) -fno-strict-aliasing -fvisibility=hidden -Wno-unused -Wno-gnu-folding-constant $(BUILD_CFLAGS)
CPPFLAGS = -Iapi $(TRACEPOINT_CPPFLAGS) $(BUILD_CPPFLAGS)
LDFLAGS  = -lpthread $(LTO_LDFLAGS) $(TRACEPOINT_LIBS)
DEPFLAGS = -MMD -MP -MF $(@:obj/%.o=.deps/%.d)
COMPILE  = $(CC) $(CFLAGS) $(CPPFLAGS) $(DEPFLAGS) -o $@
LINK     = $(CC) $(LDFLAGS) -o $@
PLATFORM = gnu-linux

ALL_TESTS = $(foreach COLLECTOR,$(COLLECTORS),$(addsuffix .$(COLLECTOR),$(TESTS)))

all: $(ALL_TESTS:%=bin/%)
.deps obj bin: ; mkdir -p $@

include $(wildcard .deps/*)

obj/gc-platform.o: src/gc-platform-$(PLATFORM).c | .deps obj
	$(COMPILE) -c $<
obj/gc-stack.o: src/gc-stack.c | .deps obj
	$(COMPILE) -c $<
obj/gc-options.o: src/gc-options.c | .deps obj
	$(COMPILE) -c $<
obj/gc-tracepoint.o: src/gc-tracepoint.c | .deps obj
	$(COMPILE) -c $<
obj/%.gc-ephemeron.o: src/gc-ephemeron.c | .deps obj
	$(COMPILE) -DGC_EMBEDDER=\"../benchmarks/$*-embedder.h\" -c $<
obj/%.gc-finalizer.o: src/gc-finalizer.c | .deps obj
	$(COMPILE) -DGC_EMBEDDER=\"../benchmarks/$*-embedder.h\" -c $<

GC_STEM_bdw   	   = bdw
GC_CPPFLAGS_bdw    = -DGC_CONSERVATIVE_ROOTS=1 -DGC_CONSERVATIVE_TRACE=1
GC_IMPL_CFLAGS_bdw = `pkg-config --cflags bdw-gc`
GC_LIBS_bdw        = `pkg-config --libs bdw-gc` -lm

GC_STEM_semi       = semi
GC_CPPFLAGS_semi   = -DGC_PRECISE_ROOTS=1
GC_LIBS_semi       = -lm

GC_STEM_pcc        = pcc
GC_CPPFLAGS_pcc    = -DGC_PRECISE_ROOTS=1 -DGC_PARALLEL=1
GC_LIBS_pcc        = -lm

GC_STEM_generational_pcc   = $(GC_STEM_pcc)
GC_CPPFLAGS_generational_pcc = $(GC_CPPFLAGS_pcc) -DGC_GENERATIONAL=1
GC_LIBS_generational_pcc   = $(GC_LIBS_pcc)

define mmc_variant
GC_STEM_$(1)       = mmc
GC_CPPFLAGS_$(1)   = $(2)
GC_LIBS_$(1)       = -lm
endef

define generational_mmc_variants
$(call mmc_variant,$(1)mmc,$(2))
$(call mmc_variant,$(1)generational_mmc,$(2) -DGC_GENERATIONAL=1)
endef

define parallel_mmc_variants
$(call generational_mmc_variants,$(1),$(2))
$(call generational_mmc_variants,$(1)parallel_,$(2) -DGC_PARALLEL=1)
endef

define trace_mmc_variants
$(call parallel_mmc_variants,,-DGC_PRECISE_ROOTS=1)
$(call parallel_mmc_variants,stack_conservative_,-DGC_CONSERVATIVE_ROOTS=1)
$(call parallel_mmc_variants,heap_conservative_,-DGC_CONSERVATIVE_ROOTS=1 -DGC_CONSERVATIVE_TRACE=1)
endef

$(eval $(call trace_mmc_variants))

# $(1) is the benchmark, $(2) is the collector configuration
make_gc_var    = $$($(1)$(subst -,_,$(2)))
gc_impl        = $(call make_gc_var,GC_STEM_,$(1)).c
gc_attrs       = $(call make_gc_var,GC_STEM_,$(1))-attrs.h
gc_cppflags    = $(call make_gc_var,GC_CPPFLAGS_,$(1))
gc_cppflags    += -DGC_ATTRS=\"../api/$(call gc_attrs,$(1))\"
gc_impl_cflags = $(call make_gc_var,GC_IMPL_CFLAGS_,$(1))
gc_libs        = $(call make_gc_var,GC_LIBS_,$(1))
define benchmark_template
obj/$(1).$(2).gc.o: src/$(call gc_impl,$(2)) | .deps obj
	$$(COMPILE) $(call gc_cppflags,$(2)) $(call gc_impl_cflags,$(2)) -DGC_EMBEDDER=\"../benchmarks/$(1)-embedder.h\" -c $$<
obj/$(1).$(2).o: benchmarks/$(1).c | .deps obj
	$$(COMPILE) $(call gc_cppflags,$(2)) -c $$<
bin/$(1).$(2): obj/$(1).$(2).gc.o obj/$(1).$(2).o obj/gc-stack.o obj/gc-options.o obj/gc-platform.o obj/gc-tracepoint.o obj/$(1).gc-ephemeron.o obj/$(1).gc-finalizer.o | bin
	$$(LINK) $$^ $(call gc_libs,$(2))
endef

$(foreach BENCHMARK,$(TESTS),\
  $(foreach COLLECTOR,$(COLLECTORS),\
    $(eval $(call benchmark_template,$(BENCHMARK),$(COLLECTOR)))))

.PRECIOUS: $(ALL_TESTS) $(OBJS)

clean:
	rm -f $(ALL_TESTS)
	rm -rf .deps obj bin

# Clear some of the default rules.
.SUFFIXES:
.SECONDARY:
%.c:;
Makefile:;

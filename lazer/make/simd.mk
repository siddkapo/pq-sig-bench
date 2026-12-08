# Selection is at build time. Rebuild on the machine where the library will run.
SIMD ?= auto
SIMD_ROOT := $(abspath $(dir $(lastword $(MAKEFILE_LIST)))/..)
SIMD_REQUIRED := AES AVX512F AVX512BW AVX512DQ AVX512VL AVX512VBMI AVX512VBMI2 AVX512VNNI VAES
SIMD_HOST_MACROS := $(shell $(CC) -march=native -dM -E -x c /dev/null)
SIMD_MISSING := $(strip $(foreach f,$(SIMD_REQUIRED),$(if $(findstring __$(f)__,$(SIMD_HOST_MACROS)),,$(f))))

ifeq ($(SIMD),auto)
SIMD_SELECTED := $(if $(SIMD_MISSING),portable,avx512)
else ifneq ($(filter $(SIMD),portable avx512),)
SIMD_SELECTED := $(SIMD)
else
$(error SIMD must be auto, portable or avx512)
endif

SIMD_CONFIG := $(SIMD_ROOT)/.build/simd-config
SIMD_DEPS := $(SIMD_CONFIG) $(SIMD_ROOT)/src/portable_simd.h
ifeq ($(SIMD_SELECTED),portable)
SIMDE_HEADER := $(SIMD_ROOT)/third_party/simde-0.8.2/simde/x86/avx512.h
SIMD_FLAGS := -march=native -mno-avx512f -mno-vaes -DLAZER_PORTABLE_SIMD \
 -I$(SIMD_ROOT)/third_party/simde-0.8.2 -include $(SIMD_ROOT)/src/portable_simd.h
SIMD_DEPS += $(SIMDE_HEADER)
else
SIMD_FLAGS := -march=native -mavx512f -mavx512bw -mavx512dq -mavx512vl \
 -mavx512vbmi -mavx512vbmi2 -mavx512vnni -mvaes -maes
endif

$(SIMD_ROOT)/third_party/simde-0.8.2/simde/x86/avx512.h: $(SIMD_ROOT)/third_party/simde-0.8.2.tar.gz
	tar -xzf $< -C $(SIMD_ROOT)/third_party
	touch $@

.PHONY: FORCE_SIMD_CONFIG simd-info
FORCE_SIMD_CONFIG:

# Changing modes must rebuild existing libraries even without `make clean`.
$(SIMD_CONFIG): FORCE_SIMD_CONFIG
	@mkdir -p $(dir $@)
	@printf '%s\n' '$(CC) $(SIMD_SELECTED) $(SIMD_FLAGS)' > $@.tmp
	@cmp -s $@.tmp $@ || cp $@.tmp $@
	@rm -f $@.tmp

simd-info:
	@echo 'SIMD requested: $(SIMD); selected: $(SIMD_SELECTED)'
	@echo 'Native instruction sets missing on build host: $(SIMD_MISSING)'

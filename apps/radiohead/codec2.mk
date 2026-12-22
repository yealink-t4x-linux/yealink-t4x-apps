# SPDX-License-Identifier: AGPL-3.0-or-later
# Codec2, shared by the RadioHead app (its test tools) and its Codec2 module (../radiohead.codec2).
# Include after app.mk: it uses O, ARM_CC and HOST_CC.
# Codec2 3200 for M17 voice, from its release, built here as a static library
# once for the phone and once for this PC. The phone has no other vocoder for
# it, and no FPU: Codec2 is floating point, so it runs soft-float. Counted
# under qemu-arm against the phone's measured speed (docs/aec.md's bench), a
# 20 ms frame is about 5.1 million instructions to encode, some 14 ms on the
# phone, and 4 million to decode: tight, so check it there with
# tools/c2bench.c. Single-precision constants save 2 to 9% of that.
# LGPL-2.1: its COPYING goes in the app folder as LICENSE.codec2. Needs curl. Only the speech codec's files are built, not the
# modems; codebooks are made from their text files by its generate_codebook,
# as its CMake build does.
CODEC2_VERSION = 1.2.0
CODEC2_SHA256 = cbccae52b2c2ecc5d2757e407da567eb681241ff8dadce39d779a7219dbcf449
C2 = $(O)/codec2-$(CODEC2_VERSION)
C2_FILES = codec2.c codec2_fft.c kiss_fft.c kiss_fftr.c lpc.c nlp.c postfilter.c sine.c interp.c lsp.c mbest.c phase.c \
	quantise.c pack.c newamp1.c
C2_BOOKS = codebook codebookd codebookjmv codebookge codebooknewamp1 codebooknewamp1_energy codebooknewamp2 codebooknewamp2_energy
C2_CFLAGS = -O2 -fsingle-precision-constant -std=gnu99 -w -ffunction-sections -fdata-sections -I$(C2)/src -I$(O)/c2-gen
ARM_AR ?= $(patsubst %gcc,%ar,$(ARM_CC))
HOST_AR ?= ar

$(O)/codec2-$(CODEC2_VERSION).tar.gz:
	@mkdir -p $(@D)
	curl -fsSL -o $@.part https://github.com/drowe67/codec2/archive/refs/tags/$(CODEC2_VERSION).tar.gz
	echo "$(CODEC2_SHA256)  $@.part" | sha256sum -c -
	mv $@.part $@

$(C2)/src/codec2.h: $(O)/codec2-$(CODEC2_VERSION).tar.gz
	tar -C $(O) -xzf $<
	touch $@

# what its CMake build would make: version.h, and the codebooks
$(O)/c2-gen/codebook.c: $(C2)/src/codec2.h
	@mkdir -p $(O)/c2-gen/codec2
	sed -e 's/@CODEC2_VERSION_MAJOR@/1/; s/@CODEC2_VERSION_MINOR@/2/; s/#cmakedefine CODEC2_VERSION_PATCH .*/#define CODEC2_VERSION_PATCH 0/' \
		-e 's/@CODEC2_VERSION@/$(CODEC2_VERSION)/' $(C2)/cmake/version.h.in > $(O)/c2-gen/codec2/version.h
	$(HOST_CC) -O1 -o $(O)/c2-gen/generate_codebook $(C2)/src/generate_codebook.c -lm
	cd $(C2)/src/codebook && G=$(abspath $(O))/c2-gen && \
	$$G/generate_codebook lsp_cb lsp1.txt lsp2.txt lsp3.txt lsp4.txt lsp5.txt lsp6.txt lsp7.txt lsp8.txt lsp9.txt lsp10.txt > $$G/codebook.c.part && \
	$$G/generate_codebook lsp_cbd dlsp1.txt dlsp2.txt dlsp3.txt dlsp4.txt dlsp5.txt dlsp6.txt dlsp7.txt dlsp8.txt dlsp9.txt dlsp10.txt > $$G/codebookd.c && \
	$$G/generate_codebook lsp_cbjmv lspjmv1.txt lspjmv2.txt lspjmv3.txt > $$G/codebookjmv.c && \
	$$G/generate_codebook ge_cb gecb.txt > $$G/codebookge.c && \
	$$G/generate_codebook newamp1vq_cb train_120_1.txt train_120_2.txt > $$G/codebooknewamp1.c && \
	$$G/generate_codebook newamp1_energy_cb newamp1_energy_q.txt > $$G/codebooknewamp1_energy.c && \
	$$G/generate_codebook newamp2vq_cb codes_450.txt > $$G/codebooknewamp2.c && \
	$$G/generate_codebook newamp2_energy_cb newamp2_energy_q.txt > $$G/codebooknewamp2_energy.c && \
	mv $$G/codebook.c.part $$G/codebook.c

C2_ARM_OBJ = $(addprefix $(O)/c2-arm/,$(C2_FILES:.c=.o) $(addsuffix .o,$(C2_BOOKS)))
C2_HOST_OBJ = $(addprefix $(O)/c2-host/,$(C2_FILES:.c=.o) $(addsuffix .o,$(C2_BOOKS)))
$(C2_ARM_OBJ) $(C2_HOST_OBJ): $(O)/c2-gen/codebook.c
$(addprefix $(O)/c2-arm/,$(C2_FILES:.c=.o)): $(O)/c2-arm/%.o: $(C2)/src/%.c
	@mkdir -p $(@D)
	$(ARM_CC) $(C2_CFLAGS) -c -o $@ $<
$(addprefix $(O)/c2-host/,$(C2_FILES:.c=.o)): $(O)/c2-host/%.o: $(C2)/src/%.c
	@mkdir -p $(@D)
	$(HOST_CC) $(C2_CFLAGS) -g -c -o $@ $<
$(addprefix $(O)/c2-arm/,$(addsuffix .o,$(C2_BOOKS))): $(O)/c2-arm/%.o: $(O)/c2-gen/codebook.c
	@mkdir -p $(@D)
	$(ARM_CC) $(C2_CFLAGS) -c -o $@ $(O)/c2-gen/$*.c
$(addprefix $(O)/c2-host/,$(addsuffix .o,$(C2_BOOKS))): $(O)/c2-host/%.o: $(O)/c2-gen/codebook.c
	@mkdir -p $(@D)
	$(HOST_CC) $(C2_CFLAGS) -g -c -o $@ $(O)/c2-gen/$*.c
$(C2)/src/%.c: $(C2)/src/codec2.h ;
$(O)/c2-arm/libcodec2.a: $(C2_ARM_OBJ)
	rm -f $@ && $(ARM_AR) rcs $@ $^
$(O)/c2-host/libcodec2.a: $(C2_HOST_OBJ)
	rm -f $@ && $(HOST_AR) rcs $@ $^
$(O)/LICENSE.codec2: $(C2)/src/codec2.h
	cp $(C2)/COPYING $@

C2_INC = -I$(C2)/src -I$(O)/c2-gen

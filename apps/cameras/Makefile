# SPDX-License-Identifier: AGPL-3.0-or-later
APP = cameras
SRC = cameras.c fetch.c picture.c rtsp.c vdec.c tjpgd/tjpgd.c
EXTRA = LICENSE.ffmpeg
# speed over size: decoding pictures is the whole point
CFLAGS = -O2
LDLIBS = -pthread
# a full path, so the tests can point the cameras at pictures in tests/
O = $(CURDIR)/build
include $(T48_SDK)/share/t48/app.mk

# https:// on the phone, with the SDK's mbedTLS; the simulator's build has
# http:// and file:// only, so it needs nothing the PC may not have
$(O)/arm/$(APP)/$(APP): CFLAGS += -DCAM_TLS
$(O)/arm/$(APP)/$(APP): LDLIBS += -lmbedtls -lmbedx509 -lmbedcrypto

# FFmpeg's H.264 decoder and nothing else, for streams (rtsp:// addresses),
# from its release: once for the phone, with its ARMv6 code (the ARM1176 has
# no NEON), once for the simulator. LGPL-2.1-or-later: LICENSE.ffmpeg. Needs
# curl and xz. Built on every core: CI makes it for each channel on each push.
FFMPEG_VERSION = 8.0
FFMPEG_SHA256 = b2751fccb6cc4c77708113cd78b561059b6fa904b24162fa0be2d60273d27b8e
FFMPEG_SRC = $(O)/ffmpeg-$(FFMPEG_VERSION)
FFMPEG_ONLY = --disable-everything --disable-programs --disable-doc --disable-network \
	--disable-avdevice --disable-avformat --disable-avfilter --disable-swscale --disable-swresample \
	--disable-autodetect --disable-pthreads --disable-debug --enable-static --disable-shared \
	--pkg-config=false --enable-decoder=h264
FF_LIBS = lib/libavcodec.a lib/libavutil.a

$(O)/ffmpeg-$(FFMPEG_VERSION).tar.xz:
	@mkdir -p $(@D)
	curl -fsSL -o $@.part https://ffmpeg.org/releases/ffmpeg-$(FFMPEG_VERSION).tar.xz
	echo "$(FFMPEG_SHA256)  $@.part" | sha256sum -c -
	mv $@.part $@

$(FFMPEG_SRC)/configure: $(O)/ffmpeg-$(FFMPEG_VERSION).tar.xz
	tar -C $(O) -xJf $<
	touch $@

$(O)/ff-arm/lib/libavcodec.a: $(FFMPEG_SRC)/configure
	rm -rf $(O)/ff-arm-build && mkdir -p $(O)/ff-arm-build
	cd $(O)/ff-arm-build && $(FFMPEG_SRC)/configure --prefix=$(O)/ff-arm $(FFMPEG_ONLY) \
		--enable-cross-compile --cross-prefix=$(T48_SDK)/bin/arm-buildroot-linux-musleabi- \
		--arch=arm --cpu=arm1176jzf-s --target-os=linux --disable-neon --disable-vfp --disable-armv6t2 >/dev/null
	$(MAKE) -j$$(nproc) -C $(O)/ff-arm-build install >/dev/null

$(O)/ff-host/lib/libavcodec.a: $(FFMPEG_SRC)/configure
	rm -rf $(O)/ff-host-build && mkdir -p $(O)/ff-host-build
	cd $(O)/ff-host-build && $(FFMPEG_SRC)/configure --prefix=$(O)/ff-host $(FFMPEG_ONLY) --cc=$(HOST_CC) --disable-x86asm >/dev/null
	$(MAKE) -j$$(nproc) -C $(O)/ff-host-build install >/dev/null

$(O)/arm/$(APP)/$(APP): $(O)/ff-arm/lib/libavcodec.a
$(O)/arm/$(APP)/$(APP): CFLAGS += -I$(O)/ff-arm/include
$(O)/arm/$(APP)/$(APP): LDLIBS += $(addprefix $(O)/ff-arm/,$(FF_LIBS))
$(O)/host/$(APP)/$(APP): $(O)/ff-host/lib/libavcodec.a
$(O)/host/$(APP)/$(APP): CFLAGS += -I$(O)/ff-host/include
$(O)/host/$(APP)/$(APP): LDLIBS += $(addprefix $(O)/ff-host/,$(FF_LIBS))

# with cameras: pictures from files and from a small web server, on the
# T48S's screen (tests/pictures) and on a T46S's (tests/small). Each folder's
# cameras.conf.in has @DIR@ for the folder itself.
check: check-pictures check-small check-single
check-pictures check-small check-single: $(O)/host/$(APP)/$(APP)
	@d=tests/$(patsubst check-%,%,$@); model='$(if $(filter check-small,$@),--model t46s)'; \
	for t in $$d/*.script; do echo "== $$t"; rm -rf $(O)/sim; mkdir -p $(O)/sim/apps; \
		sed "s#@DIR@#$(CURDIR)/tests/pictures#g" $$d/cameras.conf.in > $(O)/sim/apps/cameras.conf; \
		$(SIM) $$model --app $(APP) --script $$t || exit 1; done

.PHONY: check-pictures check-small check-single

# how fast one camera can be, run by hand on the phone (see bench.c)
bench: $(O)/arm/cameras-bench
$(O)/arm/cameras-bench: bench.c fetch.c picture.c rtsp.c vdec.c tjpgd/tjpgd.c $(wildcard *.h) $(O)/ff-arm/lib/libavcodec.a
	@mkdir -p $(@D)
	$(ARM_CC) -O2 $(T48_FLAGS) -DCAM_TLS -I$(O)/ff-arm/include -static -s -o $@ bench.c fetch.c picture.c rtsp.c vdec.c tjpgd/tjpgd.c \
		-lmbedtls -lmbedx509 -lmbedcrypto $(addprefix $(O)/ff-arm/,$(FF_LIBS)) -lm
.PHONY: bench

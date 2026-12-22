# SPDX-License-Identifier: AGPL-3.0-or-later
APP = cameras
SRC = cameras.c camcfg.c discover.c wsd.c onvif.c fetch.c picture.c rtsp.c vdec.c tjpgd/tjpgd.c
# CCTV's page on the phone's web setup page (firmware API level 14): the cameras, their addresses and logins
WEB = web
EXTRA = LICENSE.ffmpeg
# speed over size: decoding pictures is the whole point
CFLAGS = -O2
LDLIBS = -pthread
# a full path, so the tests can point the cameras at pictures in tests/
O = $(CURDIR)/build
include $(T48_SDK)/share/t48/app.mk

# https:// through the firmware's TLS helper (app API 12, t48_tls_connect):
# the app carries no TLS of its own, on the phone or in the simulator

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
# cameras.json.in (the cameras, as the page writes them) and cameras.conf.in
# (the settings) have @DIR@ for tests/pictures.
check: check-pictures check-small check-single
# the simulator's log to a file: waitlog reads it (stderr is a pipe in CI)
check-pictures check-small check-single: $(O)/host/$(APP)/$(APP)
	@d=tests/$(patsubst check-%,%,$@); model='$(if $(filter check-small,$@),--model t46s)'; \
	for t in $$d/*.script; do echo "== $$t"; rm -rf $(O)/sim; mkdir -p $(O)/sim/apps $(O)/sim/$(APP); \
		sed "s#@DIR@#$(CURDIR)/tests/pictures#g" $$d/cameras.conf.in > $(O)/sim/apps/cameras.conf; \
		sed "s#@DIR@#$(CURDIR)/tests/pictures#g" $$d/cameras.json.in > $(O)/sim/$(APP)/cameras.json; \
		$(SIM) $$model --app $(APP) --script $$t 2>$(O)/sim.log; r=$$?; cat $(O)/sim.log; [ $$r = 0 ] || exit 1; done

.PHONY: check-pictures check-small check-single

# The agent (level 12): a second program, run by the shell in the background, that
# watches the cameras over ONVIF and sends notifications, with a still from a camera's
# picture URL (fetch.c and picture.c, as the app's; https:// through the TLS helper).
AGENT = cameras-agent
AGENT_SRC = agent.c camcfg.c discover.c wsd.c onvif.c fetch.c picture.c tjpgd/tjpgd.c
AGENT_H = camcfg.h discover.h wsd.h onvif.h fetch.h picture.h
all: $(O)/arm/$(APP)/$(AGENT) $(O)/host/$(APP)/$(AGENT)
package: $(O)/arm/$(APP)/$(AGENT)
$(O)/arm/$(APP)/$(AGENT): $(AGENT_SRC) $(AGENT_H) Makefile
	@mkdir -p $(@D)
	$(ARM_CC) -Os $(T48_FLAGS) -static -s -Wl,--gc-sections -o $@ $(AGENT_SRC) -lt48 -pthread -lm
$(O)/host/$(APP)/$(AGENT): $(AGENT_SRC) $(AGENT_H) Makefile $(HOST_LIB)
	@mkdir -p $(@D)
	$(HOST_CC) -O2 -g $(T48_FLAGS) -I$(T48_SHARE)/libt48/include -o $@ $(AGENT_SRC) $(HOST_LIB) -pthread -lm

# ONVIF's parts on their own: the login digest, the events in a camera's answer, the time, the
# profiles; WS-Discovery's answers; the files (camcfg.c, with libt48's JSON reader)
$(O)/test_onvif: tests/test_onvif.c onvif.c onvif.h wsd.c wsd.h camcfg.c camcfg.h $(HOST_LIB)
	@mkdir -p $(O)
	$(HOST_CC) -O1 -g $(T48_FLAGS) -I$(T48_SHARE)/libt48/include -fsanitize=address,undefined -o $@ tests/test_onvif.c onvif.c wsd.c camcfg.c \
		$(HOST_LIB) -pthread -lm
test-onvif: $(O)/test_onvif
	$(O)/test_onvif tests/alerts

# Discovery and alerts from a stand-in ONVIF camera (tests/alerts/fakeonvif.py, which answers
# WS-Discovery too, at CCTV_WSD_TO). In tests/alerts the agent is let run as the owner would (the
# "agents" settings file): it finds the cameras from their addresses and logins, and the doorbell
# opens CCTV on that camera by itself. In tests/discover it is not: the app finds them itself.
check-alerts check-discover: $(O)/host/$(APP)/$(APP) $(O)/host/$(APP)/$(AGENT)
	@d=tests/$(patsubst check-%,%,$@); for t in $$d/*.script; do echo "== $$t"; rm -rf $(O)/sim; mkdir -p $(O)/sim/apps $(O)/sim/$(APP); \
		sed "s#@DIR@#$(CURDIR)/tests/pictures#g" $$d/cameras.conf.in > $(O)/sim/apps/cameras.conf; \
		cp $$d/cameras.json $(O)/sim/$(APP)/cameras.json; \
		echo cameras=$(if $(filter check-alerts,$@),on,off) > $(O)/sim/agents; \
		python3 tests/alerts/fakeonvif.py 18080 $(O)/sim/onvif-events tests/pictures 18702 > $(O)/sim/fake.log 2>&1 & fake=$$!; sleep 0.5; \
		CCTV_WSD_TO=127.0.0.1:18702 $(SIM) $(if $(filter check-discover,$@),--app $(APP)) --script $$t 2>$(O)/sim.log; r=$$?; kill $$fake; cat $(O)/sim.log $(O)/sim/fake.log; \
		[ $$r = 0 ] || exit 1; done
check: test-onvif check-alerts check-discover
.PHONY: test-onvif check-alerts check-discover

# how fast one camera can be, run by hand on the phone (see bench.c)
bench: $(O)/arm/cameras-bench
$(O)/arm/cameras-bench: bench.c fetch.c picture.c rtsp.c vdec.c tjpgd/tjpgd.c $(wildcard *.h) $(O)/ff-arm/lib/libavcodec.a
	@mkdir -p $(@D)
	$(ARM_CC) -O2 $(T48_FLAGS) -I$(O)/ff-arm/include -static -s -o $@ bench.c fetch.c picture.c rtsp.c vdec.c tjpgd/tjpgd.c \
		-lt48 $(addprefix $(O)/ff-arm/,$(FF_LIBS)) -lm
.PHONY: bench

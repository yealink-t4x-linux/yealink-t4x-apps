# SPDX-License-Identifier: AGPL-3.0-or-later
# The RadioHead app's Codec2 module: Codec2 3200 in software, M17's voice, as a
# codec module (../radiohead/MODULES.md). Codec2's licence (LGPL-2.1) goes beside it.
APP = radiohead.codec2
SRC = codec2mod.c
EXTRA = $(O)/LICENSE.codec2
include $(T48_SDK)/share/t48/app.mk
include ../radiohead/codec2.mk

$(O)/arm/$(APP)/$(APP): $(O)/c2-arm/libcodec2.a $(O)/LICENSE.codec2
$(O)/arm/$(APP)/$(APP): CFLAGS += $(C2_INC)
$(O)/arm/$(APP)/$(APP): LDLIBS += $(O)/c2-arm/libcodec2.a
$(O)/host/$(APP)/$(APP): $(O)/c2-host/libcodec2.a $(O)/LICENSE.codec2
$(O)/host/$(APP)/$(APP): CFLAGS += $(C2_INC)
$(O)/host/$(APP)/$(APP): LDLIBS += $(O)/c2-host/libcodec2.a

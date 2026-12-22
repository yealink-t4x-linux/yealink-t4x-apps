# SPDX-License-Identifier: AGPL-3.0-or-later
APP = doom
# the engine in engine/ and what it needs from the phone
SRC = doom.c game.c wads.c dg_t48.c sound.c $(wildcard engine/*.c)
# Freedoom, and its licence texts, travel with the app
EXTRA = freedoom1.wad.gz COPYING.freedoom.txt CREDITS.freedoom.txt COPYING.doomgeneric.txt
CFLAGS = -O2 -Iengine -DCMAP256 -DDOOMGENERIC_RESX=320 -DDOOMGENERIC_RESY=200 \
         -DNORMALUNIX -DLINUX -DFEATURE_SOUND -D_DEFAULT_SOURCE -fno-strict-aliasing \
         -Wno-unused-parameter -Wno-sign-compare -Wno-unused-variable \
         -Wno-unused-but-set-variable -Wno-missing-field-initializers \
         -Wno-parentheses -Wno-char-subscripts -Wno-pointer-sign
LDLIBS = -lz
include $(T48_SDK)/share/t48/app.mk

# the tests unpack Freedoom, and make a stand-in for a USB stick
export DOOM_MOUNTS = $(CURDIR)/build/test-mounts
export TMPDIR = $(CURDIR)/build/tmp

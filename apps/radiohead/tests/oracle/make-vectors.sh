#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# Make tests/dmr-vectors.txt from MMDVMHost, as a check on dmr_fec.c by a second
# implementation. Needs git and a C++ compiler; the vectors are kept in the
# repository, so this is only run to make them again.
#   tests/oracle/make-vectors.sh [MMDVMHOST_DIR]
set -e
here=$(cd "$(dirname "$0")" && pwd)
src=${1:-}
if [ -z "$src" ]; then
    src=$(mktemp -d)/MMDVMHost
    git clone -q --depth 1 https://github.com/g4klx/MMDVMHost.git "$src"
fi
w=$(mktemp -d)
# the DMR files only, with a Log.h that logs nothing (theirs needs a JSON library)
files="DMRFullLC DMRLC BPTC19696 Hamming RS129 CRC DMRSlotType Golay2087 DMREMB QR1676 DMREmbeddedData Utils"
for f in $files; do cp "$src/$f.cpp" "$src/$f.h" "$w/"; done
cp "$src/DMRDefines.h" "$src/Defines.h" "$w/" 2>/dev/null || cp "$src/DMRDefines.h" "$w/"
cat > "$w/Log.h" <<'EOF2'
#pragma once
#include <ctime>
#include <sys/time.h>
inline void LogDebug(const char*, ...) {}
inline void LogMessage(const char*, ...) {}
inline void LogInfo(const char*, ...) {}
inline void LogWarning(const char*, ...) {}
inline void LogError(const char*, ...) {}
inline void LogFatal(const char*, ...) {}
inline void Log(unsigned int, const char*, ...) {}
EOF2
(cd "$w" && c++ -O1 -std=c++17 -I. -o oracle "$here/oracle.cpp" $(for f in $files; do echo $f.cpp; done))
"$w/oracle" > "$here/../dmr-vectors.txt"
echo "$(wc -l < "$here/../dmr-vectors.txt") vectors from MMDVMHost $(git -C "$src" rev-parse --short HEAD)"

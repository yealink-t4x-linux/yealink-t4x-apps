#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# Make tests/ysf-vectors.txt from MMDVM_CM's YSF2DMR, as a check on ysf.c by a
# second implementation. Needs git and a C++ compiler; the vectors are kept in
# the repository, so this is only run to make them again.
#   tests/oracle/make-ysf-vectors.sh [MMDVM_CM_DIR]
set -e
here=$(cd "$(dirname "$0")" && pwd)
src=${1:-}
if [ -z "$src" ]; then
    src=$(mktemp -d)/MMDVM_CM
    git clone -q --depth 1 https://github.com/nostar/MMDVM_CM.git "$src"
fi
src=$src/YSF2DMR
w=$(mktemp -d)
# the YSF files only, with a Log.h that logs nothing
files="ModeConv Golay24128 YSFConvolution YSFFICH YSFPayload CRC Utils"
for f in $files; do cp "$src/$f.cpp" "$src/$f.h" "$w/"; done
cp "$src/YSFDefines.h" "$src/DMRDefines.h" "$src/Defines.h" "$src/RingBuffer.h" "$w/"
cat > "$w/Log.h" <<'EOF2'
#pragma once
#include <string>
inline void Log(unsigned int, const char*, ...) {}
#define LogDebug(fmt, ...) Log(1U, fmt, ##__VA_ARGS__)
#define LogMessage(fmt, ...) Log(2U, fmt, ##__VA_ARGS__)
#define LogInfo(fmt, ...) Log(3U, fmt, ##__VA_ARGS__)
#define LogWarning(fmt, ...) Log(4U, fmt, ##__VA_ARGS__)
#define LogError(fmt, ...) Log(5U, fmt, ##__VA_ARGS__)
#define LogFatal(fmt, ...) Log(6U, fmt, ##__VA_ARGS__)
EOF2
(cd "$w" && c++ -O1 -std=c++17 -I. -o oracle "$here/ysf-oracle.cpp" $(for f in $files; do echo $f.cpp; done))
"$w/oracle" > "$here/../ysf-vectors.txt"
echo "$(wc -l < "$here/../ysf-vectors.txt") vectors from MMDVM_CM $(git -C "$src" rev-parse --short HEAD)"

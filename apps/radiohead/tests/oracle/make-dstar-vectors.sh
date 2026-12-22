#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# Make tests/dstar-vectors.txt from MMDVMHost, as a check on dstar.c's header
# CRC by a second implementation. Needs git and a C++ compiler; the vectors
# are kept in the repository, so this is only run to make them again.
#   tests/oracle/make-dstar-vectors.sh [MMDVMHOST_DIR]
set -e
here=$(cd "$(dirname "$0")" && pwd)
src=${1:-}
if [ -z "$src" ]; then
    src=$(mktemp -d)/MMDVMHost
    git clone -q --depth 1 https://github.com/g4klx/MMDVMHost.git "$src"
fi
w=$(mktemp -d)
cp "$src/CRC.cpp" "$src/CRC.h" "$src/Utils.h" "$src/Defines.h" "$w/"
cat > "$w/Log.h" <<'EOF2'
#pragma once
inline void LogDebug(const char*, ...) {}
inline void LogMessage(const char*, ...) {}
inline void LogInfo(const char*, ...) {}
inline void LogWarning(const char*, ...) {}
inline void LogError(const char*, ...) {}
inline void Log(unsigned int, const char*, ...) {}
EOF2
(cd "$w" && c++ -O1 -std=c++17 -I. -o oracle "$here/dstar-oracle.cpp" CRC.cpp)
"$w/oracle" > "$here/../dstar-vectors.txt"
echo "$(wc -l < "$here/../dstar-vectors.txt") vectors from MMDVMHost $(git -C "$src" rev-parse --short HEAD)"

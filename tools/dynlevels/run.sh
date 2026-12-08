#!/bin/sh
# DYNENV: builds and runs the determinism test for the dynamic level generation (Plan 4c) with the host's C++ compiler.
# The expected checksum covers 8000 cave maps and the random stream: if it changes, every map in existing games changes too.
set -e
here=$(cd "$(dirname "$0")" && pwd)
src="$here/../../source/D2Common"
out=${TMPDIR:-/tmp}/dynlevels_test
${CXX:-c++} -std=c++17 -O2 -Wall -I"$src/include" "$here/dynlevels_test.cpp" "$src/src/Drlg/DrlgDynLayout.cpp" -o "$out"
"$out" --expect 603437d3

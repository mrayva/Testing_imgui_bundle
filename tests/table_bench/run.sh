#!/usr/bin/env bash
# Builds bench.cpp against DearSQL's release objects and runs it.
# needs: <dearsql>/scripts/build release, and this repo configured in $KITCHEN_BUILD (flatbuffers headers)
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$here/../.." && pwd)
dearsql=${DEARSQL_DIR:-$HOME/dearsql}
dbuild=$dearsql/build_release
kbuild=${KITCHEN_BUILD:-$repo/build_refresh}
out=${BENCH_OUT:-$kbuild/table_bench}
mkdir -p "$out"
flags=$dbuild/CMakeFiles/dearsql.dir/flags.make
var() { sed -n "s/^$1 = //p" "$flags"; }
eval "args=($(var CXX_DEFINES) $(var CXX_INCLUDES) $(var CXX_FLAGS))"
# the grid editor uses imgui_stdlib, which DearSQL ships but does not build
stdlib=$dearsql/external/imshell/external/imgui/misc/cpp
args+=(-I"$stdlib")
/usr/bin/c++ "${args[@]}" -std=gnu++2b -c "$stdlib/imgui_stdlib.cpp" -o "$out/imgui_stdlib.o"
/usr/bin/c++ "${args[@]}" -std=gnu++2b -DFLATBUFFERS_LOCALE_INDEPENDENT=0 -I"$repo" \
    -idirafter "$kbuild/vcpkg_installed/x64-linux/include" -c "$here/bench.cpp" -o "$out/bench.o"
link=$(sed -e "s# CMakeFiles/dearsql.dir/src/main.cpp.o # $out/bench.o $out/imgui_stdlib.o #" \
    -e "s# -o dearsql # -o $out/table_bench #" \
    -e "s# -Wl,--dependency-file=[^ ]*##" "$dbuild/CMakeFiles/dearsql.dir/link.txt")
(cd "$dbuild" && eval "$link")
"$out/table_bench"

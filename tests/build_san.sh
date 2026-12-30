#!/usr/bin/env bash
# Build build/rime-san one translation unit at a time.
# The Makefile san rule compiles every source in a single -O1 -g command,
# which OOM-kills cc1plus in the ~1 GiB container cgroup; per-file -g0 with
# a final link stays well inside it.
set -euo pipefail
cd "$(dirname "$0")/.."

CXX="${CXX:-g++}"
FLAGS="-std=c++20 -Wall -Wextra -Werror -I. -O1 -g0 -fsanitize=address,undefined -fno-omit-frame-pointer"
OBJ="${SAN_OBJ_DIR:-/tmp/rime-san-obj}"

rm -rf "$OBJ"
mkdir -p "$OBJ"
for f in compiler/*/*.cpp; do
    o="$OBJ/${f//\//_}.o"
    "$CXX" $FLAGS -c "$f" -o "$o"
done
"$CXX" -fsanitize=address,undefined "$OBJ"/*.o -o build/rime-san
echo "built build/rime-san"

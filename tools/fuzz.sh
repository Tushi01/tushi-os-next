#!/bin/sh
# Deterministic parser fuzzing (track G hardening): builds the
# host fuzz suite with ASan/UBSan and runs it.  Usage:
#   tools/fuzz.sh [scale]
# scale multiplies every declared iteration count (default 1 =
# the CI run: 200k ELF64 + 200k PE32+ + 20k TushiFS mounts +
# 200k path_resolve + 100k sockaddr + 100k proc/dev syntax +
# 100k wayland-wire = 920k mutated inputs, fixed PRNG seed, so
# any crash reproduces from the printed target + iteration).
set -eu
cd "$(dirname "$0")/.."
SCALE="${1:-1}"
HOST_CC="${HOST_CC:-gcc}"
mkdir -p build
"$HOST_CC" -std=c11 -Wall -Wextra -Werror \
    -fsanitize=address,undefined \
    -Iexec -Ifs -Idrivers -Ikernel -Icompositor \
    tests/host/test_fuzz.c exec/elf64.c exec/pe32.c fs/tushifs.c \
    compositor/wayland_server.c \
    -o build/host-tests-fuzz
./build/host-tests-fuzz "$SCALE"

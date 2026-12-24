#!/bin/sh
# Inside the image of ./Dockerfile: build rb, window and all, into $1.
set -eu
out=${1:-/src/build/linux}
host=$(uname -m)-conda-linux-gnu
export CC="$host-gcc" CXX="$host-g++"
# The sysroot's kernel headers are of glibc 2.28's time and don't name this
# system call. Its number is the same everywhere, and a kernel without it says so.
cmake -S /src -B "$out" -G Ninja -DCMAKE_BUILD_TYPE=Release -DRB_STANDALONE=ON -DRB_GUI=ON \
      -DCMAKE_CXX_FLAGS=-DSYS_pidfd_open=434
cmake --build "$out" --target rockbottom --parallel "$(nproc)"
"$out/rb" --version
# docker writes as root: hand it to whoever owns the source
chown -R "$(stat -c %u:%g /src)" "$out"

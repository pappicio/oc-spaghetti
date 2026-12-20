#!/bin/sh
# Build oc-spaghetti for the Creator 5 (Ingenic X2600E, MIPS32r5 + MSA) on the Ubuntu VM.
#   sh build.sh
# NCNN is built once in build/ (or reused from NCNN_INST, e.g. the benchmark build).
set -eu
TC="${TC:-/home/ubuntu/ingenic-toolchain/mips-xburst2-linux-toolchain-r6.0.0/bin/mips-xburst2-linux-gnu-}"
NCNN_SHA=ca64aee9ac658bb0a30a4b8fa2631aef1e5b354b
FLAGS="-march=mips32r5 -mhard-float -mfp64 -mmsa -mnan=2008"
HERE="$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)"
B="$HERE/build"
mkdir -p "$B"
[ -x "${TC}g++" ] || { echo "missing ${TC}g++"; exit 1; }

NCNN_INST="${NCNN_INST:-$HOME/oc-spaghetti-bench/work/inst-msa}"
if [ ! -f "$NCNN_INST/lib/libncnn.a" ]; then
    NCNN_INST="$B/ncnn-inst"
    if [ ! -f "$NCNN_INST/lib/libncnn.a" ]; then
        command -v cmake >/dev/null || { echo "install cmake: sudo apt install -y cmake"; exit 1; }
        if [ ! -f "$B/ncnn/CMakeLists.txt" ]; then
            git init -q "$B/ncnn"
            git -C "$B/ncnn" remote add origin https://github.com/Tencent/ncnn.git
            git -C "$B/ncnn" fetch -q --depth 1 origin "$NCNN_SHA"
            git -C "$B/ncnn" checkout -q --detach FETCH_HEAD
        fi
        cat > "$B/tc.cmake" <<TCE
set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR mips)
set(CMAKE_C_COMPILER "${TC}gcc")
set(CMAKE_CXX_COMPILER "${TC}g++")
set(CMAKE_C_FLAGS_INIT "$FLAGS")
set(CMAKE_CXX_FLAGS_INIT "$FLAGS")
TCE
        cmake -S "$B/ncnn" -B "$B/ncnn-build" -DCMAKE_TOOLCHAIN_FILE="$B/tc.cmake" -DCMAKE_BUILD_TYPE=Release \
            -DNCNN_VULKAN=OFF -DNCNN_OPENMP=OFF -DNCNN_BUILD_TOOLS=OFF -DNCNN_BUILD_EXAMPLES=OFF \
            -DNCNN_BUILD_BENCHMARK=OFF -DNCNN_BUILD_TESTS=OFF -DNCNN_SHARED_LIB=OFF \
            -DNCNN_MSA=ON -DNCNN_MXU=OFF -DNCNN_MXU2=OFF -DNCNN_MMI=OFF -DCMAKE_INSTALL_PREFIX="$NCNN_INST" > "$B/cmake.log"
        cmake --build "$B/ncnn-build" -j"$(nproc)" > "$B/make.log"
        cmake --install "$B/ncnn-build" > /dev/null
    fi
fi
echo "NCNN: $NCNN_INST"

O="$B/obj"; mkdir -p "$O"
for f in main util json; do
    "${TC}gcc" $FLAGS -O2 -std=gnu99 -Wall -Wextra -c "$HERE/src/$f.c" -o "$O/$f.o"
done
"${TC}g++" $FLAGS -O2 -Wall -c -I"$NCNN_INST/include/ncnn" "$HERE/src/detect.cpp" -o "$O/detect.o"
"${TC}g++" $FLAGS -static -o "$HERE/scripts/oc-spaghetti" "$O/main.o" "$O/util.o" "$O/json.o" "$O/detect.o" \
    "$NCNN_INST/lib/libncnn.a" -lpthread -lm
"${TC}strip" "$HERE/scripts/oc-spaghetti"
chmod 755 "$HERE/scripts/oc-spaghetti"
ls -l "$HERE/scripts/oc-spaghetti"

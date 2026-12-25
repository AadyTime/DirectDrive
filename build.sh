#!/bin/sh
# Run from the kit folder. Builds only the research helper and its local libraries.
set -eu
release=ffmpeg-8.0.1
src=${1:-$release.tar.xz}
echo "05ee0b03119b45c0bdb4df654b96802e909e0a752f72e4fe3794f487229e5a41  $src" | shasum -a 256 -c -
mkdir build
tar -xf "$src" -C build
cd build/$release
./configure --disable-all --disable-autodetect --disable-asm --disable-doc --disable-debug --disable-pthreads --enable-avcodec --enable-avutil --enable-decoder=h264 --cc=clang
python3 ../../inject.py
make -j6 libavcodec/libavcodec.a libavutil/libavutil.a
cd ../..
sh link.sh

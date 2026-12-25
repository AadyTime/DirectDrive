#!/bin/sh
set -eu
python3 tables.py
root=build/ffmpeg-8.0.1
clang -O3 -Wall -I"$root" solo.c "$root"/libavcodec/libavcodec.a "$root"/libavutil/libavutil.a -lm -o solo

clang -O3 -Wall -I"$root" solo-dense.c "$root"/libavcodec/libavcodec.a "$root"/libavutil/libavutil.a -lm -o solo-dense

#!/usr/bin/env bash
# One FFmpeg build with the Visual C++ compiler, run inside MSYS2 by
# build_ffmpeg.ps1 (which sets up the compiler environment first).
#
#   build.sh <ffmpeg-src> <nv-codec-headers-src> <amf-headers-dir> <build-dir> <prefix>
#
# Only what gsr-win uses is built: the NVIDIA (NVENC) and AMD (AMF) H.264 / HEVC /
# AV1 encoders fed with D3D11 textures, the AAC encoder, MP4 and MKV output,
# and libswresample. No programs, no network, no external libraries, so the
# DLLs depend on Windows alone (static C runtime, like gsr-win.exe).
set -euo pipefail

src=$1 nv=$2 amf=$3 bld=$4 prefix=$5
mkdir -p "$bld"

# NVIDIA's headers decide the oldest driver the NVENC encoders accept
# (n12.0 = driver 522.25, n11.1 = driver 471.41). configure finds them through
# pkg-config, so install them into a private prefix.
make -C "$nv" PREFIX="$bld/deps" install > /dev/null
export PKG_CONFIG_PATH="$bld/deps/lib/pkgconfig"

# cl.exe wants Windows paths for include folders.
amf_win=$(cygpath -m "$amf")
deps_win=$(cygpath -m "$bld/deps/include")

mkdir -p "$bld/ffmpeg"
cd "$bld/ffmpeg"
"$src/configure" \
    --toolchain=msvc --arch=x86_64 --target-os=win64 \
    --prefix="$prefix" \
    --enable-shared --disable-static \
    --disable-programs --disable-doc --disable-debug \
    --disable-autodetect --disable-everything \
    --disable-network --disable-avdevice --disable-avfilter --disable-swscale \
    --disable-x86asm \
    --enable-w32threads \
    --enable-d3d11va --enable-ffnvcodec --enable-nvenc --enable-amf \
    --enable-encoder=aac,h264_nvenc,hevc_nvenc,av1_nvenc,h264_amf,hevc_amf,av1_amf \
    --enable-muxer=mp4,matroska \
    --enable-protocol=file \
    --enable-parser=h264,hevc,av1,aac \
    --extra-cflags="-MT -I$amf_win -I$deps_win" \
    > configure.log 2>&1 || { tail -40 configure.log; tail -60 ffbuild/config.log; exit 1; }

# The configure summary, for the log.
grep -E "^(External libraries|Enabled encoders|Enabled muxers|Enabled hwaccels)" -A3 configure.log || true

make -j"$(nproc)" > make.log 2>&1 || { tail -60 make.log; exit 1; }
make install > install.log 2>&1 || { tail -40 install.log; exit 1; }
echo "built into $prefix"

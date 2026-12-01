#!/usr/bin/env bash
# Reproducible static ARMv7hf FFmpeg 7.1 build for Panasonic DP-UB820 (zig cc, musl, fully static).
set -euo pipefail
B="$(cd "$(dirname "$0")" && pwd)"
SRC="$B/src/ffmpeg-7.1"
BUILD="$B/build"
PREFIX="$B/install"
export PATH="$B/bin:$PATH"
mkdir -p "$BUILD"
cd "$BUILD"

DEMUXERS="matroska,mov,mpegts,mpegtsraw,mpegps,mpegvideo,avi,asf,flv,live_flv,ogg,mjpeg,rm,wtv,h264,hevc,m4v,aac,ac3,eac3,dts,truehd,mlp,mp3,flac,wav,srt,ass,webvtt"
MUXERS="mpegts,null,rawvideo,pcm_s16le,wav,srt"
DECODERS="mpeg4,msmpeg4v1,msmpeg4v2,msmpeg4v3,wmv1,wmv2,h263,h263i,flv,mjpeg,theora,vp8,vp9,rv10,rv20,mpeg1video,mpeg2video,\
aac,aac_latm,mp1,mp1float,mp2,mp2float,mp3,mp3float,ac3,eac3,dca,truehd,mlp,flac,vorbis,opus,pcm_*,wmav1,wmav2,cook,\
subrip,srt,ass,ssa,webvtt,movtext,text,pgssub,dvdsub"
ENCODERS="ac3,pcm_s16le,rawvideo,wrapped_avframe,mpeg2video,mpeg1video,subrip,srt,ass"
PARSERS="h264,hevc,mpegvideo,mpeg4video,aac,aac_latm,ac3,dca,mlp,vp9,mpegaudio,vorbis,opus,flac,vp8,h263,mjpeg"
BSFS="setts,h264_mp4toannexb,hevc_mp4toannexb,aac_adtstoasc,extract_extradata,mpeg4_unpack_bframes,vp9_superframe,dump_extradata"   # dump_extradata: DivX agent 2026-11-29 (VOL in band for hardware MPEG-4)
PROTOCOLS="file,pipe,fd"
FILTERS="aresample,aformat,anull,scale,format,null,copy,acopy"

"$SRC/configure" \
  --prefix="$PREFIX" \
  --enable-cross-compile --arch=arm --target-os=linux \
  --cc=arm-zcc --ar=arm-zar --ranlib=arm-zranlib --pkg-config=false \
  --enable-static --disable-shared \
  --enable-small --disable-debug --disable-doc --disable-stripping \
  --disable-autodetect --disable-network \
  --disable-everything \
  --disable-ffplay --disable-ffprobe --enable-ffmpeg \
  --disable-avdevice --disable-postproc \
  --enable-avformat --enable-avcodec --enable-avutil --enable-swscale --enable-swresample --enable-avfilter \
  --enable-pthreads --enable-neon --enable-vfp --enable-armv6t2 --enable-asm --enable-inline-asm \
  --enable-demuxer="$DEMUXERS" --enable-muxer="$MUXERS" \
  --enable-decoder="$DECODERS" --enable-encoder="$ENCODERS" \
  --enable-parser="$PARSERS" --enable-bsf="$BSFS" \
  --enable-protocol="$PROTOCOLS" --enable-filter="$FILTERS" \
  --extra-cflags="-fno-sanitize=undefined" \
  --extra-ldflags="-static -Wl,-z,stack-size=2097152" \
  "$@"

make -j"$(nproc)"
make install
# strip a copy. Host /usr/bin/strip can't read ARM ELF and `zig objcopy --strip-*` is
# "unimplemented" in zig 0.17.1, so use binutils-arm-linux-gnu's strip (Fedora pkg, already installed).
cp ffmpeg_g "$PREFIX/bin/ffmpeg_g"
arm-linux-gnu-strip -o "$PREFIX/bin/ffmpeg" ffmpeg_g
ls -l "$PREFIX/bin"

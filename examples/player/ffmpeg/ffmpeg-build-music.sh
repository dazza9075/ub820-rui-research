#!/usr/bin/env bash
# build-music.sh (2026-11-30, music player): a SMALL second static ffmpeg for the music player only (the film ffmpeg
# stays untouched). Source: src/ffmpeg-7.1-music = hard-link copy of src/ffmpeg-7.1 with ONE real file changed,
# libavformat/mpegtsenc.c: pcm_bluray in plain (188-byte) TS gets stream_type 0x80 and one LPCM frame per PES,
# exactly as m2ts mode writes it (the UB820's AVD only decoded BD LPCM that way: findings/music-player.md).
# Out: build-music/, install-music/bin/ffmpeg -> copied to ~/ub820-research/poc/ffmpeg-music
set -euo pipefail
B="$(cd "$(dirname "$0")" && pwd)"
SRC="$B/src/ffmpeg-7.1-music"; BUILD="$B/build-music"; PREFIX="$B/install-music"
export PATH="$B/bin:$PATH"; mkdir -p "$BUILD"; cd "$BUILD"
DEMUXERS="pcm_s16le,mp3,flac,mov,ogg,wav,aiff,aac,ac3,eac3,matroska,asf,image2,mjpeg,png_pipe,jpeg_pipe"
MUXERS="mpegts,null,image2,mjpeg,ffmetadata,pcm_s16le"
DECODERS="mp1,mp1float,mp2,mp2float,mp3,mp3float,flac,aac,aac_latm,alac,vorbis,opus,pcm_*,wmav1,wmav2,ac3,eac3,mjpeg,png,bmp"
ENCODERS="ac3,pcm_bluray,pcm_s16le,mjpeg"
PARSERS="mpegaudio,flac,aac,aac_latm,ac3,vorbis,opus,mjpeg,png,mpegvideo"
PROTOCOLS="file,pipe,fd"
FILTERS="aresample,aformat,anull,acopy,scale,format,null,copy,pad,crop"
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
  --enable-parser="$PARSERS" \
  --enable-protocol="$PROTOCOLS" --enable-filter="$FILTERS" \
  --extra-cflags="-fno-sanitize=undefined" \
  --extra-ldflags="-static -Wl,-z,stack-size=2097152" \
  "$@"
make -j"$(nproc)"
make install
cp ffmpeg_g "$PREFIX/bin/ffmpeg_g"
arm-linux-gnu-strip -o "$PREFIX/bin/ffmpeg" ffmpeg_g
ls -l "$PREFIX/bin"

#!/bin/sh
# Builds the small FFmpeg (third/ffmpeg-config.sh) for the Brick's ARM64 chip, on an
# ordinary PC (cross-compiling, fast), with the same older Debian as the app.
set -e
cd "$(dirname "$0")/.."
V=6.1.2
docker run --rm -v "$PWD":/src -w /src debian:bullseye sh -c '
  rm -f /etc/apt/sources.list.d/*
  try() {
    printf "%s\n" "$@" > /etc/apt/sources.list
    echo "--- trying: $*"
    apt-get -o Acquire::Check-Valid-Until=false update -qq &&
    apt-get install -y -qq gcc-aarch64-linux-gnu make curl xz-utils ca-certificates >/dev/null
  }
  try "deb http://deb.debian.org/debian bullseye main" "deb http://archive.debian.org/debian-security bullseye-security main" ||
  try "deb http://archive.debian.org/debian bullseye main" "deb http://archive.debian.org/debian-security bullseye-security main" ||
  { echo "no working package source for bullseye"; exit 1; }
  curl -sfL https://ffmpeg.org/releases/ffmpeg-'$V'.tar.xz | tar xJ -C /tmp
  cd /tmp/ffmpeg-'$V'
  . /src/third/ffmpeg-config.sh
  ./configure $FF_CONFIG --enable-cross-compile --arch=aarch64 --target-os=linux \
      --cross-prefix=aarch64-linux-gnu- --extra-cflags="-mcpu=cortex-a53" --prefix=/src/third/ffmpeg-arm64
  make -j$(nproc) >/dev/null && make install >/dev/null
  echo "FFmpeg '$V' for ARM64: done"'

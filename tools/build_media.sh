#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
mkdir -p .deps
cd .deps
test -f ff.tar.xz || curl -fSL https://ffmpeg.org/releases/ffmpeg-7.1.3.tar.xz -o ff.tar.xz
echo 'f0bf043299db9e3caacb435a712fc541fbb07df613c4b893e8b77e67baf3adbe  ff.tar.xz' | sha256sum -c -
target=${1:-linux}
case "$target" in linux|win) ;; *) echo "Expected linux or win" >&2; exit 2;; esac
prefix=$PWD/$target
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
tar xf ff.tar.xz -C "$work"
cd "$work/ffmpeg-7.1.3"
set --
if [ "$target" = win ]; then
  set -- --enable-cross-compile --target-os=mingw32 --arch=x86_64 --cross-prefix=x86_64-w64-mingw32- --cc=x86_64-w64-mingw32-clang
fi
./configure --prefix=/rtv --disable-autodetect --disable-everything --disable-programs --disable-doc --disable-debug --disable-network --disable-x86asm --disable-avdevice --disable-avformat --disable-avfilter --disable-swscale --disable-swresample --enable-decoder=atrac3p,h264 "$@"
make -j5
make install DESTDIR="$work/install"
mkdir -p "$prefix"
cp -r "$work/install/rtv" "$prefix/"

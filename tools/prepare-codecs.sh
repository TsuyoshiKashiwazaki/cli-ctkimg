#!/usr/bin/env bash
set -euo pipefail
base=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd -P)
root="$base/.build/sysroot"
work="$base/.build/codec-work"
mkdir -p "$root" "$work"
# Each invocation retains its own official downloads and extracted copies.
run=$(mktemp -d "$work/run.XXXXXXXX")
tools="$run/tools"
mkdir -p "$tools" "$run/lists/partial" "$run/apt-cache/partial" "$run/build"
aptopts=(-o "Dir::Etc::sourcelist=$run/sources.list" -o Dir::Etc::sourceparts=- -o "Dir::State::lists=$run/lists" -o "Dir::Cache::archives=$run/apt-cache" -o APT::Get::List-Cleanup=0)
printf '%s\n' 'deb-src http://archive.ubuntu.com/ubuntu noble main universe' 'deb-src http://archive.ubuntu.com/ubuntu noble-updates main universe' 'deb-src http://security.ubuntu.com/ubuntu noble-security main universe' > "$run/sources.list"
fetch_deb() {
  local spec=$1 dest=$2 d x
  d=$(mktemp -d "$run/deb.XXXXXXXX"); x=$(mktemp -d "$run/deb-extract.XXXXXXXX")
  (cd "$d" && apt-get download "$spec")
  dpkg-deb -x "$d"/*.deb "$x"
  cp -a "$x"/. "$dest"/
}
for p in 'libavif-dev=1.0.4-1ubuntu3' 'libaom-dev=3.8.2-2ubuntu0.2' 'libdav1d-dev=1.4.1-1build1' 'libwebp-dev=1.3.2-0.4build3' 'libopenjp2-7-dev=2.5.0-2ubuntu0.6' 'libjxr-dev=1.2~git20170615.f752187-5.1ubuntu2' 'libpng-dev=1.6.43-5ubuntu0.7' 'zlib1g-dev=1:1.3.dfsg-3.1ubuntu2.3' 'libjpeg-turbo8-dev=2.1.5-2ubuntu2'; do fetch_deb "$p" "$root"; done
for p in cmake cmake-data ninja-build nasm meson pkgconf pkgconf-bin libpkgconf3 libarchive13t64 libjsoncpp25 librhash0 libuv1t64; do fetch_deb "$p" "$tools"; done
# Some upstream version probes call git even for a source archive. Disable that probe.
mkdir -p "$run/shims"
printf '#!/bin/sh\nexit 1\n' > "$run/shims/git"
chmod +x "$run/shims/git"
export PATH="$run/shims:$tools/usr/bin:$PATH"
export LD_LIBRARY_PATH="$tools/usr/lib/x86_64-linux-gnu${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
export CMAKE_ROOT="$tools/usr/share/cmake-3.28"
export PYTHONPATH="$tools/usr/lib/python3/dist-packages${PYTHONPATH:+:$PYTHONPATH}"
export PKG_CONFIG_LIBDIR="$root/usr/lib/x86_64-linux-gnu/pkgconfig"
export PKG_CONFIG_SYSROOT_DIR="$root"
apt-get "${aptopts[@]}" update
source_pkg() {
 local spec=$1 name=$2 d x
 d=$(mktemp -d "$run/source-download.XXXXXXXX"); x=$(mktemp -d "$run/source-extract.XXXXXXXX")
 (cd "$d" && apt-get "${aptopts[@]}" source --download-only "$spec")
 dpkg-source -x "$d"/*.dsc "$x/src"
 printf -v "$name" '%s' "$x/src"
}
source_pkg 'dav1d=1.4.1-1build1' DAV
source_pkg 'libwebp=1.3.2-0.4build3' WEBP
source_pkg 'jxrlib=1.2~git20170615.f752187-5.1ubuntu2' JXR
source_pkg 'libavif=1.0.4-1ubuntu3' AVIF
meson setup "$run/build/dav1d" "$DAV" --prefix=/usr --libdir=lib/x86_64-linux-gnu --default-library=static -Denable_tools=false -Denable_tests=false -Dbuildtype=release
DESTDIR="$root" ninja -j 4 -C "$run/build/dav1d" install
cmake -S "$WEBP" -B "$run/build/webp" -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$root/usr" -DCMAKE_INSTALL_LIBDIR=lib/x86_64-linux-gnu -DWEBP_BUILD_ANIM_UTILS=OFF -DWEBP_BUILD_CWEBP=OFF -DWEBP_BUILD_DWEBP=OFF -DWEBP_BUILD_GIF2WEBP=OFF -DWEBP_BUILD_IMG2WEBP=OFF -DWEBP_BUILD_VWEBP=OFF -DWEBP_BUILD_WEBPINFO=OFF -DWEBP_BUILD_WEBPMUX=OFF -DWEBP_BUILD_EXTRAS=OFF -DWEBP_BUILD_LIBWEBPMUX=OFF
cmake --build "$run/build/webp" -j 4
cmake --install "$run/build/webp"
mkdir -p "$root/usr/include/sharpyuv" "$run/build/jxr"
cp "$WEBP/sharpyuv/sharpyuv.h" "$WEBP/sharpyuv/sharpyuv_csp.h" "$root/usr/include/sharpyuv/"
make -C "$JXR" -j 4 DIR_BUILD="$run/build/jxr" "$run/build/jxr/libjpegxr.a" "$run/build/jxr/libjxrglue.a"
cp "$run/build/jxr/libjpegxr.a" "$run/build/jxr/libjxrglue.a" "$root/usr/lib/x86_64-linux-gnu/"
cmake -S "$AVIF" -B "$run/build/avif" -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$root/usr" -DCMAKE_INSTALL_LIBDIR=lib/x86_64-linux-gnu -DAVIF_CODEC_AOM=SYSTEM -DAVIF_CODEC_DAV1D=SYSTEM -DAVIF_BUILD_APPS=OFF -DBUILD_SHARED_LIBS=OFF
cmake --build "$run/build/avif" -j 4
cmake --install "$run/build/avif"
licenses="$root/usr/share/licenses/ctkimg-codecs"
mkdir -p "$licenses"
for p in libavif-dev libaom-dev libdav1d-dev libwebp-dev libopenjp2-7-dev libjxr-dev libpng-dev zlib1g-dev libjpeg-turbo8-dev; do
  cp "$root/usr/share/doc/$p/copyright" "$licenses/$p.copyright"
done
find "$run" -path '*/source-download.*/*.dsc' -exec sha256sum {} + > "$licenses/source-dsc-sha256.txt"
printf '%s\n' 'All source packages and binary development packages are from the Ubuntu 24.04 noble, noble-updates or noble-security archives. Exact source versions are pinned in tools/prepare-codecs.sh; the matching Debian/Ubuntu copyright files are alongside this notice.' > "$licenses/SOURCES.txt"
cat > "$run/build/link-smoke.c" <<'EOF'
#include <stdio.h>
#include <string.h>
#include <avif/avif.h>
#include <webp/encode.h>
#include <sharpyuv/sharpyuv.h>
#include <openjpeg-2.5/openjpeg.h>
#include <jxrlib/JXRGlue.h>
#include <png.h>
#include <zlib.h>
#include <jpeglib.h>
int main(void) {
  struct jpeg_error_mgr jpegerr;
  PKFactory *f = NULL;
  if (!WebPGetEncoderVersion() || !SharpYuvGetVersion() || !opj_version() || !png_get_libpng_ver(NULL) || !zlibVersion() || !jpeg_std_error(&jpegerr)) return 1;
  if (PKCreateFactory(&f, PK_SDK_VERSION) != 0 || !f) return 2;
  f->Release(&f);
  avifImage *img = avifImageCreate(2, 2, 8, AVIF_PIXEL_FORMAT_YUV444);
  avifImage *out = avifImageCreateEmpty();
  avifEncoder *enc = avifEncoderCreate();
  avifDecoder *dec = avifDecoderCreate();
  avifRWData bytes = AVIF_DATA_EMPTY;
  if (!img || !out || !enc || !dec || avifImageAllocatePlanes(img, AVIF_PLANES_YUV) != AVIF_RESULT_OK) return 3;
  for (int p = 0; p < 3; p++) for (int y = 0; y < 2; y++) memset(img->yuvPlanes[p] + y * img->yuvRowBytes[p], p ? 128 : 100, 2);
  enc->codecChoice = AVIF_CODEC_CHOICE_AOM;
  dec->codecChoice = AVIF_CODEC_CHOICE_DAV1D;
  if (avifEncoderWrite(enc, img, &bytes) != AVIF_RESULT_OK || avifDecoderReadMemory(dec, out, bytes.data, bytes.size) != AVIF_RESULT_OK || out->width != 2 || out->height != 2) return 4;
  printf("static codecs OK; AVIF AOM -> dav1d: %zu bytes\n", bytes.size);
  avifRWDataFree(&bytes); avifEncoderDestroy(enc); avifDecoderDestroy(dec); avifImageDestroy(img); avifImageDestroy(out);
  return 0;
}
EOF
cc -static -D__ANSI__ -I"$root/usr/include" -I"$root/usr/include/jxrlib" -I"$root/usr/include/x86_64-linux-gnu" "$run/build/link-smoke.c" -L"$root/usr/lib/x86_64-linux-gnu" -Wl,--start-group -lavif -laom -ldav1d -lwebp -lsharpyuv -lopenjp2 -ljxrglue -ljpegxr -lpng16 -lz -ljpeg -Wl,--end-group -lm -lpthread -ldl -o "$run/build/link-smoke"
"$run/build/link-smoke"
printf 'Work directory: %s\n' "$run"

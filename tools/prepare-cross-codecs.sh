#!/usr/bin/env bash
# Build staged codec sources with the tools already present in .build/cross-prep.
# Generic dav1d, AOM and JPEG builds are for functional testing, not performance parity.
# JPEG XR fixes and platform behavior must be verified before production use.
set -euo pipefail
base=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd -P)
w="$base/.build/cross-prep"
zig="$w/zig/zig"
jobs=${CTK_CROSS_JOBS:-2}
[[ $jobs == 1 || $jobs == 2 ]] || { printf 'CTK_CROSS_JOBS must be 1 or 2\n' >&2; exit 2; }
export ZIG_GLOBAL_CACHE_DIR="$w/zig-cache" ZIG_LOCAL_CACHE_DIR="$w/zig-cache-local"
export PATH="$w/local-tools/usr/bin:$PATH"
export LD_LIBRARY_PATH="$w/local-tools/usr/lib/x86_64-linux-gnu${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
export PYTHONPATH="$w/local-tools/usr/lib/python3/dist-packages${PYTHONPATH:+:$PYTHONPATH}"
export CMAKE_ROOT="$w/local-tools/usr/share/cmake-3.28"
check_load() {
  python3 -I -c 'import os; m={}; exec("for l in open(\"/proc/meminfo\"):\n p=l.split()\n if len(p)>1: m[p[0][:-1]]=int(p[1])"); assert os.getloadavg()[0]<=16 and m["MemAvailable"]>=6*1024*1024, "load exceeds 16 or available memory below 6 GiB"'
}
for target in "$@"; do
  case "$target" in
    windows) triple=x86_64-windows-gnu; system=Windows; cpu=x86_64; meson_system=windows ;;
    macos) triple=aarch64-macos; system=Darwin; cpu=aarch64; meson_system=darwin ;;
    *) printf 'Expected windows or macos: %s\n' "$target" >&2; exit 2 ;;
  esac
  for s in "$zig" "$w/source/dav1d/meson.build" "$w/source/libwebp/CMakeLists.txt"; do test -e "$s" || { printf 'Missing prerequisite: %s\n' "$s" >&2; exit 1; }; done
  check_load
  t="$w/$target"; mkdir -p "$t/bin" "$t/prefix" "$t/build" "$t/stage"
  install_cmake() {
    local dir=$1
    python3 -I -c 'import pathlib,sys; base=pathlib.PurePosixPath(sys.argv[1]); p=pathlib.Path(sys.argv[2]); rows=[l.split("=",1) for l in p.read_text().splitlines() if l.startswith("CMAKE_INSTALL_") and ":PATH=" in l]; bad=[(k,v) for k,v in rows if v.startswith("/") and not pathlib.PurePosixPath(v).is_relative_to(base)]; assert not bad, f"install cache outside prefix: {bad}"' "$t/prefix" "$dir/CMakeCache.txt"
    DESTDIR="$t/stage" cmake --install "$dir"
    python3 -I -c 'import pathlib,sys; root=sys.argv[1]+"/"; paths=pathlib.Path(sys.argv[2]).read_text().splitlines(); assert paths and all(p.startswith(root) and ".." not in pathlib.PurePosixPath(p).parts for p in paths), "install manifest escapes prefix"' "$t/prefix" "$dir/install_manifest.txt"
    cp -a "$t/stage$t/prefix/." "$t/prefix/"
  }
  printf '#!/bin/sh\nif [ "$#" = 1 ] && [ "$1" = "-Wl,--version" ]; then exec "%s" ld.lld --version; fi\nexec "%s" cc -target %s "$@"\n' "$zig" "$zig" "$triple" > "$t/bin/cc"
  printf '#!/bin/sh\nexec "%s" c++ -target %s "$@"\n' "$zig" "$triple" > "$t/bin/c++"
  printf '#!/bin/sh\nexec "%s" ar "$@"\n' "$zig" > "$t/bin/ar"
  printf '#!/bin/sh\nexec "%s" ranlib "$@"\n' "$zig" > "$t/bin/ranlib"
  chmod +x "$t/bin/cc" "$t/bin/c++" "$t/bin/ar" "$t/bin/ranlib"
  printf '[binaries]\nc = '\''%s'\''\nar = '\''%s'\''\nstrip = '\''/usr/bin/true'\''\n[host_machine]\nsystem = '\''%s'\''\ncpu_family = '\''%s'\''\ncpu = '\''%s'\''\nendian = '\''little'\''\n' "$t/bin/cc" "$t/bin/ar" "$meson_system" "$cpu" "$cpu" > "$t/cross.ini"
  if test ! -f "$t/build/dav1d/build.ninja"; then
    meson setup "$t/build/dav1d" "$w/source/dav1d" --cross-file "$t/cross.ini" --prefix "$t/prefix" --libdir lib --default-library static --buildtype release -Denable_asm=false -Denable_tools=false -Denable_tests=false
  fi
  check_load
  DESTDIR="$t/stage" ninja -C "$t/build/dav1d" -j "$jobs" install
  cp -a "$t/stage$t/prefix/." "$t/prefix/"
  check_load
  cmake -S "$w/source/libwebp" -B "$t/build/webp" -G Ninja -DCMAKE_SYSTEM_NAME="$system" -DCMAKE_C_COMPILER="$t/bin/cc" -DCMAKE_CXX_COMPILER="$t/bin/c++" -DCMAKE_AR="$t/bin/ar" -DCMAKE_RANLIB=/usr/bin/true -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$t/prefix" -DCMAKE_INSTALL_LIBDIR=lib -DCMAKE_INSTALL_OLDINCLUDEDIR="$t/prefix/include" -DBUILD_SHARED_LIBS=OFF -DWEBP_BUILD_ANIM_UTILS=OFF -DWEBP_BUILD_CWEBP=OFF -DWEBP_BUILD_DWEBP=OFF -DWEBP_BUILD_GIF2WEBP=OFF -DWEBP_BUILD_IMG2WEBP=OFF -DWEBP_BUILD_VWEBP=OFF -DWEBP_BUILD_WEBPINFO=OFF -DWEBP_BUILD_WEBPMUX=OFF -DWEBP_BUILD_EXTRAS=OFF -DWEBP_BUILD_LIBWEBPMUX=OFF
  check_load
  cmake --build "$t/build/webp" -j "$jobs"
  install_cmake "$t/build/webp"
  mkdir -p "$t/prefix/include/sharpyuv"
  cp "$w/source/libwebp/sharpyuv/sharpyuv.h" "$w/source/libwebp/sharpyuv/sharpyuv_csp.h" "$t/prefix/include/sharpyuv/"
  for pkg in zlib jpeg openjpeg aom libpng libavif; do
    case "$pkg" in zlib) lib=libz.a ;; jpeg) lib=libjpeg.a ;; openjpeg) lib=libopenjp2.a ;; aom) lib=libaom.a ;; libpng) lib=libpng16.a ;; libavif) lib=libavif.a ;; esac
    if [[ -f "$t/prefix/lib/$lib" ]]; then continue; fi
    test -f "$w/source/$pkg/CMakeLists.txt" || { printf 'Missing source: %s\n' "$pkg" >&2; exit 1; }
    extra=()
    case "$pkg" in
      zlib)
        extra=(-DZLIB_BUILD_EXAMPLES=OFF)
        # Ubuntu's DFSG source omits the Windows resource; only zlibstatic is built.
        if [[ ! -e "$w/source/zlib/win32/zlib1.rc" ]]; then mkdir -p "$w/source/zlib/win32"; : > "$w/source/zlib/win32/zlib1.rc"; fi
        # Classic Mac OS fallback disables fdopen, unlike modern Apple platforms.
        python3 -I -c 'from pathlib import Path; import sys; p=Path(sys.argv[1]); b=p.read_bytes(); old=b"#if defined(MACOS) || defined(TARGET_OS_MAC)"; new=b"#if (defined(MACOS) || defined(TARGET_OS_MAC)) && !defined(__APPLE__)"; assert b.count(old)+b.count(new)==1; p.write_bytes(b.replace(old,new))' "$w/source/zlib/zutil.h" ;;
      jpeg) extra=(-DENABLE_SHARED=OFF -DENABLE_STATIC=ON -DWITH_SIMD=OFF -DWITH_TURBOJPEG=OFF) ;;
      openjpeg) extra=(-DBUILD_CODEC=OFF -DBUILD_TESTING=OFF -DBUILD_THIRDPARTY=OFF) ;;
      aom) extra=(-DENABLE_TESTS=0 -DENABLE_DOCS=0 -DENABLE_EXAMPLES=0 -DENABLE_TOOLS=0 -DCONFIG_RUNTIME_CPU_DETECT=0 -DAOM_TARGET_CPU=generic) ;;
      libpng) extra=(-DPNG_SHARED=OFF -DPNG_STATIC=ON -DPNG_TESTS=OFF -DPNG_TOOLS=OFF -DZLIB_LIBRARY="$t/prefix/lib/libz.a" -DZLIB_INCLUDE_DIR="$t/prefix/include") ;;
      libavif) extra=(-DAVIF_CODEC_AOM=SYSTEM -DAVIF_CODEC_DAV1D=SYSTEM -DAVIF_BUILD_APPS=OFF -DAOM_INCLUDE_DIR="$t/prefix/include" -DAOM_LIBRARY="$t/prefix/lib/libaom.a" -DDAV1D_INCLUDE_DIR="$t/prefix/include" -DDAV1D_LIBRARY="$t/prefix/lib/libdav1d.a") ;;
    esac
    check_load
    cmake --fresh -S "$w/source/$pkg" -B "$t/build/$pkg" -G Ninja -DCMAKE_SYSTEM_NAME="$system" -DCMAKE_SYSTEM_PROCESSOR="$cpu" -DCMAKE_C_COMPILER="$t/bin/cc" -DCMAKE_C_FLAGS="-I$t/prefix/include" -DCMAKE_CXX_COMPILER="$t/bin/c++" -DCMAKE_AR="$t/bin/ar" -DCMAKE_RANLIB=/usr/bin/true -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$t/prefix" -DCMAKE_INSTALL_LIBDIR="$t/prefix/lib" -DCMAKE_INSTALL_OLDINCLUDEDIR="$t/prefix/include" -DBUILD_SHARED_LIBS=OFF "${extra[@]}"
    check_load
    if [[ $pkg == zlib ]]; then
      cmake --build "$t/build/$pkg" --target zlibstatic -j "$jobs"
      mkdir -p "$t/prefix/include" "$t/prefix/lib"
      cp "$w/source/zlib/zlib.h" "$t/build/zlib/zconf.h" "$t/prefix/include/"
      if [[ $target == windows ]]; then zlib_archive=libzlibstatic.a; else zlib_archive=libz.a; fi
      cp "$t/build/zlib/$zlib_archive" "$t/prefix/lib/libz.a"
    else
      cmake --build "$t/build/$pkg" -j "$jobs"
      install_cmake "$t/build/$pkg"
    fi
  done
  jxr_hash=$(sha256sum "${BASH_SOURCE[0]}" | cut -d ' ' -f 1)
  jxr_stamp="$t/build/jxr.stamp"
  if [[ ! -f "$t/prefix/lib/libjpegxr.a" || ! -f "$t/prefix/lib/libjxrglue.a" || ! -f "$jxr_stamp" || $(<"$jxr_stamp") != "$jxr_hash" ]]; then
    check_load
    jxr_build="$t/build/jxr-$jxr_hash"
    mkdir -p "$jxr_build" "$t/prefix/include/jxrlib"
    # Upstream ANSI pointer-width check omits 64-bit Windows (LLP64).
    python3 -I -c 'from pathlib import Path; import sys; p=Path(sys.argv[1]); b=p.read_bytes(); old=b"#if __LP64__"; new=b"#if defined(_WIN64) || __LP64__"; assert b.count(old)+b.count(new)==1; p.write_bytes(b.replace(old,new))' "$w/source/jxrlib/image/sys/ansi.h"
    # Declare the source's own byte-swap function for modern Apple C compilers.
    python3 -I -c 'from pathlib import Path; import sys; p=Path(sys.argv[1]); b=p.read_bytes(); old=b"#include \"decode.h\""; new=old+b"\n#if defined(__APPLE__) && !defined(_BIG__ENDIAN_)\nU32 _byteswap_ulong(U32);\n#endif"; assert b.count(old)==1; b=b if new in b else b.replace(old,new); p.write_bytes(b)' "$w/source/jxrlib/image/decode/segdec.c"
    # JXR strings use U16 code units, while wchar_t is platform-dependent.
    python3 -I -c 'from pathlib import Path; import sys; p=Path(sys.argv[1]); b=p.read_bytes(); old=b"#include <JXRGlue.h>"; fn=b"\nstatic size_t jxr_u16len(const U16 *s) { const U16 *p = s; while (*p) ++p; return (size_t)(p - s); }"; assert b.count(old)==1; b=b if old+fn in b else b.replace(old,old+fn); pairs=((b"wcslen((wchar_t *) var.VT.pwszVal)",b"jxr_u16len(var.VT.pwszVal)"),(b"wcslen((wchar_t *) varSrc.VT.pwszVal)",b"jxr_u16len(varSrc.VT.pwszVal)"));
for a,c in pairs:
 assert b.count(a)+b.count(c)==1; b=b.replace(a,c)
p.write_bytes(b)' "$w/source/jxrlib/jxrgluelib/JXRGlueJxr.c"
    # Avoid shifting a negative signed value in the bit reader.
    python3 -I -c 'from pathlib import Path; import sys; p=Path(sys.argv[1]); b=p.read_bytes(); old=b"uiBits &= ~(-1 << cBits);"; new=b"uiBits &= (((U32)1 << cBits) - 1);"; assert b.count(old)+b.count(new)==1; p.write_bytes(b.replace(old,new))' "$w/source/jxrlib/image/sys/strcodec.c"
    # Preserve the intended low-five-bit shift and unsigned coefficient shifts.
    python3 -I -c 'from pathlib import Path; import sys; p=Path(sys.argv[1]); b=p.read_bytes(); old=b"pIO->uiAccumulator << (32 - pIO->cBitsUsed)"; new=b"pIO->uiAccumulator << ((32 - pIO->cBitsUsed) & 31)"; assert b.count(old)+b.count(new)==1; p.write_bytes(b.replace(old,new))' "$w/source/jxrlib/image/sys/strcodec.c"
    python3 -I -c 'from pathlib import Path; import sys; p=Path(sys.argv[1]); b=p.read_bytes(); names=(b"aDC[1][k]",b"aDC[2][k]",b"pCoeffs[k]");
for v in names:
 old=v+b" <<= iModelBits;"; new=v+b" = (PixelI)((U32)"+v+b" << iModelBits);"; assert b.count(old)+b.count(new)==2, v; b=b.replace(old,new)
p.write_bytes(b)' "$w/source/jxrlib/image/decode/segdec.c"
    # Use the Windows CRT byte-swap implementation rather than redeclaring it.
    python3 -I -c 'from pathlib import Path; import sys; p=Path(sys.argv[1]); b=p.read_bytes(); old=b"#if (defined(WIN32) && !defined(UNDER_CE)) || (defined(UNDER_CE) && defined(_ARM_))"; new=old+b" || defined(_WIN32)"; assert b.count(old)==1; b=b if new in b else b.replace(old,new); p.write_bytes(b)' "$w/source/jxrlib/image/sys/strcodec.c"
    jxr_cc="$t/bin/cc -UWIN32"
    PATH="$t/bin:$PATH" make -C "$w/source/jxrlib" -j "$jobs" CC="$jxr_cc" DIR_BUILD="$jxr_build" "$jxr_build/libjpegxr.a" "$jxr_build/libjxrglue.a"
    cp "$jxr_build/libjpegxr.a" "$jxr_build/libjxrglue.a" "$t/prefix/lib/"
    cp "$w/source/jxrlib/common/include/"*.h "$w/source/jxrlib/image/sys/windowsmediaphoto.h" "$w/source/jxrlib/jxrgluelib/"*.h "$w/source/jxrlib/jxrtestlib/"*.h "$t/prefix/include/jxrlib/"
    printf '%s\n' "$jxr_hash" > "$jxr_stamp"
  fi
done

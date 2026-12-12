#!/usr/bin/env bash
set -euo pipefail
base=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd -P)
platform=${1:-}
prep=${CTK_CROSS_PREP:-"$base/.build/cross-prep"}
case "$platform" in
    windows)
        target=x86_64-pc-windows-gnu
        filename=ctkimg.exe
        linker="$base/tools/windows-link.sh"
        export CTK_WINDOWS_CC="$prep/$platform/bin/cc"
        system=(-l dylib=bcrypt -l dylib=advapi32)
        ;;
    macos)
        target=aarch64-apple-darwin
        filename=ctkimg
        linker="$prep/$platform/bin/cc"
        system=()
        export MACOSX_DEPLOYMENT_TARGET=13.0
        ;;
    *) printf 'Usage: %s windows|macos\n' "$0" >&2; exit 2 ;;
esac
prefix="$prep/$platform/prefix"
cc="$prep/$platform/bin/cc"
rustc="$prep/rust/bin/rustc"
zig="$prep/zig/zig"
libs=(avif aom dav1d webpdemux webp sharpyuv openjp2 jxrglue jpegxr jpeg png16 z)
for tool in "$cc" "$rustc" "$zig" "$linker"; do
    if [[ ! -x "$tool" ]]; then printf 'Missing tool: %s\n' "$tool" >&2; exit 2; fi
done
for lib in "${libs[@]}"; do
    if [[ ! -f "$prefix/lib/lib$lib.a" ]]; then
        printf 'Missing static library: %s/lib/lib%s.a\n' "$prefix" "$lib" >&2
        exit 2
    fi
done
out="$base/.build/port-check/$platform"
mkdir -p "$out"
obj=$(mktemp -d "$out/build.XXXXXXXX")
objects=()
for name in support platform standard avif webp jp2 jxr; do
    extra=()
    if [[ $platform == windows && $name == jxr ]]; then
        extra=(-UWIN32)
    fi
    "$cc" -std=gnu11 -O2 -Wall -Wextra -fstack-protector-strong \
        -D__ANSI__ -DDISABLE_PERF_MEASUREMENT -DOPJ_STATIC -DAVIF_STATIC -DPNG_STATIC \
        "${extra[@]}" -I"$prefix/include" -I"$prefix/include/openjpeg-2.5" -I"$prefix/include/jxrlib" \
        -I"$base/native" -c "$base/native/$name.c" -o "$obj/$name.o"
    objects+=("$obj/$name.o")
done
"$zig" ar rcs "$obj/libctk.a" "${objects[@]}"
args=()
for lib in "${libs[@]}"; do args+=(-l "static=$lib"); done
# rustc also invokes rust-objcopy from the same toolchain on macOS targets.
LD_LIBRARY_PATH="$prep/rust/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" \
"$rustc" --target "$target" --edition=2021 --crate-name ctkimg -C opt-level=3 \
    -C panic=abort -C strip=symbols -C "linker=$linker" \
    "$base/src/main.rs" -L "native=$obj" -L "native=$prefix/lib" -l static=ctk \
    "${args[@]}" "${system[@]}" -o "$obj/$filename"
install -m 0755 "$obj/$filename" "$out/$filename"
printf '%s\n' "$out/$filename"

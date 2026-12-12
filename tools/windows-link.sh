#!/usr/bin/env bash
# Map rustc's MinGW library names to those accepted by Zig's C driver.
set -eu
args=()
for arg in "$@"; do
    case "$arg" in
        -lmsvcrt) args+=(-lc) ;;
        -l:libpthread.a) args+=(-lpthread) ;;
        *) args+=("$arg") ;;
    esac
done
exec "${CTK_WINDOWS_CC:?run tools/build-cross.sh windows}" "${args[@]}"

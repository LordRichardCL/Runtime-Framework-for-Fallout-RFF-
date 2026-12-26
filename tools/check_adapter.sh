#!/usr/bin/env bash
# Type-checks the F4SE adapter (src/f4se) against the pinned CommonLibF4
# submodule without Windows or MSVC: clang targets the Windows x64 ABI using
# mingw-w64 headers and parses every adapter file, including all template
# instantiations (Papyrus bindings, DispatchMethodCall argument packing).
#
# CommonLibF4's own struct-size static_asserts fail under a non-MSVC standard
# library; those are expected and ignored. Anything reported is a real problem
# in this repository's code (or a new library-side error it triggers).
#
# Requirements (Debian/Ubuntu): clang, g++-mingw-w64-x86-64-win32, libfmt-dev,
#   libspdlog-dev, libboost-dev, git.     Usage: tools/check_adapter.sh [files...]
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
CLF4="$ROOT/extern/CommonLibF4/CommonLibF4"
CACHE="${RFF_CHECK_CACHE:-$ROOT/build/check-adapter}"
GCC_DIR="$(ls -d /usr/lib/gcc/x86_64-w64-mingw32/*-win32 2>/dev/null | sort -V | tail -1)"

[[ -f "$CLF4/CMakeLists.txt" ]] || { echo "missing submodule: git submodule update --init --recursive" >&2; exit 2; }
[[ -n "$GCC_DIR" ]] || { echo "missing mingw-w64 (win32 threads) headers: apt install g++-mingw-w64-x86-64-win32" >&2; exit 2; }

mkdir -p "$CACHE/deps" "$CACHE/shim/F4SE"
[[ -d "$CACHE/mmio" ]] || git clone -q --depth 1 https://github.com/Ryan-rsm-McKenzie/mmio.git "$CACHE/mmio"
for d in fmt spdlog boost; do ln -sfn "/usr/include/$d" "$CACHE/deps/$d"; done
ln -sfn "$CLF4/include/F4SE/Interfaces.h" "$CACHE/shim/F4SE/interfaces.h"  # case-insensitive include upstream

CXXFLAGS=(--target=x86_64-w64-windows-gnu "--gcc-install-dir=$GCC_DIR"
	-D__GTHREAD_HIDE_WIN32API=1 -DSPDLOG_COMPILED_LIB -DFLT_MAX=3.402823466e+38F
	-DENABLE_FALLOUT_F4=1 -DENABLE_FALLOUT_NG=1
	-std=c++23 -fms-extensions -fdelayed-template-parsing -fsyntax-only -ferror-limit=0 -w
	-isystem "$CACHE/shim" -isystem "$CACHE/deps" -isystem "$CACHE/mmio/include" -isystem "$CLF4/include"
	-I "$ROOT/include" -I "$ROOT/src/f4se" -include "$ROOT/src/f4se/PCH.h")

errors() { clang++ "${CXXFLAGS[@]}" "$1" 2>&1 | grep -E "error" | grep -v "errors generated" | sed -E 's/:[0-9]+:[0-9]+:/:/' | sort -u || true; }

# Baseline: library-only noise from including the headers.
# One per run, so several runs can work side by side.
tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT
base="$tmp/baseline.txt"
printf '#include "Platform.h"\n' > "$tmp/baseline.cpp"
errors "$tmp/baseline.cpp" > "$base"

cd "$ROOT"
files=("$@"); [[ ${#files[@]} -gt 0 ]] || files=(src/f4se/*.cpp)
fail=0
for f in "${files[@]}"; do
	new="$(errors "$f" | comm -13 "$base" - || true)"
	if [[ -n "$new" ]]; then
		echo "== $f"; echo "$new"; fail=1
	else
		echo "ok  $f"
	fi
done
exit $fail

#!/bin/sh
# Runs the wasm runtime tests (spec suite, interpreter + AArch64 JIT) as an aarch64 Linux binary under qemu-user.
# Needs qemu-aarch64(-static) on PATH or QEMU=/path/to/qemu-aarch64-static. Run from the repository root.
set -e
QEMU=${QEMU:-qemu-aarch64-static}
OUT=${OUT:-/tmp/macro_arm64}
mkdir -p "$OUT/o"
SRC="tests/wasm_tests.cpp core/src/mods/WasmDecode.cpp core/src/mods/WasmInstance.cpp core/src/mods/WasmJit.cpp
     core/src/mods/WasmJitX64.cpp core/src/mods/WasmJitArm64.cpp core/src/mods/ModApi.cpp core/src/mods/ModManager.cpp
     core/src/Json.cpp core/src/Log.cpp core/src/Format.cpp core/src/FileSystem.cpp core/src/DirectoryMount.cpp
     core/src/Uri.cpp core/src/Utf8Path.cpp"
for f in $SRC; do
    zig c++ -target aarch64-linux-musl -std=c++20 -O2 -Icore/include -c "$f" -o "$OUT/o/$(echo "$f" | tr / _).o" &
done
wait
zig c++ -target aarch64-linux-musl "$OUT"/o/*.o -o "$OUT/wasm_tests"
"$QEMU" "$OUT/wasm_tests" "$@"

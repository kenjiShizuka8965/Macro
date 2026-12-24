#!/bin/sh
# Runs the wasm runtime tests (spec suite, interpreter + AArch64 JIT) as an aarch64 Linux binary under qemu-user.
# Needs qemu-aarch64(-static) on PATH or QEMU=/path/to/qemu-aarch64-static. Run from the repository root.
set -e
QEMU=${QEMU:-qemu-aarch64-static}
OUT=${OUT:-/tmp/macro_arm64}
mkdir -p "$OUT/o"
SRC="tests/wasm_tests.cpp lib/wasm/src/WasmDecode.cpp lib/wasm/src/WasmInstance.cpp lib/wasm/src/WasmJit.cpp
     lib/wasm/src/WasmJitX64.cpp lib/wasm/src/WasmJitArm64.cpp lib/wasm/src/WasmFuel.cpp lib/wasm/src/WasmBrowser.cpp
     modules/mods/src/ModApi.cpp modules/mods/src/ModManager.cpp modules/mods/src/ModsModule.cpp core/src/ModFiles.cpp core/src/Scheduler.cpp core/src/Ecs.cpp core/src/Events.cpp core/src/Assets.cpp core/src/Settings.cpp core/src/Profiler.cpp core/src/JobSystem.cpp core/src/ThreadBudget.cpp
     core/src/Json.cpp core/src/Log.cpp core/src/Format.cpp core/src/FileSystem.cpp core/src/DirectoryMount.cpp
     core/src/Uri.cpp core/src/Utf8Path.cpp"
for f in $SRC; do
    zig c++ -target aarch64-linux-musl -std=c++20 -O2 -Icore/include -Ilib/wasm/include -Imodules/mods/include -c "$f" -o "$OUT/o/$(echo "$f" | tr / _).o" &
done
wait
zig c++ -target aarch64-linux-musl "$OUT"/o/*.o -o "$OUT/wasm_tests"
"$QEMU" "$OUT/wasm_tests" "$@"

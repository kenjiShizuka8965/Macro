#!/bin/sh
# Syntax + type check of a generated .metal file with clang against a stand-in metal_stdlib (tools/gfx/msl_shim).
# For gfx_tests without a Mac:  MSL_CHECK=tools/gfx/check_msl.sh zig build test
# On a Mac use Apple's compiler: MSL_CHECK="xcrun -sdk macosx metal -c -o /dev/null" zig build test
here=$(dirname "$0")
exec clang++ -std=c++17 -fsyntax-only -Wno-unknown-attributes -Wno-unused-value -I "$here/msl_shim" -x c++ "$1"

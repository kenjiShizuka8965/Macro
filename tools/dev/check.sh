#!/usr/bin/env bash
# Full verification with a one-line-per-step summary (details in /tmp/check-*.log).
#   tools/dev/check.sh [build] [test] [win] [web] [game] [smoke] [cmake]   (no args = all but cmake)
# Expects zig on PATH (or ZIG_DIR); TurboRacers next to MacroEngine.
set -u
cd "$(dirname "$0")/../.."
ENGINE=$PWD; GAME=$ENGINE/../TurboRacers
export PATH=${ZIG_DIR:-/home/claude/tools/zig-x86_64-linux-0.17.1}:$PATH
steps=${*:-build test win web game smoke}
run() { # name, command...
  local name=$1; shift
  local t0=$(date +%s)
  if "$@" > /tmp/check-$name.log 2>&1; then echo "ok   $name ($(( $(date +%s)-t0 ))s)"
  else echo "FAIL $name ($(( $(date +%s)-t0 ))s):"; grep -E "error:|FAIL|failed" /tmp/check-$name.log | grep -v "^failed command" | head -8; fi
}
for s in $steps; do case $s in
  build) run build zig build -Doptimize=fast ;;
  test)  run test zig build test -Doptimize=fast ;;
  win)   run win zig build -Dtarget=x86_64-windows-gnu -Doptimize=fast --prefix /tmp/winout ;;
  web)   run web bash -c "cd '$GAME' && zig build web -Doptimize=fast" ;;
  cmake) run cmake bash -c "python3 tools/dev/gen_cmake.py && cmake -S . -B /tmp/build-cmake -G Ninja -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ >/dev/null && ninja -C /tmp/build-cmake && cd /tmp/build-cmake && ctest --output-on-failure" ;;
  game)  run game bash -c "cd '$GAME' && zig build -Doptimize=fast --prefix /tmp/fast" ;;
  smoke) (pgrep -f "http.server 8124" >/dev/null || (cd "$GAME/zig-out/web" && nohup python3 -m http.server 8124 --bind 127.0.0.1 >/dev/null 2>&1 &)); sleep 1
         n=$(timeout 150 python3 tools/web/web_touch_smoke.py http://localhost:8124/ 250 300 350 400 2>&1 | tee /tmp/check-smoke.log | grep -c "Race built")
         [ "$n" = 2 ] && echo "ok   smoke" || { echo "FAIL smoke (Race built x$n)"; grep -iE "error|missing" /tmp/check-smoke.log | head -5; } ;;
esac; done

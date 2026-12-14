#!/bin/sh
# Snapshot for the user: tools/dev/archive.sh <letter> [date]  -> ../MacroEngine_TurboRacers_<date><letter>.zip
# Removes older snapshots, keeps the notes (MEMORY/HISTORY/TODO/TESTING), skips build output and caches.
set -e
cd "$(dirname "$0")/../../.."
date=${2:-$(date +%Y-%m-%d)}
name="MacroEngine_TurboRacers_${date}${1:?letter}.zip"
rm -f MacroEngine_TurboRacers_*.zip
zip -qr "$name" MacroEngine TurboRacers MEMORY.md HISTORY.md TODO.md TESTING.md \
  -x "*/.zig-cache/*" "*/zig-out/*" "TurboRacers/vs/*" "*/__pycache__/*" "*/.hotreload/*" "MacroEngine/a.out"
echo "$(pwd)/$name"

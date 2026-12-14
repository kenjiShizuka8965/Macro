#!/bin/sh
# Headless screenshot of an app (Xvfb): tools/dev/shot.sh MODEL [renderer=gl] [tag=a]
# env: EXTRA="--anim ..." extra args, WAIT=seconds before F12 (default 5), APP=model_viewer, KEYS="k l" keys before F12.
# Writes /tmp/shots/<tag>.png and /tmp/shot_<tag>.log. Compare with OpenCV, don't look at images.
export DISPLAY=:85
Xvfb :85 -screen 0 1280x720x24 +extension GLX >/dev/null 2>&1 &
XP=$!; sleep 1
BIN="$(cd "$(dirname "$0")/../.." && pwd)/zig-out/bin"
TAG=$(printf %s "${3:-a}" | tr -cd "A-Za-z0-9_.-"); APP=${APP:-model_viewer}; TITLE=$([ "$APP" = model_viewer ] && echo "Model viewer" || echo "UI demo")
mkdir -p /tmp/shots; rm -rf "$HOME/Pictures/$TITLE"
(cd "$BIN" && ./$APP "$1" $EXTRA --renderer ${2:-gl} --size 1280x720 --no-vsync > /tmp/shot_$TAG.log 2>&1) &
sleep ${WAIT:-5}
WID=$(xdotool search --name "${TITLE%% *}" | head -1)
for k in $KEYS; do xdotool key --window $WID $k; sleep 0.3; done
xdotool key --window $WID F12; sleep 1.5
pkill -f "$BIN/$APP" 2>/dev/null; pkill -x $APP 2>/dev/null; sleep 0.5; kill $XP
cp "$HOME/Pictures/$TITLE/"*.png /tmp/shots/$TAG.png && echo /tmp/shots/$TAG.png

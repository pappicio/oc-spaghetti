#!/bin/sh
set -u
PLUGIN_DIR="${OC_PLUGIN_DIR:-$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)}"
. "$PLUGIN_DIR/scripts/common.sh"
pkill -f "scripts/oc-spaghetti" 2>/dev/null || true
if [ -x "$PYTHON" ] && [ -f "$PLUGIN_DIR/scripts/oc_navi.py" ]; then
    OC_NAVI_HOST="$(soc_ip)" "$PYTHON" -I "$PLUGIN_DIR/scripts/oc_navi.py" remove "OC Spaghetti" $PORT "/" "$ICON" 94 || true
fi
SCREEN_CMD=/usr/data/opencreator/bridge/cmd/oc-happyscreen      # its page on the touchscreen
[ ! -x "$SCREEN_CMD" ] || "$SCREEN_CMD" --own remove oc-spaghetti || true
echo "[OC Spaghetti] Stopped. Settings and alert snapshots kept in $DATA_DIR (delete it to reset)."
exit 0

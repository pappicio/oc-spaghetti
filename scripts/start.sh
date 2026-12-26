#!/bin/sh
# OC Spaghetti - runs the native daemon at the lowest CPU priority, so Klipper always comes first.
set -eu
PLUGIN_DIR="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
BIN="$PLUGIN_DIR/scripts/oc-spaghetti"
[ -f "$BIN" ] || { echo "[OC Spaghetti] Native binary missing: $BIN" >&2; exit 1; }
[ -x "$BIN" ] || chmod +x "$BIN" 2>/dev/null || true
exec nice -n 19 "$BIN" --data-dir /usr/data/opencreator/oc_spaghetti_data --port 8793
